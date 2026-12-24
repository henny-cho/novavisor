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
#include <variant>

namespace nova::vcpu {
namespace {

// An HVC no route claimed, charged to the trapping VM's diagnostic budget.
void report_unclaimed_hvc(VcpuSlot self, UnclaimedHvc unclaimed) noexcept {
  console_mux::guest_diag(vm_of(self), "trap_handler", "unknown HVC func_id=0x", console::Hex{unclaimed.func_id},
                          " — SMCCC NOT_SUPPORTED");
}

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
  const nova::VcpuSlot    self    = nova::vcpu::enter_from_guest(ctx);
  const nova::TrapOutcome outcome = nova::trap::route_lower_sync(ctx, self);
  static_assert(std::variant_size_v<nova::TrapOutcome> == 2, "every outcome alternative is handled below");
  if (const auto* exit = std::get_if<nova::TrapExit>(&outcome)) {
    nova::vcpu::finish_trap(*ctx, self, *exit);
  } else if (const auto* unclaimed = std::get_if<nova::UnclaimedHvc>(&outcome)) {
    nova::vcpu::report_unclaimed_hvc(self, *unclaimed);
  }
  nova::vcpu::commit_switch(ctx);
}

extern "C" void el2_trap_irq(nova::TrapContext* ctx) noexcept {
  // IRQ handlers ask vgic::resident(): an earlier handler in the same drain may retire the guest.
  static_cast<void>(nova::vcpu::enter_from_guest(ctx));
  nova::core_gic::drain();
  nova::vcpu::commit_switch(ctx);
}
