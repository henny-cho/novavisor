#pragma once

// Per-VM heartbeat watchdog. HVC_HEARTBEAT (x1 = window in ms, 0 disarms) re-arms the VM's deadline on
// its boot vCPU's core, where a burst from any sibling coalesces to its newest request. A missed window
// warm-resets the VM; the rebooted guest re-opts in, and boot generations reject old-instance updates.

#include "contracts/telemetry.hpp"
#include "contracts/vcpu_reset.hpp"
#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

struct watchdog_component {
  // HVC_HEARTBEAT: x1 = window in ms, 0 disarms.
  static void handle_hvc(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  // Fired on the boot vCPU's core when its life ends: the heartbeat deadline goes with it.
  static void on_vcpu_reset(VcpuResetCall* call) noexcept;

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcRouteService>(&watchdog_component::hvc_routes),
                                             cib::extend<VcpuResetService>(&watchdog_component::on_vcpu_reset),
                                             cib::extend<TelemetryService>(&watchdog_component::telemetry));
};

} // namespace nova
