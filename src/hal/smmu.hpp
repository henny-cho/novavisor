#pragma once

// Board-neutral access to the active SMMUv3: its register frame and the protocol run on it.

#include "hal/board/active/smmuv3.hpp"
#include "hal/drivers/smmuv3_protocol.hpp"

#include <cstdint>

namespace nova::smmu::hw {

inline constexpr std::uint32_t kEventIntid = board::active::kSmmuEventIntid;
inline constexpr std::uint32_t kErrorIntid = board::active::kSmmuErrorIntid;

using drivers::smmuv3::bring_up_translation;
using drivers::smmuv3::BringUpStep;
using drivers::smmuv3::CommandRing;
using drivers::smmuv3::drain_events;
using drivers::smmuv3::DrainStats;
using drivers::smmuv3::enable_faults;
using drivers::smmuv3::runtime_error_name;
using drivers::smmuv3::RuntimeError;
using drivers::smmuv3::RuntimeLayout;
using drivers::smmuv3::shut_down;
using drivers::smmuv3::validate_capabilities;

// The register frame and the wait budget the protocol is instantiated on.
using Frame = board::active::Smmuv3;

} // namespace nova::smmu::hw
