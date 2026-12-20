// HVC_TIMER_SET arms the calling vCPU's own soft-timer one-shot; its expiry becomes that vCPU's virtual
// timer interrupt (vINTID 27). No vCPU can hold another's timer.

#include "core_timer/core_timer.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/esr.hpp"
#include "nova/arch/trap_context.hpp"
#include "soft_timer/soft_timer.hpp"

#include <cstdint>
#include <optional>

namespace nova {
namespace {

// One TIMER_SET one-shot per vCPU, armed and cancelled on that vCPU's affinity core.
DomainArray<VcpuSlot, soft_timer::Timer> g_timer_set;

// Retire and reseed cancel this timer, so the slot still names the life that armed it.
void on_timer_set(VcpuSlot slot) noexcept {
  static_cast<void>(vcpu::post_virq(slot, kGuestTimerVintid)); // a timer PPI re-asserts on the next re-arm
}

} // namespace

void core_timer_component::handle_hvc(HvcCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->func_id != NOVA_HVC_FN_TIMER_SET) {
    return; // not ours — leave unclaimed for other subscribers
  }
  call->handled       = true;
  const VcpuSlot self = call->self;
  soft_timer::arm<&on_timer_set>(g_timer_set[self], hyp_timer::deadline_after(call->ctx->x[1]), self);
  call->ctx->x[0] = 0; // SMCCC success: no other vCPU can hold this timer
}

void core_timer_component::on_vcpu_reset(VcpuResetCall* call) noexcept {
  soft_timer::cancel(g_timer_set[call->slot]);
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
    static_cast<void>(vcpu::post_virq(*resident, kGuestTimerVintid)); // a timer PPI re-asserts on the next re-arm
  }
}

} // namespace nova
