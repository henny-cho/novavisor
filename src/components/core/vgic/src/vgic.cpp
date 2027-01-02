// vGICv3 glue: register semantics live in the pure model; this file routes MMIO traps, keeps
// residency, and mirrors model state to the hardware virtual CPU interface.

#include "vgic/vgic.hpp"

#include "console_mux/console_mux.hpp"
#include "contracts/vm_liveness.hpp"
#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/gic_virt.hpp"
#include "hal/per_cpu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/arch/gicv3/ich.hpp"
#include "nova/arch/gicv3/sgi.hpp"
#include "nova/arch/sysreg_trap.hpp"
#include "nova/sync.hpp"
#include "vgic/vgic_delivery.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nova::vgic {
namespace {

// Emulated GIC frames. The guest-platform contract fixes these IPAs
// (independent of where the board's physical GIC sits); Stage 2 leaves
// them unmapped on purpose so accesses trap into the MMIO routes (dist_mmio, redist_mmio).
inline constexpr std::uint64_t kGicdIpaBase = NOVA_GICD_IPA_BASE;
inline constexpr std::uint64_t kGicrIpaBase = NOVA_GICR_IPA_BASE;

// Per-vCPU state (flat slot-indexed): the redistributor model is VM-locked and posted to from any core,
// the register shadows are touched only by the owning core; residency is per core (ICH_* is banked).
DomainArray<VcpuSlot, CpuState> g_cpu;
// Written only by load()/unload() on the owning core: the record cannot disagree with the hardware.
PerCpu<std::optional<VcpuSlot>> g_resident;
std::size_t                     g_lr_count    = 0;
std::size_t                     g_active_regs = 0;
std::uint64_t                   g_vtr         = 0; // cached ICH_VTR_EL2 (boot-immutable)
std::uint64_t                   g_vmcr_reset  = 0; // vmcr_reset(g_vtr): its binary points come from the hardware

// One distributor view per VM. Its vCPUs' MMIO and SPI posts race across cores, so a per-VM lock serializes
// that VM's register-file RMWs; no path touches two VMs, so one VM's MMIO burst never stalls another.
DomainArray<VmId, DistState>      g_dist;
DomainArray<VmId, sync::SpinLock> g_vm_lock;

// Announce that `slot`'s deliverable set changed. Subscribers route the
// refill to the slot's owning core; with none composed this is a no-op.
void request_reevaluate(VcpuSlot slot) noexcept {
  VirqReevaluateCall call{.slot = slot};
  cib::service<VirqReevaluateService>(&call);
}

// Move one vCPU's deliverable pending INTIDs into its shadow list registers.
[[nodiscard]] auto deliver(VcpuSlot index) noexcept -> Refill {
  CpuState& cpu = g_cpu[index];

  // The delivery model stays pure, so the injection is observed here
  // instead: the shadow is diffed across the refill, and a slot that
  // newly holds an interrupt is the hop.
  const std::array<std::uint64_t, kMaxLrs> before = cpu.lr;

  Refill refilled{};
  {
    const VmId  vm = vm_of(index);
    sync::Guard guard{g_vm_lock[vm]}; // refill claims `pending` bits — races sibling-frame MMIO
    refilled = refill(cpu, g_dist[vm], g_lr_count, static_cast<std::uint32_t>(vcpu_of(index)), guest_of(vm).vcpus);
  }
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    if (cpu.lr[i] != before[i] && (cpu.lr[i] & kLrStatePending) != 0U) {
      trace_emit(NOVA_TRACE_EV_VGIC_INJECT, static_cast<std::uint32_t>(index.raw()),
                 trace::pair(lr_vintid(cpu.lr[i]), static_cast<std::uint32_t>(i)), cpu.lr_source[i]);
    }
  }
  return refilled;
}

// The shadow list registers into the hardware. Overflow arms the underflow maintenance IRQ, so draining LRs pull
// the queue.
void mirror(const CpuState& cpu, const Refill& refilled) noexcept {
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    gic_virt::write_lr(i, cpu.lr[i]);
  }
  gic_virt::write_hcr(gic_virt::kIchHcrBase | (refilled.overflow ? gic_virt::kIchHcrUie : 0U));
}

// Only the resident's EOIs are in the hardware, so only the resident is passed here.
void drain_eois(VcpuSlot index) noexcept {
  const std::uint64_t eisr = gic_virt::read_eisr();
  if (eisr == 0U) {
    return;
  }

  // The hardware is the truth for the EoI'd slots: pull them into the
  // shadow before the model consumes their sources, then mirror the
  // slots it emptied back out.
  CpuState& cpu = g_cpu[index];
  for (std::size_t i = 0; i < g_lr_count && i < cpu.lr.size(); ++i) {
    if ((eisr & (1ULL << i)) != 0U) {
      cpu.lr[i] = gic_virt::read_lr(i);
    }
  }
  const EoiHarvest harvest = harvest_eois(cpu, eisr, g_lr_count);
  for (std::size_t i = 0; i < g_lr_count && i < cpu.lr.size(); ++i) {
    if ((harvest.cleared & (1ULL << i)) != 0U) {
      gic_virt::write_lr(i, 0);
    }
  }
  for (const Eoi& eoi : harvest.sourced.span()) {
    trace_emit(NOVA_TRACE_EV_VGIC_EOI, static_cast<std::uint32_t>(index.raw()),
               trace::pair(eoi.virtual_intid, eoi.physical_intid));
    VirtualEoiCall call{.slot = index, .eoi = eoi};
    cib::service<VirtualEoiService>(&call);
  }
}

// The resident's registers are the live truth: read them into its shadow. Its EOIs go first, since an ended LR reads
// as free and the next refill would drop the source behind it.
void capture(VcpuSlot index) noexcept {
  drain_eois(index);
  CpuState& cpu = g_cpu[index];
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    cpu.lr[i] = gic_virt::read_lr(i);
  }
  for (std::size_t i = 0; i < g_active_regs; ++i) {
    cpu.active[i] = gic_virt::read_active(i);
  }
  cpu.vmcr      = gic_virt::read_vmcr();
  cpu.synced_at = telemetry::last_turn();
}

void log_raz_wi(VmId vm, const char* frame, std::uint64_t off) noexcept {
  console_mux::guest_diag(vm, "vgic", "RAZ/WI ", frame, " offset 0x", console::Hex{off});
}

// A parked interface holds no guest state and signals nothing (ICH_HCR_EL2.En = 0).
void park() noexcept {
  gic_virt::write_hcr(0);
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    gic_virt::write_lr(i, 0);
  }
  for (std::size_t i = 0; i < g_active_regs; ++i) {
    gic_virt::write_active(i, 0);
  }
}

auto dist_mmio(MmioCall& call) noexcept -> Emulation {
  const std::uint64_t          off  = call.ipa - kGicdIpaBase;
  const VmId                   vm   = vm_of(call.self);
  DistState&                   dist = g_dist[vm];
  WriteResult                  write{};
  std::optional<std::uint64_t> read;
  {
    sync::Guard guard{g_vm_lock[vm]}; // SPI banks race post/refill across cores
    if (call.write) {
      write = dist_write(dist, off, call.size, call.value);
    } else {
      read       = dist_read(dist, off, call.size);
      call.value = read.value_or(0);
    }
  }
  if (!read && !write.known) {
    log_raz_wi(vm, "GICD", off);
    return Emulation::kDone;
  }
  // Re-evaluate only for writes that change deliverability or routing: a Linux GICv3 probe issues ~100
  // cosmetic writes, each otherwise a refill or cross-core SGI per vCPU. Done after dropping the lock.
  if (write.delivery) {
    for (std::size_t v = 0; const auto target = vcpu_slot(vm, v); ++v) {
      request_reevaluate(*target);
    }
  }
  return Emulation::kDone;
}

// The decoded frame is the vCPU index within the ACCESSING guest's VM;
// unmapped frames complete RAZ/WI (the guest's TYPER walk stops at Last
// and never reaches them).
auto redist_mmio(MmioCall& call) noexcept -> Emulation {
  const std::uint64_t                 off   = call.ipa - kGicrIpaBase;
  const VmId                          vm    = vm_of(call.self);
  const std::optional<RedistFrameRef> frame = decode_redist_frame(off, guest_of(vm).vcpus);
  const std::optional<VcpuSlot>       slot  = frame ? vcpu_slot(vm, frame->vcpu) : std::nullopt;
  if (!slot) {
    log_raz_wi(vm, "GICR", off); // a read keeps the zero the dispatcher preloads
    return Emulation::kDone;
  }
  CpuState&           cpu    = g_cpu[*slot];
  const std::uint64_t in_off = frame->offset;

  if (call.write) {
    WriteResult write{};
    {
      sync::Guard guard{g_vm_lock[vm]}; // sibling frames are cross-core writable
      write = redist_write(cpu.redist, in_off, call.size, call.value);
    }
    if (!write.known) {
      log_raz_wi(vm, "GICR", off);
      return Emulation::kDone;
    }
    if (write.delivery) {
      request_reevaluate(*slot);
    }
    return Emulation::kDone;
  }
  std::optional<std::uint64_t> read;
  {
    sync::Guard guard{g_vm_lock[vm]}; // sibling frames are cross-core writable
    read = redist_read(cpu.redist, in_off, call.size, frame->id);
  }
  if (!read) {
    log_raz_wi(vm, "GICR", off);
  }
  call.value = read.value_or(0);
  return Emulation::kDone;
}

// The ICC registers ICH_HCR_EL2.TC traps (those common to both groups), by encoding.
inline constexpr std::uint16_t kIccPmr    = esr::sysreg_key(3, 0, 4, 6, 0);
inline constexpr std::uint16_t kIccDir    = esr::sysreg_key(3, 0, 12, 11, 1);
inline constexpr std::uint16_t kIccRpr    = esr::sysreg_key(3, 0, 12, 11, 3);
inline constexpr std::uint16_t kIccSgi1r  = esr::sysreg_key(3, 0, 12, 11, 5);
inline constexpr std::uint16_t kIccAsgi1r = esr::sysreg_key(3, 0, 12, 11, 6);
inline constexpr std::uint16_t kIccSgi0r  = esr::sysreg_key(3, 0, 12, 11, 7);
inline constexpr std::uint16_t kIccCtlr   = esr::sysreg_key(3, 0, 12, 12, 4);

// A trapped ICC_SGI1R write pends the SGI on each sibling it names; an off target keeps a bit its next seed
// clears.
void post_sgi(VcpuSlot self, std::uint64_t value) noexcept {
  const VmId               vm      = vm_of(self);
  const arch::gicv3::Sgi1r sgi     = arch::gicv3::decode_sgi1r(value);
  std::uint32_t            targets = sgi1r_targets(sgi, vcpu_of(self), guest_of(vm).vcpus);
  for (std::size_t v = 0; targets != 0U; ++v, targets >>= 1U) {
    if ((targets & 1U) == 0U) {
      continue;
    }
    if (const std::optional<VcpuSlot> target = vcpu_slot(vm, v)) {
      static_cast<void>(post_private(*target, sgi.intid)); // an SGI INTID is always private: nothing to report
    }
  }
}

// The resident guest took the trap on its own core, so its VMCR is live in hardware. ICC_PMR_EL1: the
// priority mask lives in ICH_VMCR_EL2.VPMR [31:24], emulated as the ICV view the trap bypassed.
auto emulate_pmr(SysregCall& call) noexcept -> Emulation {
  const std::uint64_t vmcr = gic_virt::read_vmcr();
  if (call.sysreg.write) {
    gic_virt::write_vmcr((vmcr & ~arch::gicv3::kVmcrVpmrAll) |
                         ((call.value & arch::gicv3::kVmcrVpmrMask) << arch::gicv3::kVmcrVpmrShift));
  } else {
    call.value = (vmcr >> arch::gicv3::kVmcrVpmrShift) & arch::gicv3::kVmcrVpmrMask;
  }
  return Emulation::kDone;
}

// ICC_CTLR_EL1 mirrors the implemented PRIbits/IDbits from ICH_VTR (EOImode/CBPR stay 0) and ignores
// writes. A zero answer would tell the guest "one priority bit, 16-bit INTIDs".
auto emulate_ctlr(SysregCall& call) noexcept -> Emulation {
  if (!call.sysreg.write) {
    call.value = arch::gicv3::icc_ctlr_view(g_vtr);
  }
  return Emulation::kDone;
}

// ICC_RPR_EL1: always the idle priority, whatever the guest has taken.
auto emulate_rpr(SysregCall& call) noexcept -> Emulation {
  if (!call.sysreg.write) {
    call.value = 0xFF;
  }
  return Emulation::kDone;
}

// The write-only ICC registers: a read is UNDEFINED and faults the guest.
auto ignore_write(SysregCall& call) noexcept -> Emulation {
  return call.sysreg.write ? Emulation::kDone : Emulation::kUnclaimed;
}

// ICC_SGI1R_EL1, write-only too: a write pends the SGI on each sibling it names.
auto emulate_sgi1r(SysregCall& call) noexcept -> Emulation {
  const Emulation verdict = ignore_write(call);
  if (verdict == Emulation::kDone) {
    post_sgi(call.self, call.value);
  }
  return verdict;
}

} // namespace

void init_cpu() noexcept {
  park(); // ICH_* is banked per core and its LR reset state is UNKNOWN; load() brings VMCR and HCR
  gic::enable_ppi(gic_virt::kMaintenanceIntid);
}

void init() noexcept {
  g_vtr         = gic_virt::vtr(); // boot-immutable (homogeneous cores)
  g_vmcr_reset  = arch::gicv3::vmcr_reset(g_vtr);
  g_active_regs = arch::gicv3::vtr_active_regs(g_vtr);
  // The LR count is a hardware-derived array index: clamp it to the
  // shadow size instead of trusting the 5-bit field's full range.
  g_lr_count = std::min(gic_virt::lr_count(), kMaxLrs);
  console::line("vGIC: ", console::Dec{g_lr_count}, " list registers, GICD/GICR emulation active\n");
}

void cpu_reset(VcpuSlot index) noexcept {
  sync::Guard guard{g_vm_lock[vm_of(index)]}; // a sibling can MMIO this redistributor frame
  g_cpu[index]           = CpuState{};
  g_cpu[index].vmcr      = g_vmcr_reset;
  g_cpu[index].synced_at = telemetry::last_turn(); // a reset shadow is this VCPU's state, now
}

auto resident() noexcept -> std::optional<VcpuSlot> {
  return g_resident.local();
}

// Push deliverable pending INTIDs of one vCPU into its list registers; whether it has a vIRQ to take.
auto reevaluate(VcpuSlot index) noexcept -> bool {
  const bool resident = g_resident.local() == index;
  if (resident) {
    capture(index);
  }
  const Refill refilled = deliver(index);
  if (resident) {
    mirror(g_cpu[index], refilled);
  }
  return refilled.signals;
}

void load(VcpuSlot slot) noexcept {
  const Refill    refilled = deliver(slot); // self-heal a notification that raced an off/on transition
  const CpuState& cpu      = g_cpu[slot];
  gic_virt::write_vmcr(cpu.vmcr); // before mirror() lets the interface signal
  for (std::size_t i = 0; i < g_active_regs; ++i) {
    gic_virt::write_active(i, cpu.active[i]);
  }
  mirror(cpu, refilled);
  g_resident.local() = slot;
}

void unload() noexcept {
  std::optional<VcpuSlot>& resident = g_resident.local();
  if (!resident) {
    return;
  }
  capture(*resident);
  park();
  resident.reset();
}

void retire(VcpuSlot slot) noexcept {
  if (g_resident.local() == slot) {
    unload(); // parks the interface: no maintenance IRQ can name the retired vCPU
  }
  const VmId vm       = vm_of(slot);
  bool       returned = false;
  {
    sync::Guard guard{g_vm_lock[vm]};
    returned = return_spis(g_cpu[slot], g_dist[vm]);
  }
  for (std::size_t v = 0; const auto sibling = returned ? vcpu_slot(vm, v) : std::nullopt; ++v) {
    request_reevaluate(*sibling);
  }
}

auto post_private(VcpuSlot slot, std::uint32_t vintid) noexcept -> PostResult {
  WriteResult pend{};
  {
    sync::Guard guard{g_vm_lock[vm_of(slot)]}; // every redistributor RMW holds this lock
    pend = pend_private(g_cpu[slot].redist, vintid);
  }
  if (!pend.delivery) {
    return pend.known ? PostResult::kPosted : PostResult::kInvalid;
  }
  trace_emit(NOVA_TRACE_EV_VGIC_PRIVATE, static_cast<std::uint32_t>(slot.raw()), vintid);
  request_reevaluate(slot);
  return PostResult::kPosted;
}

auto post_spi(VmId vm, std::uint32_t vintid) noexcept -> PostResult {
  WriteResult   pend{};
  std::uint32_t route = 0;
  {
    // Pending and route in one critical section: an injector-side route snapshot could go stale against a
    // concurrent IROUTER write.
    sync::Guard guard{g_vm_lock[vm]};
    pend = pend_spi(g_dist[vm], vintid);
    if (pend) {
      route = spi_target(g_dist[vm], vintid, guest_of(vm).vcpus);
    }
  }
  if (!pend.delivery) {
    return pend.known ? PostResult::kPosted : PostResult::kInvalid;
  }
  trace_emit(NOVA_TRACE_EV_VGIC_POST, static_cast<std::uint32_t>(vm.raw()), vintid);
  if (const std::optional<VcpuSlot> target = vcpu_slot(vm, route)) {
    request_reevaluate(*target);
  }
  return PostResult::kPosted;
}

auto post_spi_tracked(VmId vm, std::uint32_t vintid, std::uint32_t physical_intid) noexcept -> PostResult {
  if (vintid < kNumPrivate || vintid >= kMaxIntid) {
    return PostResult::kInvalid;
  }
  bool          asks  = false;
  std::uint32_t route = 0;
  {
    sync::Guard    guard{g_vm_lock[vm]};
    std::uint32_t& source = g_dist[vm].spi_source[vintid - kNumPrivate];
    if (source != 0U) {
      return source == physical_intid ? PostResult::kPosted : PostResult::kConflict;
    }
    source = physical_intid;
    asks   = pend_spi(g_dist[vm], vintid).delivery;
    route  = spi_target(g_dist[vm], vintid, guest_of(vm).vcpus);
  }
  // Both INTIDs in one word, physical in the high half: the binding is the whole content of this event.
  trace_emit(NOVA_TRACE_EV_VGIC_BIND, static_cast<std::uint32_t>(vm.raw()), trace::pair(vintid, physical_intid));
  if (const std::optional<VcpuSlot> target = asks ? vcpu_slot(vm, route) : std::nullopt) {
    request_reevaluate(*target);
  }
  return PostResult::kPosted;
}

namespace {

// An off VM has nothing to deliver to; posting anyway leaves a pending bit for whatever boots there next.
auto command_spi(command::Record c) noexcept -> std::uint64_t {
  VmLivenessCall vm{.vm = argument_vm(c.a)};
  cib::service<VmLivenessService>(&vm);
  return vm.live && post_spi(vm.vm, static_cast<std::uint32_t>(c.b)) == PostResult::kPosted ? NOVA_CMD_RESULT_OK
                                                                                            : NOVA_CMD_RESULT_STATE;
}

} // namespace

} // namespace nova::vgic

namespace nova {

// The SPIs offered are the ones GICD_TYPER advertises to a guest.
void vgic_component::commands(CommandCall* call) noexcept {
  call->declare(
      {.op    = NOVA_CMD_OP_SPI,
       .words = 2,
       .a     = vm_argument(),
       .b = {.kind = NOVA_CMD_ARG_PLAIN, .lo = vgic::kNumPrivate, .hi = vgic::kMaxIntid - 1, .def = vgic::kNumPrivate},
       .run = &vgic::command_spi});
}

void vgic_component::on_vm_reset(VmResetCall* call) noexcept {
  sync::Guard guard{vgic::g_vm_lock[call->vm]};
  vgic::g_dist[call->vm] = vgic::DistState{};
}

// Injection state is the only route to it: the gdb stub's register set
// carries no ICH_*, so the EL2 shadow is all there is.
void vgic_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(vgic::g_cpu);
  call->declare(vgic::g_dist);
  call->declare(vgic::g_resident);
  call->declare(vgic::g_lr_count);
}

void vgic_component::mmio_routes(RouteCall<MmioRoutes>* call) noexcept {
  call->declare(vgic::kGicdIpaBase, vgic::kGicdIpaBase + vgic::kGicdFrameSize - 1U, &vgic::dist_mmio);
  call->declare(vgic::kGicrIpaBase, vgic::kGicrIpaBase + (kMaxVcpusPerVm * vgic::kGicrFrameSize) - 1U,
                &vgic::redist_mmio);
}

void vgic_component::sysreg_routes(RouteCall<SysregRoutes>* call) noexcept {
  call->declare(vgic::kIccPmr, &vgic::emulate_pmr);
  call->declare(vgic::kIccCtlr, &vgic::emulate_ctlr);
  call->declare(vgic::kIccRpr, &vgic::emulate_rpr);
  call->declare(vgic::kIccSgi1r, &vgic::emulate_sgi1r);
  // EOImode 0 makes DIR a NOP; one security state has no ASGI1R; no Group 0 SGIs for SGI0R.
  for (const std::uint16_t write_only : {vgic::kIccDir, vgic::kIccAsgi1r, vgic::kIccSgi0r}) {
    call->declare(write_only, &vgic::ignore_write);
  }
}

void vgic_component::irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  call->declare(gic_virt::kMaintenanceIntid, &vgic_component::handle_irq);
}

void vgic_component::handle_irq(const IrqCall& /*call*/) noexcept {
  // unload() parks the interface, so an idle core sees at most one interrupt latched before the park.
  if (const std::optional<VcpuSlot> resident = vgic::resident()) {
    static_cast<void>(
        vgic::reevaluate(*resident)); // harvests its EOIs, then tops the LRs up; UIE drops once the queue is empty
  }
}

} // namespace nova
