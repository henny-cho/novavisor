// Host tests for the quiesce tracker: restore waits for every live vCPU's ACK, duplicates and strays are
// ignored, and retries are bounded and aimed only at the vCPUs still pending. Which lifecycle an ACK
// belongs to is the claim word's question (claim_model_test).

#include "smp/quiesce_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using nova::lifecycle::AckResult;
using nova::lifecycle::kMaxQuiesceRetries;
using nova::lifecycle::TimeoutResult;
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

TEST(QuiesceModel, TimeoutRetriesAreBounded) {
  Tracker tracker;
  tracker.begin(0b11U);
  for (std::uint8_t retry = 1; retry <= kMaxQuiesceRetries; ++retry) {
    EXPECT_EQ(tracker.on_timeout(), TimeoutResult::kRetry);
    EXPECT_EQ(tracker.retries(), retry);
    EXPECT_EQ(tracker.pending_mask(), 0b11U);
  }
  EXPECT_EQ(tracker.on_timeout(), TimeoutResult::kFailed);
  EXPECT_EQ(tracker.pending_mask(), 0b11U);
}

TEST(QuiesceModel, TimeoutRetriesOnlyPendingVcpus) {
  Tracker tracker;
  tracker.begin(0b11U);
  ASSERT_EQ(tracker.acknowledge(0), AckResult::kPending);
  EXPECT_EQ(tracker.on_timeout(), TimeoutResult::kRetry);
  EXPECT_EQ(tracker.pending_mask(), 0b10U);
  EXPECT_EQ(tracker.acknowledge(1), AckResult::kReady);
  EXPECT_EQ(tracker.on_timeout(), TimeoutResult::kIgnored);
}

TEST(QuiesceModel, ABeginStartsAFreshCount) {
  Tracker tracker;
  tracker.begin(0b11U);
  ASSERT_EQ(tracker.on_timeout(), TimeoutResult::kRetry);
  tracker.begin(0b01U);
  EXPECT_EQ(tracker.retries(), 0);
  EXPECT_EQ(tracker.pending_mask(), 0b01U);
}

} // namespace
