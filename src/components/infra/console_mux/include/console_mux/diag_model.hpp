#pragma once

// Pure per-VM budget for the EL2 lines a guest can cause, host-testable: a fixed window admits a burst
// and counts the rest, reported with the VM's next admitted line.

#include <cstdint>
#include <limits>

namespace nova::console_mux {

// Lines one VM may make EL2 print per window; the rest are counted and reported with its next admitted line.
inline constexpr std::uint32_t kDiagBurst    = 8;
inline constexpr std::uint64_t kDiagWindowMs = 1000;

struct DiagBudget {
  std::uint64_t window_start = 0;
  std::uint32_t used         = 0;
  std::uint32_t suppressed   = 0;
};

struct DiagVerdict {
  bool          print   = false;
  std::uint32_t dropped = 0; // suppressed in earlier windows; reported before this line
};

// Admit one line at `now`. A counter read behind `window_start` (cross-core skew) stays in the current window.
[[nodiscard]] constexpr auto admit(DiagBudget& budget, std::uint64_t now, std::uint64_t window) noexcept
    -> DiagVerdict {
  if (now >= budget.window_start && now - budget.window_start >= window) {
    const std::uint32_t dropped = budget.suppressed;
    budget                      = DiagBudget{.window_start = now, .used = 1, .suppressed = 0};
    return {.print = true, .dropped = dropped};
  }
  if (budget.used < kDiagBurst) {
    ++budget.used;
    return {.print = true};
  }
  if (budget.suppressed != std::numeric_limits<std::uint32_t>::max()) {
    ++budget.suppressed;
  }
  return {};
}

} // namespace nova::console_mux
