#pragma once

// State and declarations the core_vcpu translation units share; under src/ so peers cannot reach it.

#include "core_vcpu/core_vcpu.hpp"
#include "hal/cpu.hpp"
#include "hal/per_cpu.hpp"
#include "nova/abi/guest.hpp"
#include "soft_timer/soft_timer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nova::vcpu {

// SPSR_EL2 value to restore on ERET into a fresh guest:
//   M[3:0]   = 0b0101  EL1h  (EL1, using SP_EL1)
//   M[4]     = 0       AArch64 execution state
//   F (b6)   = 1       FIQ masked
//   I (b7)   = 1       IRQ masked
//   A (b8)   = 1       SError masked
//   D (b9)   = 1       Debug masked
//   others   = 0
// The guest unmasks I itself once its vector table is installed.
inline constexpr std::uint64_t kSpsrEl1h = 0x3C5ULL;

// Preemption quantum. Converted to counter ticks at init from the
// platform clock; board-specific tuning waits for a second board
// (single-source trigger discipline).
inline constexpr std::uint64_t kSliceMs = 10;

// How far the quantum may be moved at runtime, and the ends that fall
// out of it. A decade either side of the boot value: nearer the bottom
// it approaches the cost of the switch it schedules and the machine
// spends its time changing guests, nearer the top the other budgets
// this firmware counts in milliseconds start to be decided by the
// scheduler rather than by their own timers. An experiment moves the
// quantum; it does not redesign the scheduler.
//
// The band is spelled here, once. set_slice_us() refuses outside it and
// slice_band() publishes it, so a host offering choices is offering what
// this machine takes rather than what its sources once said.
inline constexpr std::uint64_t kSliceSpan  = 10;
inline constexpr std::uint64_t kSliceUs    = kSliceMs * 1000;
inline constexpr std::uint64_t kSliceMinUs = kSliceUs / kSliceSpan;
inline constexpr std::uint64_t kSliceMaxUs = kSliceUs * kSliceSpan;

// Per-core scheduler state: the ownership of this core's FP register file, and a mirror of the last
// CPTR_EL2.TFP value written so the switch path can skip the common no-change case.
struct CpuSched {
  // When the resident last changed, on the trace ring's clock, so a switch record can say how long the
  // outgoing vCPU stayed.
  std::uint64_t since = 0;
  fp::Ownership fp;
  bool          fp_trap = false; // meaningless until seed_fp_trap runs on this core
};

extern DomainArray<VcpuSlot, Vcpu> g_vcpus;
extern std::size_t                 g_count; // vCPU slots; boot-immutable after init()
// Set at init and movable from there by set_slice_us(). Atomic because
// a peer core reads it while arming its own quantum; relaxed on both
// sides, since the only ordering that matters is that a core sees one
// value or the other.
extern std::atomic<std::uint64_t>           g_slice_ticks;
extern PerCpu<CpuSched>                     g_sched;
extern lifecycle::RestartBudget<kMaxGuests> g_budget; // per-VM — micro-reboot is a VM-level policy

static_assert(std::atomic<PowerState>::is_always_lock_free);

// The scheduler's detailed state is owner-core only. Cross-core PSCI,
// reset fan-out, and console liveness use this minimal published view.
extern DomainArray<VcpuSlot, std::atomic<PowerState>> g_published_state;

// Per-VM virtual-counter offset (CNTVCT = CNTPCT - offset), written on
// every switch-in like VTTBR. Cold start and warm reset re-base it to
// the current physical count, so a VM's virtual counter starts near
// zero on every (re)boot — a rebooted guest never sees time jump.
// A VM's vCPUs can run on different cores, so every switch-in reads a
// release-published value instead of racing an owner-core reset write.
extern DomainArray<VmId, std::atomic<std::uint64_t>> g_cntvoff;
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

// Incremented whenever a VM's boot vCPU enters a new powered-on
// instance. Cross-core watchdog requests use it as a stale-work token.
extern DomainArray<VmId, std::atomic<std::uint64_t>> g_vm_generation;
extern bool                                          g_scheduler_started;

// vCPUs not yet retired, machine-wide — the only scheduler state
// shared across cores. Each core idles on its own empty ready-set; the
// halt line is printed exactly once, by whichever core retires the
// last vCPU.
extern std::atomic<std::size_t> g_alive;
extern std::atomic<bool>        g_halt_announced;

// A reset can temporarily retire every VCPU while cross-core ACKs are
// still in flight; a remote start can also be accepted before g_alive
// is incremented on its owner. Keep idle schedulers draining IRQs until
// each transition publishes an on VCPU, rolls back, or gives up.
extern std::atomic<std::size_t> g_lifecycle_transitions;

// Each configured slot's core, parsed once from guest_table() at init(); empty for a slot past its VM's
// vCPU count, which is never seeded, started or picked and stays kOff for the machine's life.
extern DomainArray<VcpuSlot, std::optional<cpu::CpuId>> g_core;

[[nodiscard]] inline auto valid_slot(VcpuSlot slot) noexcept -> bool {
  return g_core[slot].has_value();
}

inline void publish_power(VcpuSlot slot, PowerState state) noexcept {
  g_published_state[slot].store(state, std::memory_order_release);
}

[[nodiscard]] inline auto published_power(VcpuSlot slot) noexcept -> PowerState {
  return g_published_state[slot].load(std::memory_order_acquire);
}

inline void publish_cntvoff(VmId vm, std::uint64_t value) noexcept {
  g_cntvoff[vm].store(value, std::memory_order_release);
}

// Each vCPU's parked-CNTV wake-up, armed and cancelled on its affinity core.
extern DomainArray<VcpuSlot, soft_timer::Timer> g_cntv_wake;

// Scheduler services the lifecycle transitions reach (sched.cpp).
void reschedule_slice() noexcept;
void seed_fp_trap(bool trap) noexcept;
void request_switch(sched::SwitchIntent intent) noexcept;

// The guest entries. enter_from_guest refreshes the resident's shadow and names it;
// commit_switch is the only place a frame changes hands, at the exit both entries return through.
[[nodiscard]] auto enter_from_guest(TrapContext* ctx) noexcept -> VcpuSlot;
void               commit_switch(TrapContext* frame) noexcept;
void               claim_fp(VcpuSlot self) noexcept; // lazy FP: save the previous owner, restore `self`
// A guest fault the router could not emulate: `self` retires, then VmFaultService may recover its VM.
void handle_guest_fault(VcpuSlot self) noexcept;

} // namespace nova::vcpu
