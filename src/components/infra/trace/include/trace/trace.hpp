#pragma once

// Places the trace rings at the board's reserved PA. The rings are nova's inline storage and emitting is
// hal/trace.hpp, so a profile without this component links and every emit drops. Always on: a build switch
// would recreate "tracing was off when it happened" to save six stores and a counter read.

#include "hal/cpu.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/trace.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova {

// A core past the last ring would index g_ring out of bounds on every emit: unreachable, not a counted loss.
static_assert(cpu::kMaxCpus <= NOVA_TRACE_MAX_RINGS, "this board has more cores than the trace region has rings");

// The region is divided by the core count, so a board can only reserve too little: a floor, not a ceiling.
static_assert(trace::records_per_ring(board::active::kTraceSize, cpu::kMaxCpus) >= NOVA_TRACE_MIN_CAPACITY,
              "this board reserves less trace region than the T layer is worth");

// The rings must not reach the pristine images recovery reloads from; unlike the DTB generator's check
// over a config's placements, this runs for every build.
static_assert(board::active::kTracePa + board::active::kTraceSize <= board::active::kGuestPristinePa,
              "the trace region overruns the pristine guest images");

// The IVC page is the guests' window into EL2 memory; reaching into the rings would let a guest rewrite its trace.
static_assert(board::active::kIvcShmPa + NOVA_IVC_SHM_SIZE <= board::active::kTracePa,
              "the IVC shared page overruns the trace region");

namespace trace_detail {

inline void place() noexcept {
  trace::place(reinterpret_cast<void*>(static_cast<std::uintptr_t>(board::active::kTracePa)), board::active::kTraceSize,
               cpu::kMaxCpus, static_cast<std::uint32_t>(hyp_timer::freq()));
}

} // namespace trace_detail

struct trace_component {
  constexpr static auto INIT = flow::action<"trace_init">([]() noexcept { trace_detail::place(); });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeStart>(*INIT));
};

} // namespace nova
