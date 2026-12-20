#pragma once

// One trapped MSR/MRS (EC 0x18), dispatched by its encoding to the one owner that claimed it at boot. The
// dispatcher moves x[rt] (xzr reads as zero and discards writes), so a handler sees a value, never the frame.
// ELR advances only after a kDone; an unclaimed or refused access is a guest fault.

#include "nova/abi/guest.hpp"
#include "nova/arch/sysreg_trap.hpp"
#include "nova/route.hpp"
#include "trap_handler/emulation.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

struct SysregCall {
  esr::SysregTrap sysreg{};
  std::uint64_t   value = 0; // write: the guest's value; read: zero until the handler answers
  VcpuSlot        self;      // the trapping vCPU, fixed once at the guest entry
};

using SysregHandler = Emulation (*)(SysregCall& call) noexcept;
using SysregRoutes  = RouteTable<std::uint16_t, SysregHandler, 16>;

// Declared into once at init; a second claim of any encoding stops the boot.
struct SysregRouteService : public callback::service<RouteCall<SysregRoutes>*> {};

// RAZ/WI: a read keeps the zero the dispatcher preloads, a write is dropped.
[[nodiscard]] inline auto raz_wi(SysregCall& /*call*/) noexcept -> Emulation {
  return Emulation::kDone;
}

} // namespace nova
