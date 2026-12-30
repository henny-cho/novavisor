#include "nova/arch/smmuv3/queue.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using nova::arch::smmuv3::QueueState;

// The SMMU's side of the event queue: record one event, or flag overflow once when full.
[[nodiscard]] constexpr auto record_event(QueueState& queue) noexcept -> bool {
  if (!queue.consistent()) {
    return false;
  }
  if (queue.full()) {
    if (!nova::arch::smmuv3::event_overflow_pending(queue)) {
      queue.producer ^= nova::arch::smmuv3::kEventQueueOverflow;
    }
    return false;
  }
  return queue.try_produce();
}

TEST(SmmuQueue, EmptyQueueTransitionsThroughOneEntry) {
  QueueState queue{.log2_entries = 2};
  EXPECT_TRUE(queue.empty());
  EXPECT_FALSE(queue.full());
  EXPECT_FALSE(queue.try_consume());

  EXPECT_TRUE(queue.try_produce());
  EXPECT_FALSE(queue.empty());
  EXPECT_EQ(queue.producer_index(), 1);

  EXPECT_TRUE(queue.try_consume());
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.consumer_index(), 1);
}

TEST(SmmuQueue, FullUsesWrapPhaseAtMatchingIndex) {
  QueueState queue{.log2_entries = 2};
  for (std::uint32_t i = 0; i < queue.capacity(); ++i) {
    ASSERT_TRUE(queue.try_produce());
  }

  EXPECT_TRUE(queue.full());
  EXPECT_FALSE(queue.empty());
  EXPECT_EQ(queue.producer_index(), queue.consumer_index());
  EXPECT_NE(queue.producer & queue.wrap_mask(), queue.consumer & queue.wrap_mask());
  EXPECT_FALSE(queue.try_produce());
}

TEST(SmmuQueue, WrapsProducerAndConsumerWithoutAmbiguity) {
  QueueState queue{.log2_entries = 2};
  for (std::uint32_t round = 0; round < 2; ++round) {
    for (std::uint32_t i = 0; i < queue.capacity(); ++i) {
      ASSERT_TRUE(queue.try_produce());
    }
    EXPECT_TRUE(queue.full());
    for (std::uint32_t i = 0; i < queue.capacity(); ++i) {
      ASSERT_TRUE(queue.try_consume());
    }
    EXPECT_TRUE(queue.empty());
  }

  EXPECT_EQ(queue.producer & queue.pointer_mask(), 0);
  EXPECT_EQ(queue.consumer & queue.pointer_mask(), 0);
}

TEST(SmmuQueue, PreservesRegisterStatusBitsOnAdvance) {
  constexpr std::uint32_t status = 1U << 31U;
  QueueState              queue{.log2_entries = 2, .producer = status, .consumer = status};

  ASSERT_TRUE(queue.try_produce());
  EXPECT_EQ(queue.producer & status, status);
  ASSERT_TRUE(queue.try_consume());
  EXPECT_EQ(queue.consumer & status, status);
  EXPECT_TRUE(queue.empty());
}

TEST(SmmuQueue, RejectsImpossibleProducerDistance) {
  QueueState queue{.log2_entries = 2, .producer = 5, .consumer = 0};
  EXPECT_EQ(queue.used(), 5);
  EXPECT_FALSE(queue.consistent());
  EXPECT_FALSE(queue.empty());
  EXPECT_FALSE(queue.full());
  EXPECT_FALSE(queue.try_produce());
  EXPECT_FALSE(queue.try_consume());
}

TEST(SmmuQueue, EventOverflowTogglesOnceAndAcknowledgesProducer) {
  QueueState queue{.log2_entries = 1};
  ASSERT_TRUE(record_event(queue));
  ASSERT_TRUE(record_event(queue));
  ASSERT_TRUE(queue.full());

  EXPECT_FALSE(record_event(queue));
  EXPECT_TRUE(nova::arch::smmuv3::event_overflow_pending(queue));
  const std::uint32_t overflowed = queue.producer;

  EXPECT_FALSE(record_event(queue));
  EXPECT_EQ(queue.producer, overflowed);

  // Acknowledging clears only the flag: it shares a register with the read pointer, which must not rewind and
  // re-present an event the driver already handled.
  ASSERT_TRUE(queue.try_consume());
  const std::uint32_t position = queue.consumer & queue.pointer_mask();
  EXPECT_EQ(position, 1U);

  nova::arch::smmuv3::acknowledge_event_overflow(queue);
  EXPECT_FALSE(nova::arch::smmuv3::event_overflow_pending(queue));
  EXPECT_EQ(queue.consumer & queue.pointer_mask(), position);
}

} // namespace
