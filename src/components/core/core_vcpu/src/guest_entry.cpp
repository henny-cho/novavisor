// The two lower-EL guest entries vec.S calls. Both name the trapping vCPU once, route, then hand the
// frame over at most once: every switch a handler asked for is committed here, after its work and EOIs.

#include "core_gic/core_gic.hpp"
#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"
#include "trap_handler/trap_handler.hpp"
#include "vcpu_internal.hpp"

namespace nova::vcpu {
namespace {

void finish_trap(const TrapContext& frame, VcpuSlot self, TrapExit exit) noexcept {
  switch (exit) {
  case TrapExit::kDone:
    return;
  case TrapExit::kWfi:
    wait_for_interrupt(self);
    return;
  case TrapExit::kWfe:
    yield_current(); // spin-wait hint: give the core away once
    return;
  case TrapExit::kFpSimd:
    claim_fp(self);
    return;
  case TrapExit::kGuestFault:
    handle_guest_fault(frame, self);
    return;
  }
}

} // namespace
} // namespace nova::vcpu

extern "C" void el2_trap_lower_sync(nova::TrapContext* ctx) noexcept {
  const nova::VcpuSlot self = nova::vcpu::enter_from_guest(ctx);
  nova::vcpu::finish_trap(*ctx, self, nova::trap::route_lower_sync(ctx, self));
  nova::vcpu::commit_switch(ctx);
}

extern "C" void el2_trap_irq(nova::TrapContext* ctx) noexcept {
  // IRQ handlers ask vgic::resident(): an earlier handler in the same drain may retire the guest.
  static_cast<void>(nova::vcpu::enter_from_guest(ctx));
  nova::core_gic::drain();
  nova::vcpu::commit_switch(ctx);
}
