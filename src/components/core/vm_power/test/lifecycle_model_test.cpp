// Host tests for the VM lifecycle policy: restore waits for every live vCPU's ACK, a spent restart budget
// stays spent until a cold start, and the finish decision over every input. Which lifecycle an ACK belongs to is the
// claim word's question (claim_model_test).

#include "vm_power/lifecycle_model.hpp"

#include <array>
#include <cstdint>
#include <gtest/gtest.h>

namespace {

using nova::lifecycle::AckResult;
using nova::lifecycle::DmaGate;
using nova::lifecycle::finish_action;
using nova::lifecycle::finish_verdict;
using nova::lifecycle::FinishAction;
using nova::lifecycle::kMaxRestarts;
using nova::lifecycle::QuiesceTracker;

TEST(QuiesceModel, RestoreIsReadyOnlyAfterEveryAck) {
  QuiesceTracker tracker;
  tracker.begin(0b11U);
  EXPECT_FALSE(tracker.ready());
  EXPECT_EQ(tracker.acknowledge(1), AckResult::kPending);
  EXPECT_FALSE(tracker.ready());
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kReady);
  EXPECT_TRUE(tracker.ready());
}

TEST(QuiesceModel, DuplicateAcksAreIgnored) {
  QuiesceTracker tracker;
  tracker.begin(0b11U);
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kPending);
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kIgnored);
  EXPECT_EQ(tracker.pending_mask(), 0b10U);
}

TEST(QuiesceModel, EmptyLiveSetIsReadyAtOnce) {
  QuiesceTracker tracker;
  tracker.begin(0);
  EXPECT_TRUE(tracker.ready());
}

TEST(QuiesceModel, AnAckNobodyWaitsForIsIgnored) {
  QuiesceTracker tracker;
  tracker.begin(0b01U);
  EXPECT_EQ(tracker.acknowledge(2), AckResult::kIgnored);
  EXPECT_EQ(tracker.pending_mask(), 0b01U);
}

TEST(QuiesceModel, ABeginReplacesThePendingSet) {
  QuiesceTracker tracker;
  tracker.begin(0b11U);
  ASSERT_EQ(tracker.acknowledge(1), AckResult::kPending);
  tracker.begin(0b11U);
  EXPECT_EQ(tracker.pending_mask(), 0b11U); // the previous lifecycle's ACK does not count
}

TEST(RestartBudget, ASpentBudgetStaysExhaustedUntilItsColdStartRefillsIt) {
  nova::lifecycle::RestartBudget budget;
  unsigned                       spent = 0;
  for (; budget.left(); budget.spend()) {
    ++spent;
  }
  EXPECT_EQ(spent, kMaxRestarts);
  budget.spend(); // spending past the end stays exhausted
  EXPECT_FALSE(budget.left());
  budget.refill();
  EXPECT_TRUE(budget.left());
}

constexpr std::array<bool, 2>    kBools{false, true};
constexpr std::array<DmaGate, 3> kGates{DmaGate::kNone, DmaGate::kPending, DmaGate::kFailed};

TEST(FinishAction, NothingEndsBeforeEveryAckAndTheDrain) {
  for (const bool stop : kBools) {
    for (const bool budget : kBools) {
      for (const DmaGate dma : kGates) {
        EXPECT_EQ(finish_action(false, stop, dma, budget), FinishAction::kWait);
      }
      EXPECT_EQ(finish_action(true, stop, DmaGate::kPending, budget), FinishAction::kWait);
    }
  }
}

TEST(FinishAction, ADeviceThatWouldNotStopIsolatesWhateverElseHolds) {
  for (const bool stop : kBools) {
    for (const bool budget : kBools) {
      EXPECT_EQ(finish_action(true, stop, DmaGate::kFailed, budget), FinishAction::kIsolate);
    }
  }
}

TEST(FinishVerdict, OnlyAQuiescingLifecycleEnds) {
  using namespace nova::lifecycle;
  const std::uint64_t reserved  = *claim_idle(kOnBit, Lifecycle::kReset, Origin::kHost);
  const std::uint64_t quiescing = enter(reserved, Phase::kQuiescing);
  EXPECT_EQ(finish_verdict(quiescing, true, DmaGate::kNone, true), FinishAction::kRestore);
  EXPECT_EQ(finish_verdict(claim_or_mark_stop(quiescing), true, DmaGate::kNone, true), FinishAction::kStop);
  for (const std::uint64_t other :
       {reserved, enter(quiescing, Phase::kBooting), enter(quiescing, Phase::kIsolated), settle(quiescing, true)}) {
    EXPECT_EQ(finish_verdict(other, true, DmaGate::kNone, true), FinishAction::kWait);
  }
}

TEST(FinishAction, ADrainedVmRestoresOnlyWithoutAStopAndWithARestartLeft) {
  EXPECT_EQ(finish_action(true, false, DmaGate::kNone, true), FinishAction::kRestore);
  EXPECT_EQ(finish_action(true, false, DmaGate::kNone, false), FinishAction::kStop); // budget exhausted
  EXPECT_EQ(finish_action(true, true, DmaGate::kNone, true), FinishAction::kStop);
  EXPECT_EQ(finish_action(true, true, DmaGate::kNone, false), FinishAction::kStop);
}

} // namespace
