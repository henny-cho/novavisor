#include "dma_device/dma_device.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "dma_device/lifecycle_model.hpp"
#include "hal/console.hpp"
#include "hal/dma_device.hpp"
#include "hal/gic.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/sync.hpp"
#include "smmu/smmu.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace nova::dma_device {
namespace {

// The registry's capacity is the ABI's: the image generator refuses an
// inventory above it, so a board cannot describe more devices than this
// tracks.
inline constexpr std::size_t   kMaxDevices = dma::kMaxDevices;
inline constexpr std::uint64_t kTimeoutMs  = 2'000;

namespace device = hw::device;

sync::SpinLock        g_lock;
Registry<kMaxDevices> g_registry;
bool                  g_registry_valid = false;

// dma::InterruptTrigger is the guest-shareable ABI spelling of the same
// two GIC trigger modes as arch::gicv3::SpiTrigger; nova/abi must not
// pull in an arch header, so bridge the two here.
[[nodiscard]] constexpr auto to_spi_trigger(dma::InterruptTrigger trigger) noexcept -> gic::SpiTrigger {
  return trigger == dma::InterruptTrigger::kLevel ? gic::SpiTrigger::kLevel : gic::SpiTrigger::kEdge;
}

// The board's one DMA device has stopped its transfer, with what it wrote visible.
[[nodiscard]] auto drained() noexcept -> bool {
  device::acquire_memory();
  return !device::dma_running();
}

// The device states how it resets. Draining is the only reset this component performs, so a board whose
// device needs another cannot carry it.
static_assert(device::kResetCapability == dma::ResetCapability::kQuiesce, "the board's DMA device resets by draining");

[[nodiscard]] auto interrupt_for_device(dma::DeviceId device_id) noexcept -> const dma::DeviceInterrupt* {
  for (const dma::DeviceInterrupt& interrupt : dma::device_interrupt_table()) {
    if (interrupt.device_id == device_id) {
      return &interrupt;
    }
  }
  return nullptr;
}

[[nodiscard]] auto interrupt_for_physical(std::uint32_t intid) noexcept -> const dma::DeviceInterrupt* {
  for (const dma::DeviceInterrupt& interrupt : dma::device_interrupt_table()) {
    if (interrupt.physical_intid == intid) {
      return &interrupt;
    }
  }
  return nullptr;
}

void mask_interrupt(dma::DeviceId device_id) noexcept {
  if (const dma::DeviceInterrupt* interrupt = interrupt_for_device(device_id); interrupt != nullptr) {
    static_cast<void>(gic::mask_spi(interrupt->physical_intid));
  }
}

void reset_interrupt(dma::DeviceId device_id) noexcept {
  if (const dma::DeviceInterrupt* interrupt = interrupt_for_device(device_id); interrupt != nullptr) {
    static_cast<void>(gic::mask_spi(interrupt->physical_intid));
    device::clear_interrupts();
    static_cast<void>(gic::clear_pending_spi(interrupt->physical_intid));
  }
}

[[nodiscard]] auto prepare_interrupt(dma::DeviceId device_id, VmId vm) noexcept -> bool {
  const dma::DeviceInterrupt* interrupt = interrupt_for_device(device_id);
  if (interrupt == nullptr) {
    return true;
  }
  reset_interrupt(device_id);
  return gic::configure_spi(interrupt->physical_intid, vcpu::owner(boot_slot(vm)), to_spi_trigger(interrupt->trigger));
}

void log_state(VmId vm, std::string_view state, std::uint64_t generation = 0) noexcept {
  if (generation != 0U) {
    console::line("[dma] VM ", console::Dec{vm.raw()}, " ", state, " generation ", console::Dec{generation}, "\n");
  } else {
    console::line("[dma] VM ", console::Dec{vm.raw()}, " ", state, "\n");
  }
}

// What one walk over a VM's entries found: the devices it collected, and
// the verdict that stopped it. kSkip means nothing stopped it, so the
// collected devices are the whole set that walk is responsible for.
struct ScanOutcome {
  std::array<dma::DeviceId, kMaxDevices> device_ids{};
  std::size_t                            count   = 0;
  ScanAction                             verdict = ScanAction::kSkip;

  [[nodiscard]] constexpr auto complete() const noexcept -> bool { return verdict == ScanAction::kSkip; }

  [[nodiscard]] constexpr auto devices() const noexcept -> std::span<const dma::DeviceId> {
    return {device_ids.data(), count};
  }
};

// The one walk over the entries a VM owns: classify each, run `act` on
// the collected ones, and stop at the first entry the walk cannot act
// on. Runs under g_lock, so `act` must not touch hardware.
template <typename Classify, typename Act>
[[nodiscard]] auto scan_owned(VmId vm, Classify classify, Act act) noexcept -> ScanOutcome {
  ScanOutcome outcome{};
  for (Entry& entry : g_registry.entries()) {
    if (entry.owner_vm != vm) {
      continue;
    }
    const ScanAction action = classify(entry);
    switch (action) {
    case ScanAction::kSkip:
      continue;
    case ScanAction::kFail:
    case ScanAction::kPending:
      outcome.verdict = action;
      return outcome;
    case ScanAction::kCollect:
      act(entry);
      outcome.device_ids[outcome.count++] = entry.device_id;
    }
  }
  return outcome;
}

// Both quiesce walks ask the same question of an entry.
[[nodiscard]] auto quiescing_action(const Entry& entry) noexcept -> ScanAction {
  return classify_quiescing(entry.state, entry.bus_master_blocked);
}

// A quiesce walk that stopped answers the caller with its verdict.
[[nodiscard]] constexpr auto quiesce_result(ScanAction verdict) noexcept -> QuiesceResult {
  return verdict == ScanAction::kFail ? QuiesceResult::kFailed : QuiesceResult::kPending;
}

void fail_vm(VmId vm, const char* reason) noexcept {
  ScanOutcome scan{};
  {
    sync::Guard guard{g_lock};
    // Isolation touches every device the VM still holds, whatever
    // lifecycle state it is in.
    scan = scan_owned(
        vm,
        [](const Entry& entry) noexcept {
          return entry.state == State::kUnavailable ? ScanAction::kSkip : ScanAction::kCollect;
        },
        [](const Entry&) noexcept {});
    g_registry.fail_owner(vm);
  }
  for (const dma::DeviceId device_id : scan.devices()) {
    reset_interrupt(device_id);
    static_cast<void>(device::disable_bus_master()); // best effort: the VM is isolated either way
  }
  static_cast<void>(smmu::quarantine_vm(vm));
  console::line("[dma] VM ", console::Dec{vm.raw()}, " isolated: ", reason, "\n");
}

[[nodiscard]] auto complete_quiesce(VmId vm) noexcept -> QuiesceResult {
  ScanOutcome scan{};
  {
    sync::Guard guard{g_lock};
    scan = scan_owned(vm, quiescing_action, [](const Entry&) noexcept {});
  }
  if (!scan.complete()) {
    return quiesce_result(scan.verdict);
  }

  // The registry holds only the board's device, and draining resets it.
  if (scan.count != 0 && !drained()) {
    return QuiesceResult::kPending;
  }

  ScanOutcome detaching{};
  {
    sync::Guard guard{g_lock};
    detaching = scan_owned(vm, quiescing_action, [](Entry& entry) noexcept { entry.state = State::kDetaching; });
  }
  if (!detaching.complete()) {
    return quiesce_result(detaching.verdict);
  }
  if (detaching.count == 0) {
    return QuiesceResult::kComplete;
  }
  if (!smmu::detach_vm(vm)) {
    fail_vm(vm, "stream detach");
    return QuiesceResult::kFailed;
  }
  static_cast<void>(smmu::poll_events());
  {
    sync::Guard guard{g_lock};
    for (Entry& entry : g_registry.entries()) {
      if (entry.owner_vm == vm && entry.state == State::kDetaching) {
        entry.state      = State::kQuiesced;
        entry.generation = 0;
      }
    }
  }
  log_state(vm, "quiesced");
  return QuiesceResult::kComplete;
}

} // namespace

// Probe and configure one device. Runs unlocked at boot: init is
// single-core, and prepare_interrupt programs the GIC — hardware MMIO
// must not sit under the registry spinlock.
[[nodiscard]] auto probe_device(dma::DeviceId device_id, VmId owner_vm) noexcept -> State {
  if (!device::present()) {
    return State::kUnavailable;
  }
  if (!device::configure_bar()) {
    console::write("[dma] device configuration failed\n");
    return State::kFailed;
  }
  if (!prepare_interrupt(device_id, owner_vm)) {
    console::write("[dma] interrupt configuration failed\n");
    return State::kFailed;
  }
  return State::kQuiesced;
}

void init() noexcept {
  bool valid = false;
  {
    sync::Guard guard{g_lock}; // every registry mutation takes the lock, init included
    valid            = g_registry.load(dma::assignment_table(), device::kDmaDeviceId, vm_id);
    g_registry_valid = valid;
  }
  if (!valid) {
    console::write("[dma] device registry configuration failed\n");
    return;
  }

  for (Entry& entry : g_registry.entries()) {
    const State probed = probe_device(entry.device_id, entry.owner_vm);
    sync::Guard guard{g_lock};
    entry.state              = probed;
    entry.bus_master_blocked = probed == State::kQuiesced;
  }
}

auto begin_quiesce(VmId vm) noexcept -> QuiesceResult {
  for (const dma::Assignment& assignment : dma::assignment_table()) {
    if (assignment.vm == vm.raw()) {
      mask_interrupt(assignment.device_id);
    }
  }

  ScanOutcome scan{};
  bool        pending = false;
  {
    sync::Guard guard{g_lock};
    if (!g_registry_valid) {
      return QuiesceResult::kFailed;
    }
    scan = scan_owned(
        vm,
        [&pending](const Entry& entry) noexcept {
          const ScanAction action = classify_begin_quiesce(entry.state);
          if (action != ScanAction::kPending) {
            return action;
          }
          // Already mid-quiesce: not this walk's device, but the VM still
          // has to converge through complete_quiesce.
          pending = true;
          return ScanAction::kSkip;
        },
        [](Entry& entry) noexcept {
          entry.state              = State::kQuiescing;
          entry.deadline           = hyp_timer::deadline_after_ms(kTimeoutMs);
          entry.bus_master_blocked = false;
        });
  }
  if (!scan.complete()) {
    return QuiesceResult::kFailed; // the only verdict left that stops this walk
  }

  for (const dma::DeviceId device_id : scan.devices()) {
    reset_interrupt(device_id);
    if (!device::disable_bus_master()) {
      fail_vm(vm, "bus-master disable");
      return QuiesceResult::kFailed;
    }
    sync::Guard guard{g_lock};
    if (Entry* entry = g_registry.find(device_id); entry != nullptr && entry->state == State::kQuiescing) {
      entry->bus_master_blocked = true;
    }
  }
  return pending || scan.count != 0 ? complete_quiesce(vm) : QuiesceResult::kComplete;
}

auto poll_quiesce(VmId vm) noexcept -> QuiesceResult {
  ScanOutcome   scan{};
  std::uint64_t deadline = UINT64_MAX;
  {
    sync::Guard guard{g_lock};
    if (!g_registry_valid) {
      return QuiesceResult::kFailed;
    }
    scan = scan_owned(vm, quiescing_action, [&deadline](const Entry& entry) noexcept {
      if (entry.deadline < deadline) {
        deadline = entry.deadline;
      }
    });
  }
  if (!scan.complete()) {
    return quiesce_result(scan.verdict);
  }
  if (scan.count == 0) {
    return QuiesceResult::kComplete;
  }
  if (!drained()) {
    if (hyp_timer::now() < deadline) {
      return QuiesceResult::kPending;
    }
    fail_vm(vm, "device drain timeout");
    return QuiesceResult::kFailed;
  }
  return complete_quiesce(vm);
}

auto resume_vm(VmId vm, std::uint64_t generation) noexcept -> bool {
  ScanOutcome scan{};
  {
    sync::Guard guard{g_lock};
    if (!g_registry_valid || generation == 0U || g_registry.owner_failed(vm)) {
      return false;
    }
    if (g_registry.owner_active(vm, generation)) {
      return true;
    }
    scan = scan_owned(
        vm, [](const Entry& entry) noexcept { return classify_resume(entry.state); },
        [](Entry& entry) noexcept { entry.state = State::kResuming; });
  }
  // Resume never defers: a stopped walk means some entry is not quiesced.
  if (!scan.complete()) {
    return false;
  }
  if (scan.count == 0) {
    return true;
  }

  static_cast<void>(smmu::poll_events());
  if (!smmu::attach_vm(vm, generation)) {
    fail_vm(vm, "stream attach");
    return false;
  }
  for (const dma::DeviceId device_id : scan.devices()) {
    if (!prepare_interrupt(device_id, vm)) {
      fail_vm(vm, "interrupt prepare");
      return false;
    }
    if (!device::enable_bus_master()) {
      fail_vm(vm, "bus-master enable");
      return false;
    }
  }
  {
    sync::Guard guard{g_lock};
    for (Entry& entry : g_registry.entries()) {
      if (entry.owner_vm == vm && entry.state == State::kResuming) {
        entry.generation         = generation;
        entry.state              = State::kActive;
        entry.bus_master_blocked = false;
      }
    }
  }
  for (const dma::DeviceId device_id : scan.devices()) {
    if (const dma::DeviceInterrupt* interrupt = interrupt_for_device(device_id);
        interrupt != nullptr && !gic::unmask_spi(interrupt->physical_intid)) {
      fail_vm(vm, "interrupt unmask");
      return false;
    }
  }
  log_state(vm, "resumed", generation);
  return true;
}

auto can_start(VmId vm) noexcept -> bool {
  sync::Guard guard{g_lock};
  return g_registry_valid && !g_registry.owner_failed(vm);
}

auto is_active(VmId vm, std::uint64_t generation) noexcept -> bool {
  sync::Guard guard{g_lock};
  return g_registry_valid && g_registry.owner_active(vm, generation);
}

auto start_dma(dma::DeviceId device_id, VmId vm, std::uint64_t generation, std::uint64_t source,
               std::uint64_t destination, std::uint64_t count, bool to_ram) noexcept -> bool {
  sync::Guard  guard{g_lock};
  const Entry* entry = g_registry.find(device_id);
  const bool   ok = g_registry_valid && entry != nullptr && entry->owner_vm == vm && entry->state == State::kActive &&
                  generation != 0U && entry->generation == generation &&
                  device::start_dma(source, destination, count, to_ram);
  // A transaction leaving the device for the SMMU. The address is the
  // one the device is given, which is the IPA the SMMU translates.
  if (ok) {
    trace_emit(NOVA_TRACE_EV_DMA_START, static_cast<std::uint32_t>(vm.raw()), to_ram ? source : destination, count);
  }
  return ok;
}

} // namespace nova::dma_device

namespace nova {

// Which device belongs to which VM, and where each one is in its
// lifecycle.
void dma_device_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&dma_device::g_registry, sizeof dma_device::g_registry);
}

// One route per physical INTID of the link-time device table, which the image generator keeps distinct.
void dma_device_component::irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  for (const dma::DeviceInterrupt& interrupt : dma::device_interrupt_table()) {
    call->declare(interrupt.physical_intid, &dma_device_component::handle_irq);
  }
}

void dma_device_component::handle_irq(const IrqCall& call) noexcept {
  const dma::DeviceInterrupt* interrupt = dma_device::interrupt_for_physical(call.intid);
  if (interrupt == nullptr) {
    std::unreachable(); // routed only for INTIDs declared from the same table
  }
  static_cast<void>(gic::mask_spi(interrupt->physical_intid));

  std::optional<VmId> vm;
  std::uint64_t       generation = 0;
  {
    sync::Guard              guard{dma_device::g_lock};
    const dma_device::Entry* entry = dma_device::g_registry.find(interrupt->device_id);
    if (dma_device::g_registry_valid && entry != nullptr && entry->state == dma_device::State::kActive) {
      vm         = entry->owner_vm;
      generation = entry->generation;
    }
  }
  if (!vm) {
    return;
  }
  switch (vgic::post_spi_tracked(*vm, interrupt->virtual_intid, interrupt->physical_intid, generation)) {
  case vgic::PostResult::kPosted:
  case vgic::PostResult::kTargetOff: // an SPI is VM-global: never reported for one
    return;
  case vgic::PostResult::kConflict:
    dma_device::fail_vm(*vm, "virtual interrupt held by another source");
    return;
  case vgic::PostResult::kInvalid:
    dma_device::fail_vm(*vm, "virtual interrupt binding invalid");
    return;
  }
}

void dma_device_component::handle_virtual_eoi(VirtualEoiCall* call) noexcept {
  const VmId vm = vm_of(call->slot);
  for (const dma::DeviceInterrupt& interrupt : dma::device_interrupt_table()) {
    if (interrupt.physical_intid != call->token.physical_intid || interrupt.virtual_intid != call->virtual_intid) {
      continue;
    }
    call->handled = true;
    bool current  = false;
    {
      sync::Guard              guard{dma_device::g_lock};
      const dma_device::Entry* entry = dma_device::g_registry.find(interrupt.device_id);
      current                        = dma_device::g_registry_valid && entry != nullptr && entry->owner_vm == vm &&
                entry->state == dma_device::State::kActive && entry->generation == call->token.generation;
    }
    if (current) {
      static_cast<void>(gic::clear_pending_spi(interrupt.physical_intid));
      if (!gic::unmask_spi(interrupt.physical_intid)) {
        dma_device::fail_vm(vm, "interrupt rearm");
      }
    }
    return;
  }
}

// The DMA half of VM power. Claiming every request tells the caller a
// device stack is present; the per-op answers are the same ones VM
// lifecycle used to call directly.
void dma_device_component::handle_quiesce(DmaQuiesceCall* call) noexcept {
  call->handled = true;
  switch (call->op) {
  case DmaQuiesceOp::kBegin:
    call->result = dma_device::begin_quiesce(call->vm);
    return;
  case DmaQuiesceOp::kPoll:
    call->result = dma_device::poll_quiesce(call->vm);
    return;
  case DmaQuiesceOp::kResume:
    call->result =
        dma_device::resume_vm(call->vm, call->generation) ? DmaQuiesceResult::kComplete : DmaQuiesceResult::kFailed;
    return;
  case DmaQuiesceOp::kCanStart:
    call->result = dma_device::can_start(call->vm) ? DmaQuiesceResult::kComplete : DmaQuiesceResult::kFailed;
    return;
  }
}

} // namespace nova
