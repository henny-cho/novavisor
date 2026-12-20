#pragma once

// vCPU state, the per-core scheduler and EL1 entry. A switch swaps the live EL2 trap frame with the
// target's saved copy, so vec.S resumes whichever guest is now resident. Every function naming a vCPU
// runs on its affinity core (smp routes foreign requests) except post_virq; other cores see only the
// atomic power-state and counter-offset snapshots.

#include "core_vcpu/fp_model.hpp"
#include "core_vcpu/lifecycle_model.hpp"
#include "core_vcpu/sched_model.hpp"
#include "hal/cpu.hpp"
#include "hal/fp.hpp"
#include "hal/vcpu_context.hpp"
#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"
#include "telemetry/telemetry.hpp"
#include "trap_handler/command.hpp"
#include "trap_handler/hvc.hpp"
#include "trap_handler/sysreg.hpp"
#include "vgic/vgic.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>
#include <optional>

namespace nova {

// Per-VCPU runtime state, owned by core_vcpu. `ctx` and `el1` shadow
// registers that live in hardware while the VCPU is resident, so they
// are this VCPU's state as of `synced_at` and no earlier — the writers
// are switch-out, reseed, and the guest entries' refresh. The virtual
// interrupt state (redistributor, pending, LR shadows) is owned by the
// vgic component, keyed by the same index.
struct Vcpu {
  using State = sched::State;

  TrapContext         ctx{}; // GP regs + SP_EL1 + ELR/SPSR_EL2
  arch::El1SysregBank el1{}; // EL1 sysregs + SP_EL0 + CNTV
  arch::FpBank        fp{};  // Q0–Q31 + FPSR/FPCR — stale while owner (fp_model.hpp)
  // The publisher turn these two were last made true at — a lower bound
  // on their age, since the door that took them ran after that turn.
  // Zero until the first turn: a reader cannot get this from the publish
  // stamp, which dates the copy of this struct rather than the registers
  // it shadows.
  std::uint64_t synced_at = 0;
  State         state     = State::kOff;
};

} // namespace nova

namespace nova::vcpu {

// Cross-core-visible PSCI power state. kOnPending is reserved by the
// requesting core before a CPU_ON/VM_START mailbox message becomes
// visible, so concurrent callers cannot both report success.
enum class PowerState : std::uint8_t { kOff, kOnPending, kOn };

// Residency is the vGIC's record of what this core's interface holds. A trap handler names the
// trapping vCPU by its call's `self` instead: a retirement inside the same trap empties residency.
[[nodiscard]] inline auto resident() noexcept -> std::optional<VcpuSlot> {
  return vgic::resident();
}

// The core a configured vCPU slot runs on, its static affinity: parsed from the guest table once at
// boot, where a vCPU pinned to a core the board lacks stops the machine.
[[nodiscard]] auto owner(VcpuSlot slot) noexcept -> cpu::CpuId;

// A VM's virtual-counter offset (CNTVCT = CNTPCT - offset). Guest values
// crossing into EL2 are in virtual time and the trace ring is physical,
// so whoever carries one across rebases it through this.
auto cntvoff(VmId vm) noexcept -> std::uint64_t;

// Switches happen only where EL2 returns to a guest; these record what the exit owes. Give the core to
// the next kReady vCPU once (no-op when none is ready).
void yield_current() noexcept;

// WFI and PSCI CPU_SUSPEND: return at once when a vIRQ is deliverable, otherwise park `self` as kBlocked
// (an armed CNTV is mirrored into a soft-timer wake-up) and leave the core at the exit.
void wait_for_interrupt(VcpuSlot self) noexcept;

// kBlocked → kReady (no-op for other states). Called when a
// deliverable vIRQ is posted and when the mirrored CNTV deadline
// expires; cancels the soft-timer mirror either way.
void wake(VcpuSlot index) noexcept;

// Reserve an off slot for one start request. The atomic Off→OnPending
// transition is safe from any core. cancel_start rolls back a request
// rejected before its owner activates it.
[[nodiscard]] auto reserve_start(VcpuSlot slot) noexcept -> bool;
void               cancel_start(VcpuSlot slot) noexcept;

// Cold-start is split so device isolation can adopt the new generation
// before vcpu 0 becomes runnable. A zero generation means preparation
// failed; publication accepts only the exact prepared generation.
[[nodiscard]] auto prepare_start_vm(VmId vm) noexcept -> std::uint64_t;
[[nodiscard]] auto publish_start_vm(VmId vm, std::uint64_t generation) noexcept -> bool;

// Replace the seeded boot instance before MainLoop starts. A preboot
// device verifier uses this after quarantining the initial generation,
// so the guest and its streams become active under one fresh token.
[[nodiscard]] auto renew_preboot_generation(VmId vm) noexcept -> std::uint64_t;

// Complete a reserved PSCI CPU_ON: seed a secondary vCPU slot at
// `entry` with context_id in x0 (SP stays 0 — PSCI leaves it to the
// guest). False when the reservation is absent, the slot is foreign-affinity,
// or its VM has retired.
[[nodiscard]] auto start_vcpu(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> bool;

// Publish kOff for a local vCPU (CPU_OFF, VM quiesce). A resident target unloads now and leaves the core
// at the next guest exit, so a coordinator can send its ACK first.
void retire_vcpu(VcpuSlot slot) noexcept;

// Temporarily keep empty schedulers draining cross-call IRQs while all
// vCPUs of a VM are quiesced for reset.
void begin_lifecycle_transition() noexcept;
void end_lifecycle_transition() noexcept;

// Warm reset follows the same prepare/publish boundary. Memory restore
// and generation advance happen while every vCPU remains off.
[[nodiscard]] auto prepare_reset_quiesced_vm(VmId vm) noexcept -> std::uint64_t;
[[nodiscard]] auto publish_reset_vm(VmId vm, std::uint64_t generation) noexcept -> bool;

// Post a vIRQ from any core. A private INTID pends on `slot` (kTargetOff unless it is published kOn); an
// SPI is VM-global and the vGIC routes it with the pending update.
[[nodiscard]] auto post_virq(VcpuSlot slot, std::uint32_t vintid) noexcept -> vgic::PostResult;

// Is this vCPU slot powered on? Safe from any core through an atomic
// published snapshot.
[[nodiscard]] auto vcpu_on(VcpuSlot slot) noexcept -> bool;

// Exact published state for PSCI CPU_ON/AFFINITY_INFO. Slots past a VM's
// vCPU count read as kOff.
[[nodiscard]] auto power_state(VcpuSlot slot) noexcept -> PowerState;

// Is any vCPU of this VM powered on? Safe from every core through the
// same atomic snapshots as vcpu_on().
[[nodiscard]] auto vm_on(VmId vm) noexcept -> bool;

// Monotonic boot-instance generation. Watchdog updates carry this
// value so delayed work from an old instance cannot alter a new one.
[[nodiscard]] auto vm_generation(VmId vm) noexcept -> std::uint64_t;

// Refill a target on this core after its deliverable set changed; a newly deliverable interrupt wakes
// kBlocked. Foreign and off slots are skipped.
void reevaluate_virq(VcpuSlot slot) noexcept;

// Move the preemption quantum, machine-wide. False outside a decade
// either side of the boot value: shorter and it approaches the cost of
// the switch it schedules, longer and a guest waiting its turn can miss
// the window a VM reset gives it to quiesce.
[[nodiscard]] auto set_slice_us(std::uint64_t microseconds) noexcept -> bool;

// The band set_slice_us accepts, and the value it booted with. Asked
// for rather than derived, so a caller offers what will be taken
// instead of learning the bound by being refused.
// Microseconds at the width the command page publishes them, so a band
// that outgrew that field is a narrowing error where it is built rather
// than a truncated number the host would believe.
struct SliceBand {
  std::uint32_t min_us     = 0;
  std::uint32_t default_us = 0;
  std::uint32_t max_us     = 0;
};

[[nodiscard]] auto slice_band() noexcept -> SliceBand;

// Seed all VCPUs from guest_table() (RuntimeStart).
void init() noexcept;

// Enter this core's scheduler: run the first local kReady VCPU (ERET
// — the only way back is a hardware trap), or idle in wfi + IRQ drain
// until a cross-call hands the core one. The primary enters VCPU 0
// immediately; secondaries start idle.
[[noreturn]] void enter_cpu() noexcept;

} // namespace nova::vcpu

namespace nova {

// Fired on every VM cold-start seed and warm reset, after the guest is
// fully quiesced. Emulated per-VM devices subscribe to drop the previous
// instance's state (RX FIFOs, interrupt masks) so a rebooted guest never
// inherits it — and adding a device never requires editing core_vcpu.
struct VmResetCall {
  VmId vm;
};

struct VmResetService : public callback::service<VmResetCall*> {};

// Fired after core_vcpu retired a faulting vCPU. At most one subscriber recovers the VM (smp: warm reset);
// with none the faulting vCPU stays off and the rest of the VM keeps running.
struct VmFaultCall {
  VmId vm;
};

struct VmFaultService : public callback::service<VmFaultCall*> {};

// Fired on a vCPU's affinity core when its life ends (retire) or restarts (reseed): owners of per-vCPU state
// above core_vcpu drop what belonged to the previous life.
struct VcpuResetCall {
  VcpuSlot slot;
};

struct VcpuResetService : public callback::service<VcpuResetCall*> {};

// Owns both lower-EL guest entries: each syncs the resident's shadow, routes, then
// commits the switch the handlers asked for.
struct core_vcpu_component {
  // Claims HVC_YIELD (HVC_VM_START belongs to smp — affinity routing).
  static void handle_hvc(HvcCall* call) noexcept;

  // Debug and PMU registers read as zero and ignore writes (MDCR_EL2 traps them all).
  static void handle_sysreg(SysregCall* call) noexcept;

  // Owner-local half of the reevaluate fan-out; reevaluate_virq already skips foreign and off slots.
  static void reevaluate_local(VirqReevaluateCall* call) noexcept { vcpu::reevaluate_virq(call->slot); }

  constexpr static auto INIT  = flow::action<"core_vcpu_init">([]() noexcept { vcpu::init(); });
  constexpr static auto ENTER = flow::action<"core_vcpu_enter">([]() noexcept { vcpu::enter_cpu(); });

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  // The host commands this component carries out: the scheduler slice,
  // and virtual SPI injection — which is already routed here, because
  // the VM-state gate an injection needs is this component's and the
  // vGIC cannot ask for it without depending back on us.
  static void commands(CommandCall* call) noexcept;

  constexpr static auto config =
      cib::config(cib::exports<VmResetService, VcpuResetService, VmFaultService>, cib::extend<cib::RuntimeStart>(*INIT),
                  cib::extend<cib::MainLoop>(*ENTER), cib::extend<HvcService>(&core_vcpu_component::handle_hvc),
                  cib::extend<SysregService>(&core_vcpu_component::handle_sysreg),
                  cib::extend<VirqReevaluateService>(&core_vcpu_component::reevaluate_local),
                  cib::extend<CommandService>(&core_vcpu_component::commands),
                  cib::extend<TelemetryService>(&core_vcpu_component::telemetry));
};

} // namespace nova
