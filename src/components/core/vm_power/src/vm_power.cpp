// VM power. A start, reset or stop claims the VM's claim word, then the boot vCPU's owner core runs it: every
// live vCPU retires and acknowledges, DMA drains and detaches, and the VM is left off or boots its next
// instance. CPU_ON reserves a vCPU slot and completes on its owner core.

#include "vm_power/vm_power.hpp"

#include "contracts/dma_quiesce.hpp"
#include "contracts/vm_reset.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "guest_image/guest_image.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/panic.hpp"
#include "hal/per_cpu.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "smp/smp.hpp"
#include "soft_timer/soft_timer.hpp"
#include "vm_power/claim_model.hpp"
#include "vm_power/lifecycle_model.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace nova::vm_power {
namespace {

using lifecycle::Lifecycle;

// A delivered quiesce acks in microseconds, so one this late is worth a line.
inline constexpr std::uint64_t kQuiesceOverdueMs = 400;
inline constexpr std::uint64_t kDmaPollMs        = 1;
// One restore step, and what the core gets before the next one: its vCPUs as much again, a core none of them wants
// a fraction of it, since an expired timer would outrank every device interrupt pending there.
inline constexpr std::uint64_t kRestoreStepMs    = 1;
inline constexpr std::uint64_t kRestorePauseMs   = 1;
inline constexpr std::uint64_t kIdlePauseDivisor = 16;

// Any core changes the claim word, only through claim_model's transitions; the rest of the per-VM state
// belongs to the VM boot vCPU's owner core.
DomainArray<VmId, std::atomic<std::uint64_t>>                g_claim; // each VM's power state (claim_model.hpp)
DomainArray<VmId, lifecycle::QuiesceTracker<kMaxVcpusPerVm>> g_lifecycle;
DomainArray<VmId, lifecycle::RestartBudget>                  g_budget;
DomainArray<VmId, lifecycle::DmaGate>                        g_dma;
DomainArray<VmId, soft_timer::Timer>                         g_quiesce_timer;
// The coordinator's own next step: a DMA drain poll, then the restore's steps.
DomainArray<VmId, soft_timer::Timer> g_step_timer;
// When this core may take its next restore step: one instant for every VM restoring here, or one VM's pause would
// be another's step.
PerCpu<std::uint64_t> g_restore_turn;
// When each VM's current lifecycle began, on the trace ring's clock, so its terminal record is a span.
DomainArray<VmId, std::uint64_t> g_lifecycle_since;

// The ring's outcome vocabulary, mirrored so an emit site reads as a word.
enum class LifecycleOutcome : std::uint8_t {
  kStopped     = NOVA_TRACE_LC_STOPPED,
  kRestarted   = NOVA_TRACE_LC_RESTARTED,
  kLeftStopped = NOVA_TRACE_LC_LEFT_STOPPED,
  kDmaFailed   = NOVA_TRACE_LC_DMA_FAILED,
  kStarted     = NOVA_TRACE_LC_STARTED,
};

// One record per lifecycle, spanning from its start to now.
void record_lifecycle_end(VmId vm, LifecycleOutcome outcome) noexcept {
  trace_emit(NOVA_TRACE_EV_VM_LIFECYCLE, static_cast<std::uint32_t>(vm.raw()), g_lifecycle_since[vm],
             static_cast<std::uint64_t>(outcome) | (vcpu::generation(vm) << NOVA_TRACE_PAIR_SHIFT));
}

void finish(VmId vm) noexcept;
void on_quiesce_overdue(VmId vm) noexcept;
void on_dma_drain(VmId vm) noexcept;

// The DMA half of VM power, published to whichever device stack subscribes; unclaimed means no DMA.
[[nodiscard]] auto dma_quiesce(DmaQuiesceOp op, VmId vm, std::uint64_t generation = 0) noexcept -> DmaQuiesceResult {
  DmaQuiesceCall call{.op = op, .vm = vm, .generation = generation};
  cib::service<DmaQuiesceService>(&call);
  return dma_quiesce_outcome(call.handled, call.result);
}

[[nodiscard]] auto claim_word(VmId vm) noexcept -> std::uint64_t {
  return g_claim[vm].load(std::memory_order_acquire);
}

// Apply one pure transition (claim_model.hpp) to the VM's claim word; returns the word it replaced.
template <typename Transition>
[[nodiscard]] auto transition(VmId vm, Transition next) noexcept -> std::uint64_t {
  std::uint64_t seen = claim_word(vm);
  while (!g_claim[vm].compare_exchange_weak(seen, next(seen), std::memory_order_acq_rel)) {
  }
  return seen;
}

[[nodiscard]] auto claim(VmId vm, Lifecycle kind) noexcept -> LifecycleResult {
  std::uint64_t seen = claim_word(vm);
  while (const std::optional<std::uint64_t> next = lifecycle::claim_idle(seen, kind)) {
    if (g_claim[vm].compare_exchange_weak(seen, *next, std::memory_order_acq_rel)) {
      return LifecycleResult::kAccepted;
    }
  }
  return lifecycle::phase_of(seen) == lifecycle::Phase::kIdle ? LifecycleResult::kMoot : LifecycleResult::kBusy;
}

// A lifecycle owns the VM, so no vCPU of it may start.
[[nodiscard]] auto blocked(VmId vm) noexcept -> bool {
  return lifecycle::phase_of(claim_word(vm)) != lifecycle::Phase::kIdle;
}

// Back to idle, the VM left on or off. Only the coordinator moves its own lifecycle, so neither here nor in
// enter() does the word replaced decide anything.
void release(VmId vm, bool on) noexcept {
  static_cast<void>(transition(vm, [on](std::uint64_t word) { return lifecycle::settle(word, on); }));
}

void enter(VmId vm, lifecycle::Phase phase) noexcept {
  static_cast<void>(transition(vm, [phase](std::uint64_t word) { return lifecycle::enter(word, phase); }));
}

// The previous instance is gone: reseed the boot vCPU, mint the next token, let every device model drop
// the VM's state. 0 when core_vcpu refused the reseed.
[[nodiscard]] auto next_instance(VmId vm) noexcept -> std::uint64_t {
  const std::uint64_t generation = vcpu::reseed_boot(vm);
  if (generation != 0U) {
    VmResetCall reset{.vm = vm};
    cib::service<VmResetService>(&reset);
  }
  return generation;
}

// One bounded step of the restore, if it is this core's turn for one. When to come back; nothing once the window
// holds the boot image again.
[[nodiscard]] auto restore_step(VmId vm) noexcept -> std::optional<std::uint64_t> {
  std::uint64_t& turn = g_restore_turn.local();
  if (hyp_timer::now() < turn) {
    return turn;
  }
  const auto          restored = guest_image::restore_until(vm, hyp_timer::deadline_after_ms(kRestoreStepMs));
  const std::uint64_t pause    = hyp_timer::ms_to_ticks(kRestorePauseMs);
  turn                         = hyp_timer::deadline_after(vcpu::core_in_demand() ? pause : pause / kIdlePauseDivisor);
  if (!restored) {
    return arch::deadline_after(turn, 1); // behind a VM that was waiting for this turn
  }
  console::line("[vm_power] VM ", console::Dec{vm.raw()}, " restored ", console::Dec{restored->written_bytes}, "/",
                console::Dec{restored->examined_bytes}, " bytes\n");
  return std::nullopt;
}

// Owner core, every vCPU off: bring the next instance up with DMA attached to its generation before it runs.
[[nodiscard]] auto boot_instance(VmId vm) noexcept -> bool {
  const std::uint64_t generation = next_instance(vm);
  if (generation == 0U || dma_quiesce(DmaQuiesceOp::kResume, vm, generation) != DmaQuiesceResult::kComplete) {
    return false;
  }
  if (vcpu::publish_boot(vm)) {
    return true;
  }
  static_cast<void>(dma_quiesce(DmaQuiesceOp::kBegin, vm)); // detach again; the VM stays off either way
  return false;
}

// The one way an instance boots, for a start as for a reset, entered in kBooting. A window an earlier instance ran
// in is restored first, a step per entry, so this core's other vCPUs, timers and cross-calls run in between.
template <Lifecycle Cause>
  requires(Cause == Lifecycle::kStart || Cause == Lifecycle::kReset)
void boot(VmId vm) noexcept {
  if (vcpu::generation(vm) != 0U) {
    if (const std::optional<std::uint64_t> next = restore_step(vm)) {
      soft_timer::arm<&boot<Cause>>(g_step_timer[vm], *next, vm);
      return;
    }
  }
  const bool booted = boot_instance(vm);
  release(vm, booted); // held until here: nothing else can claim the VM while its memory moves
  if constexpr (Cause == Lifecycle::kReset) {
    const std::uint64_t outage = hyp_timer::now_relaxed() - g_lifecycle_since[vm];
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, booted ? " restarted after " : " left stopped after ",
                  console::Dec{outage * 1000U / hyp_timer::freq()}, " ms\n");
    record_lifecycle_end(vm, booted ? LifecycleOutcome::kRestarted : LifecycleOutcome::kLeftStopped);
  } else {
    if (!booted) {
      console::line("[vm_power] VM ", console::Dec{vm.raw()}, " start failed\n");
    }
    record_lifecycle_end(vm, booted ? LifecycleOutcome::kStarted : LifecycleOutcome::kLeftStopped);
  }
}

// A guest marks its stop while still published on (stop_current), so it was either in the live set and has
// acked since, or marked before begin's scan: either way the bit is final once every ACK is in.
void finish(VmId vm) noexcept {
  const std::uint64_t word   = claim_word(vm);
  const auto          action = lifecycle::finish_verdict(word, g_lifecycle[vm].ready(), g_dma[vm], g_budget[vm].left());
  if (action == lifecycle::FinishAction::kWait) {
    return;
  }
  const bool stop = lifecycle::stop_of(word);
  soft_timer::cancel(g_quiesce_timer[vm]);
  soft_timer::cancel(g_step_timer[vm]);

  switch (action) {
  case lifecycle::FinishAction::kWait:
    std::unreachable(); // returned above
  case lifecycle::FinishAction::kIsolate:
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " stopped after DMA isolation failure\n");
    enter(vm, lifecycle::Phase::kIsolated);
    record_lifecycle_end(vm, LifecycleOutcome::kDmaFailed);
    return;
  case lifecycle::FinishAction::kStop:
    release(vm, /*on=*/false);
    if (stop) {
      console::line("[vm_power] VM ", console::Dec{vm.raw()}, " stopped\n");
    } else {
      console::line("[vm_power] VM ", console::Dec{vm.raw()}, " restart budget exhausted — stopping\n");
    }
    record_lifecycle_end(vm, stop ? LifecycleOutcome::kStopped : LifecycleOutcome::kLeftStopped);
    return;
  case lifecycle::FinishAction::kRestore:
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " quiesced — restoring\n");
    g_budget[vm].spend();
    enter(vm, lifecycle::Phase::kBooting);
    boot<Lifecycle::kReset>(vm);
    return;
  }
}

void arm_dma_poll(VmId vm) noexcept {
  soft_timer::arm<&on_dma_drain>(g_step_timer[vm], hyp_timer::deadline_after_ms(kDmaPollMs), vm);
}

// Armed only while the drain is pending, which nothing but this poll ends.
void on_dma_drain(VmId vm) noexcept {
  switch (dma_quiesce(DmaQuiesceOp::kPoll, vm)) {
  case DmaQuiesceResult::kPending:
    arm_dma_poll(vm);
    return;
  case DmaQuiesceResult::kComplete:
    g_dma[vm] = lifecycle::DmaGate::kNone;
    break;
  case DmaQuiesceResult::kFailed:
    g_dma[vm] = lifecycle::DmaGate::kFailed;
    break;
  }
  finish(vm);
}

// One quiesce of one target, carried to its owner core and acknowledged back to the coordinator.
struct Quiesce {
  VcpuSlot      slot;
  std::uint64_t epoch = 0;
};

// Coordinator: count the ACK if its lifecycle is still quiescing.
void acknowledge(const Quiesce& ack) noexcept {
  const VmId vm = vm_of(ack.slot);
  if (!lifecycle::quiescing_in(claim_word(vm), ack.epoch)) {
    return; // from a lifecycle that moved on
  }
  if (g_lifecycle[vm].acknowledge(vcpu_of(ack.slot)) == lifecycle::AckResult::kReady) {
    finish(vm);
  }
}

// Target's owner core: retire it while its lifecycle still waits for it, then acknowledge. A resident target
// leaves at this core's next guest exit.
void quiesce(const Quiesce& request) noexcept {
  const VmId vm = vm_of(request.slot);
  if (!lifecycle::quiescing_in(claim_word(vm), request.epoch)) {
    return; // stale: from a settled or superseded lifecycle
  }
  vcpu::retire_vcpu(request.slot);
  smp::run_on<&acknowledge>(vcpu::owner(boot_slot(vm)), request);
}

// Every quiesce was delivered, so a vCPU still pending is held up in EL2 or its core is stuck. Only a report: the
// VM stays claimed and its memory untouched until the last ACK, however late, finishes the lifecycle.
void on_quiesce_overdue(VmId vm) noexcept {
  if (!g_lifecycle[vm].ready()) {
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " still waiting for vCPU mask 0x",
                  console::Hex{g_lifecycle[vm].pending_mask()}, " after ", console::Dec{kQuiesceOverdueMs}, " ms\n");
  }
}

// Boot vCPU's owner core: start the lifecycle its caller claimed. Every live vCPU's core is online (a start
// reserves only on one), so every quiesce is delivered. A local vCPU retired here leaves its core at the next
// guest exit.
void begin(VmId vm) noexcept {
  if (lifecycle::phase_of(claim_word(vm)) != lifecycle::Phase::kReserved) {
    panic::fail("[vm_power] VM ", console::Dec{vm.raw()}, " lifecycle begun without its claim");
  }

  std::uint32_t live_mask = 0;
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if (vcpu::vcpu_on(*slot)) {
      live_mask |= std::uint32_t{1} << v;
    }
  }

  g_lifecycle[vm].begin(live_mask);
  enter(vm, lifecycle::Phase::kQuiescing);
  const std::uint64_t claimed = claim_word(vm);
  const std::uint64_t epoch   = lifecycle::epoch_of(claimed); // every quiesce carries it
  g_lifecycle_since[vm]       = hyp_timer::now_relaxed();
  console::line("[vm_power] VM ", console::Dec{vm.raw()},
                lifecycle::stop_of(claimed) ? " stop epoch " : " reset epoch ", console::Dec{epoch}, " pending mask 0x",
                console::Hex{live_mask}, "\n");

  switch (dma_quiesce(DmaQuiesceOp::kBegin, vm)) {
  case DmaQuiesceResult::kComplete:
    g_dma[vm] = lifecycle::DmaGate::kNone;
    break;
  case DmaQuiesceResult::kPending:
    g_dma[vm] = lifecycle::DmaGate::kPending;
    arm_dma_poll(vm);
    break;
  case DmaQuiesceResult::kFailed:
    g_dma[vm] = lifecycle::DmaGate::kFailed;
    break;
  }

  soft_timer::arm<&on_quiesce_overdue>(g_quiesce_timer[vm], hyp_timer::deadline_after_ms(kQuiesceOverdueMs), vm);
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if ((live_mask & (std::uint32_t{1} << v)) != 0U) {
      // A local target retires and acknowledges right here.
      smp::run_on<&quiesce>(vcpu::owner(*slot), Quiesce{.slot = *slot, .epoch = epoch});
    }
  }
  finish(vm); // an empty or all-local live set is ready now
}

// Begin the reset or stop this caller just claimed on the VM's coordinator, the boot vCPU's owner core; the
// claim word carries which.
void begin_claimed(VmId vm) noexcept {
  smp::run_on<&begin>(vcpu::owner(boot_slot(vm)), vm);
}

// One claim-serialized begin for every reset and stop; it never touches a frame.
[[nodiscard]] auto request_lifecycle(VmId vm, Lifecycle kind) noexcept -> LifecycleResult {
  const LifecycleResult claimed = claim(vm, kind);
  if (claimed == LifecycleResult::kAccepted) {
    begin_claimed(vm);
  }
  return claimed;
}

// A caller resident in `vm` never returns into it once a lifecycle owns the VM; its trap exit switches.
[[nodiscard]] auto leave(VmId vm, LifecycleResult begun) noexcept -> LifecycleResult {
  if (const std::optional<VcpuSlot> self = vcpu::resident();
      begun == LifecycleResult::kAccepted && self && vm_of(*self) == vm) {
    vcpu::retire_vcpu(*self);
  }
  return begun;
}

[[nodiscard]] auto stop(VmId vm) noexcept -> LifecycleResult {
  return leave(vm, request_lifecycle(vm, Lifecycle::kStop));
}

// Fault recovery that did not start says why; the fault itself was already reported.
void report_fault_recovery(VmId vm, LifecycleResult result) noexcept {
  switch (result) {
  case LifecycleResult::kAccepted:
  case LifecycleResult::kMoot:
    return;
  case LifecycleResult::kBusy:
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " fault recovery covered by the lifecycle in flight\n");
    return;
  }
}

// Any core: the generation and power checks are atomic reads, and reset routes to the boot owner.
void recover_dma_fault(VmId vm, std::uint64_t stream_id, std::uint64_t generation) noexcept {
  if (vcpu::generation(vm) != generation || !vcpu::vm_on(vm)) {
    return;
  }
  console::line("[vm_power] DMA fault in VM ", console::Dec{vm.raw()}, " sid ", console::Dec{stream_id}, " generation ",
                console::Dec{generation}, " — resetting\n");
  report_fault_recovery(vm, reset(vm));
}

// Boot vCPU's owner core: a start its caller claimed. Every vCPU is off, so there is nothing to quiesce.
void begin_start(VmId vm) noexcept {
  g_lifecycle_since[vm] = hyp_timer::now_relaxed();
  g_budget[vm].refill();
  enter(vm, lifecycle::Phase::kBooting);
  boot<Lifecycle::kStart>(vm);
}

// A CPU_ON, carried to the target's owner core.
struct CpuOnArgs {
  VcpuSlot      slot;
  std::uint64_t entry      = 0;
  std::uint64_t context_id = 0;
};

// Owner side of CPU_ON. A re-onlined boot vCPU starts a new instance; core_vcpu moves the token with it.
void complete_cpu_on(const CpuOnArgs& args) noexcept {
  if (blocked(vm_of(args.slot)) || !vcpu::start_vcpu(args.slot, args.entry, args.context_id)) {
    vcpu::cancel_start(args.slot);
  }
}

// No sibling of `self` runs or is starting: every other vCPU is off or leaving with its own CPU_OFF.
[[nodiscard]] auto last_on(VcpuSlot self) noexcept -> bool {
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm_of(self), v); ++v) {
    if (*slot != self && vcpu::carries_vm(vcpu::power_state(*slot))) {
      return false;
    }
  }
  return true;
}

} // namespace

auto start(VmId vm) noexcept -> bool {
  const cpu::CpuId owner = vcpu::owner(boot_slot(vm));
  if (!smp::online(owner) || dma_quiesce(DmaQuiesceOp::kCanStart, vm) != DmaQuiesceResult::kComplete ||
      claim(vm, Lifecycle::kStart) != LifecycleResult::kAccepted) {
    return false;
  }
  smp::run_on<&begin_start>(owner, vm);
  return true;
}

auto reset(VmId vm) noexcept -> LifecycleResult {
  return leave(vm, request_lifecycle(vm, Lifecycle::kReset));
}

// The stop is marked while the caller is still published on, so a lifecycle in flight waits for its ACK or began
// after the mark: finish() reads it either way. The caller then retires whatever the claim said, never resuming.
void stop_current(VcpuSlot self) noexcept {
  const VmId vm = vm_of(self);
  if (lifecycle::phase_of(transition(vm, lifecycle::claim_or_mark_stop)) == lifecycle::Phase::kIdle) {
    begin_claimed(vm); // the claim just taken
  }
  vcpu::retire_vcpu(self);
}

// Reserve, complete on the owner core, roll the reservation back on any refusal.
auto cpu_on(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> StartResult {
  if (blocked(vm_of(slot))) {
    return StartResult::kDenied;
  }
  // Online only ever turns true, so a slot reserved here never names a core that cannot run it.
  const cpu::CpuId owner = vcpu::owner(slot);
  if (!smp::online(owner)) {
    return StartResult::kFailed;
  }
  if (!vcpu::reserve_start(slot)) {
    switch (vcpu::power_state(slot)) {
    case vcpu::PowerState::kOn:
    case vcpu::PowerState::kOffPending:
      return StartResult::kAlreadyOn;
    case vcpu::PowerState::kOnPending:
      return StartResult::kOnPending;
    case vcpu::PowerState::kOff:
      return StartResult::kFailed;
    }
  }
  if (blocked(vm_of(slot))) { // a claim raced the reservation
    vcpu::cancel_start(slot);
    return StartResult::kDenied;
  }
  smp::run_on<&complete_cpu_on>(owner, CpuOnArgs{.slot = slot, .entry = entry, .context_id = context_id});
  if (owner != cpu::id()) {
    return StartResult::kAccepted; // the caller observes the boot through its own synchronization
  }
  return vcpu::power_state(slot) == vcpu::PowerState::kOn ? StartResult::kAccepted : StartResult::kFailed;
}

// The last vCPU out stops its VM. Each caller reads as leaving before it looks at its siblings, so of two
// leaving at once at least one sees the other and claims the stop; the claim lands before that caller's
// retire, so the VM is never all-off and unclaimed. A lifecycle in flight decides the VM instead.
void cpu_off(VcpuSlot self) noexcept {
  vcpu::begin_off(self);
  std::atomic_thread_fence(std::memory_order_seq_cst); // orders this store before the siblings' loads
  const bool claimed = last_on(self) && claim(vm_of(self), Lifecycle::kStop) == LifecycleResult::kAccepted;
  vcpu::retire_vcpu(self);
  if (claimed) {
    begin_claimed(vm_of(self));
  }
}

void autostart() noexcept {
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    if ((i == 0 || guest_table()[i].auto_start) && !start(*vm)) {
      console::line("[vm_power] VM ", console::Dec{i}, " autostart failed\n");
    }
  }
}

} // namespace nova::vm_power

namespace nova {

namespace {

// The three power operations, offered to the host: the functions the guest-facing paths already call. Out
// of range is told apart from refused, so an advertised VM band is one the handler really enforces.
auto command_stop(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return vm_power::stop(*vm) == vm_power::LifecycleResult::kAccepted ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

auto command_reset(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return vm_power::reset(*vm) == vm_power::LifecycleResult::kAccepted ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

auto command_start(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return vm_power::start(*vm) ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

} // namespace

// The band is the expression the handlers check against, so what the page offers and what a command is
// refused for cannot drift.
void vm_power_component::commands(CommandCall* call) noexcept {
  const auto         last = static_cast<std::uint32_t>(guest_table().size() - 1);
  const command::Arg vm{.kind = NOVA_CMD_ARG_VM, .lo = 0, .hi = last};
  call->declare({.op = NOVA_CMD_OP_STOP, .words = 1, .a = vm, .run = &command_stop});
  call->declare({.op = NOVA_CMD_OP_RESET, .words = 1, .a = vm, .run = &command_reset});
  call->declare({.op = NOVA_CMD_OP_START, .words = 1, .a = vm, .run = &command_start});
}

// Where each VM is in a power transition and how many warm restarts it has spent.
void vm_power_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&vm_power::g_lifecycle, sizeof vm_power::g_lifecycle);
  call->declare(&vm_power::g_claim, sizeof vm_power::g_claim);
  call->declare(&vm_power::g_budget, sizeof vm_power::g_budget);
}

// Every VM at rest in one consistent view: a VM on another core going off or on between the two passes took a
// claim, which moved its epoch.
void vm_power_component::veto_halt(HaltCall* call) noexcept {
  std::array<std::uint64_t, kMaxGuests> seen{};
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    seen[i]      = vm_power::claim_word(*vm);
    call->vetoed = call->vetoed || !lifecycle::at_rest(seen[i]);
  }
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    call->vetoed = call->vetoed || vm_power::claim_word(*vm) != seen[i];
  }
}

void vm_power_component::hvc_routes(RouteCall<HvcRoutes>* call) noexcept {
  call->declare(NOVA_HVC_FN_VM_START, &vm_power_component::handle_hvc);
}

// Ungranted, invalid and running all read -1: a caller without authority learns nothing about the VM.
void vm_power_component::handle_hvc(const HvcCall& call) noexcept {
  const std::optional<VmId> target = vm_id(call.ctx->x[1]); // guest-controlled
  const bool started = target && guest_table()[vm_of(call.self).raw()].may_start(*target) && vm_power::start(*target);
  call.ctx->x[0]     = started ? 0 : kSmcccNotSupported;
}

// The faulting vCPU is still resident and on, so the claim is visible before core_vcpu retires it.
void vm_power_component::handle_vm_fault(VmFaultCall* call) noexcept {
  vm_power::report_fault_recovery(call->vm, vm_power::request_lifecycle(call->vm, vm_power::Lifecycle::kReset));
}

void vm_power_component::handle_dma_fault(DmaFaultCall* call) noexcept {
  call->handled                  = true;
  const dma::FaultNotice& notice = call->notice;
  vm_power::recover_dma_fault(notice.owner_vm, notice.stream_id, notice.generation);
}

} // namespace nova
