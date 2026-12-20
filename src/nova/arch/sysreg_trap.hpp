#pragma once

// nova/arch/sysreg_trap.hpp
//
// Trapped MSR/MRS syndrome decode (EC 0x18) — the pure half of the
// system-register emulation path (the dispatch lives in trap_handler).
// Split from esr.hpp for the same reason as data_abort.hpp: consumed
// only by sysreg emulation subscribers.
//
// Reference: Arm ARM D17.2.37, "ISS encoding for an exception from
// MSR, MRS, or System instruction execution in AArch64 state". The
// encoding names the register by its (Op0, Op1, CRn, CRm, Op2) tuple
// and the transfer register by Rt (31 = xzr/wzr).
//
// This header has no dependencies beyond <cstdint> and is safe to
// include in host-side GTest builds.

#include <cstdint>

namespace nova::esr {

inline constexpr std::uint64_t kSrOp0Shift = 20U;
inline constexpr std::uint64_t kSrOp0Mask  = 0x3U;
inline constexpr std::uint64_t kSrOp2Shift = 17U;
inline constexpr std::uint64_t kSrOp2Mask  = 0x7U;
inline constexpr std::uint64_t kSrOp1Shift = 14U;
inline constexpr std::uint64_t kSrOp1Mask  = 0x7U;
inline constexpr std::uint64_t kSrCrnShift = 10U;
inline constexpr std::uint64_t kSrCrnMask  = 0xFU;
inline constexpr std::uint64_t kSrRtShift  = 5U;
inline constexpr std::uint64_t kSrRtMask   = 0x1FU;
inline constexpr std::uint64_t kSrCrmShift = 1U;
inline constexpr std::uint64_t kSrCrmMask  = 0xFU;
inline constexpr std::uint64_t kSrReadBit  = 1ULL << 0U; // Direction: 1 = MRS (read)

struct SysregTrap {
  std::uint8_t op0   = 0;
  std::uint8_t op1   = 0;
  std::uint8_t crn   = 0;
  std::uint8_t crm   = 0;
  std::uint8_t op2   = 0;
  std::uint8_t rt    = 0; // kSrtZeroReg (31) = xzr/wzr
  bool         write = false;
};

[[nodiscard]] constexpr auto parse_sysreg_trap(std::uint64_t esr) noexcept -> SysregTrap {
  return SysregTrap{
      .op0   = static_cast<std::uint8_t>((esr >> kSrOp0Shift) & kSrOp0Mask),
      .op1   = static_cast<std::uint8_t>((esr >> kSrOp1Shift) & kSrOp1Mask),
      .crn   = static_cast<std::uint8_t>((esr >> kSrCrnShift) & kSrCrnMask),
      .crm   = static_cast<std::uint8_t>((esr >> kSrCrmShift) & kSrCrmMask),
      .op2   = static_cast<std::uint8_t>((esr >> kSrOp2Shift) & kSrOp2Mask),
      .rt    = static_cast<std::uint8_t>((esr >> kSrRtShift) & kSrRtMask),
      .write = (esr & kSrReadBit) == 0U,
  };
}

// The debug registers MDCR_EL2 traps (Op0 2, Op1 0 and the EL0 DCC at Op1 3): breakpoints, watchpoints,
// MDSCR, OS lock, DCC, claim tags. The trace unit (Op1 1) is not among them.
[[nodiscard]] constexpr auto is_debug(const SysregTrap& s) noexcept -> bool {
  return s.op0 == 2 && (s.op1 == 0 || s.op1 == 3);
}

// PMUv3: PMINTEN*/PMMIR (Op1 0) and PMCR..PMUSERENR (Op1 3) at CRn 9 CRm 12-14, event counters and types
// (Op1 3, CRn 14, CRm 8-15). SPE's PMS*/PMB* (CRn 9 CRm 9-10) are not PMUv3.
[[nodiscard]] constexpr auto is_pmu(const SysregTrap& s) noexcept -> bool {
  return s.op0 == 3 && (s.op1 == 0 || s.op1 == 3) &&
         ((s.crn == 9 && s.crm >= 12 && s.crm <= 14) || (s.op1 == 3 && s.crn == 14 && s.crm >= 8));
}

// CNTP_TVAL/CTL/CVAL_EL0 = S3_3_C14_C2_{0,1,2} — the EL1 physical
// timer bank (trapped by CNTHCTL_EL2.EL1PCEN = 0). The whole crm
// group is the bank: op2 3..7 are unallocated and undef at EL1.
[[nodiscard]] constexpr auto is_cntp_el1_timer(const SysregTrap& s) noexcept -> bool {
  return s.op0 == 3 && s.op1 == 3 && s.crn == 14 && s.crm == 2;
}

} // namespace nova::esr
