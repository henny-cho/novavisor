#pragma once

// Exports every shared lifecycle and control service and the per-core boot phases once, from the component
// every composition places, so a subscriber links whether or not its publisher is composed.

#include "contracts/command.hpp"
#include "contracts/dma_fault.hpp"
#include "contracts/dma_quiesce.hpp"
#include "contracts/halt.hpp"
#include "contracts/phase.hpp"
#include "contracts/telemetry.hpp"
#include "contracts/vcpu_reset.hpp"
#include "contracts/vm_fault.hpp"
#include "contracts/vm_liveness.hpp"
#include "contracts/vm_reset.hpp"

#include <cib/top.hpp>

namespace nova {

struct contracts_component {
  constexpr static auto config = cib::config(
      cib::exports<VmResetService, VcpuResetService, VmLivenessService, VmFaultService, HaltVetoService, HaltService,
                   TelemetryService, CommandService, DmaFaultService, DmaQuiesceService, PerCpuInit, PerCpuOnline>,
      cib::extend<cib::RuntimeStart>(*boot::kAnnounced >> *boot::kCoresOnline >> *boot::kObservable));
};

} // namespace nova
