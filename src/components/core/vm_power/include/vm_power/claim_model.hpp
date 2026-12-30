#pragma once

// One atomic word per VM is its power state: [63:61] phase, [60] stop, [59] on, [58:56] origin, [55:0] epoch.
// These pure transitions are the only way the word changes. The epoch outlives a release, so a message carrying an
// older one is recognisably stale and two equal reads mean nothing happened in between.

#include "nova/abi/trace_ring.h"

#include <cstdint>
#include <optional>

namespace nova::lifecycle {

// kIdle       no lifecycle owns the VM: it runs (on) or is off
// kReserved   claimed; its coordinator has not begun
// kQuiescing  the instance is leaving: vCPU ACKs and the DMA drain are outstanding
// kBooting    every vCPU is off: the window is restored and the next instance attached
// kIsolated   its device would not stop or could not be attached, so the VM never runs again; off, latched for good
enum class Phase : std::uint8_t { kIdle, kReserved, kQuiescing, kBooting, kIsolated };

// What a VM is claimed for.
enum class Lifecycle : std::uint8_t { kStart, kReset, kStop };

// Who asked for it, in the trace ring's vocabulary. An idle word keeps the last one's.
enum class Origin : std::uint8_t {
  kNone      = NOVA_TRACE_BY_NONE,
  kBoot      = NOVA_TRACE_BY_BOOT,
  kHost      = NOVA_TRACE_BY_HOST,
  kManager   = NOVA_TRACE_BY_MANAGER,
  kGuest     = NOVA_TRACE_BY_GUEST,
  kWatchdog  = NOVA_TRACE_BY_WATCHDOG,
  kVcpuFault = NOVA_TRACE_BY_VCPU_FAULT,
  kDmaFault  = NOVA_TRACE_BY_DMA_FAULT,
};

inline constexpr unsigned      kPhaseShift  = 61;
inline constexpr std::uint64_t kStopBit     = 1ULL << 60U;
inline constexpr std::uint64_t kOnBit       = 1ULL << 59U;
inline constexpr unsigned      kOriginShift = 56;
inline constexpr std::uint64_t kOriginMask  = 0x7;
inline constexpr std::uint64_t kEpochMask   = (1ULL << kOriginShift) - 1U;

static_assert(NOVA_TRACE_BY_DMA_FAULT == kOriginMask, "the field is full: one more origin takes a bit from the epoch");
static_assert(((kOriginMask << kOriginShift) | kEpochMask) == kOnBit - 1U, "origin and epoch fill what lies below on");

[[nodiscard]] constexpr auto phase_of(std::uint64_t w) noexcept -> Phase {
  return static_cast<Phase>(w >> kPhaseShift);
}
[[nodiscard]] constexpr auto stop_of(std::uint64_t w) noexcept -> bool {
  return (w & kStopBit) != 0U;
}
[[nodiscard]] constexpr auto on_of(std::uint64_t w) noexcept -> bool {
  return (w & kOnBit) != 0U;
}
[[nodiscard]] constexpr auto epoch_of(std::uint64_t w) noexcept -> std::uint64_t {
  return w & kEpochMask;
}
[[nodiscard]] constexpr auto origin_of(std::uint64_t w) noexcept -> Origin {
  return static_cast<Origin>((w >> kOriginShift) & kOriginMask);
}
[[nodiscard]] constexpr auto word(Phase phase, bool stop, Origin origin, std::uint64_t epoch) noexcept
    -> std::uint64_t {
  return (static_cast<std::uint64_t>(phase) << kPhaseShift) | (stop ? kStopBit : 0U) |
         (static_cast<std::uint64_t>(origin) << kOriginShift) | (epoch & kEpochMask);
}

// Idle -> reserved under the next nonzero epoch. A start claims only a VM that is off, a reset or stop only one
// that is on; nothing otherwise, or while a lifecycle owns the VM.
[[nodiscard]] constexpr auto claim_idle(std::uint64_t w, Lifecycle kind, Origin origin) noexcept
    -> std::optional<std::uint64_t> {
  if (phase_of(w) != Phase::kIdle || on_of(w) == (kind == Lifecycle::kStart)) {
    return std::nullopt;
  }
  const std::uint64_t next = (epoch_of(w) + 1U) & kEpochMask;
  return word(Phase::kReserved, kind == Lifecycle::kStop, origin, next == 0U ? 1U : next);
}

// A fault resets only the instance it names: every later lifecycle runs under another epoch.
[[nodiscard]] constexpr auto claim_instance(std::uint64_t w, std::uint64_t instance, Origin origin) noexcept
    -> std::optional<std::uint64_t> {
  return epoch_of(w) == instance ? claim_idle(w, Lifecycle::kReset, origin) : std::nullopt;
}

// The lifecycle moves on under the epoch claim_idle minted, keeping any stop marked meanwhile.
[[nodiscard]] constexpr auto enter(std::uint64_t w, Phase phase) noexcept -> std::uint64_t {
  return word(phase, stop_of(w), origin_of(w), epoch_of(w));
}

// Back to idle, on or off; the stop is consumed with the lifecycle, the epoch stays so late messages stay stale.
[[nodiscard]] constexpr auto settle(std::uint64_t w, bool on) noexcept -> std::uint64_t {
  return word(Phase::kIdle, false, origin_of(w), epoch_of(w)) | (on ? kOnBit : 0U);
}

// No instance runs or is about to: the VM is off, or isolated for good.
[[nodiscard]] constexpr auto at_rest(std::uint64_t w) noexcept -> bool {
  return phase_of(w) == Phase::kIsolated || (phase_of(w) == Phase::kIdle && !on_of(w));
}

// A guest's own stop: claim its VM for one, or make the reset in flight end as one, now the guest's doing.
// A stop already in flight stays whoever asked for it, and a VM at rest stays as it is.
[[nodiscard]] constexpr auto claim_or_mark_stop(std::uint64_t w) noexcept -> std::uint64_t {
  if (const auto claimed = claim_idle(w, Lifecycle::kStop, Origin::kGuest)) {
    return *claimed;
  }
  return stop_of(w) || at_rest(w) ? w : word(phase_of(w), true, Origin::kGuest, epoch_of(w));
}

// The lifecycle `epoch` named is still quiescing: its requests retire their targets and its ACKs count.
[[nodiscard]] constexpr auto quiescing_in(std::uint64_t w, std::uint64_t epoch) noexcept -> bool {
  return phase_of(w) == Phase::kQuiescing && epoch_of(w) == epoch;
}

} // namespace nova::lifecycle
