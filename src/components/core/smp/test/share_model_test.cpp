#include "smp/share_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>

namespace nova::smp {
namespace {

constexpr std::uint64_t kWindow = 1000;
constexpr std::uint64_t kGive   = 50;

// What senders that never pause get out of `span`: every pass starts as soon as the last answer allows.
auto given_over(std::uint64_t cost, std::uint64_t span, bool wanted) -> std::uint64_t {
  Share         share{};
  std::uint64_t now   = 7'000'000;
  std::uint64_t given = 0;
  for (const std::uint64_t end = now + span; now < end;) {
    const std::uint64_t begin = now;
    now += cost;
    given += cost;
    now = share.charge(begin, now, kWindow, kGive, wanted).value_or(now);
  }
  return given;
}

TEST(SmpShare, AFloodGetsNoMoreThanItsShareAndOnePassPerWindow) {
  for (const std::uint64_t cost : {1U, 7U, 50U}) {
    EXPECT_LE(given_over(cost, 1'000'000, true), 1'000'000U * (kGive + cost) / kWindow) << "cost " << cost;
  }
}

TEST(SmpShare, AFloodedIdleCoreIsFreeAboutHalfTheTime) {
  for (const std::uint64_t cost : {1U, 7U, 50U}) {
    EXPECT_LE(given_over(cost, 1'000'000, false), 1'000'000U * (kGive + cost) / (2 * kGive + cost)) << "cost " << cost;
  }
}

TEST(SmpShare, AnIdleCoreStillStopsToTakeItsOtherInterrupts) {
  Share share{};
  EXPECT_EQ(share.charge(5000, 5060, kWindow, kGive, false), std::optional<std::uint64_t>{5060 + kGive});
  EXPECT_EQ(share.charge(5110, 5111, kWindow, kGive, false), std::nullopt); // and starts over, its share whole
}

TEST(SmpShare, APassLongerThanTheShareStillLeavesTheRestOfAWindow) {
  Share share{};
  EXPECT_EQ(share.charge(5000, 5400, kWindow, kGive, true), std::optional<std::uint64_t>{5400 + 950});
}

// The most any stretch of one window can hold: the end of one share and the whole of the next.
TEST(SmpShare, TwoSharesMeetAcrossAWindowsEdge) {
  Share share{};
  EXPECT_EQ(share.charge(5000, 5001, kWindow, kGive, true), std::nullopt);
  EXPECT_EQ(share.charge(5951, 5999, kWindow, kGive, true), std::nullopt); // 49 of 50
  EXPECT_TRUE(share.charge(6000, 6050, kWindow, kGive, true));
}

TEST(SmpShare, SparseRequestsNeverWait) {
  Share share{};
  for (std::uint64_t t = 10'000; t < 1'000'000; t += 250) {
    EXPECT_EQ(share.charge(t, t + 10, kWindow, kGive, true), std::nullopt) << t; // four in a window: 40 of 50
  }
}

} // namespace
} // namespace nova::smp
