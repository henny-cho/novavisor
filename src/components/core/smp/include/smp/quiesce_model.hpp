#pragma once

// Pure quiesce tracking for one lifecycle, host-testable. QuiesceTracker holds memory restore until every
// live vCPU has acknowledged and bounds recovery when an ACK is lost; which lifecycle an ACK belongs to is
// the claim word's epoch (claim_model.hpp), checked before the tracker is asked.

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

} // namespace nova::lifecycle
