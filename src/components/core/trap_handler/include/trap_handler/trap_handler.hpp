#pragma once

// Routes every synchronous exception from a lower EL by ESR_EL2.EC: HVC, sysreg and
// MMIO go to their services, WFx and FP/SIMD return to the guest entry, guest faults escalate to
// GuestFaultService and inconsistent classes halt. Also exports DmaFaultService and CommandService.
// Every service has its own header so a subscriber compiles without its publisher.

#include "nova/arch/trap_context.hpp"
#include "trap_handler/command.hpp"
#include "trap_handler/dma_fault.hpp"
#include "trap_handler/guest_fault.hpp"
#include "trap_handler/hvc.hpp"
#include "trap_handler/mmio.hpp"
#include "trap_handler/sysreg.hpp"
#include "trap_handler/trap_outcome.hpp"

#include <cib/top.hpp>
#include <nexus/callback.hpp>

namespace nova {

// Dump every TrapContext register to the console. Shared by all fatal
// trap paths (lower-EL default handler, EL2 self-trap, unhandled vector).
void dump_trap_context(const TrapContext* ctx) noexcept;

struct trap_handler_component {
  // Exports the trap services; components (guest_console, vgic, smp, ...) subscribe to them.
  constexpr static auto config = cib::config(
      cib::exports<HvcService, SysregService, MmioService, GuestFaultService, DmaFaultService, CommandService>);
};

} // namespace nova
