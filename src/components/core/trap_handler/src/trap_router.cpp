// The lower-EL EC router, the route tables it dispatches through, and the EL2 fatal-exception entry vec.S
// calls. Data aborts dispatch in data_abort.cpp, the register dump is trap_dump.cpp.

#include "dispatch.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/panic.hpp"
#include "hal/trace.hpp"
#include "nova/arch/esr.hpp"
#include "nova/arch/sysreg_trap.hpp"
#include "nova/arch/trap_context.hpp"
#include "trap_handler/elr_policy.hpp"
#include "trap_handler/sysreg.hpp"
#include "trap_handler/trap_handler.hpp"

#include <array>
#include <cib/top.hpp>
#include <cstdint>
#include <string_view>

namespace nova {

namespace trap {

MmioRoutes g_mmio_routes;

} // namespace trap

namespace {

HvcRoutes    g_hvc_routes;
SysregRoutes g_sysreg_routes;

// One collector for every table this component dispatches: each owner declares its keys, and a refused
// claim (a duplicate, an empty range, a full table) stops the boot before any guest runs.
template <typename Service, typename Table>
void collect(Table& table, const char* kind) noexcept {
  RouteCall<Table> call{.table = &table};
  cib::service<Service>(&call);
  if (call.refused != 0) {
    panic::fail(kind, " route refused at 0x", console::Hex{call.first_refused}, " (", console::Dec{call.refused},
                " refused)");
  }
}

auto dispatch_hvc(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome {
  // SMCCC: the function ID is x0[31:0], not the instruction's immediate. Shared with the SMC conduit, which
  // the router has already stepped over; an HVC needs no advance at all.
  static_assert(trap::elr_policy(esr::ExceptionClass::kHvcAa64) == trap::ElrAdvance::kNone &&
                trap::elr_policy(esr::ExceptionClass::kSmcAa64) == trap::ElrAdvance::kBeforeDispatch);
  const HvcCall call{.ctx = ctx, .func_id = static_cast<std::uint32_t>(ctx->x[0]), .self = self};
  if (const HvcHandler handler = g_hvc_routes.find(call.func_id); handler != nullptr) {
    handler(call);
    return TrapExit::kDone;
  }
  // SMCCC fast calls return in x0–x3; leaving x1–x3 with the guest's arguments violates the convention a
  // caller may rely on.
  ctx->x[0] = kSmcccNotSupported;
  ctx->x[1] = 0;
  ctx->x[2] = 0;
  ctx->x[3] = 0;
  return UnclaimedHvc{.func_id = call.func_id};
}

// The one place a trapped MRS/MSR touches the frame: xzr reads as zero and discards writes.
auto dispatch_sysreg(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome {
  const esr::SysregTrap s       = esr::parse_sysreg_trap(ctx->esr);
  const bool            has_x   = s.rt != esr::kSrtZeroReg;
  SysregCall            call    = {.sysreg = s, .value = s.write && has_x ? ctx->x[s.rt] : 0U, .self = self};
  const SysregHandler   handler = g_sysreg_routes.find(esr::sysreg_key(s));
  if (handler == nullptr || handler(call) == Emulation::kUnclaimed) {
    console::line("[trap_handler] unclaimed guest sysreg trap\n");
    dump_trap_context(ctx);
    return TrapExit::kGuestFault;
  }
  if (!s.write && has_x) {
    ctx->x[s.rt] = call.value;
  }
  // ELR points AT the trapped MSR/MRS. Advance only after successful
  // emulation so fault diagnostics retain the offending instruction.
  static_assert(trap::elr_policy(esr::ExceptionClass::kMsrMrs) == trap::ElrAdvance::kOnClaim);
  ctx->elr += 4;
  return TrapExit::kDone;
}

} // namespace

void trap::collect_routes() noexcept {
  collect<HvcRouteService>(g_hvc_routes, "HVC");
  collect<SysregRouteService>(g_sysreg_routes, "sysreg");
  collect<MmioRouteService>(trap::g_mmio_routes, "MMIO");
}

// Each supported class forwards to its dispatch; WFx, FP/SIMD, unclaimed HVCs and unhandled guest exceptions
// go back to the guest entry.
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
    // Both SMCCC conduits dispatch through the same HVC routes — HCR_EL2.TSC
    // traps the guest's SMC so it never reaches firmware at EL3.
    return dispatch_hvc(ctx, self);

  case esr::ExceptionClass::kWfx:
    return (ctx->esr & esr::kWfxTiWfe) != 0 ? TrapExit::kWfe : TrapExit::kWfi;

  case esr::ExceptionClass::kFpSimd:
    static_assert(trap::elr_policy(esr::ExceptionClass::kFpSimd) == trap::ElrAdvance::kNever);
    return TrapExit::kFpSimd;

  case esr::ExceptionClass::kMsrMrs:
    return dispatch_sysreg(ctx, self);

  case esr::ExceptionClass::kDataAbortLower:
    return trap::dispatch_data_abort(ctx, self);

  default:
    break;
  }

  // Nothing below is routed, so nothing below resumes the instruction: guest classes go back as a guest
  // fault and EL2-origin ones panic. Either way the resume rule is kFault.
  static_assert(trap::elr_policy(esr::ExceptionClass::kInstAbortLower) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kSvcAa64) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kSve) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kBrk) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kUnknown) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kDataAbortCurrent) == trap::ElrAdvance::kFault &&
                trap::elr_policy(esr::ExceptionClass::kSerror) == trap::ElrAdvance::kFault);
  if (esr::is_lower_sync_guest_fault(ec)) {
    console::line("[trap_handler] unhandled guest synchronous exception\n");
    dump_trap_context(ctx);
    return TrapExit::kGuestFault;
  }

  panic::announce("inconsistent lower-EL exception class");
  dump_trap_context(ctx);
  cpu::halt();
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
  nova::cpu::halt();
}

} // extern "C"
