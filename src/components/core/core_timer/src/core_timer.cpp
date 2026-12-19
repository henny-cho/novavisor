// HVC_TIMER_SET arms a soft-timer slot whose expiry becomes the arming guest's virtual timer
// interrupt (vINTID 27); the legacy slot is single, so it has one owner at a time.

#include "core_timer/core_timer.hpp"

#include "core_timer/legacy_slot_model.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/cpu.hpp"
#include "hal/timer.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/esr.hpp"
#include "nova/arch/trap_context.hpp"
#include "soft_timer/soft_timer.hpp"

#include <cstdint>
#include <optional>

namespace nova {
namespace {

DomainArray<cpu::CpuId, core_timer::LegacySlot> g_legacy;

// Legacy-slot expiry (runs in soft_timer's IRQ drain). False from
// post_virq only when the owner exited meanwhile — nobody to notify.
void on_timer_set_expiry(TrapContext* /*ctx*/, std::uint64_t owner) noexcept {
  core_timer::release(g_legacy[cpu::id()]);
  if (const std::optional<VcpuSlot> slot = VcpuSlot::from(owner)) { // armed with a slot's own raw()
    static_cast<void>(vcpu::post_virq(*slot, kGuestTimerVintid));   // refused only when the owner exited
  }
}

} // namespace

void core_timer_component::handle_hvc(HvcCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->func_id != NOVA_HVC_FN_TIMER_SET) {
    return; // not ours — leave unclaimed for other subscribers
  }
  call->handled = true;

  core_timer::LegacySlot& slot = g_legacy[cpu::id()];
  if (!core_timer::try_claim(slot, vcpu::current_slot().raw())) {
    call->ctx->x[0] = kSmcccNotSupported; // one-shot busy on behalf of another VCPU
    return;
  }

  soft_timer::arm(soft_timer::kSlotLegacyTimer, hyp_timer::now() + call->ctx->x[1], &on_timer_set_expiry,
                  static_cast<std::uint64_t>(slot.owner));
  call->ctx->x[0] = 0; // SMCCC success
}

void core_timer_component::handle_sysreg(SysregCall* call) noexcept {
  if (!esr::is_cntp_el1_timer(call->sysreg)) {
    return; // not ours — leave unclaimed for other subscribers
  }
  call->handled = true;

  // The EL1 physical timer bank is RAZ/WI: guests keep time through
  // CNTV only, but OS init code commonly parks CNTP defensively (e.g.
  // CVAL = ~0) before choosing a timer — swallow instead of halting.
  if (!call->sysreg.write && call->sysreg.rt != esr::kSrtZeroReg) {
    call->ctx->x[call->sysreg.rt] = 0;
  }
}

void core_timer_component::handle_irq(IrqCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->intid != kGuestTimerVintid) {
    return; // not ours (CNTHP belongs to soft_timer)
  }
  call->handled = true;

  // Native guest CNTV expiry. The firing timer is by construction the
  // resident VCPU's (a non-resident VCPU's CNTV state sits parked in
  // its EL1 bank and cannot meet the condition). Mask the level
  // assertion, then reflect the PPI as its virtual counterpart; the
  // guest clears IMASK when it re-arms CNTV_CTL.
  hyp_timer::mask_guest_virtual_timer();
  if (const std::optional<VcpuSlot> resident = vcpu::resident()) {
    static_cast<void>(vcpu::post_virq(*resident, kGuestTimerVintid)); // the resident is on and local
  }
}

} // namespace nova
