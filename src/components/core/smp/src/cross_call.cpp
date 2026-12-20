// The cross-core mailbox and the guest SGI fan-out.

#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/gic.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/arch/esr.hpp"
#include "nova/arch/trap_context.hpp"
#include "nova/sync.hpp"
#include "smp/smp.hpp"
#include "smp_internal.hpp"
#include "vgic/vgic_model.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nova::smp {

PerCpu<Mailbox, CpuAccess::kShared> g_mail;

static_assert(kMaxVcpus <= 32);
PerCpu<std::atomic<std::uint32_t>, CpuAccess::kShared> g_reevaluate;

PerCpu<std::atomic<bool>, CpuAccess::kShared> g_online;

auto enqueue(cpu::CpuId target, Request r, bool lifecycle) noexcept -> bool {
  if (!g_online[target].load(std::memory_order_acquire)) {
    return false;
  }
  Mailbox& box = g_mail[target];
  {
    sync::Guard guard{box.lock};
    // Reserve room for one quiesce command and ACK per VM. A reset must
    // never deadlock because ordinary notifications filled the box.
    if (!lifecycle && box.req.size() >= kMailboxCapacity - kLifecycleReserve) {
      return false; // burst beyond the ordinary share — caller sees a rejected call
    }
    if (!box.req.push(r)) {
      return false;
    }
  }
  gic::send_sgi(target, kCrossCallSgi);
  return true;
}

auto post_virq(VcpuSlot slot, std::uint32_t vintid) noexcept -> bool {
  if (vcpu::owner(slot) == cpu::id()) {
    return vcpu::post_virq(slot, vintid);
  }
  return enqueue(vcpu::owner(slot), {.op = Op::kPostVirq, .slot = slot, .a = vintid});
}

auto invoke_vm_owner(VmId vm, VmOwnerCall fn, std::uint64_t a, std::uint64_t b, std::uint64_t c) noexcept -> bool {
  if (fn == nullptr) {
    return false;
  }
  const cpu::CpuId owner = vcpu::owner(boot_slot(vm));
  if (owner == cpu::id()) {
    fn(vm, a, b, c); // no wire crossed; nothing to record
    return true;
  }
  // Emitted only on the crossing branch: the edge this lights is drawn
  // between two cores, and a same-core call is not evidence for it.
  trace_emit(NOVA_TRACE_EV_CROSS_CALL, static_cast<std::uint32_t>(vm.raw()), owner.raw());
  return enqueue(owner, {.op = Op::kVmOwnerCall, .slot = boot_slot(vm), .a = a, .b = b, .c = c, .callback = fn});
}

void reevaluate_virq(VcpuSlot slot) noexcept {
  if (!vcpu::vcpu_on(slot)) {
    return;
  }
  const cpu::CpuId owner = vcpu::owner(slot);
  if (owner == cpu::id()) {
    vcpu::reevaluate_virq(slot);
    return;
  }
  if (!g_online[owner].load(std::memory_order_acquire)) {
    return;
  }
  const std::uint32_t bit = std::uint32_t{1} << slot.raw();
  if (g_reevaluate[owner].fetch_or(bit, std::memory_order_acq_rel) == 0U) {
    gic::send_sgi(owner, kCrossCallSgi);
  }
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
  smp::reevaluate_virq(call->slot);
}

void smp_component::handle_sysreg(SysregCall* call) noexcept {
  if (!call->sysreg.write || !esr::is_icc_sgi1r(call->sysreg)) {
    return; // not ours (reads of trapped common regs stay unclaimed)
  }
  call->handled = true;

  const std::uint64_t value = call->sysreg.rt == esr::kSrtZeroReg ? 0 : call->ctx->x[call->sysreg.rt];
  const VcpuSlot      self  = vcpu::current_slot();
  const VmId          vm    = vm_of(self);
  const std::uint32_t intid = vgic::sgi1r_intid(value);

  std::uint32_t targets = vgic::sgi1r_targets(value, vcpu_of(self), guest_table()[vm.raw()].vcpus);
  for (std::size_t t = 0; targets != 0U; ++t, targets >>= 1U) {
    const std::optional<VcpuSlot> target = (targets & 1U) != 0U ? vcpu_slot(vm, t) : std::nullopt;
    if (target) {
      static_cast<void>(smp::post_virq(*target, intid)); // off targets drop the SGI — matches hardware
    }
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
  bool schedule_required = false;
  for (const smp::Request& r : batch.span()) {
    const VmId vm = vm_of(r.slot);
    switch (r.op) {
    case smp::Op::kStartVm:
      if (smp::lifecycle_blocks_start(vm) || !smp::start_vm_local(vm)) {
        vcpu::cancel_start(r.slot);
      }
      break;
    case smp::Op::kPostVirq:
      static_cast<void>(vcpu::post_virq(r.slot, static_cast<std::uint32_t>(r.a))); // a vCPU that went off drops it
      break;
    case smp::Op::kCpuOn:
      if (smp::lifecycle_blocks_start(vm) || !vcpu::start_vcpu(r.slot, r.a, r.b)) {
        vcpu::cancel_start(r.slot);
      }
      break;
    case smp::Op::kVmOwnerCall:
      if (r.callback != nullptr) {
        r.callback(vm, r.a, r.b, r.c);
      }
      break;
    case smp::Op::kBeginReset:
      schedule_required =
          smp::begin_lifecycle_local(vm, smp::LifecycleMode::kReset).schedule_required || schedule_required;
      break;
    case smp::Op::kBeginStop:
      schedule_required =
          smp::begin_lifecycle_local(vm, smp::LifecycleMode::kStop).schedule_required || schedule_required;
      break;
    case smp::Op::kQuiesceVcpu:
      if (smp::lifecycle_token(vm) != r.a) {
        break; // stale command from a completed or superseded reset
      }
      schedule_required = vcpu::retire_vcpu(r.slot) || schedule_required;
      if (!smp::enqueue(vcpu::owner(boot_slot(vm)), {.op = smp::Op::kQuiesceAck, .slot = r.slot, .a = r.a}, true)) {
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
  if (schedule_required) {
    vcpu::schedule_after_retire(call->ctx);
  }
}

} // namespace nova
