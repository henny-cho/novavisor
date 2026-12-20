#pragma once

// Internal entry points shared between the router TU and the per-class
// dispatch TUs. Not part of the component's public headers.

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"

namespace nova::trap {

// Stage 2 Data Abort from the guest (EC 0x24): decode, emulate through
// MmioService, escalate to GuestFaultService when not emulatable.
void dispatch_data_abort(TrapContext* ctx, VcpuSlot self) noexcept;

// Escalate an unrecoverable guest fault. A subscriber that claims it
// owns the live frame and must recover or retire the affected guest.
// With no subscriber, nobody owns VM lifecycles: stop the machine.
void dispatch_guest_fault(TrapContext* ctx, VcpuSlot self) noexcept;

} // namespace nova::trap
