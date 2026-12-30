#pragma once

// Per-VM heartbeat watchdog. NOVA_HVC_FN_HEARTBEAT (x1 = window in ms, 0 disarms) from any vCPU moves the VM's one
// deadline; its boot vCPU's core judges it. A missed window warm-resets the VM, and the rebooted guest opts in again.

#include "contracts/telemetry.hpp"
#include "contracts/vm_reset.hpp"
#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

struct watchdog_component {
  // NOVA_HVC_FN_HEARTBEAT: x1 = window in ms, 0 disarms.
  static void handle_hvc(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  static void on_vm_reset(VmResetCall* call) noexcept;

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcRouteService>(&watchdog_component::hvc_routes),
                                             cib::extend<VmResetService>(&watchdog_component::on_vm_reset),
                                             cib::extend<TelemetryService>(&watchdog_component::telemetry));
};

} // namespace nova
