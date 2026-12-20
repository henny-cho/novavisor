#pragma once

// Routes every synchronous exception from a lower EL by ESR_EL2.EC: HVC, sysreg and MMIO go to the owner
// each route table names; WFx, FP/SIMD, unclaimed HVCs and guest faults return to the guest entry;
// inconsistent classes halt. Every call type has its own header so an owner compiles without the router.

#include "nova/arch/trap_context.hpp"
#include "trap_handler/hvc.hpp"
#include "trap_handler/mmio.hpp"
#include "trap_handler/sysreg.hpp"
#include "trap_handler/trap_outcome.hpp"

#include <cib/top.hpp>
#include <flow/flow.hpp>

namespace nova {

// Dump every TrapContext register to the console. Shared by all fatal
// trap paths (lower-EL default handler, EL2 self-trap, unhandled vector).
void dump_trap_context(const TrapContext* ctx) noexcept;

namespace trap {

// Fill the HVC, sysreg and MMIO route tables from every owner's declaration; any refused claim stops the
// boot. RuntimeStart on the boot core, before any guest runs; the tables are read-only afterwards.
void collect_routes() noexcept;

} // namespace trap

struct trap_handler_component {
  constexpr static auto INIT = flow::action<"trap_handler_init">([]() noexcept { trap::collect_routes(); });

  constexpr static auto config = cib::config(cib::exports<HvcRouteService, SysregRouteService, MmioRouteService>,
                                             cib::extend<cib::RuntimeStart>(*INIT));
};

} // namespace nova
