#pragma once

// The panic-stop SGI, below hal so hal/gic.hpp can enable and match it without an include cycle.

#include <cstdint>

namespace nova {

// A panicking core broadcasts it so every other PE parks at its next trap instead of writing over the
// first failure's report.
inline constexpr std::uint32_t kPanicStopSgi = 15;

} // namespace nova
