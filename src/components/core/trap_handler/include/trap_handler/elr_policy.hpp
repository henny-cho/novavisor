#pragma once

// ELR_EL2 advance per trapped class (Arm ARM D1.11): some arrive past the instruction, some are stepped over
// before dispatch, some re-execute it. The whole class-to-advance matrix is this one switch.

#include "nova/arch/esr.hpp"

namespace nova::trap {

// How the router treats ELR_EL2 for a trapped class.
enum class ElrAdvance : std::uint8_t {
  kNone,           // arrives already past the instruction — leave it alone
  kBeforeDispatch, // step over the instruction before the handler runs
  kNever,          // stays at the instruction so returning re-executes it
  kOnClaim,        // stepped over only after its route emulated it
  kPerHandler,     // the emulation path owns the advance
  kFault,          // not routed here — escalated as a guest fault
};

[[nodiscard]] constexpr auto elr_policy(esr::ExceptionClass ec) noexcept -> ElrAdvance {
  switch (ec) {
  case esr::ExceptionClass::kHvcAa64:
    // ELR_EL2 already points to the instruction AFTER the HVC — an
    // advance here would make the guest skip its next instruction.
    return ElrAdvance::kNone;

  // Second PSCI conduit (HCR_EL2.TSC). Unlike HVC, ELR points AT the
  // trapped smc — step over it before the shared HVC dispatch.
  case esr::ExceptionClass::kSmcAa64:
  // Step over the wfi/wfe so the guest resumes after it, whether the
  // handler returns immediately or parks the vCPU first.
  case esr::ExceptionClass::kWfx:
    return ElrAdvance::kBeforeDispatch;

  case esr::ExceptionClass::kFpSimd:
    // Once the handler has made FP access legal, returning re-executes
    // the trapped instruction successfully.
    return ElrAdvance::kNever;

  case esr::ExceptionClass::kMsrMrs:
    // Advance only after successful emulation, so fault diagnostics
    // retain the offending MSR/MRS.
    return ElrAdvance::kOnClaim;

  case esr::ExceptionClass::kDataAbortLower:
    // The MMIO decode knows the instruction length and whether the
    // access was emulated at all — it advances, or faults the guest.
    return ElrAdvance::kPerHandler;

  default:
    // Unrouted: a guest-origin class returns to the guest entry as a fault and is retired, never resumed;
    // an EL2 origin panics.
    return ElrAdvance::kFault;
  }
}

} // namespace nova::trap
