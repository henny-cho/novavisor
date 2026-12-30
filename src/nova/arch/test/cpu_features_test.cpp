// What the PE offers: the silicon EL2 refuses to run on, and the speculation fields with the SMCCC verdict each
// earns.

#include "nova/arch/cpu_contract.hpp"
#include "nova/arch/cpu_features.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using namespace nova::arch;

// CSV2 at [59:56], CSV3 at [63:60].
constexpr auto pfr0(std::uint64_t csv2, std::uint64_t csv3) -> std::uint64_t {
  return (csv2 << 56U) | (csv3 << 60U);
}
// SSBS at [7:4], CSV2_frac at [35:32].
constexpr auto pfr1(std::uint64_t ssbs, std::uint64_t csv2_frac) -> std::uint64_t {
  return (ssbs << 4U) | (csv2_frac << 32U);
}
// CLRBHB at [31:28].
constexpr auto isar2(std::uint64_t clrbhb) -> std::uint64_t {
  return clrbhb << 28U;
}

// A zero field discloses nothing, so the hypervisor must not claim the
// PE is unaffected — that claim is exactly what SMCCC NOT_REQUIRED makes.
TEST(CpuFeatures, UndisclosedFieldsYieldUnknown) {
  const auto s = read_speculation_state(0, 0, 0);
  EXPECT_EQ(branch_target_mitigation(s), Mitigation::kUnknown);
  EXPECT_EQ(store_bypass_mitigation(s), Mitigation::kUnknown);
  EXPECT_EQ(branch_history_mitigation(s), Mitigation::kUnknown);
  EXPECT_EQ(fault_channel_mitigation(s), Mitigation::kUnknown);
}

TEST(CpuFeatures, BranchTargetFollowsCsv2) {
  EXPECT_EQ(branch_target_mitigation(read_speculation_state(pfr0(1, 0), 0, 0)), Mitigation::kUnaffected);
  EXPECT_EQ(branch_target_mitigation(read_speculation_state(pfr0(3, 0), 0, 0)), Mitigation::kUnaffected);
}

TEST(CpuFeatures, StoreBypassFollowsSsbs) {
  EXPECT_EQ(store_bypass_mitigation(read_speculation_state(0, pfr1(1, 0), 0)), Mitigation::kUnaffected);
  EXPECT_EQ(store_bypass_mitigation(read_speculation_state(0, pfr1(2, 0), 0)), Mitigation::kUnaffected);
}

TEST(CpuFeatures, BranchHistoryNeedsCsv2LevelTwoOrHigher) {
  EXPECT_EQ(branch_history_mitigation(read_speculation_state(pfr0(3, 0), 0, 0)), Mitigation::kUnaffected);
  EXPECT_EQ(branch_history_mitigation(read_speculation_state(pfr0(1, 0), pfr1(0, 2), 0)), Mitigation::kUnaffected);
  // CSV2 == 1 without the fraction refinement covers branch targets only.
  EXPECT_EQ(branch_history_mitigation(read_speculation_state(pfr0(1, 0), pfr1(0, 1), 0)), Mitigation::kUnknown);
}

// CLRBHB is a guest-side instruction: the guest can act, but the PE is
// still affected — the honest SMCCC answer is NOT_SUPPORTED.
TEST(CpuFeatures, ClrbhbIsAGuestSideMitigationNotAnUnaffectedPe) {
  EXPECT_EQ(branch_history_mitigation(read_speculation_state(pfr0(1, 0), pfr1(0, 1), isar2(1))),
            Mitigation::kGuestMitigates);
}

TEST(CpuFeatures, FaultChannelFollowsCsv3) {
  EXPECT_EQ(fault_channel_mitigation(read_speculation_state(pfr0(0, 1), 0, 0)), Mitigation::kUnaffected);
}

// The gate against the ID register it reads: `mmfr0` lays out ID_AA64MMFR0_EL1, and 0b010 is the 40-bit PS.
TEST(CpuContract, RefusesExactlyTheSiliconTheParametersWouldMisprogram) {
  constexpr auto mmfr0 = [](std::uint64_t pa_range, std::uint64_t tgran4, std::uint64_t tgran4_2) {
    return pa_range | (tgran4 << 28U) | (tgran4_2 << 40U);
  };
  constexpr std::uint64_t pa40 = 0b010;
  static_assert(validate_cpu_contract(mmfr0(0b010, 0, 0), pa40) == CpuContractError::kNone); // exactly enough
  static_assert(validate_cpu_contract(mmfr0(0b101, 0, 0), pa40) == CpuContractError::kNone); // more than enough
  static_assert(validate_cpu_contract(mmfr0(0b001, 0, 0), pa40) == CpuContractError::kPaRangeTooSmall);
  static_assert(validate_cpu_contract(mmfr0(0b000, 0, 0), pa40) == CpuContractError::kPaRangeTooSmall);
  // TGran4_2 == 0 defers to TGran4, where 0b1111 means the granule is absent.
  static_assert(validate_cpu_contract(mmfr0(0b101, 0x0, 0x0), pa40) == CpuContractError::kNone);
  static_assert(validate_cpu_contract(mmfr0(0b101, 0xF, 0x0), pa40) == CpuContractError::kNoStage2Gran4);
  // A non-zero TGran4_2 overrides it in both directions.
  static_assert(validate_cpu_contract(mmfr0(0b101, 0x0, 0x1), pa40) == CpuContractError::kNoStage2Gran4);
  static_assert(validate_cpu_contract(mmfr0(0b101, 0xF, 0x2), pa40) == CpuContractError::kNone);
}

// Each field reaches its own slot and no other. A neighbouring nibble
// leaking in would turn "not disclosed" into a claim the PE never made.
TEST(CpuFeatures, EachSpeculationFieldIsReadFromItsOwnBits) {
  constexpr SpeculationState mixed = read_speculation_state(pfr0(2, 1), pfr1(2, 1), isar2(1));
  constexpr SpeculationState all   = read_speculation_state(~std::uint64_t{0}, ~std::uint64_t{0}, ~std::uint64_t{0});
  constexpr SpeculationState blank = read_speculation_state(0, 0, 0);
  // Every bit set except the CSV2 nibble: its neighbours must not fill it in.
  constexpr SpeculationState without = read_speculation_state(~(0xFULL << 56U), 0, 0);

  static_assert(mixed.csv2 == 2);
  static_assert(mixed.csv3 == 1);
  static_assert(mixed.ssbs == 2);
  static_assert(mixed.csv2_frac == 1);
  static_assert(mixed.clrbhb);
  static_assert(all.csv2 == 0xF);
  static_assert(all.csv3 == 0xF);
  static_assert(all.ssbs == 0xF);
  static_assert(all.csv2_frac == 0xF);
  static_assert(all.clrbhb);
  static_assert(blank.csv2 == 0);
  static_assert(blank.csv3 == 0);
  static_assert(blank.ssbs == 0);
  static_assert(blank.csv2_frac == 0);
  static_assert(!blank.clrbhb);
  static_assert(without.csv2 == 0);
  static_assert(without.csv3 == 0xF);
}

} // namespace
