#pragma once

// Multiplexes the EL2 physical one-shot (CNTHP, PPI 26) over owner-held timers, reprogramming it to the
// earliest armed deadline after every mutation. Callbacks run inside IRQ dispatch: they may request a
// vCPU switch, which waits for the guest exit, but never perform one.

#include "core_gic/core_gic.hpp"
#include "nova/telemetry.hpp"
#include "soft_timer/timer_queue.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>
#include <span>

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

// What this component offers the S layer: the per-core queues and the deadline each core's hardware
// timer is programmed to. A plain function rather than a TelemetryService subscription: the publisher
// runs on a timer of this queue, so it already sits above this component.
[[nodiscard]] auto telemetry_spans() noexcept -> std::span<const telemetry::Span>;

} // namespace nova::soft_timer

namespace nova {

struct soft_timer_component {
  // Claims CNTHP expiry (PPI 26): drains due timers, then re-arms to the earliest remaining deadline.
  static void handle_irq(IrqCall* call) noexcept;

  // Touches the redistributor core_gic_component::INIT wakes, and expects CNTHP disarmed by
  // core_timer_component::INIT: the project nexus orders it after both.
  constexpr static auto INIT = flow::action<"soft_timer_init">([]() noexcept { soft_timer::init(); });

  constexpr static auto config =
      cib::config(cib::extend<cib::RuntimeStart>(*INIT), cib::extend<IrqService>(&soft_timer_component::handle_irq));
};

} // namespace nova
