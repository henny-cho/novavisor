#pragma once

// Places the S layer's region and copies every offered span into it on a soft_timer period of its own: a
// core taking its own copy at one instant, under a sequence that says when the copy is whole, is a snapshot
// rather than a reading smeared across a host's access. Components offer spans through TelemetryService.

#include "contracts/halt.hpp"
#include "contracts/phase.hpp"
#include "nova/abi/telemetry.h"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::telemetry {

// How stale a reading may be. Two and a half times the fastest rate the
// host samples at, so a reader never waits a turn for a value it just
// asked for — and no faster, because a turn nobody reads is a copy
// nobody wanted.
inline constexpr std::uint32_t kPeriodUs = 20'000;

// How much one turn may copy. Above today's whole set, so it bounds a
// set that grows rather than dividing the one that exists: adding a
// slot lengthens the sweep instead of lengthening an interrupt.
inline constexpr std::uint32_t kBudgetBytes = NOVA_TLM_PAYLOAD_BYTES;

// Bind the region, collect what every component offers, open it, and arm the turn. Boot core, once every
// core is online, so the first turn reads a machine that is built.
void start() noexcept;

} // namespace nova::telemetry

namespace nova {

struct telemetry_component {
  constexpr static auto INIT = flow::action<"telemetry_init">([]() noexcept { telemetry::start(); });

  // No turn follows a halt, so the final state would otherwise never be published.
  static void on_halt() noexcept;

  constexpr static auto config =
      cib::config(cib::extend<cib::RuntimeStart>(boot::kCoresOnline >> *INIT >> boot::kObservable),
                  cib::extend<HaltService>(&telemetry_component::on_halt));
};

} // namespace nova
