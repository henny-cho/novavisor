#pragma once

// Guest timers. Every core programs CNTVOFF_EL2 = 0 and CNTHCTL_EL2 and enables the CNTV PPI for itself.
// A guest's own CNTV fires a physical PPI that EL2 masks and reflects as vINTID 27 to the resident
// vCPU, the only one whose CNTV is live; NOVA_HVC_FN_TIMER_SET arms the calling vCPU's own one-shot, delivered
// as the same vINTID.

#include "contracts/phase.hpp"
#include "contracts/vcpu_reset.hpp"
#include "core_gic/core_gic.hpp"
#include "hal/gic.hpp"
#include "hal/timer.hpp"
#include "nova/abi/hvc_abi.h"
#include "trap_handler/hvc.hpp"
#include "trap_handler/sysreg.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova {

// The guest's virtual-timer INTID. Fixed by the ABI contract: the
// physical CNTV PPI and the injected vINTID coincide, so the native
// and TIMER_SET paths deliver the same interrupt.
inline constexpr std::uint32_t kGuestTimerVintid = NOVA_TIMER_VINTID;

struct core_timer_component {
  // NOVA_HVC_FN_TIMER_SET: x1 = delay in counter ticks, the calling vCPU's own one-shot.
  static void handle_hvc(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;
  // The EL1 physical timer bank is RAZ/WI: guests keep time through CNTV only, but OS init commonly parks
  // CNTP defensively (CVAL = ~0) before choosing a timer.
  static void sysreg_routes(RouteCall<SysregRoutes>* call) noexcept;
  static void handle_irq(const IrqCall& call) noexcept;
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept;
  // A vCPU's life ended: its TIMER_SET one-shot goes with it.
  static void on_vcpu_reset(VcpuResetCall* call) noexcept;

  constexpr static auto PER_CPU = flow::action<"core_timer_per_cpu">([]() noexcept {
    hyp_timer::init();
    gic::enable_ppi(kGuestTimerVintid); // physical CNTV PPI (native guest timers)
  });

  constexpr static auto config =
      cib::config(cib::extend<PerCpuInit>(*PER_CPU), cib::extend<HvcRouteService>(&core_timer_component::hvc_routes),
                  cib::extend<SysregRouteService>(&core_timer_component::sysreg_routes),
                  cib::extend<IrqRouteService>(&core_timer_component::irq_routes),
                  cib::extend<VcpuResetService>(&core_timer_component::on_vcpu_reset));
};

} // namespace nova
