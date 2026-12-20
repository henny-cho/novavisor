#pragma once

// Escalation point for unrecoverable guest faults (unclaimed MMIO, unemulatable aborts): the VM
// lifecycle owner starts bounded VM-wide recovery. With no subscriber the dispatcher halts.

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"

#include <nexus/callback.hpp>

namespace nova {

struct GuestFaultCall {
  TrapContext* ctx = nullptr;
  VcpuSlot     self; // the faulting vCPU
  bool         handled = false;
};

struct GuestFaultService : public callback::service<GuestFaultCall*> {};

} // namespace nova
