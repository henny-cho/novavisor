// The two lower-EL guest entries vec.S calls. Both name the trapping vCPU once, route, then hand the
// frame over at most once: every switch a handler asked for is committed here, after its work and EOIs.

#include "console_mux/console_mux.hpp"
#include "core_gic/core_gic.hpp"
#include "hal/console.hpp"
#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"
#include "trap_handler/trap_outcome.hpp"
#include "vcpu_internal.hpp"

#include <cstdint>

namespace nova::vcpu {
namespace {

// An HVC no component claimed, charged to the trapping VM's diagnostic budget.
void report_unclaimed_hvc(VcpuSlot self, std::uint32_t func_id) noexcept {
  console_mux::guest_diag(vm_of(self), "trap_handler", "unknown HVC func_id=0x", console::Hex{func_id},
                          " — SMCCC NOT_SUPPORTED");
}

} // namespace
} // namespace nova::vcpu

extern "C" void el2_trap_lower_sync(nova::TrapContext* ctx) noexcept {
  const nova::VcpuSlot    self    = nova::vcpu::enter_from_guest(ctx);
  const nova::TrapOutcome outcome = nova::trap::route_lower_sync(ctx, self);
  switch (outcome.kind) {
  case nova::TrapOutcome::Kind::kDone:
    break;
  case nova::TrapOutcome::Kind::kWfi:
    nova::vcpu::wait_for_interrupt(self);
    break;
  case nova::TrapOutcome::Kind::kWfe:
    nova::vcpu::yield_current(); // spin-wait hint: give the core away once
    break;
  case nova::TrapOutcome::Kind::kFpSimd:
    nova::vcpu::claim_fp(self);
    break;
  case nova::TrapOutcome::Kind::kGuestFault:
    nova::vcpu::handle_guest_fault(self);
    break;
  case nova::TrapOutcome::Kind::kUnclaimedHvc:
    nova::vcpu::report_unclaimed_hvc(self, outcome.func_id);
    break;
  }
  nova::vcpu::commit_switch(ctx);
}

extern "C" void el2_trap_irq(nova::TrapContext* ctx) noexcept {
  // IRQ handlers ask vgic::resident(): an earlier handler in the same drain may retire the guest.
  static_cast<void>(nova::vcpu::enter_from_guest(ctx));
  nova::core_gic::drain();
  nova::vcpu::commit_switch(ctx);
}
