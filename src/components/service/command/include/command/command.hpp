#pragma once

// The host's one way into a running machine: places the command ring's page and drains it on a period of
// its own, because the scheduler slice is cancelled whenever nothing competes for a core. Opcodes arrive
// through CommandService from whoever implements them, and every one runs through execute(), the one
// entry point that records.

#include "contracts/command.hpp"
#include "contracts/halt.hpp"
#include "contracts/phase.hpp"
#include "nova/command.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::command {

// How long a command may wait, and the whole of the cost this component
// adds: one timer callback per period on the primary — an acquire load,
// a comparison, and a re-arm. A hundred a second is far below anything
// a reader notices and far above anything the machine does.
inline constexpr std::uint32_t kPeriodUs = 10'000;

// Collect the ops, place the page, arm the drain. Boot core, once the machine is observable: everything a
// command can reach exists, and a host can read what a command did.
void start() noexcept;

// Carry out one command and record what became of it. External so the
// symbol survives: the event catalogue offers it as a stop point, and a
// reader breaking here holds the machine at the instant one takes
// effect.
void execute(Record command) noexcept;

} // namespace nova::command

namespace nova {

struct command_component {
  constexpr static auto INIT = flow::action<"command_init">([]() noexcept { command::start(); });

  // The ring's own opcode. Being the dispatcher does not exempt it from
  // declaring what it carries out the way everyone else does.
  static void commands(CommandCall* call) noexcept;

  // A host that has written a command may still start a VM; halting would take the drain down with the last guest.
  static void veto_halt(HaltCall* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeStart>(boot::kObservable >> *INIT),
                                             cib::extend<CommandService>(&command_component::commands),
                                             cib::extend<HaltVetoService>(&command_component::veto_halt));
};

} // namespace nova
