#pragma once

// What a fresh window holds, and how far one window's restore has come as a sequence of blocks. Pure and
// host-testable: the caller restores the block next() names, then reports it through advance().

#include "nova/abi/guest.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace nova::guest_image {

// The bytes of a fresh window from one offset on that come from one place; no source means zeros.
struct WindowRun {
  const std::uint8_t* source = nullptr;
  std::uint64_t       size   = 0;
};

// The guest binary at the window's base, its DTB at dtb_ipa, and zeros everywhere else.
[[nodiscard]] constexpr auto fresh_run(const GuestDescriptor& guest, std::uint64_t offset) noexcept -> WindowRun {
  const std::uint64_t dtb     = guest.dtb_ipa - guest.ipa_base;
  const std::uint64_t dtb_end = dtb + guest.dtb_size;
  if (offset < guest.payload_size) {
    return {.source = guest.payload + offset, .size = guest.payload_size - offset};
  }
  if (offset < dtb) {
    return {.size = dtb - offset};
  }
  if (offset < dtb_end) {
    return {.source = guest.dtb + (offset - dtb), .size = dtb_end - offset};
  }
  return {.size = guest.ipa_size - offset};
}

// The unit between two looks at the clock: the most a restore can overrun its deadline by.
inline constexpr std::uint64_t kRestoreBlock = 64ULL * 1024;

struct RestoreBlock {
  std::uint64_t offset = 0;
  std::uint64_t size   = 0;
};

struct RestoreTotals {
  std::uint64_t examined_bytes = 0;
  std::uint64_t written_bytes  = 0;
};

class RestoreCursor {
public:
  [[nodiscard]] constexpr auto next(std::uint64_t window) const noexcept -> RestoreBlock {
    return {.offset = done_.examined_bytes, .size = std::min(window - done_.examined_bytes, kRestoreBlock)};
  }

  // Count the block next() named. After the window's last one: its totals, and the cursor is back at the start.
  [[nodiscard]] constexpr auto advance(std::uint64_t window, std::uint64_t written) noexcept
      -> std::optional<RestoreTotals> {
    done_.examined_bytes += next(window).size;
    done_.written_bytes += written;
    if (done_.examined_bytes < window) {
      return std::nullopt;
    }
    const RestoreTotals totals = done_;
    done_                      = {};
    return totals;
  }

private:
  RestoreTotals done_{};
};

} // namespace nova::guest_image
