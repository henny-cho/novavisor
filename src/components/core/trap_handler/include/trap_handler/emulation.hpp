#pragma once

#include <cstdint>

namespace nova {

// What a routed sysreg or MMIO emulation did with the access. kUnclaimed: the owner refuses this one (a read
// of a write-only register, a frame its VM has no device behind), so the dispatcher faults the guest.
enum class Emulation : std::uint8_t { kDone, kUnclaimed };

} // namespace nova
