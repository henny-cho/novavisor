#pragma once

#include "hal/board/active/board.hpp"

#include <cstddef>
#include <cstdint>

namespace nova::memory {

// The active board's IVC page.
inline constexpr std::uint64_t kIvcShmPa = board::active::kIvcShmPa;

// Copy `pristine` over `destination`, skipping stores where they already match; the bytes it wrote. The two must
// not overlap.
[[nodiscard]] auto restore_changed(void* destination, const void* pristine, std::size_t size) noexcept -> std::size_t;

} // namespace nova::memory
