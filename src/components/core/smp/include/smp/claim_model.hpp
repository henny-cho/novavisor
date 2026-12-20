#pragma once

// One atomic word per VM owns its lifecycle: [63:62] phase, [61] stop, [60:0] epoch. These pure transitions
// are the only way the word changes; the epoch outlives a release, so a message carrying an older one is
// recognisably stale.

#include <cstdint>
#include <optional>

namespace nova::lifecycle {

// kReserved: claimed, begin not yet run. kIsolated: a lifecycle that could not finish, latched for good.
enum class Phase : std::uint8_t { kIdle, kReserved, kActive, kIsolated };

inline constexpr unsigned      kPhaseShift = 62;
inline constexpr std::uint64_t kStopBit    = 1ULL << 61U;
inline constexpr std::uint64_t kEpochMask  = kStopBit - 1U;

[[nodiscard]] constexpr auto phase_of(std::uint64_t w) noexcept -> Phase {
  return static_cast<Phase>(w >> kPhaseShift);
}
[[nodiscard]] constexpr auto stop_of(std::uint64_t w) noexcept -> bool {
  return (w & kStopBit) != 0U;
}
[[nodiscard]] constexpr auto epoch_of(std::uint64_t w) noexcept -> std::uint64_t {
  return w & kEpochMask;
}
[[nodiscard]] constexpr auto word(Phase phase, bool stop, std::uint64_t epoch) noexcept -> std::uint64_t {
  return (static_cast<std::uint64_t>(phase) << kPhaseShift) | (stop ? kStopBit : 0U) | (epoch & kEpochMask);
}

// Idle -> reserved under the next nonzero epoch; nothing when a lifecycle already owns the VM.
[[nodiscard]] constexpr auto claim_idle(std::uint64_t w, bool stop) noexcept -> std::optional<std::uint64_t> {
  if (phase_of(w) != Phase::kIdle) {
    return std::nullopt;
  }
  const std::uint64_t next = (epoch_of(w) + 1U) & kEpochMask;
  return word(Phase::kReserved, stop, next == 0U ? 1U : next);
}

// A guest's own stop: claim an idle VM for a stop, or make the lifecycle in flight end as one.
[[nodiscard]] constexpr auto claim_or_mark_stop(std::uint64_t w) noexcept -> std::uint64_t {
  return claim_idle(w, true).value_or(w | kStopBit);
}

// Reserved -> active keeps the epoch claim_idle minted and any stop marked meanwhile.
[[nodiscard]] constexpr auto activate(std::uint64_t w) noexcept -> std::uint64_t {
  return word(Phase::kActive, stop_of(w), epoch_of(w));
}

// Back to idle; the stop is consumed with the lifecycle, the epoch stays so late messages stay stale.
[[nodiscard]] constexpr auto settle(std::uint64_t w) noexcept -> std::uint64_t {
  return word(Phase::kIdle, false, epoch_of(w));
}

[[nodiscard]] constexpr auto isolate(std::uint64_t w) noexcept -> std::uint64_t {
  return word(Phase::kIsolated, stop_of(w), epoch_of(w));
}

// The lifecycle `epoch` named is the active one: its ACKs count and its timeout may retry.
[[nodiscard]] constexpr auto active_in(std::uint64_t w, std::uint64_t epoch) noexcept -> bool {
  return phase_of(w) == Phase::kActive && epoch_of(w) == epoch;
}

// A quiesce for `epoch` still concerns this lifecycle: an isolated one keeps retiring late targets.
[[nodiscard]] constexpr auto carries(std::uint64_t w, std::uint64_t epoch) noexcept -> bool {
  return active_in(w, epoch) || (phase_of(w) == Phase::kIsolated && epoch_of(w) == epoch);
}

} // namespace nova::lifecycle
