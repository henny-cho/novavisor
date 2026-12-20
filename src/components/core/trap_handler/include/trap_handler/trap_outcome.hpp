#pragma once

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"

#include <cstdint>

namespace nova {

// What a lower-EL synchronous trap leaves for the guest entry; the router itself never schedules.
// kGuestFault: nothing could emulate it, so the instruction must never resume.
struct TrapOutcome {
  enum class Kind : std::uint8_t { kDone, kWfi, kWfe, kFpSimd, kGuestFault } kind = Kind::kDone;
};

namespace trap {

// The EC router: everything it can finish is finished here; the rest is returned, never published.
// `self` is the trapping vCPU and fills each call it dispatches.
[[nodiscard]] auto route_lower_sync(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome;

} // namespace trap
} // namespace nova
