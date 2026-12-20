#pragma once

// One trapped MSR/MRS (EC 0x18), decoded, offered to every subscriber; the claimant emulates it through
// ctx->x[rt] (rt 31 is xzr). ELR advances only on a claim; an unclaimed trap escalates to
// GuestFaultService, since the hypervisor asked for every trap it gets.

#include "nova/abi/guest.hpp"
#include "nova/arch/sysreg_trap.hpp"
#include "nova/arch/trap_context.hpp"

#include <nexus/callback.hpp>

namespace nova {

struct SysregCall {
  TrapContext*    ctx = nullptr;
  esr::SysregTrap sysreg{};
  VcpuSlot        self; // the trapping vCPU, fixed once at the guest entry
  bool            handled = false;
};

struct SysregService : public callback::service<SysregCall*> {};

} // namespace nova
