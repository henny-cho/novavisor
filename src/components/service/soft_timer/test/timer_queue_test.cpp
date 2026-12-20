// Host-side tests for the pure intrusive deadline queue: order, ownership, re-entrancy.

#include "soft_timer/timer_queue.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

namespace {

using nova::arch::kNoDeadline;
using nova::soft_timer::Call;
using nova::soft_timer::Timer;
using nova::soft_timer::TimerQueue;

std::vector<std::uint64_t> g_fired;

void record(std::uint64_t arg) noexcept {
  g_fired.push_back(arg);
}

auto recorded(std::uint64_t arg) -> Call {
  return Call::make<&record>(arg);
}

// Drain everything due at `now`, recording callback args in order.
auto drain(TimerQueue& q, std::uint64_t now) -> std::vector<std::uint64_t> {
  g_fired.clear();
  while (const auto due = q.pop_expired(now)) {
    due->call();
  }
  return g_fired;
}

TEST(TimerQueue, EmptyQueueHasNoDeadline) {
  TimerQueue q;
  EXPECT_EQ(q.next_deadline(), kNoDeadline);
  EXPECT_FALSE(q.pop_expired(1000).has_value());
}

TEST(TimerQueue, DueTimersFireInDeadlineOrderAndLeaveTheRestArmed) {
  TimerQueue q;
  Timer      a;
  Timer      b;
  Timer      c;
  Timer      d;
  ASSERT_TRUE(q.arm(a, 300, recorded(30)));
  ASSERT_TRUE(q.arm(b, 100, recorded(10)));
  ASSERT_TRUE(q.arm(c, 200, recorded(20)));
  ASSERT_TRUE(q.arm(d, 900, recorded(90)));
  EXPECT_EQ(q.next_deadline(), 100U);
  EXPECT_EQ(drain(q, 500), (std::vector<std::uint64_t>{10, 20, 30}));
  EXPECT_EQ(q.next_deadline(), 900U);
}

TEST(TimerQueue, EqualDeadlinesFireInArmOrder) {
  TimerQueue q;
  Timer      first;
  Timer      second;
  ASSERT_TRUE(q.arm(first, 100, recorded(1)));
  ASSERT_TRUE(q.arm(second, 100, recorded(2)));
  EXPECT_EQ(drain(q, 100), (std::vector<std::uint64_t>{1, 2}));
}

TEST(TimerQueue, ReArmMovesTheTimer) {
  TimerQueue q;
  Timer      t;
  ASSERT_TRUE(q.arm(t, 100, recorded(1)));
  ASSERT_TRUE(q.arm(t, 500, recorded(2)));
  EXPECT_TRUE(drain(q, 200).empty());
  EXPECT_EQ(drain(q, 500), (std::vector<std::uint64_t>{2}));
  EXPECT_TRUE(drain(q, 1000).empty()); // fired once
}

TEST(TimerQueue, CancelUnlinksHeadMiddleAndTail) {
  TimerQueue q;
  Timer      head;
  Timer      middle;
  Timer      tail;
  ASSERT_TRUE(q.arm(head, 100, recorded(1)));
  ASSERT_TRUE(q.arm(middle, 200, recorded(2)));
  ASSERT_TRUE(q.arm(tail, 300, recorded(3)));
  ASSERT_TRUE(q.cancel(middle));
  EXPECT_EQ(drain(q, 150), (std::vector<std::uint64_t>{1}));
  ASSERT_TRUE(q.cancel(tail));
  EXPECT_EQ(q.next_deadline(), kNoDeadline);
  ASSERT_TRUE(q.arm(head, 50, recorded(4)));
  ASSERT_TRUE(q.cancel(head));
  EXPECT_TRUE(drain(q, 1000).empty());
}

TEST(TimerQueue, CancelOfAnIdleTimerSucceeds) {
  TimerQueue q;
  Timer      t;
  EXPECT_TRUE(q.cancel(t));
  EXPECT_EQ(q.next_deadline(), kNoDeadline);
}

TEST(TimerQueue, ANeverDeadlineStaysArmedWithoutProgrammingHardware) {
  TimerQueue q;
  Timer      t;
  ASSERT_TRUE(q.arm(t, kNoDeadline, recorded(1)));
  EXPECT_EQ(q.next_deadline(), kNoDeadline);
  EXPECT_TRUE(drain(q, kNoDeadline - 1).empty());
  EXPECT_TRUE(q.cancel(t));
}

TEST(TimerQueue, ExpiredNamesItsTimer) {
  TimerQueue q;
  Timer      t;
  ASSERT_TRUE(q.arm(t, 100, recorded(1)));
  const auto due = q.pop_expired(100);
  ASSERT_TRUE(due.has_value());
  EXPECT_EQ(due->timer, &t);
  EXPECT_EQ(due->deadline, 100U);
}

// Two queues are two cores: a timer linked into one is refused by the other until it goes idle.
TEST(TimerQueue, ATimerHeldByAnotherQueueIsRefused) {
  TimerQueue core0;
  TimerQueue core1;
  Timer      t;
  ASSERT_TRUE(core0.arm(t, 100, recorded(1)));
  EXPECT_FALSE(core1.arm(t, 50, recorded(2)));
  EXPECT_FALSE(core1.cancel(t));
  EXPECT_EQ(core0.next_deadline(), 100U); // the refusal left the holder intact
  ASSERT_TRUE(core0.cancel(t));
  EXPECT_TRUE(core1.arm(t, 50, recorded(2)));
  EXPECT_TRUE(core1.cancel(t));
}

// A callback re-arming one timer and cancelling a due peer: the drain honours both.
TimerQueue* g_queue = nullptr;
Timer*      g_self  = nullptr;
Timer*      g_peer  = nullptr;

void rearm_and_cancel(std::uint64_t arg) noexcept {
  g_fired.push_back(arg);
  static_cast<void>(g_queue->arm(*g_self, 1000, recorded(arg + 1))); // same queue: never refused
  static_cast<void>(g_queue->cancel(*g_peer));
}

TEST(TimerQueue, CallbackMayArmAndCancelMidDrain) {
  TimerQueue q;
  Timer      first;
  Timer      peer;
  g_queue = &q;
  g_self  = &first;
  g_peer  = &peer;
  ASSERT_TRUE(q.arm(first, 100, Call::make<&rearm_and_cancel>(std::uint64_t{7})));
  ASSERT_TRUE(q.arm(peer, 150, recorded(99)));
  EXPECT_EQ(drain(q, 200), (std::vector<std::uint64_t>{7})); // peer was due but cancelled first
  EXPECT_EQ(drain(q, 1000), (std::vector<std::uint64_t>{8}));
}

} // namespace
