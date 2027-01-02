#pragma once

// Pure accounting of the time one core gives to what other cores ask of it; cross_call.cpp is the glue.

#include "nova/arch/timebase.hpp"

#include <cstdint>
#include <optional>

namespace nova::smp {

// What a core gives in each window: a twentieth, half of what a neighbor may cost a critical VM. The rest waits at
// the GIC for the next window.
inline constexpr std::uint64_t kWindowUs = 1'000;
inline constexpr std::uint64_t kShareUs  = 50;
static_assert(kShareUs < kWindowUs);

// One core's current window, in counter ticks.
struct Share {
  std::uint64_t opened = 0;
  std::uint64_t given  = 0;

  // Charge one pass over [begin, end). Empty while the share lasts, else when the next pass may start: a core its
  // vCPUs want gives them the rest of a whole window; an idle one starts over after one more share, time enough to take
  // the interrupt that wakes one of them.
  [[nodiscard]] constexpr auto charge(std::uint64_t begin, std::uint64_t end, std::uint64_t window, std::uint64_t share,
                                      bool wanted) noexcept -> std::optional<std::uint64_t> {
    if (begin - opened >= window) {
      *this = {.opened = begin};
    }
    given += end - begin;
    if (given < share) {
      return std::nullopt;
    }
    if (!wanted) {
      *this = {};
    }
    return arch::deadline_after(end, wanted ? window - share : share);
  }
};

} // namespace nova::smp
