#pragma once

// Generic-timer facade: the hypervisor owns the EL2 physical timer, guests keep the virtual one.

#include "hal/arch/active/timer.hpp"
#include "nova/arch/timebase.hpp"

#include <cstdint>
#include <optional>

namespace nova {

namespace hyp_timer = arch::hyp_timer;

namespace timer {

// A bounded wait measured in time, not loop iterations, which mean nothing against a device's latency.
// Before a timebase is adopted it counts instead: the boot gate reports an unusable CNTFRQ_EL0 through
// the console, whose transmit wait is one of these.
class Budget {
public:
  explicit Budget(std::uint64_t microseconds) noexcept {
    if (const std::optional<std::uint64_t> ticks = arch::us_to_ticks(hyp_timer::freq(), microseconds)) {
      deadline_ = hyp_timer::deadline_after(*ticks);
    }
  }

  [[nodiscard]] auto expired() noexcept -> bool {
    if (deadline_) {
      return hyp_timer::now() >= *deadline_;
    }
    return iterations_-- == 0U;
  }

private:
  // Pre-timebase fallback only: outlasts any real handshake at a few instructions per iteration.
  static constexpr std::uint32_t kFallbackIterations = 1'000'000;

  std::optional<std::uint64_t> deadline_;
  std::uint32_t                iterations_ = kFallbackIterations;
};

} // namespace timer
} // namespace nova
