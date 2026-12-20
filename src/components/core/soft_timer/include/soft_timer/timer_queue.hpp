#pragma once

// Intrusive deadline queue, the pure core of soft_timer. Owners keep their Timer storage; a queue links only
// armed timers, earliest first, so it names none of its clients.

#include "nova/arch/timebase.hpp"
#include "nova/bound_call.hpp"

#include <cstdint>
#include <optional>

namespace nova::soft_timer {

// A callback with its typed arm-time argument. It runs in IRQ context: it may request a vCPU switch but
// never performs one.
using Call = BoundCall<8>;

class TimerQueue;

// One owner-held one-shot, linked into at most one queue while armed. Never copied: a queue points at it.
class Timer {
public:
  constexpr Timer() noexcept             = default;
  Timer(const Timer&)                    = delete;
  auto operator=(const Timer&) -> Timer& = delete;
  Timer(Timer&&)                         = delete;
  auto operator=(Timer&&) -> Timer&      = delete;
  ~Timer()                               = default;

private:
  friend class TimerQueue;
  TimerQueue*   queue_    = nullptr; // the queue holding this timer; null while idle
  Timer*        next_     = nullptr;
  std::uint64_t deadline_ = arch::kNoDeadline;
  Call          call_{};
};

class TimerQueue {
public:
  struct Expired {
    Call          call{};
    std::uint64_t deadline = 0;
    const Timer*  timer    = nullptr; // identity for the late-expiry trace record
  };

  constexpr TimerQueue() noexcept                  = default;
  TimerQueue(const TimerQueue&)                    = delete;
  auto operator=(const TimerQueue&) -> TimerQueue& = delete;
  TimerQueue(TimerQueue&&)                         = delete;
  auto operator=(TimerQueue&&) -> TimerQueue&      = delete;
  ~TimerQueue()                                    = default;

  // (Re)arm `timer` at `deadline`; equal deadlines fire in arm order. False when another queue holds it.
  [[nodiscard]] auto arm(Timer& timer, std::uint64_t deadline, const Call& call) noexcept -> bool {
    if (!cancel(timer)) {
      return false;
    }
    Timer** link = &head_;
    while (*link != nullptr && (*link)->deadline_ <= deadline) {
      link = &(*link)->next_;
    }
    timer.queue_    = this;
    timer.next_     = *link;
    timer.deadline_ = deadline;
    timer.call_     = call;
    *link           = &timer;
    return true;
  }

  // Unlink `timer` if this queue holds it; an idle timer is already cancelled. False when another queue holds it.
  [[nodiscard]] auto cancel(Timer& timer) noexcept -> bool {
    if (timer.queue_ == nullptr) {
      return true;
    }
    if (timer.queue_ != this) {
      return false;
    }
    Timer** link = &head_;
    while (*link != &timer) {
      link = &(*link)->next_;
    }
    *link        = timer.next_;
    timer.next_  = nullptr;
    timer.queue_ = nullptr;
    return true;
  }

  // Earliest armed deadline; kNoDeadline when nothing (or only a never-deadline) is armed.
  [[nodiscard]] auto next_deadline() const noexcept -> std::uint64_t {
    return head_ != nullptr ? head_->deadline_ : arch::kNoDeadline;
  }

  // Unlink and return the earliest timer due at `now`. Callers loop: a callback may arm or cancel mid-drain.
  [[nodiscard]] auto pop_expired(std::uint64_t now) noexcept -> std::optional<Expired> {
    Timer* due = head_;
    if (due == nullptr || due->deadline_ > now) {
      return std::nullopt;
    }
    head_       = due->next_;
    due->next_  = nullptr;
    due->queue_ = nullptr;
    return Expired{.call = due->call_, .deadline = due->deadline_, .timer = due};
  }

private:
  Timer* head_ = nullptr;
};

} // namespace nova::soft_timer
