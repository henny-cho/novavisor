// Per-core deadline queue driving CNTHP. Every mutation reprograms the one-shot to the earliest remaining
// deadline: CNTHP is level-triggered, so a met condition left armed would re-fire forever after EOI.

#include "soft_timer/soft_timer.hpp"

#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "hal/per_cpu.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"

#include <array>
#include <cstdint>

namespace nova::soft_timer {
namespace {

// One queue per core: CNTHP and its PPI are per-core hardware, and every timer is armed, cancelled and
// drained on the core that holds it (the queue refuses any other).
PerCpu<TimerQueue> g_queue;

// The deadline last programmed into this core's CNTHP. Nearly every trap re-runs reprogram() (the
// scheduler re-evaluates its slice) and the earliest deadline rarely changes, so a match skips msr+isb.
PerCpu<std::uint64_t> g_programmed; // 0 ≠ kNoDeadline: the first reprogram always writes

// Program this core's CNTHP to the earliest armed deadline, or park it.
void reprogram() noexcept {
  const std::uint64_t next       = g_queue.local().next_deadline();
  std::uint64_t&      programmed = g_programmed.local();
  if (next == programmed) {
    return; // hardware already matches (a met condition keeps re-firing — see header)
  }
  programmed = next;
  if (next == arch::kNoDeadline) {
    hyp_timer::stop();
  } else {
    hyp_timer::arm_at(next);
  }
}

void drain_expired() noexcept {
  // One counter read for the whole drain (now() carries an ISB): a deadline passing mid-drain is not
  // lost — reprogram() arms it and the already-met level condition retriggers the PPI.
  TimerQueue&         queue = g_queue.local();
  const std::uint64_t now   = hyp_timer::now();
  while (const auto due = queue.pop_expired(now)) {
    // Due-to-done as one record naming the timer by address; the host labels it from the image.
    trace_emit(NOVA_TRACE_EV_TIMER_LATE, 0, due->deadline, reinterpret_cast<std::uintptr_t>(due->timer));
    due->call();
  }
  reprogram();
}

} // namespace

void init() noexcept {
  gic::enable_ppi(hyp_timer::kHypTimerIntid); // per-core: this core's redistributor
}

void arm(Timer& timer, std::uint64_t deadline, const Call& call) noexcept {
  if (!g_queue.local().arm(timer, deadline, call)) {
    panic::fail("soft timer armed off the core that holds it");
  }
  reprogram();
}

void cancel(Timer& timer) noexcept {
  if (!g_queue.local().cancel(timer)) {
    panic::fail("soft timer cancelled off the core that holds it");
  }
  reprogram();
}

auto telemetry_spans() noexcept -> std::span<const telemetry::Span> {
  // Sized from the objects themselves, so a board that gains a core travels whole without this changing.
  static const std::array<telemetry::Span, 2> kSpans{{
      {.at = &g_queue, .bytes = sizeof g_queue},
      {.at = &g_programmed, .bytes = sizeof g_programmed},
  }};
  return kSpans;
}

} // namespace nova::soft_timer

namespace nova {

void soft_timer_component::handle_irq(IrqCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->intid != hyp_timer::kHypTimerIntid) {
    return; // not ours — leave unclaimed for other subscribers
  }
  call->handled = true;
  soft_timer::drain_expired();
}

} // namespace nova
