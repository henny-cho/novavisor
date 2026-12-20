// Host-side GTest suite for the ESR_EL2 routing policy and the trapped
// MSR/MRS syndrome matchers. Field extraction and the TrapContext
// layout are pinned by static_asserts in their own headers, so every
// build checks them; what remains here is the policy each syndrome
// feeds.
//
// Depends only on <cstdint> — no bare-metal headers required.

#include "nova/arch/esr.hpp"
#include "nova/arch/sysreg_trap.hpp"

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

TEST(ParseSysregTrap, DebugAndPmuPredicatesCoverExactlyTheirBanks) {
  using nova::esr::is_debug, nova::esr::is_pmu, nova::esr::parse_sysreg_trap;
  EXPECT_TRUE(is_debug(parse_sysreg_trap(sysreg_iss(2, 0, 0, 2, 2, 1, false))));    // MDSCR_EL1
  EXPECT_TRUE(is_debug(parse_sysreg_trap(sysreg_iss(2, 0, 1, 0, 4, 1, false))));    // OSLAR_EL1
  EXPECT_TRUE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 3, 9, 12, 0, 1, true))));      // PMCR_EL0
  EXPECT_TRUE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 3, 9, 14, 0, 1, false))));     // PMUSERENR_EL0
  EXPECT_TRUE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 0, 9, 14, 1, 1, false))));     // PMINTENSET_EL1
  EXPECT_TRUE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 3, 14, 15, 7, 1, false))));    // PMCCFILTR_EL0
  EXPECT_FALSE(is_debug(parse_sysreg_trap(sysreg_iss(3, 0, 12, 11, 5, 1, false)))); // ICC_SGI1R_EL1
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 3, 14, 2, 1, 1, false))));    // CNTP_CTL_EL0
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 3, 14, 3, 1, 1, false))));    // CNTV_CTL_EL0
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 0, 9, 10, 0, 1, false))));    // PMBLIMITR_EL1 (SPE)
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 0, 9, 9, 0, 1, false))));     // PMSCR_EL1 (SPE)
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 3, 9, 15, 0, 1, false))));    // past CRm 14
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 3, 14, 7, 0, 1, false))));    // below the counters
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 0, 14, 8, 0, 1, false))));    // counters are Op1 3
  EXPECT_FALSE(is_pmu(parse_sysreg_trap(sysreg_iss(3, 1, 9, 12, 0, 1, false))));    // no PMU at Op1 1
  EXPECT_FALSE(is_debug(parse_sysreg_trap(sysreg_iss(2, 1, 0, 1, 0, 1, false))));   // TRCPRGCTLR_EL1 (trace)
  EXPECT_TRUE(is_debug(parse_sysreg_trap(sysreg_iss(2, 3, 0, 1, 0, 1, true))));     // MDCCSR_EL0 (DCC)
}

TEST(ParseSysregTrap, RtThirtyOneIsZeroRegister) {
  const auto s = nova::esr::parse_sysreg_trap(sysreg_iss(3, 0, 12, 11, 5, 31, false));
  EXPECT_EQ(s.rt, 31U);
}

TEST(ParseSysregTrap, MatchesCntpEl1TimerBank) {
  // CNTP_TVAL/CTL/CVAL_EL0 = S3_3_C14_C2_{0,1,2}, reads and writes alike.
  for (std::uint64_t op2 = 0; op2 <= 2; ++op2) {
    EXPECT_TRUE(nova::esr::is_cntp_el1_timer(nova::esr::parse_sysreg_trap(sysreg_iss(3, 3, 14, 2, op2, 1, false))));
    EXPECT_TRUE(nova::esr::is_cntp_el1_timer(nova::esr::parse_sysreg_trap(sysreg_iss(3, 3, 14, 2, op2, 1, true))));
  }
}

TEST(ParseSysregTrap, CntvAndCounterRegistersAreNotCntp) {
  // CNTV_CTL_EL0 (S3_3_C14_C3_1) is the guest's live timer — never claimed.
  EXPECT_FALSE(nova::esr::is_cntp_el1_timer(nova::esr::parse_sysreg_trap(sysreg_iss(3, 3, 14, 3, 1, 1, false))));
  // CNTPCT_EL0 (S3_3_C14_C0_1) is the counter, not the timer bank.
  EXPECT_FALSE(nova::esr::is_cntp_el1_timer(nova::esr::parse_sysreg_trap(sysreg_iss(3, 3, 14, 0, 1, 1, true))));
}
