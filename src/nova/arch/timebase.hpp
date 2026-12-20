#pragma once

// The boot-time timebase contract, the tick conversions and the one deadline addition. Firmware programs
// CNTFRQ_EL0 and the architecture fixes no value, so EL2 judges what it reads: an unprogrammed register
// reads zero, every conversion is refused and every deadline saturates to "never" (no slice preempts, the
// secondary online wait never ends). Pure; the raw register value comes in through the hal facade.

#include <cstdint>
#include <limits>
#include <string_view>

namespace nova::arch {

// The usable window. Arm recommends a 1–50 MHz system counter; the
// bounds are deliberately wider so legitimate outlier silicon is not
// refused, while a value this far outside means the register was never
// correctly programmed — the same firmware bug as zero, just less
// obvious. Both fail loud rather than run with collapsed deadlines.
inline constexpr std::uint64_t kMinCounterHz = 1'000'000;
inline constexpr std::uint64_t kMaxCounterHz = 1'000'000'000;

enum class TimebaseError : std::uint8_t {
  kNone,
  kUnprogrammed, // CNTFRQ_EL0 reads zero — firmware never wrote it
  kOutOfRange,   // outside the usable window, so not a real counter rate
};

[[nodiscard]] constexpr auto validate_timebase(std::uint64_t hz) noexcept -> TimebaseError {
  if (hz == 0) {
    return TimebaseError::kUnprogrammed;
  }
  if (hz < kMinCounterHz || hz > kMaxCounterHz) {
    return TimebaseError::kOutOfRange;
  }
  return TimebaseError::kNone;
}

// The verdict at the edges that decide it, and on the rates real parts
// report. Zero keeps its own answer because an unprogrammed register is
// the defect this gate exists for, not merely a value out of range.
static_assert(
    [] {
      return validate_timebase(0) == TimebaseError::kUnprogrammed &&
             validate_timebase(kMinCounterHz - 1) == TimebaseError::kOutOfRange &&
             validate_timebase(kMinCounterHz) == TimebaseError::kNone &&
             validate_timebase(24'000'000) == TimebaseError::kNone && // a common board oscillator
             validate_timebase(62'500'000) == TimebaseError::kNone && // QEMU virt
             validate_timebase(kMaxCounterHz) == TimebaseError::kNone &&
             validate_timebase(kMaxCounterHz + 1) == TimebaseError::kOutOfRange &&
             validate_timebase(~std::uint64_t{0}) == TimebaseError::kOutOfRange;
    }(),
    "the timebase window admits every real counter rate and nothing else");

[[nodiscard]] constexpr auto to_string(TimebaseError error) noexcept -> std::string_view {
  switch (error) {
  case TimebaseError::kUnprogrammed:
    return "CNTFRQ_EL0 is zero (firmware did not program the timebase)";
  case TimebaseError::kOutOfRange:
    return "CNTFRQ_EL0 outside the usable counter range";
  case TimebaseError::kNone:
    return "ok";
  }
  return "unknown";
}

struct TickPlan {
  bool          accepted = false;
  std::uint64_t ticks    = 0;
};

// The counter value no deadline reaches: hardware and the soft-timer queue both read it as "never".
inline constexpr std::uint64_t kNoDeadline = std::numeric_limits<std::uint64_t>::max();

// `count` units of 1/PerSecond s → ticks without overflowing hz * count: whole seconds and the remainder
// convert apart, keeping sub-unit resolution on rates that do not divide evenly. A refused plan arms
// nothing.
template <std::uint64_t PerSecond>
  requires(PerSecond > 0 && PerSecond <= std::numeric_limits<std::uint32_t>::max()) // part * (hz % PerSecond) fits
[[nodiscard]] constexpr auto to_ticks(std::uint64_t hz, std::uint64_t count) noexcept -> TickPlan {
  constexpr std::uint64_t kMax    = std::numeric_limits<std::uint64_t>::max();
  const std::uint64_t     seconds = count / PerSecond;
  if (hz == 0 || seconds > kMax / hz) {
    return {};
  }
  const std::uint64_t part     = count % PerSecond;
  const std::uint64_t whole    = seconds * hz;
  const std::uint64_t fraction = (hz / PerSecond) * part + ((hz % PerSecond) * part) / PerSecond;
  if (whole > kMax - fraction) {
    return {};
  }
  return {.accepted = true, .ticks = whole + fraction};
}

[[nodiscard]] constexpr auto ms_to_ticks(std::uint64_t hz, std::uint64_t ms) noexcept -> TickPlan {
  return to_ticks<1'000>(hz, ms);
}

// The validated window guarantees hz >= 1 MHz, so a positive request never rounds to zero ticks.
[[nodiscard]] constexpr auto us_to_ticks(std::uint64_t hz, std::uint64_t us) noexcept -> TickPlan {
  return to_ticks<1'000'000>(hz, us);
}

// The second guard, at the exact remainder where it starts refusing.
// The whole seconds alone fit — the first guard admitted them — and it
// is the sub-second part that carries the sum past the end of the
// counter. On the fastest rate EL2 accepts, the room left above those
// seconds is kMax % hz ticks, so the largest remainder that still fits
// is that many ticks' worth and the next one over is refused. A plan
// that wrapped instead would arm a deadline already in the past.
static_assert(
    [] {
      constexpr std::uint64_t kMax    = std::numeric_limits<std::uint64_t>::max();
      constexpr std::uint64_t kHz     = kMaxCounterHz;
      constexpr std::uint64_t kFull   = kMax / kHz; // the most whole seconds the first guard lets through
      constexpr std::uint64_t kRoom   = kMax % kHz; // 709'551'615 ticks above them
      const TickPlan          ms_fits = ms_to_ticks(kHz, (kFull * 1000) + 709);
      const TickPlan          ms_over = ms_to_ticks(kHz, (kFull * 1000) + 710);
      const TickPlan          us_fits = us_to_ticks(kHz, (kFull * 1'000'000) + 709'551);
      const TickPlan          us_over = us_to_ticks(kHz, (kFull * 1'000'000) + 709'552);
      return kRoom == 709'551'615ULL &&                                          // where the two literals come from
             ms_fits.accepted && ms_fits.ticks == (kFull * kHz) + 709'000'000 && //
             !ms_over.accepted && ms_over.ticks == 0 &&                          // a refusal arms nothing
             us_fits.accepted && us_fits.ticks == (kFull * kHz) + 709'551'000 && //
             !us_over.accepted && us_over.ticks == 0;
    }(),
    "a remainder that would carry the tick count past the counter's end is refused, and the one below it is not");

// `ticks` after `base`, saturating at kNoDeadline: the one deadline addition, so none can wrap into the past.
[[nodiscard]] constexpr auto deadline_after(std::uint64_t base, std::uint64_t ticks) noexcept -> std::uint64_t {
  return ticks > kNoDeadline - base ? kNoDeadline : base + ticks;
}

static_assert(deadline_after(10, 5) == 15 && deadline_after(kNoDeadline - 5, 6) == kNoDeadline &&
                  deadline_after(kNoDeadline, 0) == kNoDeadline,
              "a deadline past the counter's end saturates to never instead of wrapping into the past");

} // namespace nova::arch
