#pragma once

// Virtual GICv3: emulates the GICD/GICR frames (unmapped in Stage 2), owns every vCPU's virtual
// interrupt state, and multiplexes pending vIRQs onto the list registers (overflow arms the
// underflow maintenance IRQ). core_vcpu drives residency and funnels its posts here.

#include "contracts/command.hpp"
#include "contracts/phase.hpp"
#include "contracts/telemetry.hpp"
#include "contracts/vm_reset.hpp"
#include "core_gic/core_gic.hpp"
#include "nova/abi/guest.hpp"
#include "trap_handler/mmio.hpp"
#include "trap_handler/sysreg.hpp"
#include "vgic/vgic_delivery.hpp"

#include <cib/top.hpp>
#include <cstddef>
#include <cstdint>
#include <flow/flow.hpp>
#include <optional>

namespace nova::vgic {

// Boot core, once: discovers the implemented LR count and the VMCR reset value cpu_reset() seeds from.
void init() noexcept;

// Every core on itself, after init(): parks its banked ICH_* interface and enables the maintenance PPI.
void init_cpu() noexcept;

// Reset one VCPU's virtual interrupt state to boot values (seed time).
void cpu_reset(VcpuSlot index) noexcept;

// The vCPU whose state this core's virtual CPU interface holds; empty while the core idles.
[[nodiscard]] auto resident() noexcept -> std::optional<VcpuSlot>;
// Load `slot`'s banked state into this core's parked interface and make it resident.
void load(VcpuSlot slot) noexcept;
// Bank the resident's state and park the interface (ICH_HCR_EL2 = 0, the rest zeroed): an idle core
// raises no maintenance interrupt. No-op when nothing is loaded.
void unload() noexcept;
// The vCPU is off: leave the interface if it is resident, and hand the SPIs it holds, acknowledged or not, back to the
// VM.
void retire(VcpuSlot slot) noexcept;

// Outcome of a virtual interrupt post. kTargetOff: the vCPU a private INTID names is powered off;
// kConflict: the SPI is bound to another physical source.
enum class PostResult : std::uint8_t { kPosted, kTargetOff, kInvalid, kConflict };

// Pend a private INTID (SGI/PPI) on `slot` from any core. One not pending yet asks the slot's owner, through the
// reevaluate fan-out, to refill and wake it. kInvalid beyond the private range.
[[nodiscard]] auto post_private(VcpuSlot slot, std::uint32_t vintid) noexcept -> PostResult;

// Pend an SPI in `vm`'s distributor bank from any core. The current route (GICD_IROUTER Aff0) is read with the pending
// update, and one not pending yet asks that target's owner as above. kInvalid outside the advertised SPI range.
[[nodiscard]] auto post_spi(VmId vm, std::uint32_t vintid) noexcept -> PostResult;

// post_spi for a hardware-backed SPI: the guest's EOI comes back through VirtualEoiService with the physical
// INTID behind it. While it still waits for a list register, another source's post is kConflict.
[[nodiscard]] auto post_spi_tracked(VmId vm, std::uint32_t vintid, std::uint32_t physical_intid) noexcept -> PostResult;

// Refill one owner-local target after a register-state change and report whether it now has a vIRQ the
// hardware would signal: the wfi wake predicate, so a pending but disabled INTID keeps it asleep.
[[nodiscard]] auto reevaluate(VcpuSlot index) noexcept -> bool;

} // namespace nova::vgic

namespace nova {

struct VirtualEoiCall {
  VcpuSlot  slot;
  vgic::Eoi eoi{};
};

struct VirtualEoiService : public callback::service<const VirtualEoiCall*> {};

// A vCPU's deliverable set may have changed and its LRs need refilling. Wired at compile time, so a
// post is never dropped in a pre-installation window: core_vcpu refills a target on this core, smp
// marks a foreign owner dirty and kicks it.
struct VirqReevaluateCall {
  VcpuSlot slot;
};

struct VirqReevaluateService : public callback::service<VirqReevaluateCall*> {};

struct vgic_component {
  // The GICD and GICR frame IPAs; an offset the model does not know is RAZ/WI.
  static void mmio_routes(RouteCall<MmioRoutes>* call) noexcept;

  // The maintenance PPI: refills the resident vCPU's LRs.
  static void handle_irq(const IrqCall& call) noexcept;
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept;

  // The trapped ICC "common" registers (ICH_HCR.TC): PMR is virtualized through the live ICH_VMCR.VPMR,
  // CTLR/RPR read fixed idle values, DIR and the other generators are WI, and an ICC_SGI1R write pends the
  // SGI on each sibling it names.
  static void sysreg_routes(RouteCall<SysregRoutes>* call) noexcept;

  // SPI state is VM-global, so per-vCPU cpu_reset cannot drop it: a new instance starts from boot values.
  static void on_vm_reset(VmResetCall* call) noexcept;

  // The host command that injects a virtual SPI.
  static void commands(CommandCall* call) noexcept;

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  constexpr static auto INIT    = flow::action<"vgic_init">([]() noexcept { vgic::init(); });
  constexpr static auto PER_CPU = flow::action<"vgic_per_cpu">([]() noexcept { vgic::init_cpu(); });

  constexpr static auto config = cib::config(
      cib::exports<VirtualEoiService, VirqReevaluateService>, cib::extend<cib::RuntimeInit>(*INIT),
      cib::extend<PerCpuInit>(*PER_CPU), cib::extend<MmioRouteService>(&vgic_component::mmio_routes),
      cib::extend<SysregRouteService>(&vgic_component::sysreg_routes),
      cib::extend<IrqRouteService>(&vgic_component::irq_routes),
      cib::extend<VmResetService>(&vgic_component::on_vm_reset), cib::extend<CommandService>(&vgic_component::commands),
      cib::extend<TelemetryService>(&vgic_component::telemetry));
};

} // namespace nova
