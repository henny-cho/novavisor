// Host tests for the tick conversions and the deadline sum: resolution on rates that do not divide evenly,
// the conversion overflow that is refused, and the sum that saturates instead of wrapping.

#include "nova/arch/timebase.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <limits>

namespace {

using namespace nova::arch;

constexpr std::uint64_t kMax     = std::numeric_limits<std::uint64_t>::max();
constexpr std::uint64_t kQemuHz  = 62'500'000; // QEMU virt
constexpr std::uint64_t kBoardHz = 100'000'000;

TEST(Timebase, ConvertsWholeAndFractionalMilliseconds) {
  EXPECT_EQ(ms_to_ticks(kBoardHz, 1000), kBoardHz);
  EXPECT_EQ(ms_to_ticks(kBoardHz, 1), kBoardHz / 1000);
  EXPECT_EQ(ms_to_ticks(kBoardHz, 1250), kBoardHz + kBoardHz / 4);
  EXPECT_EQ(ms_to_ticks(kQemuHz, 10), 625'000); // the 10 ms time slice
}

// A rate that is not a whole multiple of 1000 must not lose the
// remainder — the fraction term carries it.
TEST(Timebase, KeepsSubMillisecondResolutionOnOddRates) {
  constexpr std::uint64_t kOddHz = 1'000'001;
  EXPECT_EQ(ms_to_ticks(kOddHz, 1000), kOddHz);
  EXPECT_EQ(ms_to_ticks(kOddHz, 1), 1000);
}

TEST(Timebase, RejectsConversionWithoutAFrequency) {
  EXPECT_FALSE(ms_to_ticks(0, 10));
}

TEST(Timebase, RejectsConversionThatWouldOverflow) {
  EXPECT_FALSE(ms_to_ticks(kMax, 2000));
  EXPECT_FALSE(ms_to_ticks(kMax / 2, 4000));
}

TEST(Timebase, ZeroMillisecondsIsAZeroTickPlan) {
  const auto plan = ms_to_ticks(kBoardHz, 0);
  EXPECT_EQ(plan, 0);
}

// Microsecond conversion backs the driver poll budgets, so a positive
// request must never round down to "already expired".
TEST(Timebase, ConvertsMicrosecondsWithoutRoundingToZero) {
  EXPECT_EQ(us_to_ticks(kQemuHz, 1), 62U);
  EXPECT_EQ(us_to_ticks(kBoardHz, 1), 100U);
  EXPECT_EQ(us_to_ticks(kBoardHz, 10'000), kBoardHz / 100);
  EXPECT_EQ(us_to_ticks(kBoardHz, 1'000'000), kBoardHz);
  // The validated window's floor still yields a tick per microsecond.
  EXPECT_EQ(us_to_ticks(nova::arch::kMinCounterHz, 1), 1U);
}

TEST(Timebase, MicrosecondConversionRejectsBadInput) {
  EXPECT_FALSE(us_to_ticks(0, 100));
  EXPECT_FALSE(us_to_ticks(kMax, 2'000'000));
  EXPECT_EQ(us_to_ticks(kBoardHz, 0), 0U);
}

TEST(Timebase, ADeadlineAddsUntilTheCounterEndAndIsNeverPastIt) {
  EXPECT_EQ(deadline_after(100, 30'000'000), 30'000'100U);
  EXPECT_EQ(deadline_after(kMax - 10, 11), kNoDeadline); // TIMER_SET x1 near ~0, CVAL + CNTVOFF
  EXPECT_EQ(deadline_after(1, kMax), kNoDeadline);
  EXPECT_EQ(deadline_after(kNoDeadline, 0), kNoDeadline);
  EXPECT_EQ(deadline_after(kMax - 10, 9), kMax - 1);
}

// The verdict at the edges that decide it, and on the rates real parts
// report. Zero keeps its own answer because an unprogrammed register is
// the defect this gate exists for, not merely a value out of range.
TEST(Timebase, TheWindowAdmitsEveryRealRateAndNothingElse) {
  static_assert(validate_timebase(0) == TimebaseError::kUnprogrammed);
  static_assert(validate_timebase(kMinCounterHz - 1) == TimebaseError::kOutOfRange);
  static_assert(validate_timebase(kMinCounterHz) == TimebaseError::kNone);
  static_assert(validate_timebase(24'000'000) == TimebaseError::kNone); // a common board oscillator
  static_assert(validate_timebase(62'500'000) == TimebaseError::kNone); // QEMU virt
  static_assert(validate_timebase(kMaxCounterHz) == TimebaseError::kNone);
  static_assert(validate_timebase(kMaxCounterHz + 1) == TimebaseError::kOutOfRange);
  static_assert(validate_timebase(~std::uint64_t{0}) == TimebaseError::kOutOfRange);
}

// Where whole seconds fit but the remainder may not: on the fastest accepted rate the largest
// sub-second remainder that still fits is kMax % hz ticks; one more is refused rather than wrapping.
TEST(Timebase, ARemainderPastTheCountersEndIsRefused) {
  constexpr std::uint64_t kHz   = kMaxCounterHz;
  constexpr std::uint64_t kFull = kMax / kHz; // the most whole seconds that fit
  constexpr std::uint64_t kRoom = kMax % kHz; // 709'551'615 ticks above them
  static_assert(kRoom == 709'551'615ULL);     // where the literals come from
  static_assert(ms_to_ticks(kHz, (kFull * 1000) + 709) == (kFull * kHz) + 709'000'000);
  static_assert(!ms_to_ticks(kHz, (kFull * 1000) + 710));
  static_assert(us_to_ticks(kHz, (kFull * 1'000'000) + 709'551) == (kFull * kHz) + 709'551'000);
  static_assert(!us_to_ticks(kHz, (kFull * 1'000'000) + 709'552));
}

} // namespace
