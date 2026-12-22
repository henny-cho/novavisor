#pragma once

// Overflow-safe predicates over a range [base, base + size).

#include <cstdint>
#include <limits>

namespace nova {

[[nodiscard]] constexpr auto range_well_formed(std::uint64_t base, std::uint64_t size) noexcept -> bool {
  return size != 0 && base <= std::numeric_limits<std::uint64_t>::max() - (size - 1U);
}

// True when [sub, sub + len) lies inside [base, base + size). Total in len: an overlong length is refused
// rather than wrapping the bound below base, so callers need no clamp.
[[nodiscard]] constexpr auto range_contains(std::uint64_t base, std::uint64_t size, std::uint64_t sub,
                                            std::uint64_t len) noexcept -> bool {
  return len <= size && sub >= base && sub - base <= size - len;
}

} // namespace nova
