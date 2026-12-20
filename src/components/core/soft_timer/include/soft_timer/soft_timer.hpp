#pragma once

// Multiplexes the EL2 physical one-shot (CNTHP, PPI 26) over owner-held timers, reprogramming it to the
// earliest armed deadline after every mutation. Callbacks run inside IRQ dispatch: they may request a
// vCPU switch, which waits for the guest exit, but never perform one.

#include "contracts/telemetry.hpp"
#include "core_gic/core_gic.hpp"
#include "soft_timer/timer_queue.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::soft_timer {

// Enable the CNTHP PPI at the GIC (RuntimeStart).
void init() noexcept;

// Arm (or move) `timer` on this core to run its call once the counter reaches `deadline`: a past deadline
// fires at the next drain, kNoDeadline never. A timer is armed and cancelled only on the core that armed it.
void arm(Timer& timer, std::uint64_t deadline, const Call& call) noexcept;
void cancel(Timer& timer) noexcept;

template <auto Fn, typename Arg>
void arm(Timer& timer, std::uint64_t deadline, const Arg& arg) noexcept {
  arm(timer, deadline, Call::make<Fn>(arg));
}

template <auto Fn>
void arm(Timer& timer, std::uint64_t deadline) noexcept {
  arm(timer, deadline, Call::make<Fn>());
}

} // namespace nova::soft_timer

namespace nova {

struct soft_timer_component {
  // CNTHP expiry (PPI 26): drains due timers, then re-arms to the earliest remaining deadline.
  static void handle_irq(const IrqCall& call) noexcept;
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept;

  // What this component offers the S layer: the per-core queues and the deadline each core's CNTHP holds.
  static void telemetry(TelemetryCall* call) noexcept;

  // Touches the redistributor core_gic_component::INIT wakes, and expects CNTHP disarmed by
  // core_timer_component::INIT: the project nexus orders it after both.
  constexpr static auto INIT = flow::action<"soft_timer_init">([]() noexcept { soft_timer::init(); });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeStart>(*INIT),
                                             cib::extend<IrqRouteService>(&soft_timer_component::irq_routes),
                                             cib::extend<TelemetryService>(&soft_timer_component::telemetry));
};

} // namespace nova
