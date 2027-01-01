#pragma once

#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

// Guest-reachable diagnostics: EL2 self-fault, EL2 stack overflow, unbound cib service and IRQ latency sample.
// Composed only when NOVA_DIAG is on; otherwise its IDs stay unclaimed.
struct diag_hvc_component {
  static void fault_el2(const HvcCall& call) noexcept;
  static void overflow_el2(const HvcCall& call) noexcept;
  static void call_unbound(const HvcCall& call) noexcept;
  static void record_irq_sample(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcRouteService>(&diag_hvc_component::hvc_routes));
};

} // namespace nova
