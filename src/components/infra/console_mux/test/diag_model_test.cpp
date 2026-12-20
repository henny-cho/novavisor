// Host tests for the per-VM diagnostic budget: a burst prints, the rest is counted and reported once with
// the next window's first line, and neither clock skew nor a flood overflows the count.

#include "console_mux/diag_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <limits>

namespace {

using nova::console_mux::admit;
using nova::console_mux::DiagBudget;
using nova::console_mux::DiagVerdict;
using nova::console_mux::kDiagBurst;

constexpr std::uint64_t kWindow = 62'500'000; // one second on QEMU virt
constexpr std::uint64_t kNow    = 5 * kWindow;

TEST(DiagModel, ABurstPrintsThenTheRestAreCounted) {
  DiagBudget budget{};
  for (std::uint32_t i = 0; i < kDiagBurst; ++i) {
    EXPECT_TRUE(admit(budget, kNow + i, kWindow).print);
  }
  EXPECT_FALSE(admit(budget, kNow + kDiagBurst, kWindow).print);
  EXPECT_EQ(budget.suppressed, 1U);
}

TEST(DiagModel, TheNextWindowPrintsAndReportsWhatWasDroppedOnce) {
  DiagBudget        budget{.window_start = kNow, .used = kDiagBurst, .suppressed = 3};
  const DiagVerdict next = admit(budget, kNow + kWindow, kWindow);
  EXPECT_TRUE(next.print);
  EXPECT_EQ(next.dropped, 3U);
  EXPECT_EQ(admit(budget, kNow + kWindow + 1, kWindow).dropped, 0U);
}

TEST(DiagModel, ACounterReadBehindTheWindowStaysInIt) {
  DiagBudget budget{.window_start = kNow, .used = kDiagBurst, .suppressed = 0};
  EXPECT_FALSE(admit(budget, kNow - 1, kWindow).print); // another core's earlier read: no fresh window
  EXPECT_EQ(budget.window_start, kNow);
}

TEST(DiagModel, TheSuppressionCountSaturates) {
  DiagBudget budget{.window_start = kNow, .used = kDiagBurst, .suppressed = std::numeric_limits<std::uint32_t>::max()};
  EXPECT_FALSE(admit(budget, kNow + 1, kWindow).print);
  EXPECT_EQ(budget.suppressed, std::numeric_limits<std::uint32_t>::max());
}

} // namespace
