#pragma once

// Multiplexes the EL2 physical one-shot (CNTHP, PPI 26) over owner-held timers, reprogramming it to the
// earliest armed deadline after every mutation. Callbacks run inside IRQ dispatch: they may request a
// vCPU switch, which waits for the guest exit, but never perform one. Owners hold their timers in one of
// these forms, each armed on one core:
//   PerCpu<Timer>                  one per core, on that core
//   DomainArray<VcpuSlot, Timer>   one per vCPU, on the vCPU's affinity core
//   DomainArray<VmId, Timer>       one per VM, on its boot vCPU's affinity core
//   Timer                          one machine-wide, on the primary core

#include "contracts/phase.hpp"
#include "contracts/telemetry.hpp"
#include "core_gic/core_gic.hpp"
#include "soft_timer/timer_queue.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::soft_timer {

// Every core on itself: sync CNTHP to this core's queue, disarming whatever firmware left, then let its PPI in.
void init_cpu() noexcept;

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

  constexpr static auto PER_CPU = flow::action<"soft_timer_per_cpu">([]() noexcept { soft_timer::init_cpu(); });

  constexpr static auto config =
      cib::config(cib::extend<PerCpuInit>(*PER_CPU), cib::extend<IrqRouteService>(&soft_timer_component::irq_routes),
                  cib::extend<TelemetryService>(&soft_timer_component::telemetry));
};

} // namespace nova
