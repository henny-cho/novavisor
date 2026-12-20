#pragma once

// First-failure panic protocol: the first claimant owns the console raw, others are silenced and
// parked by a stop SGI, so a log holds one attributable report. The host verifier reads kPrefix here.

#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/gic.hpp"
#include "hal/trace.hpp"
#include "nova/panic.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace nova::panic {

enum class Role : std::uint8_t {
  kFirst,     // this core owns the failure report
  kRecursive, // the owner faulted again inside its own report path
  kBystander, // another core is reporting — park without output
};

inline auto enter() noexcept -> Role {
  const std::size_t me       = cpu::id().raw();
  std::size_t       expected = console::kNoPanicOwner;
  if (console::g_panic_owner.compare_exchange_strong(expected, me, std::memory_order_acq_rel)) {
    gic::broadcast_panic_stop();
    return Role::kFirst;
  }
  return expected == me ? Role::kRecursive : Role::kBystander;
}

inline constexpr std::string_view kPrefix = "[NOVA PANIC] ";

// Claim the machine and emit the headline. Returns only to the first
// claimant, so a path with more to say (a register dump) adds it and
// then halts; everything else ends in fail().
template <typename... Parts>
inline void announce(Parts... parts) noexcept {
  switch (enter()) {
  case Role::kRecursive:
    console::line("\n", kPrefix, "recursive fault inside the panic path\n");
    halt();
  case Role::kBystander:
    halt(); // the first failure owns the log
  case Role::kFirst:
    break;
  }
  // The record precedes the report, so the ring holds the panic even if the
  // console does not finish; a bystander and a recursive fault emit nothing.
  trace_emit(NOVA_TRACE_EV_PANIC, 0, reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
  console::line("\n", kPrefix, parts..., "\n");
}

// A fatal path with nothing further to report.
template <typename... Parts>
[[noreturn]] inline void fail(Parts... parts) noexcept {
  announce(parts...);
  halt();
}

// A core that cannot join the machine. The boot core has no machine without it and stops the boot; a
// secondary parks alone, and the boot core's online wait reports it missing.
template <typename... Parts>
[[noreturn]] inline void refuse_core(Parts... parts) noexcept {
  const cpu::CpuId me = cpu::id();
  if (me == cpu::kBootCpu) {
    fail(parts...);
  }
  console::line("[boot] core ", console::Dec{me.raw()}, " ", parts..., " — parking\n");
  halt();
}

} // namespace nova::panic
