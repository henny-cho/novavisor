#pragma once

// Build identity facade: the board name from the board tree and the profile from the build system, the one
// place components read either (generic code may not name a board).

#include "hal/board/active/board.hpp"

#include <string_view>

namespace nova::platform {

inline constexpr std::string_view kBoardName = board::active::kName;

#ifdef NOVA_PROFILE_NAME
inline constexpr std::string_view kProfileName = NOVA_PROFILE_NAME;
#else
inline constexpr std::string_view kProfileName = "unknown";
#endif

} // namespace nova::platform
