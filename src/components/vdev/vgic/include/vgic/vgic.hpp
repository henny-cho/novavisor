#pragma once

// Virtual GICv3: emulates the GICD/GICR frames (unmapped in Stage 2), owns every vCPU's virtual
// interrupt state, and multiplexes pending vIRQs onto the list registers (overflow arms the
// underflow maintenance IRQ). core_vcpu drives residency and funnels its posts here.

#include "core_gic/core_gic.hpp"
#include "nova/abi/guest.hpp"
#include "telemetry/telemetry.hpp"
#include "trap_handler/mmio.hpp"
#include "trap_handler/sysreg.hpp"
#include "vgic/vgic_delivery.hpp"

#include <cib/top.hpp>
#include <cstddef>
#include <cstdint>
#include <flow/flow.hpp>
#include <optional>

namespace nova::vgic {

// Cold boot (primary): discovers the implemented LR count, seeds every bank, then brings up this core.
void init() noexcept;

// Per-core half only — ICH_* and the maintenance PPI are banked per
// PE. Secondaries run this on themselves (smp bring-up).
void init_cpu() noexcept;

// Reset one VCPU's virtual interrupt state to boot values (seed time).
void cpu_reset(VcpuSlot index) noexcept;

// The vCPU whose state this core's virtual CPU interface holds; empty while the core idles.
[[nodiscard]] auto resident() noexcept -> std::optional<VcpuSlot>;
// resident() inside a guest trap, which only a loaded vCPU can raise; panics on an idle core.
[[nodiscard]] auto trapping() noexcept -> VcpuSlot;
// Load `slot`'s banked state into this core's parked interface and make it resident.
void load(VcpuSlot slot) noexcept;
// Bank the resident's state and park the interface (ICH_HCR_EL2 = 0, LRs zeroed): an idle core
// raises no maintenance interrupt. No-op when nothing is loaded.
void unload() noexcept;

// Mark a private INTID (SGI/PPI) pending in `index`'s redistributor
// and deliver what fits into its list registers. Runs on the owning
// core (core_vcpu routes). False beyond the private range.
[[nodiscard]] auto post_private(VcpuSlot index, std::uint32_t vintid) noexcept -> bool;

// Mark an SPI pending in `vm`'s distributor bank. The current route
// (GICD_IROUTER Aff0) is read atomically with the pending update, then
// that owner is notified through the reevaluate fan-out — callable
// from any core; injectors need no route pre-lookup. False outside the
// advertised SPI range.
[[nodiscard]] auto post_spi(VmId vm, std::uint32_t vintid) noexcept -> bool;

// The virtual INTIDs post_spi accepts, inclusive. The model advertises
// this range in GICD_TYPER, so it is what a guest driver sizes itself
// to and what an injector may offer.
struct SpiBand {
  std::uint32_t lo = 0;
  std::uint32_t hi = 0;
};

[[nodiscard]] auto spi_band() noexcept -> SpiBand;

// post_spi for a hardware-backed SPI: binds an EoI token (physical
// INTID + device generation) so the guest's EOI can be forwarded to
// the right device incarnation. A live token makes a re-post
// idempotent for the same source and rejects a conflicting one.
[[nodiscard]] auto post_spi_tracked(VmId vm, std::uint32_t vintid, std::uint32_t physical_intid,
                                    std::uint64_t generation) noexcept -> bool;

// Refill one owner-local target after a register-state change and
// report whether it now has a deliverable interrupt.
[[nodiscard]] auto reevaluate(VcpuSlot index) noexcept -> bool;

// Reset a VM's distributor bank (SPI state) to boot values — the VM
// warm-reset path pairs this with per-vCPU cpu_reset.
void vm_reset(VmId vm) noexcept;

// True when the VCPU has a virtual interrupt that would be signaled to
// it: software-pending and enabled, or already pending in an LR shadow.
// This is the wfi wake-up predicate — a disabled pending INTID keeps
// the VCPU asleep, matching what the hardware GIC would (not) signal.
[[nodiscard]] auto has_deliverable(VcpuSlot index) noexcept -> bool;

} // namespace nova::vgic

namespace nova {

struct VirtualEoiCall {
  VcpuSlot       slot;
  std::uint32_t  virtual_intid = 0;
  vgic::EoiToken token{};
  bool           handled = false;
};

struct VirtualEoiService : public callback::service<VirtualEoiCall*> {};

// A vCPU's deliverable set may have changed and its LRs need refilling.
// Wired at compile time rather than through a runtime hook, so a posted
// vIRQ can never be dropped in a pre-installation window. With no
// subscriber (the minimal profile) the dispatch is a no-op — the vCPU
// refills on its next switch-in.
struct VirqReevaluateCall {
  VcpuSlot slot;
};

struct VirqReevaluateService : public callback::service<VirqReevaluateCall*> {};

struct vgic_component {
  // Claims the GICD/GICR frame IPAs.
  static void handle_mmio(MmioCall* call) noexcept;

  // Claims the maintenance PPI: refills the resident VCPU's LRs.
  static void handle_irq(IrqCall* call) noexcept;

  // Claims the trapped ICC "common" registers (ICH_HCR.TC catches
  // more than the SGI generators): PMR is virtualized through the
  // live ICH_VMCR.VPMR; CTLR/RPR read fixed idle values; DIR and the
  // Group 0 generators are WI. ICC_SGI1R itself belongs to smp.
  static void handle_sysreg(SysregCall* call) noexcept;

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  constexpr static auto INIT = flow::action<"vgic_init">([]() noexcept { vgic::init(); });

  constexpr static auto config = cib::config(
      cib::exports<VirtualEoiService, VirqReevaluateService>, cib::extend<cib::RuntimeStart>(*INIT),
      cib::extend<MmioService>(&vgic_component::handle_mmio), cib::extend<IrqService>(&vgic_component::handle_irq),
      cib::extend<SysregService>(&vgic_component::handle_sysreg),
      cib::extend<TelemetryService>(&vgic_component::telemetry));
};

} // namespace nova
