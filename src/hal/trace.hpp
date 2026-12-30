#pragma once

// The one spelling of a trace emit, low enough that a hal path (a panic) can record, with the rings it writes and
// their placement at the board's reserved PA.

#include "hal/board/active/board.hpp"
#include "hal/cpu.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/trace.hpp"

#include <cstddef>
#include <cstdint>

namespace nova {

// A core past the last ring would index the rings out of bounds on every emit: unreachable, not a counted loss.
static_assert(cpu::kMaxCpus <= NOVA_TRACE_MAX_RINGS, "this board has more cores than the trace region has rings");

// The region is divided by the core count, so a board can only reserve too little: a floor, not a ceiling.
static_assert(trace::records_per_ring(board::active::kTraceSize, cpu::kMaxCpus) >= trace::kMinCapacity,
              "this board reserves less trace region than the T layer is worth");

// The rings must not reach the pristine images recovery reloads from; unlike the DTB generator's check
// over a config's placements, this runs for every build.
static_assert(board::active::kTracePa + board::active::kTraceSize <= board::active::kGuestPristinePa,
              "the trace region overruns the pristine guest images");

// The IVC page is the guests' window into EL2 memory; reaching into the rings would let a guest rewrite its trace.
static_assert(board::active::kIvcShmPa + NOVA_IVC_SHM_SIZE <= board::active::kTracePa,
              "the IVC shared page overruns the trace region");

// Inline here rather than a component's global, so an emitter needs no link dependency on whoever places them.
inline constinit trace::Rings g_trace_rings{};

// Place the rings once on the boot core, after the timebase is adopted (records carry its frequency) and
// before any emitter; an emit before this is only counted.
inline void trace_place() noexcept {
  g_trace_rings.place(reinterpret_cast<void*>(static_cast<std::uintptr_t>(board::active::kTracePa)),
                      board::active::kTraceSize, cpu::kMaxCpus, static_cast<std::uint32_t>(hyp_timer::freq()));
}

// The hot-path entry point: reads which core it is on rather than being told, and stamps with the hyp timer.
inline void trace_emit(std::uint16_t type, std::uint32_t a, std::uint64_t b = 0, std::uint64_t c = 0) noexcept {
  g_trace_rings.emit(cpu::id().raw(), hyp_timer::now_relaxed(), type, a, b, c);
}

} // namespace nova
