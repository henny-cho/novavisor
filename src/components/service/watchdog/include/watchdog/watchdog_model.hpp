#pragma once

// Pure watchdog deadline policy, host-testable.

#include "nova/arch/timebase.hpp"

#include <cstdint>
#include <optional>

namespace nova::watchdog {

// 0 disarms and is the disarmed deadline; a window the timebase cannot express is refused; the sum saturates
// (never expires).
[[nodiscard]] constexpr auto deadline_after_ms(std::uint64_t now, std::uint64_t freq, std::uint64_t window_ms) noexcept
    -> std::optional<std::uint64_t> {
  if (window_ms == 0) {
    return 0;
  }
  const std::optional<std::uint64_t> span = arch::ms_to_ticks(freq, window_ms);
  return span ? std::optional{arch::deadline_after(now, *span)} : std::nullopt;
}

} // namespace nova::watchdog
