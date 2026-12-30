// Host tests for the VM power-state word: who may claim a VM, whether its lifecycle ends as a stop, when it is
// off for good, and which epoch a late message must carry to still count.

#include "vm_power/claim_model.hpp"
#include "vm_power/lifecycle_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>

namespace {

using namespace nova::lifecycle;

constexpr std::uint64_t kOff = 0; // boot state: idle, off, epoch 0
constexpr std::uint64_t kOn  = kOnBit;

TEST(ClaimModel, AStartClaimsOnlyAnOffVmAndAResetOrStopOnlyARunningOne) {
  const std::optional<std::uint64_t> start = claim_idle(kOff, Lifecycle::kStart, Origin::kHost);
  const std::optional<std::uint64_t> stop  = claim_idle(kOn, Lifecycle::kStop, Origin::kHost);
  ASSERT_TRUE(start.has_value());
  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(phase_of(*start), Phase::kReserved);
  EXPECT_FALSE(stop_of(*start));
  EXPECT_TRUE(stop_of(*stop));
  EXPECT_EQ(epoch_of(*start), 1U);
  EXPECT_TRUE(claim_idle(kOn, Lifecycle::kReset, Origin::kHost).has_value());
  EXPECT_EQ(claim_idle(kOn, Lifecycle::kStart, Origin::kHost), std::nullopt);
  EXPECT_EQ(claim_idle(kOff, Lifecycle::kReset, Origin::kHost), std::nullopt);
  EXPECT_EQ(claim_idle(kOff, Lifecycle::kStop, Origin::kHost), std::nullopt);
}

TEST(ClaimModel, AFaultClaimsOnlyTheInstanceItNames) {
  const std::uint64_t running =
      settle(enter(*claim_idle(kOff, Lifecycle::kStart, Origin::kHost), Phase::kBooting), true);
  const auto claimed = claim_instance(running, 1, Origin::kDmaFault);
  ASSERT_TRUE(claimed.has_value());
  EXPECT_EQ(epoch_of(*claimed), 2U);
  EXPECT_EQ(origin_of(*claimed), Origin::kDmaFault);
  EXPECT_EQ(claim_instance(running, 0, Origin::kDmaFault), std::nullopt);  // an instance already gone
  EXPECT_EQ(claim_instance(*claimed, 2, Origin::kDmaFault), std::nullopt); // its own reset is under way
}

TEST(ClaimModel, AnOwnedVmIsClaimedForNothing) {
  const std::uint64_t reserved = *claim_idle(kOn, Lifecycle::kReset, Origin::kHost);
  for (const Phase phase : {Phase::kReserved, Phase::kQuiescing, Phase::kBooting, Phase::kIsolated}) {
    for (const Lifecycle kind : {Lifecycle::kStart, Lifecycle::kReset, Lifecycle::kStop}) {
      EXPECT_EQ(claim_idle(enter(reserved, phase), kind, Origin::kHost), std::nullopt);
    }
  }
}

TEST(ClaimModel, AStopMarkedOnALifecycleInFlightSurvivesItsPhasesAndIsConsumedBySettling) {
  const std::uint64_t reserved = *claim_idle(kOn, Lifecycle::kReset, Origin::kHost);
  const std::uint64_t marked   = claim_or_mark_stop(reserved); // SYSTEM_OFF during a reset
  EXPECT_EQ(phase_of(marked), Phase::kReserved);
  EXPECT_TRUE(stop_of(marked));
  const std::uint64_t quiescing = enter(marked, Phase::kQuiescing);
  EXPECT_EQ(phase_of(quiescing), Phase::kQuiescing);
  EXPECT_TRUE(stop_of(quiescing));
  EXPECT_EQ(epoch_of(quiescing), epoch_of(reserved));
  EXPECT_TRUE(stop_of(claim_or_mark_stop(enter(reserved, Phase::kQuiescing)))); // marked after begin, too
  const std::uint64_t on = settle(quiescing, true);
  EXPECT_EQ(phase_of(on), Phase::kIdle);
  EXPECT_TRUE(on_of(on));
  EXPECT_FALSE(stop_of(on)); // a later, unrelated reset is not turned into a stop
  EXPECT_EQ(epoch_of(on), epoch_of(quiescing));
}

TEST(ClaimModel, AGuestStopClaimsItsRunningVmForAStop) {
  const std::uint64_t claimed = claim_or_mark_stop(settle(*claim_idle(kOff, Lifecycle::kStart, Origin::kHost), true));
  EXPECT_EQ(phase_of(claimed), Phase::kReserved);
  EXPECT_TRUE(stop_of(claimed));
  EXPECT_EQ(origin_of(claimed), Origin::kGuest);
  EXPECT_EQ(epoch_of(claimed), 2U);
}

TEST(ClaimModel, TheEpochWrapsPastZeroWithoutTouchingTheFlags) {
  const std::uint64_t last = word(Phase::kIdle, false, Origin::kDmaFault, kEpochMask);
  const std::uint64_t next = *claim_idle(last, Lifecycle::kStart, Origin::kHost);
  EXPECT_EQ(epoch_of(next), 1U); // zero never names a lifecycle
  EXPECT_EQ(origin_of(next), Origin::kHost);
  EXPECT_FALSE(on_of(next));
  EXPECT_FALSE(stop_of(next));
}

TEST(ClaimModel, WhoeverAskedIsNamedThroughEveryPhaseAndAfterIt) {
  EXPECT_EQ(origin_of(kOff), Origin::kNone);
  const std::uint64_t reserved = *claim_idle(kOn, Lifecycle::kReset, Origin::kWatchdog);
  EXPECT_EQ(claim_idle(reserved, Lifecycle::kReset, Origin::kHost), std::nullopt); // the late one changes nothing
  const std::uint64_t quiescing = enter(reserved, Phase::kQuiescing);
  EXPECT_EQ(origin_of(quiescing), Origin::kWatchdog);
  EXPECT_EQ(origin_of(enter(quiescing, Phase::kIsolated)), Origin::kWatchdog);
  EXPECT_EQ(origin_of(settle(quiescing, true)), Origin::kWatchdog);
}

TEST(ClaimModel, AGuestAnswersForTheResetItTurnsIntoAStopButNotForAnotherOnesStop) {
  const std::uint64_t reset = enter(*claim_idle(kOn, Lifecycle::kReset, Origin::kWatchdog), Phase::kQuiescing);
  EXPECT_EQ(origin_of(claim_or_mark_stop(reset)), Origin::kGuest);
  EXPECT_EQ(phase_of(claim_or_mark_stop(reset)), Phase::kQuiescing);
  EXPECT_EQ(epoch_of(claim_or_mark_stop(reset)), epoch_of(reset));

  const std::uint64_t stop = enter(*claim_idle(kOn, Lifecycle::kStop, Origin::kHost), Phase::kQuiescing);
  EXPECT_EQ(claim_or_mark_stop(stop), stop);
  const std::uint64_t off      = settle(stop, false);
  const std::uint64_t isolated = enter(reset, Phase::kIsolated);
  EXPECT_EQ(claim_or_mark_stop(off), off);
  EXPECT_EQ(claim_or_mark_stop(isolated), isolated);
}

TEST(ClaimModel, AVmIsAtRestOnlyOffAndUnowned) {
  const std::uint64_t reserved = *claim_idle(kOff, Lifecycle::kStart, Origin::kHost);
  EXPECT_TRUE(at_rest(kOff));
  EXPECT_FALSE(at_rest(kOn));
  EXPECT_FALSE(at_rest(reserved));
  EXPECT_FALSE(at_rest(enter(reserved, Phase::kBooting)));
  EXPECT_FALSE(at_rest(settle(reserved, true)));
  EXPECT_TRUE(at_rest(settle(reserved, false)));
  EXPECT_TRUE(at_rest(enter(reserved, Phase::kIsolated))); // nothing starts it again
}

// What makes two equal reads one view: a VM that went on and off in between comes back under another epoch.
TEST(ClaimModel, ALifeBetweenTwoReadsNeverReturnsToTheSameWord) {
  const std::uint64_t ran  = settle(*claim_idle(kOff, Lifecycle::kStart, Origin::kHost), true);
  const std::uint64_t died = settle(*claim_idle(ran, Lifecycle::kStop, Origin::kHost), false);
  EXPECT_TRUE(at_rest(died));
  EXPECT_NE(died, kOff);
}

TEST(ClaimModel, OnlyTheLifecycleStillQuiescingUnderItsEpochHearsAMessage) {
  const std::uint64_t reserved  = *claim_idle(kOn | 6U, Lifecycle::kReset, Origin::kHost);
  const std::uint64_t quiescing = enter(reserved, Phase::kQuiescing);
  EXPECT_TRUE(quiescing_in(quiescing, 7));
  EXPECT_TRUE(quiescing_in(claim_or_mark_stop(quiescing), 7));      // a stop marked on it is the same lifecycle
  EXPECT_FALSE(quiescing_in(quiescing, 6));                         // a message from the lifecycle before
  EXPECT_FALSE(quiescing_in(reserved, 7));                          // not begun
  EXPECT_FALSE(quiescing_in(enter(quiescing, Phase::kBooting), 7)); // every ACK was in
  EXPECT_FALSE(quiescing_in(settle(quiescing, true), 7));
}

// A SYSTEM_OFF or EXIT racing a reset: the finish the coordinator computes is a stop, never a restore.
TEST(ClaimModel, AStopMarkedWhileReservedTurnsTheResetIntoAStop) {
  const std::uint64_t reserved  = *claim_idle(kOn, Lifecycle::kReset, Origin::kHost);
  const std::uint64_t quiescing = enter(claim_or_mark_stop(reserved), Phase::kQuiescing);
  EXPECT_EQ(finish_verdict(quiescing, /*all_acked=*/true, DmaGate::kNone, /*budget_left=*/true), FinishAction::kStop);
}

TEST(ClaimModel, AStopDuringAQuiescingResetTurnsItsFinishIntoAStop) {
  QuiesceTracker<2> tracker;
  tracker.begin(0b11U);
  const std::uint64_t marked =
      claim_or_mark_stop(enter(*claim_idle(kOn, Lifecycle::kReset, Origin::kHost), Phase::kQuiescing));
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kPending);
  EXPECT_EQ(finish_verdict(marked, tracker.ready(), DmaGate::kNone, true), FinishAction::kWait);
  EXPECT_EQ(tracker.acknowledge(1), AckResult::kReady);
  EXPECT_EQ(finish_verdict(marked, tracker.ready(), DmaGate::kNone, true), FinishAction::kStop);
  EXPECT_FALSE(
      stop_of(*claim_idle(settle(marked, true), Lifecycle::kReset, Origin::kHost))); // never leaks into the next reset
}

} // namespace
