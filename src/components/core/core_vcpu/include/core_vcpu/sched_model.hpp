#pragma once

// Pure scheduler decisions: a vCPU's state and the pick/predicate logic; sched.cpp is the glue.

#include "nova/abi/guest.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace nova::sched {

// A vCPU's one state, moved by its owner core alone but for the reservation: any core may take kOff to kOnPending,
// so concurrent callers cannot both report success, and back.
enum class State : std::uint8_t {
  kOff,        // never started, or exited
  kOnPending,  // reserved by a CPU_ON its owner core has yet to run
  kReady,      // runnable, waiting for the scheduler
  kRunning,    // resident on the core
  kBlocked,    // parked in wfi, waiting for a deliverable vIRQ
  kOffPending, // its own CPU_OFF is deciding its VM's fate before it retires
};

// It has been seeded and not left: only then does it take an interrupt.
[[nodiscard]] constexpr auto started(State state) noexcept -> bool {
  return state == State::kReady || state == State::kRunning || state == State::kBlocked;
}

// A sibling that runs or holds a start reservation carries the VM on; one leaving with its own CPU_OFF does not.
[[nodiscard]] constexpr auto carries_vm(State sibling) noexcept -> bool {
  return started(sibling) || sibling == State::kOnPending;
}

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

// Whether a door may refresh the resident vCPU's shadow of its hardware registers: only while it runs (a
// reseeding slot has not entered kRunning, an idle core's frame is EL2 scratch), and once per published `turn` past the
// shadow's `taken` one, so never before the first turn.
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

// Some vCPU runs or is ready to: EL2 work that can wait owes it the core. The resident alone does not say so,
// since a switch away from a retired one is still owed until the exit.
[[nodiscard]] inline auto in_demand(std::span<const State> states) noexcept -> bool {
  for (const State s : states) {
    if (s == State::kReady || s == State::kRunning) {
      return true;
    }
  }
  return false;
}

} // namespace nova::sched
