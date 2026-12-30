// ESR_EL2 field extraction and routing policy, and the trapped MSR/MRS matchers.

#include "nova/arch/esr.hpp"
#include "nova/arch/sysreg_trap.hpp"

#include <cstdint>
#include <gtest/gtest.h>

using namespace nova::esr;

TEST(LowerSyncPolicy, GuestOriginatedClassesAreIsolated) {
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kUnknown));
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kSvcAa64));
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kSve));
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kInstAbortLower));
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kPcAlign));
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kSpAlign));
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kBrkptLower));
  EXPECT_TRUE(is_lower_sync_guest_fault(ExceptionClass::kBrk));
}

TEST(LowerSyncPolicy, HypervisorInvariantClassesStayFatal) {
  EXPECT_FALSE(is_lower_sync_guest_fault(ExceptionClass::kInstAbortCurrent));
  EXPECT_FALSE(is_lower_sync_guest_fault(ExceptionClass::kDataAbortCurrent));
  EXPECT_FALSE(is_lower_sync_guest_fault(ExceptionClass::kBrkptCurrent));
  EXPECT_FALSE(is_lower_sync_guest_fault(ExceptionClass::kSoftstepCurrent));
  EXPECT_FALSE(is_lower_sync_guest_fault(ExceptionClass::kWatchptCurrent));
  EXPECT_FALSE(is_lower_sync_guest_fault(ExceptionClass::kSerror));
}

// The class comes from bits 31:26 and from nowhere else: neither the
// ISS below the field nor the RES0 half above it may reach the routing
// decision.
TEST(Esr, TheClassIsBits31To26Alone) {
  constexpr std::uint64_t hvc = static_cast<std::uint64_t>(ExceptionClass::kHvcAa64) << kEcShift;
  static_assert(get_ec(hvc) == ExceptionClass::kHvcAa64);
  static_assert(get_ec(static_cast<std::uint64_t>(ExceptionClass::kDataAbortLower) << kEcShift) ==
                ExceptionClass::kDataAbortLower);
  static_assert(get_ec(hvc | NOVA_ESR_ISS_MASK) == ExceptionClass::kHvcAa64);       // syndrome bits below
  static_assert(get_ec(hvc | (0xFFFF'FFFFULL << 32U)) == ExceptionClass::kHvcAa64); // reserved bits above
  static_assert(get_ec(0) == ExceptionClass::kUnknown);                             // a blank syndrome claims nothing
}

// ---------------------------------------------------------------------------
// Trapped MSR/MRS syndrome (EC 0x18)
// ---------------------------------------------------------------------------

namespace {

// Build an EC 0x18 ISS from the register tuple (Direction 0 = write).
constexpr auto sysreg_iss(std::uint64_t op0, std::uint64_t op1, std::uint64_t crn, std::uint64_t crm, std::uint64_t op2,
                          std::uint64_t rt, bool read) -> std::uint64_t {
  return (op0 << 20U) | (op2 << 17U) | (op1 << 14U) | (crn << 10U) | (rt << 5U) | (crm << 1U) | (read ? 1U : 0U);
}

} // namespace

TEST(ParseSysregTrap, DecodesIccSgi1rWrite) {
  // ICC_SGI1R_EL1 = S3_0_C12_C11_5, written through x7.
  const auto s = nova::esr::parse_sysreg_trap(sysreg_iss(3, 0, 12, 11, 5, 7, /*read=*/false));
  EXPECT_EQ(s.op0, 3U);
  EXPECT_EQ(s.op1, 0U);
  EXPECT_EQ(s.crn, 12U);
  EXPECT_EQ(s.crm, 11U);
  EXPECT_EQ(s.op2, 5U);
  EXPECT_TRUE(s.write);
  EXPECT_EQ(s.rt, 7U);
}

TEST(ParseSysregTrap, ReadDirectionAndNeighbourRegistersDecodeApart) {
  const auto read = nova::esr::parse_sysreg_trap(sysreg_iss(3, 0, 12, 11, 5, 7, /*read=*/true));
  EXPECT_FALSE(read.write);

  // ICC_ASGI1R_EL1 (op2=6) differs only in op2.
  const auto asgi = nova::esr::parse_sysreg_trap(sysreg_iss(3, 0, 12, 11, 6, 7, false));
  EXPECT_EQ(asgi.op2, 6U);
  EXPECT_EQ(asgi.crm, 11U);
}

namespace {

// Whether a trapped access's key falls in `bank`, decoded from its ISS the way the router does.
auto in_bank(const nova::esr::SysregBank& bank, std::uint64_t op0, std::uint64_t op1, std::uint64_t crn,
             std::uint64_t crm, std::uint64_t op2) -> bool {
  const std::uint16_t key =
      nova::esr::sysreg_key(nova::esr::parse_sysreg_trap(sysreg_iss(op0, op1, crn, crm, op2, 1, false)));
  return bank.lo <= key && key <= bank.hi;
}

} // namespace

TEST(SysregKey, PacksTheTupleTheSyndromeCarries) {
  const auto s = nova::esr::parse_sysreg_trap(sysreg_iss(3, 0, 12, 11, 5, 7, true));
  EXPECT_EQ(nova::esr::sysreg_key(s), nova::esr::sysreg_key(3, 0, 12, 11, 5));
  EXPECT_EQ(nova::esr::sysreg_key(3, 7, 15, 15, 7), 0xFFFFU); // every field fills its bits exactly
  EXPECT_LT(nova::esr::sysreg_key(3, 0, 12, 11, 5), nova::esr::sysreg_key(3, 0, 12, 11, 6)); // Op2 lowest
}

TEST(SysregKey, DebugAndPmuBanksCoverExactlyTheTrappedRegisters) {
  using nova::esr::kDebugEl0, nova::esr::kDebugEl1, nova::esr::kPmuEl0, nova::esr::kPmuEl1, nova::esr::kPmuEvents;
  EXPECT_TRUE(in_bank(kDebugEl1, 2, 0, 0, 2, 2));    // MDSCR_EL1
  EXPECT_TRUE(in_bank(kDebugEl1, 2, 0, 1, 0, 4));    // OSLAR_EL1
  EXPECT_TRUE(in_bank(kDebugEl0, 2, 3, 0, 1, 0));    // MDCCSR_EL0 (DCC)
  EXPECT_TRUE(in_bank(kPmuEl0, 3, 3, 9, 12, 0));     // PMCR_EL0
  EXPECT_TRUE(in_bank(kPmuEl0, 3, 3, 9, 14, 0));     // PMUSERENR_EL0
  EXPECT_TRUE(in_bank(kPmuEl1, 3, 0, 9, 14, 1));     // PMINTENSET_EL1
  EXPECT_TRUE(in_bank(kPmuEvents, 3, 3, 14, 15, 7)); // PMCCFILTR_EL0
  for (const nova::esr::SysregBank& bank : {kDebugEl1, kDebugEl0, kPmuEl1, kPmuEl0, kPmuEvents}) {
    EXPECT_FALSE(in_bank(bank, 3, 0, 12, 11, 5)); // ICC_SGI1R_EL1
    EXPECT_FALSE(in_bank(bank, 3, 3, 14, 2, 1));  // CNTP_CTL_EL0
    EXPECT_FALSE(in_bank(bank, 3, 3, 14, 3, 1));  // CNTV_CTL_EL0
    EXPECT_FALSE(in_bank(bank, 3, 0, 9, 10, 0));  // PMBLIMITR_EL1 (SPE)
    EXPECT_FALSE(in_bank(bank, 3, 0, 9, 9, 0));   // PMSCR_EL1 (SPE)
    EXPECT_FALSE(in_bank(bank, 3, 3, 9, 15, 0));  // past CRm 14
    EXPECT_FALSE(in_bank(bank, 3, 3, 14, 7, 0));  // below the counters
    EXPECT_FALSE(in_bank(bank, 3, 0, 14, 8, 0));  // counters are Op1 3
    EXPECT_FALSE(in_bank(bank, 3, 1, 9, 12, 0));  // no PMU at Op1 1
    EXPECT_FALSE(in_bank(bank, 2, 1, 0, 1, 0));   // TRCPRGCTLR_EL1 (trace)
  }
}

TEST(ParseSysregTrap, RtThirtyOneIsZeroRegister) {
  const auto s = nova::esr::parse_sysreg_trap(sysreg_iss(3, 0, 12, 11, 5, 31, false));
  EXPECT_EQ(s.rt, 31U);
}

TEST(SysregKey, CntpBankIsTheWholeTimerGroupAndNothingNext) {
  // CNTP_TVAL/CTL/CVAL_EL0 = S3_3_C14_C2_{0,1,2}; Op2 3..7 are unallocated in the same group.
  for (std::uint64_t op2 = 0; op2 <= 7; ++op2) {
    EXPECT_TRUE(in_bank(nova::esr::kCntpTimer, 3, 3, 14, 2, op2));
  }
  EXPECT_FALSE(in_bank(nova::esr::kCntpTimer, 3, 3, 14, 3, 1)); // CNTV_CTL_EL0, the guest's live timer
  EXPECT_FALSE(in_bank(nova::esr::kCntpTimer, 3, 3, 14, 0, 1)); // CNTPCT_EL0, the counter
}
