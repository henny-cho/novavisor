#include "command/command.hpp"

#include "hal/console.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/trace_ring.h"
#include "nova/arch/timebase.hpp"
#include "soft_timer/soft_timer.hpp"

#include <cib/top.hpp>
#include <cstdint>

namespace nova::command {
namespace {

Page g_page{}; // the host maps exactly this object read-write; the bridge resolves it by symbol
Ring g_ring{};

// The period in counter ticks, converted once at init: CNTFRQ is fixed
// for the machine's life and this slot re-arms a hundred times a second.
std::uint64_t g_period_ticks = 0;

// What this build carries out, collected once at init.
OpTable g_ops{};

// The ring's own opcode: no effect by design. The record is the whole
// of it — proof the ring runs end to end, and a bracket around a
// stretch of timeline.
auto mark(Record /*command*/) noexcept -> std::uint64_t {
  return NOVA_CMD_RESULT_OK;
}

// The primary's period tick.
soft_timer::Timer g_tick;

void on_tick() noexcept;

void arm() noexcept {
  soft_timer::arm<&on_tick>(g_tick, hyp_timer::deadline_after(g_period_ticks));
}

// Runs in the soft_timer IRQ drain on the primary — the single consumer
// this ring's protocol assumes. Re-arms unconditionally: an empty ring
// is the ordinary case, and a slot that stopped on finding nothing
// would make the declared wait true only once commands were arriving.
void on_tick() noexcept {
  // execute is reached through its address: taking it keeps the stop-point symbol from being inlined
  // away and collected with --gc-sections. The tally is dropped: execute() traces every command.
  static void (*const kExecute)(Record) noexcept = &execute;
  static_cast<void>(g_ring.drain([](Record command) { kExecute(command); }));
  arm();
}

} // namespace

void execute(Record command) noexcept {
  const std::uint64_t result = g_ops.dispatch(command);
  // A trace record rather than a channel of its own, so a command and
  // the effects it caused land on one axis in one clock. The two
  // argument words travel unchanged; the opcode and the verdict share
  // the remaining one. An opcode too wide for its half goes out as zero
  // rather than as whatever it truncates to, which would be some other
  // op's name against this one's verdict.
  const std::uint64_t named = command.op <= NOVA_CMD_ANSWER_MASK ? command.op : 0;
  trace_emit(NOVA_TRACE_EV_COMMAND, static_cast<std::uint32_t>(named | (result << NOVA_CMD_ANSWER_SHIFT)), command.a,
             command.b);
}

void start() noexcept {
  const auto plan = arch::us_to_ticks(hyp_timer::freq(), kPeriodUs);
  if (!plan.accepted) {
    // An unusable counter rate is the timebase contract's business.
    // Leaving the page unpublished says "no commands here", which is
    // true, rather than arming a slot the header would misdescribe.
    return;
  }
  g_period_ticks = plan.ticks;

  // Collect, then publish. The page's rows are this table projected, so
  // a row arriving after placement could not be advertised; doing both
  // here makes that order structural rather than a rule about the order
  // component inits run in.
  CommandCall call{.table = &g_ops};
  cib::service<CommandService>(&call);
  if (call.refused != 0) {
    console::line("[command] ", console::Dec{call.refused}, " ops did not fit and are not offered\n");
  }
  format(g_page.byte.data(), kPeriodUs, g_ops);
  g_ring = Ring{g_page.byte.data()};
  publish(g_page.byte.data());
  arm();
}

} // namespace nova::command

namespace nova {

void command_component::commands(CommandCall* call) noexcept {
  call->declare({.op = NOVA_CMD_OP_MARK, .words = 1, .run = &command::mark});
}

void command_component::veto_halt(HaltCall* call) noexcept {
  call->vetoed = call->vetoed || command::g_ring.spoken_to();
}

} // namespace nova
