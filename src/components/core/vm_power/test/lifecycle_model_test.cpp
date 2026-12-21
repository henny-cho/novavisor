// Host tests for the VM lifecycle policy: restore waits for every live vCPU's ACK, each VM spends only its
// own restarts, and the finish decision over every input. Which lifecycle an ACK belongs to is the claim
// word's question (claim_model_test).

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
using Tracker = nova::lifecycle::QuiesceTracker<2>;

TEST(QuiesceModel, RestoreIsReadyOnlyAfterEveryAck) {
  Tracker tracker;
  tracker.begin(0b11U);
  EXPECT_FALSE(tracker.ready());
  EXPECT_EQ(tracker.acknowledge(1), AckResult::kPending);
  EXPECT_FALSE(tracker.ready());
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kReady);
  EXPECT_TRUE(tracker.ready());
}

TEST(QuiesceModel, DuplicateAcksAreIgnored) {
  Tracker tracker;
  tracker.begin(0b11U);
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kPending);
  EXPECT_EQ(tracker.acknowledge(0), AckResult::kIgnored);
  EXPECT_EQ(tracker.pending_mask(), 0b10U);
}

TEST(QuiesceModel, EmptyLiveSetIsReadyAtOnce) {
  Tracker tracker;
  tracker.begin(0);
  EXPECT_TRUE(tracker.ready());
}

TEST(QuiesceModel, OutOfRangeAckIsIgnored) {
  Tracker tracker;
  tracker.begin(0b01U);
  EXPECT_EQ(tracker.acknowledge(2), AckResult::kIgnored);
  EXPECT_EQ(tracker.pending_mask(), 0b01U);
}

TEST(QuiesceModel, ABeginReplacesThePendingSet) {
  Tracker tracker;
  tracker.begin(0b11U);
  ASSERT_EQ(tracker.acknowledge(1), AckResult::kPending);
  tracker.begin(0b11U);
  EXPECT_EQ(tracker.pending_mask(), 0b11U); // the previous lifecycle's ACK does not count
}

TEST(RestartBudget, EachVmSpendsOnlyItsOwnAndOnlyItsColdStartRefills) {
  nova::lifecycle::RestartBudget<2> budget;
  unsigned                          first = 0;
  for (; budget.left(0); budget.spend(0)) {
    ++first;
  }
  EXPECT_EQ(first, kMaxRestarts);
  EXPECT_TRUE(budget.left(1)); // a crash loop in VM 0 leaves VM 1's restarts alone
  while (budget.left(1)) {
    budget.spend(1);
  }
  budget.spend(1); // spending past the end stays exhausted
  budget.refill(0);
  EXPECT_TRUE(budget.left(0));
  EXPECT_FALSE(budget.left(1));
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

TEST(FinishVerdict, OnlyAnActiveLifecycleEnds) {
  using namespace nova::lifecycle;
  const std::uint64_t reserved = *claim_idle(0, false);
  EXPECT_EQ(finish_verdict(reserved, true, DmaGate::kNone, true), FinishAction::kWait); // begin has not run
  EXPECT_EQ(finish_verdict(activate(reserved), true, DmaGate::kNone, true), FinishAction::kRestore);
  EXPECT_EQ(finish_verdict(isolate(activate(reserved)), true, DmaGate::kNone, true), FinishAction::kWait);
  EXPECT_EQ(finish_verdict(settle(activate(reserved)), true, DmaGate::kNone, true), FinishAction::kWait);
  EXPECT_EQ(finish_verdict(claim_or_mark_stop(activate(reserved)), true, DmaGate::kNone, true), FinishAction::kStop);
}

TEST(FinishAction, ADrainedVmRestoresOnlyWithoutAStopAndWithARestartLeft) {
  EXPECT_EQ(finish_action(true, false, DmaGate::kNone, true), FinishAction::kRestore);
  EXPECT_EQ(finish_action(true, false, DmaGate::kNone, false), FinishAction::kStop); // budget exhausted
  EXPECT_EQ(finish_action(true, true, DmaGate::kNone, true), FinishAction::kStop);
  EXPECT_EQ(finish_action(true, true, DmaGate::kNone, false), FinishAction::kStop);
}

} // namespace
