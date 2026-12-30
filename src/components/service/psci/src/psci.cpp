#include "psci/psci.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"
#include "psci/psci_model.hpp"
#include "psci/smccc_model.hpp"
#include "vm_power/vm_power.hpp"

#include <cstdint>
#include <optional>

namespace nova {
namespace {

void log_power_event(VmId vm, const char* what) noexcept {
  console::line("[psci] VM ", vm, what);
}

// CPU_ON's answer for each start outcome.
[[nodiscard]] auto cpu_on_status(vm_power::StartResult result) noexcept -> std::int32_t {
  switch (result) {
  case vm_power::StartResult::kAccepted:
    return PSCI_SUCCESS;
  case vm_power::StartResult::kAlreadyOn:
    return PSCI_ALREADY_ON;
  case vm_power::StartResult::kOnPending:
    return PSCI_ON_PENDING;
  case vm_power::StartResult::kDenied:
    return PSCI_DENIED;
  case vm_power::StartResult::kFailed:
    break;
  }
  return PSCI_INTERNAL_FAILURE;
}

// The sibling a PSCI target MPIDR names in the caller's VM; shared by CPU_ON and AFFINITY_INFO.
[[nodiscard]] auto sibling(VmId vm, std::uint64_t mpidr) noexcept -> std::optional<VcpuSlot> {
  return psci::target_vcpu(mpidr).and_then([vm](std::uint64_t t) noexcept { return vcpu_slot(vm, t); });
}

} // namespace

void psci_component::hvc_routes(RouteCall<HvcRoutes>* call) noexcept {
  call->declare(smccc::kRangeLo, smccc::kRangeHi, &psci_component::handle_smccc);
  call->declare(psci::kRangeLo, psci::kRangeHi, &psci_component::handle_hvc);
  call->declare(psci::kRangeLo | PSCI_FN_SMC64, psci::kRangeHi | PSCI_FN_SMC64, &psci_component::handle_hvc);
}

void psci_component::handle_smccc(const HvcCall& call) noexcept {
  call.ctx->x[0] = smccc::dispatch(call.func_id, call.ctx->x[1], cpu::speculation());
}

void psci_component::handle_hvc(const HvcCall& call) noexcept {
  const psci::Verdict v = psci::dispatch(call.func_id, call.ctx->x[1]);
  // The power call itself, not the SMCCC arch service: the edge is about a VM's power state changing.
  trace_emit(NOVA_TRACE_EV_PSCI, call.func_id, call.ctx->x[1], static_cast<std::uint64_t>(v.action));
  const VcpuSlot self = call.self;
  const VmId     vm   = vm_of(self);

  switch (v.action) {
  case psci::Action::kSystemOff:
    // Never returns: the caller retires first, and a reset already in flight concludes as a stop.
    log_power_event(vm, " system_off\n");
    vm_power::stop_current(self);
    return;
  case psci::Action::kSystemReset:
    // Accepted resets do not return: the live frame is replaced by the
    // fresh boot context, or the caller is retired. A request collision
    // can still report INTERNAL_FAILURE to the guest.
    log_power_event(vm, " system_reset\n");
    if (vm_power::reset(vm, lifecycle::Origin::kGuest) != vm_power::LifecycleResult::kAccepted) {
      call.ctx->x[0] = static_cast<std::uint64_t>(PSCI_INTERNAL_FAILURE);
    }
    return;
  case psci::Action::kCpuOn: {
    // The target names a sibling vCPU of the calling VM; the start is
    // affinity-routed (a remote SUCCESS means "accepted" — the caller
    // observes the boot through its own synchronization, per SMP
    // firmware convention).
    const std::optional<VcpuSlot> target = sibling(vm, call.ctx->x[1]);
    call.ctx->x[0]                       = static_cast<std::uint64_t>(
        target ? cpu_on_status(vm_power::cpu_on(*target, call.ctx->x[2], call.ctx->x[3])) : PSCI_INVALID_PARAMETERS);
    return;
  }
  case psci::Action::kCpuOff:
    // Does not return to the caller — only this vCPU retires; its
    // siblings keep running. The last vCPU promotes this to VM stop so
    // assigned DMA cannot survive without an owner.
    vm_power::cpu_off(self);
    return;
  case psci::Action::kCpuSuspend:
    // Standby is a trapped WFI by another name: the same wait, so the two cannot differ. x0 must read
    // PSCI_SUCCESS on wake, and the exit saves the frame with it.
    call.ctx->x[0] = v.ret;
    vcpu::wait_for_interrupt(self);
    return;
  case psci::Action::kAffinityInfo: {
    const std::optional<VcpuSlot> target = sibling(vm, call.ctx->x[1]);
    if (!target) {
      call.ctx->x[0] = static_cast<std::uint64_t>(PSCI_INVALID_PARAMETERS);
    } else {
      switch (vcpu::state_of(*target)) {
      case sched::State::kOff:
        call.ctx->x[0] = PSCI_AFFINITY_OFF;
        break;
      case sched::State::kOnPending:
        call.ctx->x[0] = PSCI_AFFINITY_ON_PENDING;
        break;
      case sched::State::kReady:
      case sched::State::kRunning:
      case sched::State::kBlocked:
      case sched::State::kOffPending: // on until its retire
        call.ctx->x[0] = PSCI_AFFINITY_ON;
        break;
      }
    }
    return;
  }
  case psci::Action::kNone:
    call.ctx->x[0] = v.ret;
    return;
  }
}

} // namespace nova
