// PSCI dispatch by table and convention, the SMCCC Arch range (0x8000_xxxx), and what a workaround call may claim.

#include "psci/psci_model.hpp"
#include "psci/smccc_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using namespace nova::psci;

constexpr std::uint32_t kSocIdFn = 0x8000'0002; // SMCCC_ARCH_SOC_ID, which EL2 does not offer

using nova::arch::SpeculationState;

// A PE that reports every relevant property, and one that discloses
// nothing — the two ends the workaround answers must distinguish.
constexpr SpeculationState kSafePe{.csv2 = 3, .csv2_frac = 0, .csv3 = 1, .ssbs = 2, .clrbhb = true};
constexpr SpeculationState kSilentPe{};

TEST(SmcccModel, ArchFeaturesAnswersPerFunction) {
  EXPECT_EQ(nova::smccc::dispatch(SMCCC_FN_ARCH_FEATURES, SMCCC_FN_VERSION, kSafePe), std::uint64_t{SMCCC_SUCCESS});
  EXPECT_EQ(nova::smccc::dispatch(SMCCC_FN_ARCH_FEATURES, kSocIdFn, kSafePe),
            static_cast<std::uint64_t>(SMCCC_NOT_SUPPORTED));
}

// Discovery must not promise something the call then refuses, so
// ARCH_FEATURES routes a workaround ID through the same verdict.
TEST(SmcccModel, ArchFeaturesMatchesTheWorkaroundItDescribes) {
  for (const nova::smccc::Entry& entry : nova::smccc::kTable) {
    if (entry.query == nullptr) {
      continue;
    }
    for (const SpeculationState& pe : {kSafePe, kSilentPe}) {
      EXPECT_EQ(nova::smccc::dispatch(SMCCC_FN_ARCH_FEATURES, entry.fid, pe), nova::smccc::dispatch(entry.fid, 0, pe));
    }
  }
}

// An undisclosed PE must not be told "unaffected", which stops the guest
// from mitigating. NOT_REQUIRED is a claim about the hardware, so no
// workaround may earn it here.
TEST(SmcccModel, UndisclosedPeGetsNotSupportedNotNotRequired) {
  for (const nova::smccc::Entry& entry : nova::smccc::kTable) {
    if (entry.query == nullptr) {
      continue;
    }
    EXPECT_EQ(nova::smccc::dispatch(entry.fid, 0, kSilentPe), static_cast<std::uint64_t>(SMCCC_NOT_SUPPORTED));
  }
}

// CLRBHB lets the guest clear the history itself; the PE stays affected,
// so the branch-history call must not claim otherwise. This PE is also
// the one that tells the workaround verdicts apart, so it pins which
// one the table binds to each function ID.
TEST(SmcccModel, GuestSideBhbMitigationIsNotAnUnaffectedPe) {
  constexpr SpeculationState kClrbhbOnly{.csv2 = 1, .csv2_frac = 1, .csv3 = 1, .ssbs = 2, .clrbhb = true};
  EXPECT_EQ(nova::smccc::dispatch(SMCCC_FN_WORKAROUND_3, 0, kClrbhbOnly),
            static_cast<std::uint64_t>(SMCCC_NOT_SUPPORTED));
  // Branch targets are still covered by CSV2 == 1.
  EXPECT_EQ(nova::smccc::dispatch(SMCCC_FN_WORKAROUND_1, 0, kClrbhbOnly),
            static_cast<std::uint64_t>(SMCCC_NOT_REQUIRED));
}

TEST(SmcccModel, UnknownArchIdAnswersNotSupported) {
  EXPECT_EQ(nova::smccc::dispatch(0x80001234, 0, kSafePe), static_cast<std::uint64_t>(SMCCC_NOT_SUPPORTED));
}

// The gate guest Linux uses to enable every SMCCC 1.1 call, including
// the Spectre-v2 / BHB firmware mitigations. Discoverability of the
// workaround IDs is independent of the per-PE verdict above.
TEST(SmcccModel, PsciFeaturesReportsSmcccVersionPresent) {
  EXPECT_EQ(nova::psci::dispatch(PSCI_FN_FEATURES, SMCCC_FN_VERSION).ret, std::uint64_t{PSCI_SUCCESS});
  EXPECT_EQ(nova::psci::dispatch(PSCI_FN_FEATURES, SMCCC_FN_WORKAROUND_1).ret, std::uint64_t{PSCI_SUCCESS});
  EXPECT_EQ(nova::psci::dispatch(PSCI_FN_FEATURES, kSocIdFn).ret, static_cast<std::uint64_t>(PSCI_NOT_SUPPORTED));
}

// The range routes by its bounds, not by the table: a slot nobody implements is still answered here.
TEST(PsciModel, ASlotTheTableDoesNotFillAnswersNotSupported) {
  constexpr Verdict hole          = dispatch(0x84000007, 0); // reserved, inside the range
  constexpr auto    not_supported = static_cast<std::uint64_t>(PSCI_NOT_SUPPORTED);
  static_assert(!is_implemented(0x84000007));
  static_assert(hole.action == Action::kNone);
  static_assert(hole.ret == not_supported);
}

// Across the table, bit 30 picks the calling convention and never the function, and PSCI_FEATURES reports
// every dispatched row in either convention: discovery and dispatch read one table.
TEST(PsciModel, BothConventionsDispatchAlikeAndAreReported) {
  static_assert(
      [] {
        for (const Entry& entry : kTable) {
          const auto    fid64 = entry.fid | static_cast<std::uint32_t>(PSCI_FN_SMC64);
          const Verdict v32   = dispatch(entry.fid, 0);
          const Verdict v64   = dispatch(fid64, 0);
          if (v64.action != v32.action || v64.ret != v32.ret) {
            return false;
          }
          if (dispatch(PSCI_FN_FEATURES, entry.fid).ret != std::uint64_t{PSCI_SUCCESS} ||
              dispatch(PSCI_FN_FEATURES, fid64).ret != std::uint64_t{PSCI_SUCCESS}) {
            return false;
          }
        }
        return true;
      }(),
      "every function dispatches identically through its SMC64 twin, and PSCI_FEATURES reports both");
}

// Only Aff0 names a vCPU; a higher affinity field names something the
// flat virtual topology has no seat for, and must not fold onto seat 0.
TEST(PsciModel, ATargetMpidrNamesAVcpuOnlyThroughAff0) {
  static_assert(target_vcpu(0) == 0U);
  static_assert(target_vcpu(1) == 1U);
  static_assert(target_vcpu(0xFF) == 0xFFU);
  static_assert(!target_vcpu(0x100));         // Aff1
  static_assert(!target_vcpu(0x1'0000));      // Aff2
  static_assert(!target_vcpu(0x1'0000'0000)); // Aff3
}

} // namespace
