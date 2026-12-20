#pragma once

// The full QEMU virt composition: the standard tier plus SMMU-backed device passthrough and the host
// command ring. Each component places its own boot actions; MainLoop is core_vcpu's scheduler.

#include "boot.hpp"
#include "boot_msg/boot_msg.hpp"
#include "command/command.hpp"
#include "console_mux/console_mux.hpp"
#include "contracts/contracts.hpp"
#include "core_gic/core_gic.hpp"
#include "core_mmu/core_mmu.hpp"
#include "core_timer/core_timer.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "dma_device/dma_device.hpp"
#include "dma_probe/dma_probe.hpp"
#include "guest_console/guest_console.hpp"
#include "ivc/ivc.hpp"
#include "psci/psci.hpp"
#include "smmu/smmu.hpp"
#include "smp/smp.hpp"
#include "soft_timer/soft_timer.hpp"
#include "telemetry/telemetry.hpp"
#include "trap_handler/trap_handler.hpp"
#include "vgic/vgic.hpp"
#include "vm_power/vm_power.hpp"
#include "vuart/vuart.hpp"
#include "watchdog/watchdog.hpp"

#if NOVA_DIAG
#include "diag_hvc/diag_hvc.hpp"
#endif

#include <cib/top.hpp>

namespace nova {

struct nova_project {
  constexpr static auto config =
      cib::config(cib::exports<cib::EarlyRuntimeInit, cib::RuntimeInit, cib::RuntimeStart, cib::MainLoop>,
                  cib::components<boot_component, console_mux_component, contracts_component, boot_msg_component,
                                  trap_handler_component, core_mmu_component, core_gic_component, vgic_component,
                                  soft_timer_component, core_timer_component, core_vcpu_component, telemetry_component,
                                  smp_component, vm_power_component, psci_component, ivc_component, watchdog_component,
                                  vuart_component, guest_console_component, smmu_component, dma_device_component,
                                  command_component, dma_probe_component
#if NOVA_DIAG
                                  ,
                                  diag_hvc_component
#endif
                                  >);
};

using ProjectNexus = cib::nexus<nova_project>;

} // namespace nova
