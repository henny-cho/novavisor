#pragma once

// Fixed-slot deadline queue, the pure core of soft_timer: each client owns a compile-time slot, arming
// an armed slot overwrites it, and the driver drains pop_expired() after programming next_deadline().

#include <array>
#include <cstddef>
#include <cstdint>

namespace nova::soft_timer {

// Expiry callback with the client's arm-time value. It runs in IRQ context: it may request a vCPU switch
// but never performs one.
using Callback = void (*)(std::uint64_t arg) noexcept;

inline constexpr std::uint64_t kNoDeadline = ~0ULL;

template <std::size_t N>
class TimerQueue {
public:
  struct Expired {
    Callback      fn       = nullptr;
    std::uint64_t arg      = 0;
    std::size_t   slot     = 0;
    std::uint64_t deadline = 0;
  };

  // Out-of-range slots are ignored: callers compute base + offset
  // indices, and Release builds carry no libstdc++ bounds assertions —
  // an off-by-one must not corrupt adjacent state silently.
  void arm(std::size_t slot, std::uint64_t deadline, Callback fn, std::uint64_t arg) noexcept {
    if (slot >= N) {
      return;
    }
    slots_[slot] = Slot{.deadline = deadline, .fn = fn, .arg = arg, .armed = true};
  }

  void cancel(std::size_t slot) noexcept {
    if (slot < N) {
      slots_[slot].armed = false;
    }
  }

  // Earliest armed deadline; kNoDeadline when nothing is armed.
  [[nodiscard]] auto next_deadline() const noexcept -> std::uint64_t {
    std::uint64_t next = kNoDeadline;
    for (const Slot& s : slots_) {
      if (s.armed && s.deadline < next) {
        next = s.deadline;
      }
    }
    return next;
  }

  // Disarm and return the earliest slot due at `now` (deadline order
  // keeps multi-expiry runs deterministic); false when none is due.
  // Callers loop — a callback may re-arm slots mid-drain.
  [[nodiscard]] auto pop_expired(std::uint64_t now, Expired& out) noexcept -> bool {
    std::size_t   due_idx      = N;
    std::uint64_t due_deadline = kNoDeadline;
    for (std::size_t i = 0; i < N; ++i) {
      if (slots_[i].armed && slots_[i].deadline <= now && slots_[i].deadline < due_deadline) {
        due_idx      = i;
        due_deadline = slots_[i].deadline;
      }
    }
    if (due_idx == N) {
      return false;
    }
    slots_[due_idx].armed = false;
    out = Expired{.fn = slots_[due_idx].fn, .arg = slots_[due_idx].arg, .slot = due_idx, .deadline = due_deadline};
    return true;
  }

private:
  struct Slot {
    std::uint64_t deadline = 0;
    Callback      fn       = nullptr;
    std::uint64_t arg      = 0;
    bool          armed    = false;
  };

  std::array<Slot, N> slots_{};
};

} // namespace nova::soft_timer
