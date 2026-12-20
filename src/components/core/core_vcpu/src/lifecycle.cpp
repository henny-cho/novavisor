// vCPU power primitives: seeding a fresh context, reserving, starting, retiring, and the boot vCPU's reseed
// and publication that vm_power brackets around its device steps. Per-VM state keys on vm_of(slot) and
// belongs to the boot vCPU's affinity core.

#include "console_mux/console_mux.hpp"
#include "contracts/telemetry.hpp"
#include "contracts/vcpu_reset.hpp"
#include "contracts/vm_fault.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/panic.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest.hpp"
#include "nova/sync.hpp"
#include "soft_timer/soft_timer.hpp"
#include "vcpu_internal.hpp"
#include "vgic/vgic.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace nova::vcpu {

std::size_t g_count = 0;

DomainArray<VcpuSlot, std::atomic<PowerState>> g_published_state;

DomainArray<VmId, std::atomic<std::uint64_t>> g_cntvoff;

DomainArray<VmId, std::atomic<std::uint64_t>> g_vm_generation;

DomainArray<VcpuSlot, std::optional<cpu::CpuId>> g_core;

namespace {

// Every new boot instance takes the next nonzero token: VM 0's power-on, a reseed, a re-onlined vcpu 0.
auto next_generation(VmId vm) noexcept -> std::uint64_t {
  return sync::next_nonzero(g_vm_generation[vm]);
}

// Reset a vCPU to a fresh execution context at `entry`. GP registers
// are zeroed so no EL2 (or previous-guest) values leak into it; x0
// carries `arg` (PSCI CPU_ON context_id — zero for a descriptor boot).
// Affinity-agnostic: touches only the slot's own banks, so the boot
// core may run it for every slot.
void seed_context(VcpuSlot slot, std::uint64_t entry, std::uint64_t sp, std::uint64_t arg) noexcept {
  Vcpu& v    = g_vcpus[slot];
  v.ctx      = TrapContext{};
  v.ctx.elr  = entry;
  v.ctx.sp   = sp;
  v.ctx.x[0] = arg;
  v.ctx.spsr = kSpsrEl1h;
  v.el1      = arch::El1SysregBank{};
  v.fp       = arch::FpBank{};
  // The bank is this VCPU's state again, exactly, from here: a reseed
  // is a write of what the guest will resume with. Leaving the old
  // stamp would date the fresh bank to the previous life.
  v.synced_at = telemetry::last_turn();
}

// A vCPU life ends or restarts here, on its affinity core: its parked-CNTV mirror, then every other owner
// of per-vCPU state (their timers live in this core's queue).
void end_vcpu_life(VcpuSlot slot) noexcept {
  soft_timer::cancel(g_cntv_wake[slot]);
  VcpuResetCall call{.slot = slot};
  cib::service<VcpuResetService>(&call);
}

// Owner-local half of a reseed: FP ownership, the vGIC bank and the previous life's timers.
void reseed_owner_state(VcpuSlot slot) noexcept {
  g_sched.local().fp.invalidate(slot); // what it owned in the FP file is garbage now
  vgic::cpu_reset(slot);
  end_vcpu_life(slot);
}

void seed(VcpuSlot slot, std::uint64_t entry, std::uint64_t sp, std::uint64_t arg) noexcept {
  seed_context(slot, entry, sp, arg);
  reseed_owner_state(slot);
}

// Descriptor boot state: vcpu 0's cold/warm entry, x0 = the guest's
// DTB IPA (Linux boot protocol shape). Secondary vCPUs are seeded by
// CPU_ON with a caller-supplied entry and x0 = context_id instead
// (SP is the guest's own business there — PSCI leaves it undefined).
void seed_boot_context(VcpuSlot slot) noexcept {
  const GuestDescriptor& guest = guest_table()[vm_of(slot).raw()];
  seed_context(slot, guest.entry_pc, guest.stack_top, guest.dtb_size != 0 ? guest.dtb_ipa : 0);
}

void seed_boot(VcpuSlot slot) noexcept {
  seed_boot_context(slot);
  reseed_owner_state(slot);
}

// True while a vCPU of `vm` is on or has a start reserved. `except` names a slot to ignore: a target
// excludes itself when checking that its VM is already alive (CPU_ON) or that no sibling is (boot reseed).
[[nodiscard]] auto vm_has_live(VmId vm, std::optional<VcpuSlot> except = std::nullopt) noexcept -> bool {
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if (slot != except && published_power(*slot) != PowerState::kOff) {
      return true;
    }
  }
  return false;
}

} // namespace

// Out of line beside the storage it reads: components outside this one
// convert guest timestamps with it, and a second inline copy of the
// load is how the two orderings drift apart.
auto cntvoff(VmId vm) noexcept -> std::uint64_t {
  return g_cntvoff[vm].load(std::memory_order_acquire);
}

auto vm_on(VmId vm) noexcept -> bool {
  return vm_has_live(vm);
}

auto owner(VcpuSlot slot) noexcept -> cpu::CpuId {
  const std::optional<cpu::CpuId> core = g_core[slot];
  if (!core) {
    std::unreachable(); // a VcpuSlot a caller holds names a configured vCPU, and init() typed every one
  }
  return *core;
}

auto generation(VmId vm) noexcept -> std::uint64_t {
  return g_vm_generation[vm].load(std::memory_order_acquire);
}

void init() noexcept {
  const auto        guests = guest_table();
  const std::size_t vms    = guests.size() <= kMaxGuests ? guests.size() : kMaxGuests; // init_guest_table refused more
  g_count                  = vms * kMaxVcpusPerVm;
  // Context-only: the boot core must not touch other cores' FP
  // ownership or timer queues, and every bank is already in its
  // zero-initialized reset state here.
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    for (std::size_t v = 0; const auto slot = vcpu_slot(*vm, v); ++v) {
      g_core[*slot] = cpu::CpuId::from(guests[i].cpu[v]);
      if (!g_core[*slot]) {
        panic::fail("[core_vcpu] VM ", console::Dec{i}, " vCPU ", console::Dec{v}, " is pinned to core ",
                    console::Dec{guests[i].cpu[v]}, ", past the board's ", console::Dec{cpu::kMaxCpus});
      }
      seed_boot_context(*slot);
    }
  }
  const VmId     boot_vm = VmId::at<0>(); // entry [0] always exists and always boots
  const VcpuSlot boot    = boot_slot(boot_vm);
  g_vcpus[boot].state    = sched::State::kReady;
  static_cast<void>(next_generation(boot_vm)); // read back through generation()
  publish_power(boot, PowerState::kOn);
  publish_cntvoff(boot_vm, hyp_timer::now());
  g_slice_ticks.store(hyp_timer::ms_to_ticks(kSliceMs), std::memory_order_relaxed);
  console_mux::set_liveness_probe(&vcpu_on); // focus cycling skips off VMs
  seed_fp_trap(true);                        // no owner yet — first FP use claims the file
}

auto reserve_start(VcpuSlot slot) noexcept -> bool {
  PowerState expected = PowerState::kOff;
  return g_published_state[slot].compare_exchange_strong(expected, PowerState::kOnPending, std::memory_order_acq_rel);
}

void cancel_start(VcpuSlot slot) noexcept {
  PowerState expected = PowerState::kOnPending;
  static_cast<void>(g_published_state[slot].compare_exchange_strong(expected, PowerState::kOff,
                                                                    std::memory_order_acq_rel)); // already settled
}

auto reseed_boot(VmId vm) noexcept -> std::uint64_t {
  const VcpuSlot slot = boot_slot(vm);
  if (owner(slot) != cpu::id() || vm_has_live(vm, slot) ||
      (g_vcpus[slot].state != sched::State::kOff && g_scheduler_started)) {
    return 0;
  }
  publish_cntvoff(vm, hyp_timer::now());
  seed_boot(slot);
  return next_generation(vm);
}

auto publish_boot(VmId vm) noexcept -> bool {
  const VcpuSlot slot = boot_slot(vm);
  if (owner(slot) != cpu::id() || g_vcpus[slot].state != sched::State::kOff || vm_has_live(vm, slot)) {
    return false;
  }
  g_vcpus[slot].state = sched::State::kReady;
  publish_power(slot, PowerState::kOn);
  reschedule_slice(); // the resident vCPU just gained a competitor
  return true;
}

auto start_vcpu(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> bool {
  if (owner(slot) != cpu::id() || g_vcpus[slot].state != sched::State::kOff ||
      published_power(slot) != PowerState::kOnPending || !vm_has_live(vm_of(slot), slot)) {
    return false; // the VM itself has retired — nothing to join
  }
  seed(slot, entry, /*sp=*/0, context_id);
  g_vcpus[slot].state = sched::State::kReady;
  if (vcpu_of(slot) == 0) {
    static_cast<void>(next_generation(vm_of(slot))); // a re-onlined boot vCPU is a new instance
  }
  publish_power(slot, PowerState::kOn);
  reschedule_slice();
  return true;
}

void begin_off(VcpuSlot self) noexcept {
  publish_power(self, PowerState::kOffPending); // only this core writes a running vCPU's state
}

// Retire one vCPU (CPU_OFF, VM-wide stop fan-out) on its affinity core, which holds its timers.
void retire_vcpu(VcpuSlot slot) noexcept {
  if (owner(slot) != cpu::id()) {
    return;
  }
  if (g_vcpus[slot].state == sched::State::kOff) {
    cancel_start(slot); // quiesce also cancels an accepted CPU_ON not yet executed
    return;
  }
  const bool was_current = vgic::resident() == slot;
  g_vcpus[slot].state    = sched::State::kOff;
  publish_power(slot, PowerState::kOff);
  end_vcpu_life(slot);
  if (was_current) {
    vgic::unload(); // parks the interface: no maintenance IRQ can name the retired vCPU
    g_sched.local().since = hyp_timer::now_relaxed();
    reschedule_slice();
    request_switch(sched::SwitchIntent::kScheduleOut); // the frame still holds the retired guest
  }
}

// The recovery claims the VM while `self` still counts as on, so no idle core sees the VM all-off and
// unclaimed in between; `self` then retires unless the recovery already did, and never resumes.
void handle_guest_fault(VcpuSlot self) noexcept {
  console::line("[core_vcpu] guest fault in VM ", console::Dec{vm_of(self).raw()}, " vCPU ",
                console::Dec{vcpu_of(self)}, "\n");
  VmFaultCall fault{.vm = vm_of(self)};
  cib::service<VmFaultService>(&fault);
  if (vgic::resident() == self) {
    retire_vcpu(self); // the trap exit switches away
  }
}

} // namespace nova::vcpu
