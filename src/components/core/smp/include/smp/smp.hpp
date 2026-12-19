#pragma once

// Secondary-core bring-up over the firmware PSCI SMC conduit, and the cross-core call path: work
// naming a foreign vCPU is queued into its owner core's mailbox, announced with a physical SGI and
// run in that core's IRQ drain. Bring-up runs last in RuntimeStart, after all shared state is ready.

#include "core_gic/core_gic.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "smp/dma_quiesce.hpp"
#include "telemetry/telemetry.hpp"
#include "trap_handler/command.hpp"
#include "trap_handler/dma_fault.hpp"
#include "trap_handler/guest_fault.hpp"
#include "trap_handler/hvc.hpp"
#include "trap_handler/sysreg.hpp"
#include "vgic/vgic.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::smp {

using VmOwnerCall = void (*)(VmId vm, std::uint64_t a, std::uint64_t b, std::uint64_t c) noexcept;

// Power on every secondary core and wait (bounded) for each to report
// online. A core that fails to start is logged and skipped — the
// system continues on the cores it has.
void start_secondaries() noexcept;

// Affinity-routed variants of the core_vcpu operations: executed
// directly when the target belongs to this core, delegated through
// the owning core's mailbox otherwise. A delegated result means
// "accepted", not "completed" — the owner may still reject it.
[[nodiscard]] auto start_vm(VmId vm) noexcept -> bool;
[[nodiscard]] auto post_virq(VcpuSlot slot, std::uint32_t vintid) noexcept -> bool;
// Returns a PSCI status code (nova/abi/psci.h) so the emulated
// CPU_ON can hand it straight back to the guest.
[[nodiscard]] auto cpu_on(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> std::int32_t;

// Execute idempotent VM-level work on the boot vCPU's affinity core.
// Remote calls are accepted into the cross-call mailbox.
[[nodiscard]] auto invoke_vm_owner(VmId vm, VmOwnerCall fn, std::uint64_t a, std::uint64_t b, std::uint64_t c) noexcept
    -> bool;

// Coalesced owner-local vGIC refill/wake request. It uses a per-core
// dirty bitset rather than mailbox capacity because reevaluation is
// idempotent and state-derived.
void reevaluate_virq(VcpuSlot slot) noexcept;

// VM-wide power operations route through the boot owner and share one
// serialized quiesce protocol. DMA is drained and detached before a
// reset restores memory; the new generation is attached before vcpu 0
// becomes runnable — through DmaQuiesceService (smp/dma_quiesce.hpp),
// which this component exports and a device stack subscribes to, so
// VM power does not require one to exist.
//
// `live` is the frame to switch away from if the operation retires the
// caller's vCPU. Whether that switch happens now or after the current
// interrupt is not the caller's to say — core_gic answers it.
// stop and reset both report acceptance: false means the VM is already
// off or owned by a lifecycle already in flight.
[[nodiscard]] auto stop_vm(VmId vm, TrapContext* live) noexcept -> bool;
void               cpu_off(VcpuSlot slot, TrapContext* live) noexcept;
[[nodiscard]] auto reset_vm(VmId vm, TrapContext* live) noexcept -> bool;

} // namespace nova::smp

namespace nova {

struct smp_component {
  // Claims HVC_VM_START (affinity-routed).
  static void handle_hvc(HvcCall* call) noexcept;

  // Converts an unrecoverable guest exception into a bounded VM-wide
  // warm reset while unrelated VMs keep running.
  static void handle_guest_fault(GuestFaultCall* call) noexcept;

  // Routes an isolated DMA fault to the VM owner. A generation check
  // prevents delayed notices from resetting a newer VM instance.
  static void handle_dma_fault(DmaFaultCall* call) noexcept;

  // Claims the cross-call SGI: executes queued foreign requests.
  static void handle_irq(IrqCall* call) noexcept;

  // Claims trapped ICC_SGI1R_EL1 writes (ICH_HCR.TC): decodes the
  // guest's SGI targets and posts the vINTID to each sibling vCPU,
  // affinity-routed — the guest's own IPIs cross physical cores here.
  static void handle_sysreg(SysregCall* call) noexcept;

  // Routes a vgic reevaluation request to the slot's owning core. Wired
  // at compile time, so it is live before the first guest runs — no
  // window in which a posted vIRQ wake could be dropped.
  static void handle_virq_reevaluate(VirqReevaluateCall* call) noexcept;

  constexpr static auto INIT = flow::action<"smp_start_secondaries">([]() noexcept { smp::start_secondaries(); });

  // A secondary begins touching shared state (GIC frames, VM table,
  // timer queues) the moment CPU_ON lands, so this action must run
  // last in RuntimeStart. That constraint is expressed by the project
  // nexus, which owns the whole boot chain.
  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  // VM power, offered to the host. The same three functions the guest
  // reaches through PSCI and HVC_VM_START.
  static void commands(CommandCall* call) noexcept;

  constexpr static auto config = cib::config(
      cib::exports<DmaQuiesceService>, cib::extend<cib::RuntimeStart>(*INIT),
      cib::extend<HvcService>(&smp_component::handle_hvc),
      cib::extend<GuestFaultService>(&smp_component::handle_guest_fault),
      cib::extend<DmaFaultService>(&smp_component::handle_dma_fault),
      cib::extend<IrqService>(&smp_component::handle_irq), cib::extend<SysregService>(&smp_component::handle_sysreg),
      cib::extend<VirqReevaluateService>(&smp_component::handle_virq_reevaluate),
      cib::extend<CommandService>(&smp_component::commands), cib::extend<TelemetryService>(&smp_component::telemetry));
};

} // namespace nova
