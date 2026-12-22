#pragma once

// Board-neutral access to the active SMMUv3 register frame.

#include "hal/board/active/smmuv3.hpp"

#include <cstdint>

namespace nova::smmu::hw {

inline constexpr std::uint32_t kEventIntid   = board::active::kSmmuEventIntid;
inline constexpr std::uint32_t kCommandIntid = board::active::kSmmuCommandIntid;
inline constexpr std::uint32_t kErrorIntid   = board::active::kSmmuErrorIntid;

// The register frame and the wait budget the register protocol is instantiated on.
using Frame = board::active::Smmuv3;

} // namespace nova::smmu::hw
