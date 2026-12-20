#pragma once

// Trapped MSR/MRS syndrome decode (EC 0x18) and the encoding key the sysreg route table claims ranges of;
// the dispatch lives in trap_handler. Arm ARM D17.2.37: the register is its (Op0, Op1, CRn, CRm, Op2)
// tuple, the transfer register Rt (31 = xzr/wzr). Host-testable: <cstdint> only.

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

// Op0:Op1:CRn:CRm:Op2 packed with Op2 lowest, so one CRm group (and one Op1 block) is one contiguous range.
[[nodiscard]] constexpr auto sysreg_key(unsigned op0, unsigned op1, unsigned crn, unsigned crm, unsigned op2) noexcept
    -> std::uint16_t {
  return static_cast<std::uint16_t>((op0 << 14U) | (op1 << 11U) | (crn << 7U) | (crm << 3U) | op2);
}

[[nodiscard]] constexpr auto sysreg_key(const SysregTrap& s) noexcept -> std::uint16_t {
  return sysreg_key(s.op0, s.op1, s.crn, s.crm, s.op2);
}

// An inclusive range of encodings one owner claims.
struct SysregBank {
  std::uint16_t lo;
  std::uint16_t hi;
};

// The debug registers MDCR_EL2 traps: Op0 2 at Op1 0 (breakpoints, watchpoints, MDSCR, OS lock, claim tags)
// and Op1 3 (the EL0 DCC). The trace unit (Op1 1) is not among them.
inline constexpr SysregBank kDebugEl1 = {.lo = sysreg_key(2, 0, 0, 0, 0), .hi = sysreg_key(2, 0, 15, 15, 7)};
inline constexpr SysregBank kDebugEl0 = {.lo = sysreg_key(2, 3, 0, 0, 0), .hi = sysreg_key(2, 3, 15, 15, 7)};

// PMUv3: PMINTEN*/PMMIR (Op1 0) and PMCR..PMUSERENR (Op1 3) at CRn 9 CRm 12-14, event counters and types
// (Op1 3, CRn 14, CRm 8-15). SPE's PMS*/PMB* (CRn 9 CRm 9-10) are not PMUv3.
inline constexpr SysregBank kPmuEl1    = {.lo = sysreg_key(3, 0, 9, 12, 0), .hi = sysreg_key(3, 0, 9, 14, 7)};
inline constexpr SysregBank kPmuEl0    = {.lo = sysreg_key(3, 3, 9, 12, 0), .hi = sysreg_key(3, 3, 9, 14, 7)};
inline constexpr SysregBank kPmuEvents = {.lo = sysreg_key(3, 3, 14, 8, 0), .hi = sysreg_key(3, 3, 14, 15, 7)};

// CNTP_TVAL/CTL/CVAL_EL0 = S3_3_C14_C2_{0,1,2}, the EL1 physical timer bank (trapped by
// CNTHCTL_EL2.EL1PCEN = 0). The whole CRm group is the bank: Op2 3..7 are unallocated and undef at EL1.
inline constexpr SysregBank kCntpTimer = {.lo = sysreg_key(3, 3, 14, 2, 0), .hi = sysreg_key(3, 3, 14, 2, 7)};

} // namespace nova::esr
