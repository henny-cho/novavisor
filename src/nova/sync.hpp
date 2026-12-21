#pragma once

// SMP synchronization primitives shared by hal and components. The lock is a ticket lock: a plain
// test-and-set spin let one core win indefinitely under contention (observed under TCG).

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace nova::sync {

// Destructive-interference size of every supported core; domain-indexed entries and contended lock words pad to it.
inline constexpr std::size_t kCacheLine = 64;

class SpinLock {
public:
  void lock() noexcept {
    const std::uint32_t ticket = next_.fetch_add(1, std::memory_order_relaxed);
    while (serving_.load(std::memory_order_acquire) != ticket) {
      // An inline hint, not a hal call: hal and host tests use this lock too, and it changes no meaning.
#if defined(__aarch64__)
      __asm__ volatile("yield");
#endif
    }
  }

  void unlock() noexcept {
    // Sole owner: no competing writer to serving_ until this store.
    serving_.store(serving_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
  }

private:
  // Separate cache lines: every waiter polls serving_, so a ticket
  // grab (fetch_add on next_) must not invalidate the polled line.
  alignas(kCacheLine) std::atomic<std::uint32_t> next_{0};
  alignas(kCacheLine) std::atomic<std::uint32_t> serving_{0};
};

// Scoped ownership for the common lock-around-a-block shape.
class Guard {
public:
  explicit Guard(SpinLock& lock) noexcept : lock_(lock) { lock_.lock(); }
  ~Guard() { lock_.unlock(); }
  Guard(const Guard&)                    = delete;
  auto operator=(const Guard&) -> Guard& = delete;
  Guard(Guard&&)                         = delete;
  auto operator=(Guard&&) -> Guard&      = delete;

private:
  SpinLock& lock_;
};

// Advance a monotonic counter and return its new value, skipping zero on
// wrap. Zero is reserved by the counters' readers to mean "never" (no
// generation, no update yet), so it must never be handed out as a live
// value. Contended increments retry; every caller gets a distinct value.
[[nodiscard]] inline auto next_nonzero(std::atomic<std::uint64_t>& counter) noexcept -> std::uint64_t {
  std::uint64_t current = counter.load(std::memory_order_relaxed);
  for (;;) {
    std::uint64_t next = current + 1U;
    if (next == 0) {
      next = 1;
    }
    if (counter.compare_exchange_weak(current, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
      return next;
    }
  }
}

} // namespace nova::sync
