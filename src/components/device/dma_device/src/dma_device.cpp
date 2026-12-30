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
#include <optional>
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

// dma::InterruptTrigger is the guest-shareable ABI spelling of the same
// two GIC trigger modes as arch::gicv3::SpiTrigger; nova/abi must not
// pull in an arch header, so bridge the two here.
[[nodiscard]] constexpr auto to_spi_trigger(dma::InterruptTrigger trigger) noexcept -> gic::SpiTrigger {
  return trigger == dma::InterruptTrigger::kLevel ? gic::SpiTrigger::kLevel : gic::SpiTrigger::kEdge;
}

// The device has stopped its transfer, with what it wrote visible.
[[nodiscard]] auto drained() noexcept -> bool {
  device::acquire_memory();
  return !device::dma_running();
}

// The device states how it resets. Draining is the only reset this component performs, so a board whose
// device needs another cannot carry it.
static_assert(device::kResetCapability == dma::ResetCapability::kQuiesce, "the board's DMA device resets by draining");

// The device's interrupt as this run assigned it; null when no VM owns the device.
[[nodiscard]] auto interrupt() noexcept -> const dma::DeviceInterrupt* {
  for (const dma::DeviceInterrupt& candidate : dma::device_interrupt_table()) {
    if (candidate.device_id == device::kDmaDeviceId) {
      return &candidate;
    }
  }
  return nullptr;
}

// Masked, and cleared at the device and the distributor. False when the mask or the clear did not take.
[[nodiscard]] auto reset_interrupt() noexcept -> bool {
  const dma::DeviceInterrupt* const irq = interrupt();
  if (irq == nullptr) {
    return true;
  }
  const bool masked = gic::mask_spi(irq->physical_intid);
  device::clear_interrupts();
  return gic::clear_pending_spi(irq->physical_intid) && masked;
}

// Cleared, masked and routed to the owner's boot core.
[[nodiscard]] auto prepare_interrupt(VmId vm) noexcept -> bool {
  const dma::DeviceInterrupt* const irq = interrupt();
  return irq == nullptr || (reset_interrupt() && gic::configure_spi(irq->physical_intid, vcpu::owner(boot_slot(vm)),
                                                                    to_spi_trigger(irq->trigger)));
}

[[nodiscard]] auto unmask_interrupt() noexcept -> bool {
  const dma::DeviceInterrupt* const irq = interrupt();
  return irq == nullptr || gic::unmask_spi(irq->physical_intid);
}

void fail_vm(VmId vm, std::string_view reason) noexcept {
  {
    sync::Guard guard{g_lock};
    g_device.fail();
  }
  // Best effort: the VM is isolated either way.
  static_cast<void>(reset_interrupt());
  static_cast<void>(device::disable_bus_master());
  smmu::block_vm(vm);
  console::line("[dma] VM ", console::Dec{vm.raw()}, " isolated: ", reason, "\n");
}

// Probes and configures the device behind its blocked streams.
[[nodiscard]] auto bring_up(VmId owner) noexcept -> State {
  if (!device::present()) {
    return State::kUnavailable;
  }
  if (!device::configure_bar()) {
    console::line("[dma] device configuration failed\n");
    return State::kFailed;
  }
  if (!prepare_interrupt(owner)) {
    console::line("[dma] interrupt configuration failed\n");
    return State::kFailed;
  }
  return State::kQuiesced;
}

} // namespace

void init() noexcept {
  if (const std::optional<VmId> owner = dma::owner_of(dma::assignment_table(), device::kDmaDeviceId)) {
    const State state = bring_up(*owner);
    sync::Guard guard{g_lock};
    g_device = {.owner = owner, .state = state};
  }
}

auto quiesce(VmId vm) noexcept -> QuiesceResult {
  if (snapshot().owner != vm) {
    return QuiesceResult::kComplete;
  }
  bool started = false;
  {
    sync::Guard guard{g_lock};
    started = g_device.drain(hyp_timer::deadline_after_ms(kTimeoutMs));
  }
  if (started) {
    if (!reset_interrupt()) {
      fail_vm(vm, "interrupt reset");
      return QuiesceResult::kFailed;
    }
    if (!device::disable_bus_master()) {
      fail_vm(vm, "bus-master disable");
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
    fail_vm(vm, "device drain timeout");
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
  console::line("[dma] VM ", console::Dec{vm.raw()}, " quiesced\n");
  return QuiesceResult::kComplete;
}

auto resume_vm(VmId vm, std::uint64_t instance) noexcept -> bool {
  const Device now = snapshot();
  if (now.owner != vm || now.state == State::kUnavailable) {
    return true;
  }
  if (now.state != State::kQuiesced) {
    return false;
  }

  static_cast<void>(smmu::poll_events());
  smmu::attach_vm(vm, instance);
  if (!prepare_interrupt(vm)) {
    fail_vm(vm, "interrupt prepare");
    return false;
  }
  if (!device::enable_bus_master()) {
    fail_vm(vm, "bus-master enable");
    return false;
  }
  bool active = false;
  {
    sync::Guard guard{g_lock};
    active = g_device.activate();
  }
  if (!active || !unmask_interrupt()) {
    fail_vm(vm, "activation");
    return false;
  }
  if (instance == kProbeInstance) {
    console::line("[dma] VM ", console::Dec{vm.raw()}, " resumed for the boot check\n");
  } else {
    console::line("[dma] VM ", console::Dec{vm.raw()}, " resumed generation ", console::Dec{instance}, "\n");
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
  call->declare(&dma_device::g_device, sizeof dma_device::g_device);
}

void dma_device_component::irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  if (const dma::DeviceInterrupt* const irq = dma_device::interrupt()) {
    call->declare(irq->physical_intid, &dma_device_component::handle_irq);
  }
}

void dma_device_component::handle_irq(const IrqCall& call) noexcept {
  const bool                        masked = gic::mask_spi(call.intid);
  const dma::DeviceInterrupt* const irq    = dma_device::interrupt();
  const dma_device::Device          now    = dma_device::snapshot();
  if (irq == nullptr || !now.owner || now.state == dma_device::State::kUnavailable ||
      now.state == dma_device::State::kFailed) {
    return;
  }
  if (!masked) { // a level left open would arrive again without end
    dma_device::fail_vm(*now.owner, "interrupt mask");
    return;
  }
  if (now.state != dma_device::State::kActive) {
    return;
  }
  switch (vgic::post_spi_tracked(*now.owner, irq->virtual_intid, irq->physical_intid)) {
  case vgic::PostResult::kPosted:
  case vgic::PostResult::kTargetOff: // an SPI is VM-global: never reported for one
    return;
  case vgic::PostResult::kConflict:
    dma_device::fail_vm(*now.owner, "virtual interrupt held by another source");
    return;
  case vgic::PostResult::kInvalid:
    dma_device::fail_vm(*now.owner, "virtual interrupt binding invalid");
    return;
  }
}

void dma_device_component::handle_virtual_eoi(const VirtualEoiCall* call) noexcept {
  const VmId                        vm  = vm_of(call->slot);
  const dma::DeviceInterrupt* const irq = dma_device::interrupt();
  if (irq == nullptr || irq->physical_intid != call->eoi.physical_intid ||
      irq->virtual_intid != call->eoi.virtual_intid || !dma_device::snapshot().serves(vm)) {
    return;
  }
  if (!gic::clear_pending_spi(irq->physical_intid) || !dma_device::unmask_interrupt()) {
    dma_device::fail_vm(vm, "interrupt rearm");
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
