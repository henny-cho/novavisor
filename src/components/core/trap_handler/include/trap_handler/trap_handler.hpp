#pragma once

// Routes every synchronous exception from a lower EL by ESR_EL2.EC; the guest entry (core_vcpu) acts on
// the outcome:
//   - HVC_AA64, SMC_AA64 : dispatch the HVC route table; an unclaimed ID answers NOT_SUPPORTED
//                          and the guest entry charges it to the VM's diagnostic budget
//   - WFx                : return kWfi / kWfe; the guest entry blocks or yields
//   - FP_SIMD            : return kFpSimd; the guest entry hands the FP bank to the vCPU
//   - MSR_MRS            : dispatch the sysreg route table, a guest fault when unclaimed
//   - DATA_ABORT_LOWER   : dispatch the MMIO route table, a guest fault when unemulatable
//                          or unclaimed
//   - guest-originated   : dump TrapContext and return a guest fault
//   - inconsistent ECs   : dump TrapContext and halt.
// Every call type has its own header so an owner compiles without the router.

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
// boot. RuntimeInit on the boot core, before any guest runs; the tables are read-only afterwards.
void collect_routes() noexcept;

} // namespace trap

struct trap_handler_component {
  constexpr static auto INIT = flow::action<"trap_handler_init">([]() noexcept { trap::collect_routes(); });

  constexpr static auto config = cib::config(cib::exports<HvcRouteService, SysregRouteService, MmioRouteService>,
                                             cib::extend<cib::RuntimeInit>(*INIT));
};

} // namespace nova
