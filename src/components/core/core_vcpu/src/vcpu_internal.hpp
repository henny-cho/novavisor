#pragma once

// State and declarations the core_vcpu translation units share; under src/ so peers cannot reach it.

#include "core_vcpu/core_vcpu.hpp"
#include "core_vcpu/fp_model.hpp"
#include "core_vcpu/power_model.hpp"
#include "core_vcpu/sched_model.hpp"
#include "hal/cpu.hpp"
#include "hal/fp.hpp"
#include "hal/per_cpu.hpp"
#include "hal/vcpu_context.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/trace_ring.h"
#include "nova/arch/trap_context.hpp"
#include "soft_timer/soft_timer.hpp"

#include <atomic>
#include <cstdint>
#include <optional>

namespace nova {

// Per-vCPU runtime state, owned by core_vcpu. `ctx` and `el1` shadow registers that live in hardware while the
// vCPU is resident, so they are current as of `synced_at`; vgic owns the virtual interrupt state per slot.
struct Vcpu {
  using State = sched::State;

  TrapContext ctx{}; // GP regs + SP_EL1 + ELR/SPSR_EL2
  el1::Bank   el1{}; // EL1 sysregs + SP_EL0 + CNTV
  fpu::Bank   fp{};  // Q0–Q31 + FPSR/FPCR — stale while owner (fp_model.hpp)
  // Publisher turn at which `ctx` and `el1` were last synced, a lower bound on their age; zero before the first
  // turn. The publish stamp cannot say this: it dates the copy of this struct, not the registers.
  std::uint64_t synced_at = 0;
  // When it last stopped to wait, on the trace ring's clock and never cleared: `state` says whether it waits now.
  std::uint64_t blocked_at = 0;
  State         state      = State::kOff;
};

} // namespace nova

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

// Preemption quantum, converted to counter ticks at init from the platform clock.
inline constexpr std::uint64_t kSliceMs = 10;

// The quantum's runtime band, a decade either side of the boot value: lower approaches the switch's own cost,
// higher lets the scheduler decide other millisecond budgets.
inline constexpr std::uint64_t kSliceSpan  = 10;
inline constexpr std::uint64_t kSliceUs    = kSliceMs * 1000;
inline constexpr std::uint64_t kSliceMinUs = kSliceUs / kSliceSpan;
inline constexpr std::uint64_t kSliceMaxUs = kSliceUs * kSliceSpan;

// Per-core scheduler state: the ownership of this core's FP register file, and a mirror of the last
// CPTR_EL2.TFP value written so the switch path can skip the common no-change case.
struct CpuSched {
  // When the resident last changed, or this core came up, on the trace ring's clock, so a switch record can say how
  // long the outgoing vCPU stayed.
  std::uint64_t since = 0;
  fp::Ownership fp;
  bool          fp_trap = false; // set by init_cpu, before anything runs here
};

extern DomainArray<VcpuSlot, Vcpu> g_vcpus;
// Set at init, moved by the slice command. Relaxed on both sides: a core arming its own quantum needs only to
// see one value or the other.
extern std::atomic<std::uint64_t> g_slice_ticks;
extern PerCpu<CpuSched>           g_sched;

static_assert(std::atomic<PowerState>::is_always_lock_free);

// The scheduler's detailed state is owner-core only. Cross-core PSCI,
// reset fan-out, and liveness queries use this minimal published view.
extern DomainArray<VcpuSlot, std::atomic<PowerState>> g_published_state;

// Per-VM CNTVOFF (CNTVCT = CNTPCT - offset), re-based at cold start and warm reset so a VM's counter restarts
// near zero. Release-published, since a VM's vCPUs switch in on different cores.
extern DomainArray<VmId, std::atomic<std::uint64_t>> g_cntvoff;
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

// The halt line is printed exactly once, by whichever core first sees every vCPU off.
extern std::atomic<bool> g_halt_announced;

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

// What ended a vCPU's wait, in the trace ring's vocabulary.
enum class WaitEnd : std::uint8_t {
  kTimer = NOVA_TRACE_WAIT_TIMER,
  kVirq  = NOVA_TRACE_WAIT_VIRQ,
  kOff   = NOVA_TRACE_WAIT_OFF,
};

// Scheduler services the lifecycle transitions reach (sched.cpp).
void end_wait(VcpuSlot slot, WaitEnd how) noexcept; // owner core, slot kBlocked: record the wait it leaves
void reschedule_slice() noexcept;
void seed_fp_trap(bool trap) noexcept;
void request_switch(sched::SwitchIntent intent) noexcept;

// The guest entries. enter_from_guest refreshes the resident's shadow and names it;
// commit_switch is the only place a frame changes hands, at the exit both entries return through.
[[nodiscard]] auto enter_from_guest(TrapContext* ctx) noexcept -> VcpuSlot;
void               commit_switch(TrapContext* frame) noexcept;
void               claim_fp(VcpuSlot self) noexcept; // lazy FP: save the previous owner, restore `self`
// A guest fault the router could not emulate, `frame` as it trapped: VmFaultService may recover the VM, then
// `self` retires unless that already did it.
void handle_guest_fault(const TrapContext& frame, VcpuSlot self) noexcept;

// Give the core to the next kReady vCPU once, at the exit (no-op when none is ready).
void yield_current() noexcept;

} // namespace nova::vcpu
