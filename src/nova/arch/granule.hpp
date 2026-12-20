#pragma once

#include "nova/arch/granule.h"

#include <cstdint>

namespace nova::arch {

inline constexpr std::uint64_t kPageShift = NOVA_PAGE_SHIFT;
inline constexpr std::uint64_t kPageSize  = 1ULL << kPageShift;
inline constexpr std::uint64_t kPageMask  = kPageSize - 1; // offset within a page

} // namespace nova::arch
