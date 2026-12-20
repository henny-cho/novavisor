// vGICv3 glue: register semantics live in the pure model; this file routes MMIO traps, keeps
// residency, and mirrors model state to the hardware virtual CPU interface.

#include "vgic/vgic.hpp"

#include "console_mux/console_mux.hpp"
#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/gic_virt.hpp"
#include "hal/per_cpu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/arch/esr.hpp"
#include "nova/arch/gicv3/vtr.hpp"
#include "nova/sync.hpp"
#include "vgic/vgic_delivery.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nova::vgic {
namespace {

// Hardware registers that carry live guest state while resident. The
// VMCR reset value is runtime-derived from ICH_VTR (binary-point
// minimums); init() seeds every bank and cpu_reset() re-seeds one.
struct HwBank {
  std::uint64_t vmcr = 0;
  std::uint64_t hcr  = gic_virt::kIchHcrBase;
};

// Emulated GIC frames. The guest-platform contract fixes these IPAs
// (independent of where the board's physical GIC sits); Stage 2 leaves
// them unmapped on purpose so accesses trap into handle_mmio.
inline constexpr std::uint64_t kGicdIpaBase = NOVA_GICD_IPA_BASE;
inline constexpr std::uint64_t kGicrIpaBase = NOVA_GICR_IPA_BASE;

// Per-vCPU state (flat slot-indexed): the redistributor model is VM-locked and posted to from any core,
// the LR shadow and HwBank are touched only by the owning core; residency is per core (ICH_* is banked).
DomainArray<VcpuSlot, CpuState> g_cpu;
DomainArray<VcpuSlot, HwBank>   g_hw;
// Written only by load()/unload() on the owning core: the record cannot disagree with the hardware.
PerCpu<std::optional<VcpuSlot>> g_resident;
std::size_t                     g_lr_count   = 0;
std::uint64_t                   g_vtr        = 0; // cached ICH_VTR_EL2 (boot-immutable)
std::uint64_t                   g_vmcr_reset = 0; // vmcr_reset(g_vtr)

// One distributor view per VM — the SPI banks are VM-global state
// (enable/pending/route shared by the VM's vCPUs). Two cores' guests
// can MMIO their views concurrently and an SPI post can race a sibling
// vCPU's MMIO — a per-VM lock serializes that VM's distributor and
// redistributor register-file RMWs (MMIO write, post, refill). No path
// touches two VMs' banks, so one VM's MMIO burst never stalls another.
DomainArray<VmId, DistState>                      g_dist;
DomainArray<VmId, std::array<EoiToken, kNumSpis>> g_spi_tokens;
DomainArray<VmId, sync::SpinLock>                 g_vm_lock;

// Announce that `slot`'s deliverable set changed. Subscribers route the
// refill to the slot's owning core; with none composed this is a no-op.
void request_reevaluate(VcpuSlot slot) noexcept {
  VirqReevaluateCall call{.slot = slot};
  cib::service<VirqReevaluateService>(&call);
}

// Refresh a resident vCPU's LR shadow from the live hardware registers
// — the guest retires entries as it runs, so the hardware is the truth
// while resident. Mutates the shadow; a no-op for non-resident vCPUs.
void sync_resident_lrs(VcpuSlot index) noexcept {
  if (g_resident.local() != index) {
    return;
  }
  CpuState& cpu = g_cpu[index];
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    cpu.lr[i] = gic_virt::read_lr(i);
  }
  cpu.synced_at = telemetry::last_turn();
}

// Push deliverable pending INTIDs of one VCPU into its list registers.
// For the resident VCPU the hardware LRs are the live truth: sync them
// into the shadow first, refill, and write everything back. Overflow
// arms the underflow maintenance IRQ so draining LRs pull the queue.
void flush(VcpuSlot index) noexcept {
  CpuState&  cpu      = g_cpu[index];
  const bool resident = g_resident.local() == index;

  sync_resident_lrs(index);

  // The delivery model stays pure, so the injection is observed here
  // instead: the shadow this function already reads is diffed across
  // the refill, and a slot that newly holds an interrupt is the hop.
  std::array<std::uint64_t, kMaxLrs> before{};
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    before[i] = cpu.lr[i];
  }

  bool overflow = false;
  {
    const VmId  vm = vm_of(index);
    sync::Guard guard{g_vm_lock[vm]}; // refill claims `pending` bits — races sibling-frame MMIO
    overflow = refill(cpu, g_lr_count, &g_dist[vm], static_cast<std::uint32_t>(vcpu_of(index)),
                      guest_table()[vm.raw()].vcpus, &g_spi_tokens[vm]);
  }
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    if (cpu.lr[i] != before[i] && (cpu.lr[i] & kLrStatePending) != 0U) {
      // The generation says whether a physical interrupt is behind this
      // one: refill moves the token here, so its presence is the answer.
      trace_emit(NOVA_TRACE_EV_VGIC_INJECT, static_cast<std::uint32_t>(index.raw()),
                 lr_vintid(cpu.lr[i]) | (static_cast<std::uint64_t>(i) << NOVA_TRACE_PAIR_SHIFT),
                 cpu.lr_token[i].generation);
    }
  }
  const std::uint64_t hcr = gic_virt::kIchHcrBase | (overflow ? gic_virt::kIchHcrUie : 0U);

  if (resident) {
    for (std::size_t i = 0; i < g_lr_count; ++i) {
      gic_virt::write_lr(i, cpu.lr[i]);
    }
    gic_virt::write_hcr(hcr);
  } else {
    g_hw[index].hcr = hcr;
  }
}

// Only the resident's EOIs are in the hardware, so only the resident is passed here.
void drain_eois(VcpuSlot index) noexcept {
  const std::uint64_t eisr = gic_virt::read_eisr();
  if (eisr == 0U) {
    return;
  }

  // The hardware is the truth for the EoI'd slots: pull them into the
  // shadow before the model consumes their tokens, then mirror the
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
  for (std::size_t i = 0; i < harvest.count; ++i) {
    trace_emit(NOVA_TRACE_EV_VGIC_EOI, static_cast<std::uint32_t>(index.raw()),
               harvest.tokens[i].virtual_intid |
                   (static_cast<std::uint64_t>(harvest.tokens[i].physical_intid) << NOVA_TRACE_PAIR_SHIFT),
               harvest.tokens[i].generation);
    VirtualEoiCall call{
        .slot          = index,
        .virtual_intid = harvest.tokens[i].virtual_intid,
        .token         = harvest.tokens[i],
    };
    cib::service<VirtualEoiService>(&call);
  }
}

// The wfi wake predicate: a pending vIRQ enabled for this vCPU, or one already pending in an LR. A pending
// LR answers without the distributor lock, so the shadow is judged first.
auto has_deliverable(VcpuSlot index) noexcept -> bool {
  sync_resident_lrs(index);
  CpuState& cpu = g_cpu[index];
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    if ((cpu.lr[i] & kLrStatePending) != 0U) {
      return true;
    }
  }
  const VmId  vm = vm_of(index);
  sync::Guard guard{g_vm_lock[vm]};
  return deliverable(cpu.redist) != 0U ||
         spi_deliverable(g_dist[vm], static_cast<std::uint32_t>(vcpu_of(index)), guest_table()[vm.raw()].vcpus) != 0U;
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
}

void dist_mmio(MmioCall* call, std::uint64_t off) noexcept {
  const VmId  vm   = vm_of(call->self);
  DistState&  dist = g_dist[vm];
  WriteResult write{};
  bool        known = false;
  {
    sync::Guard guard{g_vm_lock[vm]}; // SPI banks race post/refill across cores
    if (call->write) {
      // SPIs holding a live EoI token must survive an ICPENDR1 clear;
      // the model enforces it, this glue only snapshots the token set
      // inside the same critical section.
      const std::uint32_t keep_pending = off == kGicdIcpendr1 ? pending_token_mask(g_spi_tokens[vm]) : 0U;
      write                            = dist_write(dist, off, call->size, call->value, keep_pending);
      known                            = write.known;
    } else {
      const MmioRead r = dist_read(dist, off, call->size);
      known            = r.known;
      call->value      = r.value;
    }
  }
  if (!known) {
    log_raz_wi(vm, "GICD", off);
    return;
  }
  // Fan reevaluation out only for writes that change deliverability or
  // routing — a Linux GICv3 probe issues ~100 cosmetic writes
  // (priority/config/group), each of which would otherwise cost every
  // vCPU of the VM a refill or a physical cross-core SGI. Fan out after
  // dropping the model lock; the SMP hook coalesces remote owner work
  // and local targets refill immediately.
  if (write.delivery) {
    for (std::size_t v = 0; const auto target = vcpu_slot(vm, v); ++v) {
      request_reevaluate(*target);
    }
  }
}

// The decoded frame is the vCPU index within the ACCESSING guest's VM;
// unmapped frames complete RAZ/WI (the guest's TYPER walk stops at Last
// and never reaches them).
void redist_mmio(MmioCall* call, std::uint64_t off) noexcept {
  const VmId                    vm    = vm_of(call->self);
  const RedistFrameRef          frame = decode_redist_frame(off, guest_table()[vm.raw()].vcpus);
  const std::optional<VcpuSlot> slot  = frame.valid ? vcpu_slot(vm, frame.vcpu) : std::nullopt;
  if (!slot) {
    if (!call->write) {
      call->value = 0;
    }
    log_raz_wi(vm, "GICR", off);
    return;
  }
  CpuState&           cpu    = g_cpu[*slot];
  const std::uint64_t in_off = frame.offset;

  if (call->write) {
    WriteResult write{};
    {
      sync::Guard guard{g_vm_lock[vm]}; // sibling frames are cross-core writable
      write = redist_write(cpu.redist, in_off, call->size, call->value);
    }
    if (!write.known) {
      log_raz_wi(vm, "GICR", off);
      return;
    }
    if (write.delivery) {
      request_reevaluate(*slot);
    }
    return;
  }
  MmioRead r;
  {
    sync::Guard guard{g_vm_lock[vm]}; // sibling frames are cross-core writable
    r = redist_read(cpu.redist, in_off, call->size, frame.id);
  }
  if (!r.known) {
    log_raz_wi(vm, "GICR", off);
  }
  call->value = r.value;
}

// A trapped ICC_SGI1R write pends the SGI on each sibling it names; an off target keeps a bit its next seed
// clears.
void post_sgi(VcpuSlot self, std::uint64_t value) noexcept {
  const VmId          vm      = vm_of(self);
  const std::uint32_t intid   = sgi1r_intid(value);
  std::uint32_t       targets = sgi1r_targets(value, vcpu_of(self), guest_table()[vm.raw()].vcpus);
  for (std::size_t v = 0; targets != 0U; ++v, targets >>= 1U) {
    if ((targets & 1U) == 0U) {
      continue;
    }
    if (const std::optional<VcpuSlot> target = vcpu_slot(vm, v)) {
      static_cast<void>(post_private(*target, intid)); // an SGI INTID is always private: nothing to report
    }
  }
}

} // namespace

void init_cpu() noexcept {
  park(); // ICH_* is banked per core and its LR reset state is UNKNOWN; load() brings VMCR and HCR
  gic::enable_ppi(gic_virt::kMaintenanceIntid);
}

void init() noexcept {
  g_vtr        = gic_virt::vtr(); // boot-immutable (homogeneous cores)
  g_vmcr_reset = arch::gicv3::vmcr_reset(g_vtr);
  // The LR count is a hardware-derived array index: clamp it to the
  // shadow size instead of trusting the 5-bit field's full range.
  g_lr_count = std::min(gic_virt::lr_count(), kMaxLrs);
  for (std::size_t i = 0; const auto slot = VcpuSlot::from(i); ++i) {
    g_hw[*slot].vmcr = g_vmcr_reset;
  }
  init_cpu();
  console::line("vGIC: ", console::Dec{g_lr_count}, " list registers, GICD/GICR emulation active\n");
}

void cpu_reset(VcpuSlot index) noexcept {
  {
    sync::Guard guard{g_vm_lock[vm_of(index)]}; // a sibling can MMIO this redistributor frame
    g_cpu[index]           = CpuState{};
    g_cpu[index].synced_at = telemetry::last_turn(); // a reset shadow is this VCPU's state, now
  }
  g_hw[index] = HwBank{.vmcr = g_vmcr_reset, .hcr = gic_virt::kIchHcrBase};
}

auto resident() noexcept -> std::optional<VcpuSlot> {
  return g_resident.local();
}

void load(VcpuSlot slot) noexcept {
  flush(slot); // self-heal a notification that raced an off/on transition
  const CpuState& cpu = g_cpu[slot];
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    gic_virt::write_lr(i, cpu.lr[i]);
  }
  gic_virt::write_vmcr(g_hw[slot].vmcr);
  gic_virt::write_hcr(g_hw[slot].hcr);
  g_resident.local() = slot;
}

void unload() noexcept {
  std::optional<VcpuSlot>& resident = g_resident.local();
  if (!resident) {
    return;
  }
  const VcpuSlot slot = *resident;
  drain_eois(slot);
  CpuState& cpu = g_cpu[slot];
  for (std::size_t i = 0; i < g_lr_count; ++i) {
    cpu.lr[i] = gic_virt::read_lr(i);
  }
  cpu.synced_at   = telemetry::last_turn();
  g_hw[slot].vmcr = gic_virt::read_vmcr();
  g_hw[slot].hcr  = gic_virt::read_hcr();
  park();
  resident.reset();
}

auto post_private(VcpuSlot slot, std::uint32_t vintid) noexcept -> PostResult {
  {
    sync::Guard guard{g_vm_lock[vm_of(slot)]}; // every redistributor RMW holds this lock
    if (!pend_private(g_cpu[slot].redist, vintid)) {
      return PostResult::kInvalid;
    }
  }
  trace_emit(NOVA_TRACE_EV_VGIC_PRIVATE, static_cast<std::uint32_t>(slot.raw()), vintid);
  request_reevaluate(slot);
  return PostResult::kPosted;
}

auto spi_band() noexcept -> SpiBand {
  return {.lo = kNumPrivate, .hi = kMaxIntid - 1};
}

auto post_spi(VmId vm, std::uint32_t vintid) noexcept -> PostResult {
  std::optional<std::uint32_t> route;
  {
    // Pending and route in one critical section: an injector-side route snapshot could go stale against a
    // concurrent IROUTER write.
    sync::Guard guard{g_vm_lock[vm]};
    route = pend_spi(g_dist[vm], vintid, guest_table()[vm.raw()].vcpus);
  }
  if (!route) {
    return PostResult::kInvalid;
  }
  // No token: nothing physical is behind this one; only post_spi_tracked binds one.
  trace_emit(NOVA_TRACE_EV_VGIC_POST, static_cast<std::uint32_t>(vm.raw()), vintid);
  if (const std::optional<VcpuSlot> target = vcpu_slot(vm, *route)) {
    request_reevaluate(*target);
  }
  return PostResult::kPosted;
}

auto post_spi_tracked(VmId vm, std::uint32_t vintid, std::uint32_t physical_intid, std::uint64_t generation) noexcept
    -> PostResult {
  if (vintid < kNumPrivate || vintid >= kMaxIntid || generation == 0U) {
    return PostResult::kInvalid;
  }
  std::optional<std::uint32_t> route;
  {
    sync::Guard guard{g_vm_lock[vm]};
    EoiToken&   token = g_spi_tokens[vm][vintid - kNumPrivate];
    if (token.valid()) {
      return token.physical_intid == physical_intid && token.generation == generation ? PostResult::kPosted
                                                                                      : PostResult::kConflict;
    }
    token = {.virtual_intid = vintid, .physical_intid = physical_intid, .generation = generation};
    route = pend_spi(g_dist[vm], vintid, guest_table()[vm.raw()].vcpus);
  }
  // Both INTIDs in one word, physical in the high half: the binding is the whole content of this event.
  trace_emit(NOVA_TRACE_EV_VGIC_BIND, static_cast<std::uint32_t>(vm.raw()),
             vintid | (static_cast<std::uint64_t>(physical_intid) << NOVA_TRACE_PAIR_SHIFT), generation);
  if (const std::optional<VcpuSlot> target = route ? vcpu_slot(vm, *route) : std::nullopt) {
    request_reevaluate(*target);
  }
  return PostResult::kPosted;
}

auto reevaluate(VcpuSlot index) noexcept -> bool {
  flush(index);
  return has_deliverable(index);
}

} // namespace nova::vgic

namespace nova {

void vgic_component::on_vm_reset(VmResetCall* call) noexcept {
  sync::Guard guard{vgic::g_vm_lock[call->vm]};
  vgic::g_dist[call->vm]       = vgic::DistState{};
  vgic::g_spi_tokens[call->vm] = {};
}

// Injection state is the only route to it: the gdb stub's register set
// carries no ICH_*, so the EL2 shadow is all there is.
void vgic_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&vgic::g_cpu, sizeof vgic::g_cpu);
  call->declare(&vgic::g_spi_tokens, sizeof vgic::g_spi_tokens);
  call->declare(&vgic::g_dist, sizeof vgic::g_dist);
  call->declare(&vgic::g_resident, sizeof vgic::g_resident);
  call->declare(&vgic::g_lr_count, sizeof vgic::g_lr_count);
}

void vgic_component::handle_mmio(MmioCall* call) noexcept {
  if (call->ipa >= vgic::kGicdIpaBase && call->ipa < vgic::kGicdIpaBase + vgic::kGicdFrameSize) {
    call->handled = true;
    vgic::dist_mmio(call, call->ipa - vgic::kGicdIpaBase);
    return;
  }
  if (call->ipa >= vgic::kGicrIpaBase && call->ipa < vgic::kGicrIpaBase + kMaxVcpusPerVm * vgic::kGicrFrameSize) {
    call->handled = true;
    vgic::redist_mmio(call, call->ipa - vgic::kGicrIpaBase);
  }
}

// ICH_HCR.TC (set for vSGI routing) traps every ICC register common to
// Group 0 and Group 1, not just the SGI generators. The resident guest
// took the trap on its own core, so its VMCR is live in hardware.
void vgic_component::handle_sysreg(SysregCall* call) noexcept {
  const esr::SysregTrap& s = call->sysreg;
  if (s.op0 != 3 || s.op1 != 0) {
    return;
  }

  // ICC_PMR_EL1 (S3_0_C4_C6_0): the priority mask lives in
  // ICH_VMCR_EL2.VPMR [31:24] — emulate the ICV view the trap bypassed.
  if (s.crn == 4 && s.crm == 6 && s.op2 == 0) {
    call->handled                     = true;
    constexpr std::uint64_t kVpmrMask = 0xFFULL << 24U;
    const std::uint64_t     vmcr      = gic_virt::read_vmcr();
    if (s.write) {
      const std::uint64_t pmr = (s.rt == esr::kSrtZeroReg ? 0 : call->ctx->x[s.rt]) & 0xFFU;
      gic_virt::write_vmcr((vmcr & ~kVpmrMask) | (pmr << 24U));
    } else if (s.rt != esr::kSrtZeroReg) {
      call->ctx->x[s.rt] = (vmcr >> 24U) & 0xFFU;
    }
    return;
  }

  if (s.crn != 12 || s.crm != 11) {
    // ICC_CTLR_EL1: mirror the implemented PRIbits/IDbits from ICH_VTR
    // (EOImode/CBPR stay 0); nothing writable we honor. A zero answer
    // would tell the guest "one priority bit, 16-bit INTIDs".
    if (s.crn == 12 && s.crm == 12 && s.op2 == 4) {
      call->handled = true;
      if (!s.write && s.rt != esr::kSrtZeroReg) {
        call->ctx->x[s.rt] = arch::gicv3::icc_ctlr_view(vgic::g_vtr);
      }
    }
    return;
  }
  switch (s.op2) {
  case 1: // ICC_DIR_EL1 — deactivation is a NOP with EOImode 0
  case 6: // ICC_ASGI1R_EL1 — no other security state
  case 7: // ICC_SGI0R_EL1 — no Group 0 SGIs
    call->handled = true;
    return;
  case 3: // ICC_RPR_EL1 — idle priority (no active interrupt tracked)
    call->handled = true;
    if (!s.write && s.rt != esr::kSrtZeroReg) {
      call->ctx->x[s.rt] = 0xFF;
    }
    return;
  case 5: // ICC_SGI1R_EL1 is write-only; a read stays unclaimed and faults the guest
    if (s.write) {
      call->handled = true;
      vgic::post_sgi(call->self, s.rt == esr::kSrtZeroReg ? 0 : call->ctx->x[s.rt]);
    }
    return;
  default:
    return;
  }
}

void vgic_component::handle_irq(IrqCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->intid != gic_virt::kMaintenanceIntid) {
    return;
  }
  call->handled = true;
  // unload() parks the interface, so an idle core sees at most one interrupt latched before the park.
  if (const std::optional<VcpuSlot> resident = vgic::resident()) {
    vgic::drain_eois(*resident);
    vgic::flush(*resident); // underflow: top the LRs up; flush drops UIE once the queue is empty
  }
}

} // namespace nova
