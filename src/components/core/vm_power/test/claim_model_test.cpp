// Host tests for the VM lifecycle claim word: who owns a VM's lifecycle, whether it ends as a stop, and
// which epoch a late message must carry to still count.

#include "vm_power/claim_model.hpp"
#include "vm_power/lifecycle_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>

namespace {

using namespace nova::lifecycle;

constexpr std::uint64_t kIdle = 0; // boot state: idle, no stop, epoch 0

TEST(ClaimModel, AnIdleVmIsClaimedUnderTheNextEpochAndABusyOneIsNot) {
  const std::optional<std::uint64_t> reset = claim_idle(kIdle, false);
  ASSERT_TRUE(reset.has_value());
  EXPECT_EQ(phase_of(*reset), Phase::kReserved);
  EXPECT_FALSE(stop_of(*reset));
  EXPECT_EQ(epoch_of(*reset), 1U);
  EXPECT_EQ(claim_idle(*reset, true), std::nullopt);
  EXPECT_EQ(claim_idle(activate(*reset), true), std::nullopt);
  EXPECT_EQ(claim_idle(isolate(activate(*reset)), false), std::nullopt); // isolation is latched
}

TEST(ClaimModel, AStopMarkedOnALifecycleInFlightSurvivesActivationAndIsConsumedBySettling) {
  const std::uint64_t reserved = *claim_idle(kIdle, false);
  const std::uint64_t marked   = claim_or_mark_stop(reserved); // SYSTEM_OFF during a reset
  EXPECT_EQ(phase_of(marked), Phase::kReserved);
  EXPECT_TRUE(stop_of(marked));
  const std::uint64_t active = activate(marked);
  EXPECT_EQ(phase_of(active), Phase::kActive);
  EXPECT_TRUE(stop_of(active));
  EXPECT_EQ(epoch_of(active), epoch_of(reserved));
  EXPECT_TRUE(stop_of(claim_or_mark_stop(activate(reserved)))); // marked after begin, too
  const std::uint64_t idle = settle(active);
  EXPECT_EQ(phase_of(idle), Phase::kIdle);
  EXPECT_FALSE(stop_of(idle)); // a later, unrelated reset is not turned into a stop
  EXPECT_EQ(epoch_of(idle), epoch_of(active));
}

TEST(ClaimModel, AGuestStopClaimsAnIdleVmForAStop) {
  const std::uint64_t claimed = claim_or_mark_stop(settle(activate(*claim_idle(kIdle, false))));
  EXPECT_EQ(phase_of(claimed), Phase::kReserved);
  EXPECT_TRUE(stop_of(claimed));
  EXPECT_EQ(epoch_of(claimed), 2U);
}

TEST(ClaimModel, TheEpochWrapsPastZero) {
  const std::uint64_t last = word(Phase::kIdle, false, kEpochMask);
  EXPECT_EQ(epoch_of(*claim_idle(last, false)), 1U); // zero never names a lifecycle
}

TEST(ClaimModel, OnlyTheCurrentEpochCarriesAndIsolationKeepsRetiringLateTargets) {
  const std::uint64_t active = activate(*claim_idle(word(Phase::kIdle, false, 6), false));
  EXPECT_TRUE(active_in(active, 7));
  EXPECT_TRUE(active_in(claim_or_mark_stop(active), 7)); // a stop marked on it is the same lifecycle
  EXPECT_FALSE(active_in(active, 6));
  EXPECT_FALSE(active_in(isolate(active), 7)); // an isolated lifecycle counts no ACK
  EXPECT_TRUE(carries(active, 7));
  EXPECT_FALSE(carries(active, 6)); // a message from the lifecycle before
  EXPECT_TRUE(carries(isolate(active), 7));
  EXPECT_FALSE(carries(settle(active), 7));                                   // settled: nothing left to quiesce
  EXPECT_FALSE(carries(*claim_idle(word(Phase::kIdle, false, 6), false), 7)); // reserved: not begun
}

// A SYSTEM_OFF or EXIT racing a reset: the finish the coordinator computes is a stop, never a restore.
TEST(ClaimModel, AStopMarkedWhileReservedTurnsTheResetIntoAStop) {
  const std::uint64_t reserved = *claim_idle(kIdle, false);
  const std::uint64_t active   = activate(claim_or_mark_stop(reserved));
  EXPECT_EQ(finish_verdict(active, /*all_acked=*/true, DmaGate::kNone, /*budget_left=*/true), FinishAction::kStop);
}

TEST(ClaimModel, AStopDuringAnActiveResetTurnsItsFinishIntoAStop) {
  QuiesceTracker<2> tracker;
  tracker.begin(0b11U);
  const std::uint64_t marked = claim_or_mark_stop(activate(*claim_idle(kIdle, false)));
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kPending);
  EXPECT_EQ(finish_verdict(marked, tracker.ready(), DmaGate::kNone, true), FinishAction::kWait);
  EXPECT_EQ(tracker.acknowledge(1), AckResult::kReady);
  EXPECT_EQ(finish_verdict(marked, tracker.ready(), DmaGate::kNone, true), FinishAction::kStop);
  EXPECT_FALSE(stop_of(*claim_idle(settle(marked), false))); // the stop never leaks into the next reset
}

} // namespace
