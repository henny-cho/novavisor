#pragma once

// GICv3 bring-up and EL2 IRQ dispatch: IrqService is offered every acknowledged physical INTID, a
// subscriber claims its own, and drain() EOIs after the service returns. The lower-EL IRQ entry and the
// EL2 idle loops share drain(): EL2's ICC_* accesses are always physical.

#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>
#include <nexus/callback.hpp>

namespace nova {

// A handler may request a vCPU switch but never performs one: the switch waits for the guest exit.
struct IrqCall {
  std::uint32_t intid   = 0;
  bool          handled = false;
};

struct IrqService : public callback::service<IrqCall*> {};

namespace core_gic {

// Ack → IrqService → EOI until no INTID is pending. Nothing switches inside, so every INTID is
// deactivated before the caller hands its frame to another vCPU.
void drain() noexcept;

} // namespace core_gic

struct core_gic_component {
  // A missing or unresponsive redistributor means this PE can never
  // take an interrupt — report it here rather than let every later
  // subsystem fail obscurely, and note the security state so a serial
  // log records who owns SPI grouping on this board.
  constexpr static auto INIT = flow::action<"core_gic_init">([]() noexcept {
    const bool ok = gic::init();
    console::line("[core_gic] GICv3 ", (gic::single_security_state() ? "single" : "two"),
                  "-security-state distributor\n");
    if (!ok) {
      panic::fail("no usable redistributor for this PE");
    }
  });

  constexpr static auto config = cib::config(cib::exports<IrqService>, cib::extend<cib::RuntimeStart>(*INIT));
};

} // namespace nova
