#pragma once

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"

#include <cstdint>
#include <variant>

namespace nova {

// What a lower-EL synchronous trap leaves for the guest entry; the router itself never schedules.
// kGuestFault: nothing could emulate it, so the instruction must never resume.
enum class TrapExit : std::uint8_t { kDone, kWfi, kWfe, kFpSimd, kGuestFault };

// An HVC no route claimed: the guest already holds NOT_SUPPORTED, the entry charges it to the VM's budget.
struct UnclaimedHvc {
  std::uint32_t func_id = 0;
};

// Only the unclaimed HVC carries an ID, so no other outcome can hold one.
using TrapOutcome = std::variant<TrapExit, UnclaimedHvc>;

namespace trap {

// The EC router: everything it can finish is finished here; the rest is returned, never published.
// `self` is the trapping vCPU and fills each call it dispatches.
[[nodiscard]] auto route_lower_sync(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome;

} // namespace trap
} // namespace nova
