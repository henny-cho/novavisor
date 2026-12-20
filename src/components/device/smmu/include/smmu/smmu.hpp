#pragma once

#include "contracts/telemetry.hpp"
#include "core_gic/core_gic.hpp"
#include "nova/abi/guest.hpp"
#include "smmu/domain_model.hpp"

#include <cib/top.hpp>
#include <cstddef>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::smmu {

void               init() noexcept;
void               irq_routes(RouteCall<IrqRoutes>* call) noexcept;
[[nodiscard]] auto attach_vm(VmId vm, std::uint64_t generation) noexcept -> bool;
[[nodiscard]] auto detach_vm(VmId vm) noexcept -> bool;
[[nodiscard]] auto quarantine_vm(VmId vm) noexcept -> bool;
[[nodiscard]] auto poll_events() noexcept -> std::size_t;
void               telemetry(TelemetryCall* call) noexcept;

} // namespace nova::smmu

namespace nova {

struct smmu_component {
  constexpr static auto INIT = flow::action<"smmu_init">([]() noexcept { smmu::init(); });

  // The event, command-sync and global-error SPIs.
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept { smmu::irq_routes(call); }

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept { smmu::telemetry(call); }

  // init() routes the SMMU event SPIs, so the physical GIC bring-up must have run first — the project nexus
  // orders it. A fault is published as DmaFaultService, which contracts exports.
  constexpr static auto config =
      cib::config(cib::extend<cib::RuntimeStart>(*INIT), cib::extend<IrqRouteService>(&smmu_component::irq_routes),
                  cib::extend<TelemetryService>(&smmu_component::telemetry));
};

} // namespace nova
