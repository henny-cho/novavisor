#pragma once

// Pure scheduler decisions: vCPU run states and the pick/predicate logic; sched.cpp is the glue.

#include "nova/abi/guest.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace nova::sched {

enum class State : std::uint8_t {
  kOff,     // never started, or exited
  kReady,   // runnable, waiting for the scheduler
  kRunning, // resident on the core
  kBlocked, // parked in wfi, waiting for a deliverable vIRQ
};

// Next kReady slot after `current` in ring order, `current` itself last (it may have been woken
// while scheduling out); an idle core scans from slot 0.
[[nodiscard]] inline auto pick_next(std::span<const State> states, std::optional<VcpuSlot> current) noexcept
    -> std::optional<VcpuSlot> {
  const std::size_t start = current ? current->raw() + 1 : 0;
  for (std::size_t step = 0; step < states.size(); ++step) {
    const std::size_t idx = (start + step) % states.size();
    if (states[idx] == State::kReady) {
      return VcpuSlot::from(idx);
    }
  }
  return std::nullopt;
}

// Whether a door may take the resident VCPU's shadow of the registers
// that live in hardware.
//
// Running is the whole guard against writing over state this core does
// not own: a slot between reseed and re-entry is kOff or kReady (every
// reseed path demands kOff and leaves kReady), and an idle core's frame
// is EL2 scratch rather than any guest's.
//
// `turn` is the publisher's last one and `taken` the turn this shadow
// already belongs to, so a shadow is refreshed once per published
// reading however often doors open — and never before the first turn,
// when nothing is reading yet.
[[nodiscard]] inline auto shadow_due(State state, std::uint64_t turn, std::uint64_t taken) noexcept -> bool {
  return state == State::kRunning && turn != taken;
}

// What the running core owes its frame at the next EL2 exit. Requests only ever raise it, so every
// request inside one exit folds into a single switch.
enum class SwitchIntent : std::uint8_t { kNone, kYield, kScheduleOut };

[[nodiscard]] constexpr auto raise(SwitchIntent owed, SwitchIntent asked) noexcept -> SwitchIntent {
  return asked > owed ? asked : owed;
}

// True when the resident VCPU has a runnable competitor — the
// condition for arming the preemption time slice.
[[nodiscard]] inline auto slice_needed(std::span<const State> states) noexcept -> bool {
  for (const State s : states) {
    if (s == State::kReady) {
      return true;
    }
  }
  return false;
}

} // namespace nova::sched
