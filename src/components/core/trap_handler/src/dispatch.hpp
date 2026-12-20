#pragma once

// Internal entry points shared between the router TU and the per-class
// dispatch TUs. Not part of the component's public headers.

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"
#include "trap_handler/trap_outcome.hpp"

namespace nova::trap {

// Stage 2 Data Abort from the guest (EC 0x24): decode and emulate through MmioService, or report a guest
// fault when it is not emulatable or nothing claims it.
[[nodiscard]] auto dispatch_data_abort(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome;

} // namespace nova::trap
