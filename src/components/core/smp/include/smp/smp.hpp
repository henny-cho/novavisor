#pragma once

// Secondary-core bring-up over the firmware PSCI SMC conduit, and the cross-core transport: a typed call
// for another core is queued into its mailbox, announced with a physical SGI and run in that core's IRQ
// drain; vIRQ posts are vGIC state and only their wake crosses here. Bring-up runs in RuntimeStart once
// all shared state is ready.

#include "contracts/telemetry.hpp"
#include "core_gic/core_gic.hpp"
#include "hal/cpu.hpp"
#include "nova/bound_call.hpp"
#include "vgic/vgic.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::smp {

// Power on every secondary core and wait (bounded) for each to report online. A core that fails to start
// is logged and skipped; the system continues on the cores it has.
void start_secondaries() noexcept;

// The core finished its bring-up and drains its mailbox.
[[nodiscard]] auto online(cpu::CpuId core) noexcept -> bool;

// One cross-core request: a typed call with its argument stored inline.
struct Request {
  BoundCall<24> call{};
};

enum class RunResult : std::uint8_t {
  kRanHere,     // the target is this core and the call already ran
  kQueued,      // the target's IRQ drain runs it
  kUnreachable, // the target is offline or its mailbox is full; nothing was queued
};

// Queue `request` in `core`'s mailbox and announce it with the cross-call SGI.
[[nodiscard]] auto submit(cpu::CpuId core, const Request& request) noexcept -> RunResult;

// Run Fn(arg) on `core`: inline when it is this core, else queued; sender and receiver share Arg's type.
template <auto Fn, typename Arg>
[[nodiscard]] auto run_on(cpu::CpuId core, const Arg& arg) noexcept -> RunResult {
  if (core == cpu::id()) {
    Fn(arg);
    return RunResult::kRanHere;
  }
  return submit(core, Request{.call = BoundCall<24>::make<Fn>(arg)});
}

} // namespace nova::smp

namespace nova {

struct smp_component {
  // The cross-call SGI: runs the queued calls, then the reevaluations marked for this core.
  static void handle_irq(const IrqCall& call) noexcept;
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept;

  // Remote half of the reevaluate fan-out: marks the slot dirty on its owner core and kicks it once
  // per batch (core_vcpu refills targets on this core).
  static void handle_virq_reevaluate(VirqReevaluateCall* call) noexcept;

  // A secondary touches shared state (GIC frames, VM table, timer queues) the moment CPU_ON lands, so the
  // project nexus runs this once every such state is built.
  constexpr static auto INIT = flow::action<"smp_start_secondaries">([]() noexcept { smp::start_secondaries(); });

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  constexpr static auto config =
      cib::config(cib::extend<cib::RuntimeStart>(*INIT), cib::extend<IrqRouteService>(&smp_component::irq_routes),
                  cib::extend<VirqReevaluateService>(&smp_component::handle_virq_reevaluate),
                  cib::extend<TelemetryService>(&smp_component::telemetry));
};

} // namespace nova
