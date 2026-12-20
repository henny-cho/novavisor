// The cross-core mailbox and the remote half of the vIRQ reevaluate fan-out.

#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/gic.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/sync.hpp"
#include "smp/smp.hpp"
#include "smp_internal.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nova::smp {

PerCpu<Mailbox, CpuAccess::kShared> g_mail;

static_assert(kMaxVcpus <= 32);
PerCpu<std::atomic<std::uint32_t>, CpuAccess::kShared> g_reevaluate;

PerCpu<std::atomic<bool>, CpuAccess::kShared> g_online;

auto enqueue(cpu::CpuId target, Request r) noexcept -> bool {
  if (!g_online[target].load(std::memory_order_acquire)) {
    return false;
  }
  Mailbox& box = g_mail[target];
  {
    sync::Guard guard{box.lock};
    if (!box.req.push(r)) {
      return false; // only a core that stopped draining exceeds the token bound
    }
  }
  gic::send_sgi(target, kCrossCallSgi);
  return true;
}

auto invoke_vm_owner(VmId vm, VmOwnerCall fn) noexcept -> bool {
  if (fn == nullptr) {
    return false;
  }
  const cpu::CpuId owner = vcpu::owner(boot_slot(vm));
  if (owner == cpu::id()) {
    fn(vm); // no wire crossed; nothing to record
    return true;
  }
  // Emitted only on the crossing branch: the edge this lights is drawn
  // between two cores, and a same-core call is not evidence for it.
  trace_emit(NOVA_TRACE_EV_CROSS_CALL, static_cast<std::uint32_t>(vm.raw()), owner.raw());
  return enqueue(owner, {.op = Op::kVmOwnerCall, .slot = boot_slot(vm), .callback = fn});
}

} // namespace nova::smp

namespace nova {

// Which cores are up, what work is queued for them, and where each VM
// is in a power transition.
void smp_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&smp::g_online, sizeof smp::g_online);
  call->declare(&smp::g_mail, sizeof smp::g_mail);
  call->declare(&smp::g_lifecycle, sizeof smp::g_lifecycle);
  call->declare(&smp::g_lifecycle_mode, sizeof smp::g_lifecycle_mode);
}

void smp_component::handle_virq_reevaluate(VirqReevaluateCall* call) noexcept {
  if (!vcpu::vcpu_on(call->slot)) {
    return;
  }
  const cpu::CpuId owner = vcpu::owner(call->slot);
  if (owner == cpu::id() || !smp::g_online[owner].load(std::memory_order_acquire)) {
    return; // core_vcpu refills targets on this core; an offline owner refills at its first switch-in
  }
  if (smp::g_reevaluate[owner].fetch_or(std::uint32_t{1} << call->slot.raw(), std::memory_order_acq_rel) == 0U) {
    gic::send_sgi(owner, smp::kCrossCallSgi);
  }
}

void smp_component::handle_irq(IrqCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->intid != smp::kCrossCallSgi) {
    return;
  }
  call->handled = true;

  // Copy the batch out first — executing under the lock would deadlock
  // against a sender targeting this core from another IRQ path. Only
  // the occupied entries move (typically one), not the whole box.
  smp::Mailbox&                                   box = smp::g_mail.local();
  BoundedVec<smp::Request, smp::kMailboxCapacity> batch;
  {
    sync::Guard guard{box.lock};
    for (const smp::Request& r : box.req.span()) {
      static_cast<void>(batch.push(r)); // same capacity as the box
    }
    box.req.clear();
  }
  for (const smp::Request& r : batch.span()) {
    const VmId vm = vm_of(r.slot);
    switch (r.op) {
    case smp::Op::kStartVm:
      if (smp::lifecycle_blocks_start(vm) || !smp::start_vm_local(vm)) {
        vcpu::cancel_start(r.slot);
      }
      break;
    case smp::Op::kCpuOn:
      if (smp::lifecycle_blocks_start(vm) || !vcpu::start_vcpu(r.slot, r.a, r.b)) {
        vcpu::cancel_start(r.slot);
      }
      break;
    case smp::Op::kVmOwnerCall:
      if (r.callback != nullptr) {
        r.callback(vm);
      }
      break;
    case smp::Op::kBeginReset:
      static_cast<void>(
          smp::begin_lifecycle_local(vm, smp::LifecycleMode::kReset)); // a refused begin leaves no lifecycle behind
      break;
    case smp::Op::kBeginStop:
      static_cast<void>(
          smp::begin_lifecycle_local(vm, smp::LifecycleMode::kStop)); // a refused begin leaves no lifecycle behind
      break;
    case smp::Op::kQuiesceVcpu:
      if (smp::lifecycle_token(vm) != r.a) {
        break; // stale command from a completed or superseded reset
      }
      vcpu::retire_vcpu(r.slot);
      if (!smp::enqueue(vcpu::owner(boot_slot(vm)), {.op = smp::Op::kQuiesceAck, .slot = r.slot, .a = r.a})) {
        console::write("[smp] failed to return quiesce ACK\n");
      }
      break;
    case smp::Op::kQuiesceAck:
      smp::acknowledge_quiesce(r.slot, r.a);
      break;
    }
  }

  // Drain until stable: a writer racing exchange(0) either joins this
  // loop or observes zero and sends another SGI.
  for (;;) {
    const std::uint32_t dirty = smp::g_reevaluate.local().exchange(0, std::memory_order_acq_rel);
    if (dirty == 0U) {
      break;
    }
    for (std::size_t bit = 0; const auto slot = VcpuSlot::from(bit); ++bit) {
      if (((dirty >> bit) & 1U) != 0U) {
        vcpu::reevaluate_virq(*slot);
      }
    }
  }
}

} // namespace nova
