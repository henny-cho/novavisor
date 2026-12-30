#include "dma_device/dma_device.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "dma_device/device_model.hpp"
#include "hal/console.hpp"
#include "hal/dma_device.hpp"
#include "hal/gic.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/sync.hpp"
#include "smmu/smmu.hpp"

#include <cstdint>
#include <string_view>

namespace nova::dma_device {
namespace {

inline constexpr std::uint64_t kTimeoutMs = 2'000;

namespace device = hw::device;

sync::SpinLock g_lock; // the owner's core steps the state; EOIs, transfers and failures reach it from any other
Device         g_device;

[[nodiscard]] auto snapshot() noexcept -> Device {
  sync::Guard guard{g_lock};
  return g_device;
}

// The device has stopped its transfer, with what it wrote visible: draining is its only reset.
[[nodiscard]] auto drained() noexcept -> bool {
  device::acquire_memory();
  return !device::dma_running();
}

// The device as this image assigned it; null when no VM owns it.
[[nodiscard]] auto assigned() noexcept -> const dma::AssignedDevice* {
  return dma::find_device(dma::device_table(), device::kDmaDeviceId);
}

// Masked, and cleared at the device and the distributor. False when the mask or the clear did not take.
[[nodiscard]] auto reset_interrupt(const dma::AssignedDevice& mine) noexcept -> bool {
  const bool masked = gic::mask_spi(mine.physical_intid);
  device::clear_interrupts();
  return gic::clear_pending_spi(mine.physical_intid) && masked;
}

// Cleared, masked and routed to the owner's boot core.
[[nodiscard]] auto prepare_interrupt(const dma::AssignedDevice& mine) noexcept -> bool {
  return reset_interrupt(mine) &&
         gic::configure_spi(mine.physical_intid, vcpu::owner(boot_slot(mine.owner)), mine.trigger);
}

void fail_owner(const dma::AssignedDevice& mine, std::string_view reason) noexcept {
  {
    sync::Guard guard{g_lock};
    g_device.fail();
  }
  // Best effort: the VM is isolated either way.
  static_cast<void>(reset_interrupt(mine));
  static_cast<void>(device::disable_bus_master());
  smmu::block_vm(mine.owner);
  console::line("[dma] VM ", mine.owner, " isolated: ", reason, "\n");
}

// Probes and configures the device behind its blocked streams.
[[nodiscard]] auto bring_up(const dma::AssignedDevice& mine) noexcept -> State {
  if (!device::present()) {
    return State::kUnavailable;
  }
  if (!device::configure_bar()) {
    console::line("[dma] device configuration failed\n");
    return State::kFailed;
  }
  if (!prepare_interrupt(mine)) {
    console::line("[dma] interrupt configuration failed\n");
    return State::kFailed;
  }
  return State::kQuiesced;
}

} // namespace

void init() noexcept {
  if (const dma::AssignedDevice* const mine = assigned()) {
    const State state = bring_up(*mine);
    sync::Guard guard{g_lock};
    g_device = {.owner = mine->owner, .state = state};
  }
}

auto quiesce(VmId vm) noexcept -> QuiesceResult {
  const dma::AssignedDevice* const mine = assigned();
  if (mine == nullptr || mine->owner != vm) {
    return QuiesceResult::kComplete;
  }
  bool started = false;
  {
    sync::Guard guard{g_lock};
    started = g_device.drain(hyp_timer::deadline_after_ms(kTimeoutMs));
  }
  if (started) {
    if (!reset_interrupt(*mine)) {
      fail_owner(*mine, "interrupt reset");
      return QuiesceResult::kFailed;
    }
    if (!device::disable_bus_master()) {
      fail_owner(*mine, "bus-master disable");
      return QuiesceResult::kFailed;
    }
  }

  const Device now = snapshot();
  if (now.state != State::kDraining) {
    return now.state == State::kFailed ? QuiesceResult::kFailed : QuiesceResult::kComplete;
  }
  if (!drained()) {
    if (hyp_timer::now() < now.deadline) {
      return QuiesceResult::kPending;
    }
    fail_owner(*mine, "device drain timeout");
    return QuiesceResult::kFailed;
  }
  smmu::block_vm(vm);
  static_cast<void>(smmu::poll_events());
  {
    sync::Guard guard{g_lock};
    if (!g_device.settle()) {
      return QuiesceResult::kFailed;
    }
  }
  console::line("[dma] VM ", vm, " quiesced\n");
  return QuiesceResult::kComplete;
}

auto resume_vm(VmId vm, std::uint64_t instance) noexcept -> bool {
  const dma::AssignedDevice* const mine = assigned();
  const Device                     now  = snapshot();
  if (mine == nullptr || mine->owner != vm || now.state == State::kUnavailable) {
    return true;
  }
  if (now.state != State::kQuiesced) {
    return false;
  }

  static_cast<void>(smmu::poll_events());
  smmu::attach_vm(vm, instance);
  if (!prepare_interrupt(*mine)) {
    fail_owner(*mine, "interrupt prepare");
    return false;
  }
  if (!device::enable_bus_master()) {
    fail_owner(*mine, "bus-master enable");
    return false;
  }
  bool active = false;
  {
    sync::Guard guard{g_lock};
    active = g_device.activate();
  }
  if (!active || !gic::unmask_spi(mine->physical_intid)) {
    fail_owner(*mine, "activation");
    return false;
  }
  if (instance == kProbeInstance) {
    console::line("[dma] VM ", vm, " resumed for the boot check\n");
  } else {
    console::line("[dma] VM ", vm, " resumed generation ", console::Dec{instance}, "\n");
  }
  return true;
}

auto start_dma(VmId vm, std::uint64_t source, std::uint64_t destination, std::uint64_t count, bool to_ram) noexcept
    -> bool {
  sync::Guard guard{g_lock};
  const bool  ok = g_device.serves(vm) && device::start_dma(source, destination, count, to_ram);
  // A transaction leaving the device for the SMMU. The address is the
  // one the device is given, which is the IPA the SMMU translates.
  if (ok) {
    trace_emit(NOVA_TRACE_EV_DMA_START, static_cast<std::uint32_t>(vm.raw()), to_ram ? source : destination, count);
  }
  return ok;
}

} // namespace nova::dma_device

namespace nova {

// Which VM owns the device and where it is in its lifecycle.
void dma_device_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(dma_device::g_device);
}

void dma_device_component::irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  if (const dma::AssignedDevice* const mine = dma_device::assigned()) {
    call->declare(mine->physical_intid, &dma_device_component::handle_irq);
  }
}

void dma_device_component::handle_irq(const IrqCall& call) noexcept {
  const bool                       masked = gic::mask_spi(call.intid);
  const dma::AssignedDevice* const mine   = dma_device::assigned();
  const dma_device::Device         now    = dma_device::snapshot();
  if (mine == nullptr || now.state == dma_device::State::kUnavailable || now.state == dma_device::State::kFailed) {
    return;
  }
  if (!masked) { // a level left open would arrive again without end
    dma_device::fail_owner(*mine, "interrupt mask");
    return;
  }
  if (now.state != dma_device::State::kActive) {
    return;
  }
  switch (vgic::post_spi_tracked(mine->owner, mine->virtual_intid, mine->physical_intid)) {
  case vgic::PostResult::kPosted:
  case vgic::PostResult::kTargetOff: // an SPI is VM-global: never reported for one
    return;
  case vgic::PostResult::kConflict:
    dma_device::fail_owner(*mine, "virtual interrupt held by another source");
    return;
  case vgic::PostResult::kInvalid:
    dma_device::fail_owner(*mine, "virtual interrupt binding invalid");
    return;
  }
}

void dma_device_component::handle_virtual_eoi(const VirtualEoiCall* call) noexcept {
  const dma::AssignedDevice* const mine = dma_device::assigned();
  if (mine == nullptr || mine->physical_intid != call->eoi.physical_intid ||
      mine->virtual_intid != call->eoi.virtual_intid || !dma_device::snapshot().serves(vm_of(call->slot))) {
    return;
  }
  if (!gic::clear_pending_spi(mine->physical_intid) || !gic::unmask_spi(mine->physical_intid)) {
    dma_device::fail_owner(*mine, "interrupt rearm");
  }
}

// The DMA half of VM power: each op maps to one dma_device call.
void dma_device_component::handle_quiesce(DmaQuiesceCall* call) noexcept {
  switch (call->op) {
  case DmaQuiesceOp::kQuiesce:
    call->result = dma_device::quiesce(call->vm);
    return;
  case DmaQuiesceOp::kResume:
    call->result =
        dma_device::resume_vm(call->vm, call->instance) ? DmaQuiesceResult::kComplete : DmaQuiesceResult::kFailed;
    return;
  }
}

} // namespace nova
