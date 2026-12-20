#pragma once

// Word-alignment predicates shared by the mem* routines and the pristine-restore loop: both take their word
// path only when source and destination are co-aligned.

#include <cstdint>

namespace nova::arch::word {

inline constexpr std::uintptr_t kMask     = sizeof(std::uint64_t) - 1;
inline constexpr std::uintptr_t kPairMask = (2 * sizeof(std::uint64_t)) - 1;

[[nodiscard]] inline auto misalign(const void* p) noexcept -> std::uintptr_t {
  return reinterpret_cast<std::uintptr_t>(p) & kMask;
}

} // namespace nova::arch::word
