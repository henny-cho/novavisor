// The lower-EL EC router and the EL2 fatal-exception entry vec.S calls. Data aborts dispatch in
// data_abort.cpp, the register dump is trap_dump.cpp.

#include "dispatch.hpp"
#include "hal/console.hpp"
#include "hal/panic.hpp"
#include "hal/trace.hpp"
#include "nova/arch/esr.hpp"
#include "nova/arch/sysreg_trap.hpp"
#include "nova/arch/trap_context.hpp"
#include "nova/panic.hpp"
#include "trap_handler/elr_policy.hpp"
#include "trap_handler/sysreg.hpp"
#include "trap_handler/trap_handler.hpp"

#include <array>
#include <cib/top.hpp>
#include <cstdint>
#include <string_view>

namespace nova {

namespace {

// A guest can call any function ID as fast as it likes, so an
// unconditional log line per call lets one VM flood the shared console
// (Linux probes some IDs on every context switch). Report each ID once.
std::array<std::uint32_t, 8> g_unknown_reported{};

void report_unknown_hvc(std::uint32_t func_id) noexcept {
  for (const std::uint32_t seen : g_unknown_reported) {
    if (seen == func_id) {
      return;
    }
  }
  for (std::uint32_t& slot : g_unknown_reported) {
    if (slot == 0U) {
      slot = func_id;
      break;
    }
  }
  console::line("[trap_handler] unknown HVC func_id=0x", console::Hex{func_id}, " — SMCCC NOT_SUPPORTED\n");
}

void dispatch_hvc(TrapContext* ctx, VcpuSlot self) noexcept {
  // SMCCC: the function ID lives in x0 (bits 31:0); the `hvc #imm16`
  // instruction's own immediate (ESR_EL2.ISS) is conventionally 0 and
  // is NOT the function selector.
  //
  // Shared with the SMC conduit, which the router has already stepped
  // over; an HVC needs no advance at all. Handlers that halt (HVC_EXIT)
  // never return through this path anyway.
  static_assert(trap::elr_policy(esr::ExceptionClass::kHvcAa64) == trap::ElrAdvance::kNone &&
                trap::elr_policy(esr::ExceptionClass::kSmcAa64) == trap::ElrAdvance::kBeforeDispatch);
  HvcCall call{.ctx = ctx, .func_id = static_cast<std::uint32_t>(ctx->x[0]), .self = self, .handled = false};
  cib::service<HvcService>(&call);

  if (!call.handled) {
    // SMCCC fast calls return in x0–x3; leaving x1–x3 with the guest's
    // arguments violates the convention a caller may rely on.
    ctx->x[0] = kSmcccNotSupported;
    ctx->x[1] = 0;
    ctx->x[2] = 0;
    ctx->x[3] = 0;
    report_unknown_hvc(call.func_id);
  }
}

void dispatch_sysreg(TrapContext* ctx, VcpuSlot self) noexcept {
  SysregCall call{.ctx = ctx, .sysreg = esr::parse_sysreg_trap(ctx->esr), .self = self, .handled = false};
  cib::service<SysregService>(&call);

  if (!call.handled) {
    console::write("[trap_handler] unclaimed guest sysreg trap\n");
    dump_trap_context(ctx);
    trap::dispatch_guest_fault(ctx, self);
    return;
  }

  // ELR points AT the trapped MSR/MRS. Advance only after successful
  // emulation so fault diagnostics retain the offending instruction.
  static_assert(trap::elr_policy(esr::ExceptionClass::kMsrMrs) == trap::ElrAdvance::kOnClaim);
  ctx->elr += 4;
}

} // namespace

// Each supported class forwards to its dispatch; WFx and FP/SIMD go back to the guest entry, and
// unhandled guest exceptions are isolated through GuestFaultService.
auto trap::route_lower_sync(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome {
  const auto ec = esr::get_ec(ctx->esr);
  // Before the ELR policy moves anything: the syndrome and fault address
  // as the exception arrived, not as the handler left them.
  trace_emit(NOVA_TRACE_EV_TRAP, static_cast<std::uint32_t>(ec), ctx->esr, ctx->far);

  // Classes whose ELR must be stepped over before their handler runs
  // (trap_handler/elr_policy.hpp owns the full matrix). Exactly the two
  // conduits that arrive with ELR at the trapped instruction qualify —
  // stepping an HVC here would make the guest skip the instruction after
  // it, and stepping a data abort would skip the access being emulated.
  static_assert(trap::elr_policy(esr::ExceptionClass::kSmcAa64) == trap::ElrAdvance::kBeforeDispatch &&
                trap::elr_policy(esr::ExceptionClass::kWfx) == trap::ElrAdvance::kBeforeDispatch &&
                trap::elr_policy(esr::ExceptionClass::kHvcAa64) != trap::ElrAdvance::kBeforeDispatch &&
                trap::elr_policy(esr::ExceptionClass::kFpSimd) != trap::ElrAdvance::kBeforeDispatch &&
                trap::elr_policy(esr::ExceptionClass::kMsrMrs) != trap::ElrAdvance::kBeforeDispatch &&
                trap::elr_policy(esr::ExceptionClass::kDataAbortLower) == trap::ElrAdvance::kPerHandler);
  if (trap::elr_policy(ec) == trap::ElrAdvance::kBeforeDispatch) {
    ctx->elr += 4;
  }

  switch (ec) {
  case esr::ExceptionClass::kHvcAa64:
  case esr::ExceptionClass::kSmcAa64:
    // Both SMCCC conduits fan out to the same subscribers — HCR_EL2.TSC
    // traps the guest's SMC so it never reaches firmware at EL3.
    dispatch_hvc(ctx, self);
    return {};

  case esr::ExceptionClass::kWfx:
    return {.kind = (ctx->esr & esr::kWfxTiWfe) != 0 ? TrapOutcome::Kind::kWfe : TrapOutcome::Kind::kWfi};

  case esr::ExceptionClass::kFpSimd:
    static_assert(trap::elr_policy(esr::ExceptionClass::kFpSimd) == trap::ElrAdvance::kNever);
    return {.kind = TrapOutcome::Kind::kFpSimd};

  case esr::ExceptionClass::kMsrMrs:
    dispatch_sysreg(ctx, self);
    return {};

  case esr::ExceptionClass::kDataAbortLower:
    trap::dispatch_data_abort(ctx, self);
    return {};

  default:
    break;
  }

  // Nothing below is routed, so nothing below resumes the instruction:
  // guest classes are isolated through GuestFaultService and EL2-origin
  // ones panic. Either way the resume rule is kFault.
  static_assert(trap::elr_policy(esr::ExceptionClass::kInstAbortLower) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kSvcAa64) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kSve) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kBrk) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kUnknown) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kDataAbortCurrent) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kSerror) == trap::ElrAdvance::kFault);
  if (esr::is_lower_sync_guest_fault(ec)) {
    console::write("[trap_handler] unhandled guest synchronous exception\n");
    dump_trap_context(ctx);
    trap::dispatch_guest_fault(ctx, self);
    return {};
  }

  panic::announce("inconsistent lower-EL exception class");
  dump_trap_context(ctx);
  halt();
}

namespace {

// Slot names, indexed by vector offset / 0x80 (see vec.S).
constexpr std::array<std::string_view, 16> kVectorNames{
    "el2t_sync",  "el2t_irq",  "el2t_fiq",  "el2t_serror",  "el2h_sync", "el2h_irq", "el2h_fiq", "el2h_serror",
    "lower_sync", "lower_irq", "lower_fiq", "lower_serror", "a32_sync",  "a32_irq",  "a32_fiq",  "a32_serror",
};

} // namespace

} // namespace nova

extern "C" {

// Every vector with no recovery path funnels here (vec.S TRAP_FATAL_BODY).
// The dump follows the headline, so this claims through announce() and
// halts itself rather than through fail().
void el2_trap_fatal(nova::TrapContext* ctx, std::uint64_t vector) noexcept {
  nova::panic::announce("EL2 fatal exception: vector ",
                        vector < nova::kVectorNames.size() ? nova::kVectorNames[vector] : "?");
  nova::dump_trap_context(ctx);
  nova::halt();
}

} // extern "C"
