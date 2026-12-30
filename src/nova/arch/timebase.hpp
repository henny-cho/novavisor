#pragma once

// The boot-time timebase contract, the tick conversions and the one deadline addition. Firmware programs
// CNTFRQ_EL0 and the architecture fixes no value, so EL2 judges what it reads: an unprogrammed register
// reads zero, every conversion is refused and every deadline saturates to "never" (no slice preempts). Pure; the raw
// register value comes in through the hal facade.

#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace nova::arch {

// The accepted counter window, wider than Arm's recommended 1–50 MHz so outlier silicon passes; a value outside
// it is an unprogrammed register, refused like zero rather than run with collapsed deadlines.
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

// The counter value no deadline reaches: hardware and the soft-timer queue both read it as "never".
inline constexpr std::uint64_t kNoDeadline = std::numeric_limits<std::uint64_t>::max();

// `count` units of 1/PerSecond s → ticks without overflowing hz * count: whole seconds and the remainder
// convert apart, keeping sub-unit resolution on rates that do not divide evenly. Nothing when the counter
// cannot express the span.
template <std::uint64_t PerSecond>
  requires(PerSecond > 0 && PerSecond <= std::numeric_limits<std::uint32_t>::max()) // part * (hz % PerSecond) fits
[[nodiscard]] constexpr auto to_ticks(std::uint64_t hz, std::uint64_t count) noexcept -> std::optional<std::uint64_t> {
  constexpr std::uint64_t kMax    = std::numeric_limits<std::uint64_t>::max();
  const std::uint64_t     seconds = count / PerSecond;
  if (hz == 0 || seconds > kMax / hz) {
    return std::nullopt;
  }
  const std::uint64_t part     = count % PerSecond;
  const std::uint64_t whole    = seconds * hz;
  const std::uint64_t fraction = (hz / PerSecond) * part + ((hz % PerSecond) * part) / PerSecond;
  if (whole > kMax - fraction) {
    return std::nullopt;
  }
  return whole + fraction;
}

[[nodiscard]] constexpr auto ms_to_ticks(std::uint64_t hz, std::uint64_t ms) noexcept -> std::optional<std::uint64_t> {
  return to_ticks<1'000>(hz, ms);
}

// The validated window guarantees hz >= 1 MHz, so a positive request never rounds to zero ticks.
[[nodiscard]] constexpr auto us_to_ticks(std::uint64_t hz, std::uint64_t us) noexcept -> std::optional<std::uint64_t> {
  return to_ticks<1'000'000>(hz, us);
}

// `ticks` after `base`, saturating at kNoDeadline: the one deadline addition, so none can wrap into the past.
[[nodiscard]] constexpr auto deadline_after(std::uint64_t base, std::uint64_t ticks) noexcept -> std::uint64_t {
  return ticks > kNoDeadline - base ? kNoDeadline : base + ticks;
}

} // namespace nova::arch
