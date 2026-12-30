#pragma once

// Pure watchdog deadline policy, host-testable.

#include "nova/arch/timebase.hpp"

#include <cstdint>

namespace nova::watchdog {

struct DeadlinePlan {
  bool          accepted = false;
  std::uint64_t deadline = 0;
};

// A zero window disarms; a window the timebase cannot express is refused; the sum saturates (never expires).
[[nodiscard]] constexpr auto deadline_after_ms(std::uint64_t now, std::uint64_t freq, std::uint64_t window_ms) noexcept
    -> DeadlinePlan {
  if (window_ms == 0) {
    return {.accepted = true, .deadline = 0};
  }
  const arch::TickPlan span = arch::ms_to_ticks(freq, window_ms);
  return span.accepted ? DeadlinePlan{.accepted = true, .deadline = arch::deadline_after(now, span.ticks)}
                       : DeadlinePlan{};
}

// A zero window is the disarm token, not a deadline of zero ticks: it is
// accepted, and the deadline it plans is the one the caller compares
// against to mean "nothing armed".
static_assert(
    [] {
      const DeadlinePlan disarm = deadline_after_ms(123, 0, 0);
      return disarm.accepted && disarm.deadline == 0U &&
             deadline_after_ms(arch::kNoDeadline - 1, 1'000'000, 10).deadline == arch::kNoDeadline;
    }(),
    "a zero window disarms the watchdog instead of expiring it, and a window past the counter's end never does");

} // namespace nova::watchdog
