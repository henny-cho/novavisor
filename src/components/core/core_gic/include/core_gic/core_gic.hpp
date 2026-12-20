#pragma once

// GICv3 bring-up and EL2 IRQ dispatch: each acknowledged physical INTID goes to the one owner that claimed
// it at boot, and drain() EOIs after it returns. The lower-EL IRQ entry and the EL2 idle loops share
// drain(): EL2's ICC_* accesses are always physical.

#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "nova/route.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>
#include <nexus/callback.hpp>

namespace nova {

// An acknowledged INTID; a handler that needs the interrupted vCPU asks vgic::resident(). A handler may
// request a vCPU switch but never performs one: the switch waits for the guest exit.
struct IrqCall {
  std::uint32_t intid = 0;
};

using IrqHandler = void (*)(const IrqCall& call) noexcept;
using IrqRoutes  = RouteTable<std::uint32_t, IrqHandler, 32>;

// Declared into once at core_gic INIT; a second claim stops the boot, and an INTID nobody claims is
// quarantined and reported once.
struct IrqRouteService : public callback::service<RouteCall<IrqRoutes>*> {};

namespace core_gic {

// Ack → route → EOI until no INTID is pending. Nothing switches inside, so every INTID is deactivated
// before the caller hands its frame to another vCPU.
void drain() noexcept;

// Fill the IRQ route table from every owner's declaration; any refused claim stops the boot. RuntimeStart
// on the boot core, before any owner enables its INTID; the table is read-only afterwards.
void collect_routes() noexcept;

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
    core_gic::collect_routes();
  });

  constexpr static auto config = cib::config(cib::exports<IrqRouteService>, cib::extend<cib::RuntimeStart>(*INIT));
};

} // namespace nova
