#pragma once

// Pure VM lifecycle policy, host-testable: the quiesce ACK tracker, the warm-restart budget and what the
// coordinator does once a lifecycle may end. Which lifecycle an ACK belongs to is the claim word's epoch
// (claim_model.hpp), checked before the tracker is asked.

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace nova::lifecycle {

inline constexpr std::uint8_t kMaxQuiesceRetries = 3;

enum class AckResult : std::uint8_t { kIgnored, kPending, kReady };
enum class TimeoutResult : std::uint8_t { kIgnored, kRetry, kFailed };

template <std::size_t MaxVcpus>
class QuiesceTracker {
  static constexpr std::size_t kMaskBits = std::numeric_limits<std::uint32_t>::digits;
  static_assert(MaxVcpus > 0 && MaxVcpus <= kMaskBits);

  [[nodiscard]] static consteval auto allowed_mask() noexcept -> std::uint32_t {
    if constexpr (MaxVcpus == kMaskBits) {
      return ~std::uint32_t{0};
    } else {
      return (std::uint32_t{1} << MaxVcpus) - 1U;
    }
  }

public:
  void begin(std::uint32_t live_mask) noexcept {
    pending_mask_ = live_mask & allowed_mask();
    retries_      = 0;
  }

  [[nodiscard]] auto acknowledge(std::size_t vcpu) noexcept -> AckResult {
    if (vcpu >= MaxVcpus) {
      return AckResult::kIgnored;
    }
    const std::uint32_t bit = std::uint32_t{1} << vcpu;
    if ((pending_mask_ & bit) == 0U) {
      return AckResult::kIgnored;
    }
    pending_mask_ &= ~bit;
    return pending_mask_ == 0U ? AckResult::kReady : AckResult::kPending;
  }

  [[nodiscard]] auto ready() const noexcept -> bool { return pending_mask_ == 0U; }
  [[nodiscard]] auto pending_mask() const noexcept -> std::uint32_t { return pending_mask_; }
  [[nodiscard]] auto retries() const noexcept -> std::uint8_t { return retries_; }

  // A timeout asks the coordinator to resend quiesce only for the still-pending vCPUs. After a bounded
  // number of retries the caller must fail closed without restoring memory.
  [[nodiscard]] auto on_timeout() noexcept -> TimeoutResult {
    if (ready()) {
      return TimeoutResult::kIgnored;
    }
    if (retries_ >= kMaxQuiesceRetries) {
      return TimeoutResult::kFailed;
    }
    ++retries_;
    return TimeoutResult::kRetry;
  }

private:
  std::uint32_t pending_mask_ = 0;
  std::uint8_t  retries_      = 0;
};

// Warm resets allowed between cold starts: a guest that cannot recover in a few attempts will not in fifty.
inline constexpr std::uint8_t kMaxRestarts = 3;

// One count per VM, so a crash loop spends only its own VM's restarts.
template <std::size_t N>
class RestartBudget {
public:
  [[nodiscard]] constexpr auto left(std::size_t index) const noexcept -> bool { return counts_[index] < kMaxRestarts; }

  // Spend one restart; the coordinator restores only while one is left.
  constexpr void spend(std::size_t index) noexcept {
    if (left(index)) {
      ++counts_[index];
    }
  }

  constexpr void refill(std::size_t index) noexcept { counts_[index] = 0; } // cold start

private:
  std::array<std::uint8_t, N> counts_{};
};

// The device half of a lifecycle: drained (or no DMA), still draining, or a device that would not stop.
enum class DmaGate : std::uint8_t { kNone, kPending, kFailed };

enum class FinishAction : std::uint8_t { kWait, kStop, kRestore, kIsolate };

// What the coordinator does with a VM once its lifecycle may end. The claim word supplies `stop`.
[[nodiscard]] constexpr auto finish_action(bool all_acked, bool stop, DmaGate dma, bool budget_left) noexcept
    -> FinishAction {
  if (!all_acked || dma == DmaGate::kPending) {
    return FinishAction::kWait;
  }
  if (dma == DmaGate::kFailed) {
    return FinishAction::kIsolate; // memory a device may still reach is never restored
  }
  return stop || !budget_left ? FinishAction::kStop : FinishAction::kRestore;
}

} // namespace nova::lifecycle
