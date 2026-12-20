// The ack/dispatch/EOI loop over the physical CPU interface. The lower-EL IRQ entry calls it, and so do
// EL2 idle loops after a wfi wake-up, where interrupts pend but PSTATE.I keeps them from trapping.

#include "core_gic/core_gic.hpp"

#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "hal/trace.hpp"
#include "nova/panic.hpp"

#include <cib/top.hpp>
#include <cstdint>

namespace nova::core_gic {

void drain() noexcept {
  for (;;) {
    const auto intid = gic::ack();
    if (intid >= gic::kSpecialIntidBase) {
      return; // spurious — nothing left to dispatch or EOI
    }
    if (intid == kPanicStopSgi) {
      halt(); // another core owns a first-failure report — park silently
    }
    // Every physical interrupt passes here, and this is also where EL2
    // wakes from idle — so it is the definitional gate for the wire
    // between the distributor and a PE, rather than a log line about it.
    trace_emit(NOVA_TRACE_EV_GIC_ACK, intid);

    IrqCall call{.intid = intid, .handled = false};
    cib::service<IrqService>(&call);

    if (!call.handled) { // a quarantined source cannot re-arrive: once per INTID (per PE for SGI/PPI)
      if (!gic::quarantine(intid)) {
        panic::fail("unclaimed INTID ", console::Dec{intid}, " could not be quarantined");
      }
      console::line("[core_gic] unclaimed physical IRQ INTID=", console::Dec{intid}, " — quarantined\n");
    }

    gic::eoi(intid);
  }
}

} // namespace nova::core_gic
