#pragma once

// Minimal tier: a single core running the boot guest, no SMP, no device passthrough, no vuart. No psci
// either: guest PSCI routes through vm_power, so the generated guest DT omits its psci node.

#include "boot.hpp"
#include "boot_msg/boot_msg.hpp"
#include "console_mux/console_mux.hpp"
#include "contracts/contracts.hpp"
#include "core_gic/core_gic.hpp"
#include "core_mmu/core_mmu.hpp"
#include "core_timer/core_timer.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "soft_timer/soft_timer.hpp"
#include "telemetry/telemetry.hpp"
#include "trap_handler/trap_handler.hpp"
#include "vgic/vgic.hpp"

#include <cib/top.hpp>

namespace nova {

struct nova_project {
  constexpr static auto config = cib::config(
      cib::exports<cib::EarlyRuntimeInit, cib::RuntimeInit, cib::RuntimeStart, cib::MainLoop>,
      cib::components<boot_component, console_mux_component, contracts_component, boot_msg_component,
                      trap_handler_component, core_mmu_component, core_gic_component, vgic_component,
                      soft_timer_component, core_timer_component, core_vcpu_component, telemetry_component>);
};

using ProjectNexus = cib::nexus<nova_project>;

} // namespace nova
