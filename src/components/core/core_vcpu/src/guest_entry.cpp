// The two lower-EL guest entries vec.S calls. Both name the trapping vCPU once, route, then hand the
// frame over at most once: every switch a handler asked for is committed here, after its work and EOIs.

#include "core_gic/core_gic.hpp"
#include "nova/arch/trap_context.hpp"
#include "trap_handler/trap_outcome.hpp"
#include "vcpu_internal.hpp"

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
  }
  nova::vcpu::commit_switch(ctx);
}

extern "C" void el2_trap_irq(nova::TrapContext* ctx) noexcept {
  // IRQ handlers ask vgic::resident(): an earlier handler in the same drain may retire the guest.
  static_cast<void>(nova::vcpu::enter_from_guest(ctx));
  nova::core_gic::drain();
  nova::vcpu::commit_switch(ctx);
}
