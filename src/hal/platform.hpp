#pragma once

// Build identity facade: the board name from the board tree and the tier from the build system, the one
// place components read either (generic code may not name a board).

#include "hal/board/active/board.hpp"

#include <string_view>

namespace nova::platform {

inline constexpr std::string_view kBoardName = board::active::kName;

#ifdef NOVA_TIER_NAME
inline constexpr std::string_view kTierName = NOVA_TIER_NAME;
#else
inline constexpr std::string_view kTierName = "unknown";
#endif

} // namespace nova::platform
