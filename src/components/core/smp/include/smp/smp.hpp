#pragma once

// Secondary-core bring-up over the firmware PSCI SMC conduit, and the cross-core call path: lifecycle
// work naming a foreign vCPU is queued into its owner core's mailbox, announced with a physical SGI and
// run in that core's IRQ drain; vIRQ posts are vGIC state and only their wake crosses here. Bring-up
// runs last in RuntimeStart, after all shared state is ready.

#include "core_gic/core_gic.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "smp/dma_quiesce.hpp"
#include "telemetry/telemetry.hpp"
#include "trap_handler/command.hpp"
#include "trap_handler/dma_fault.hpp"
#include "trap_handler/hvc.hpp"
#include "vgic/vgic.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::smp {

using VmOwnerCall = void (*)(VmId vm) noexcept;

// Power on every secondary core and wait (bounded) for each to report
// online. A core that fails to start is logged and skipped — the
// system continues on the cores it has.
void start_secondaries() noexcept;

// Affinity-routed variants of the core_vcpu operations: executed
// directly when the target belongs to this core, delegated through
// the owning core's mailbox otherwise. A delegated result means
// "accepted", not "completed" — the owner may still reject it.
[[nodiscard]] auto start_vm(VmId vm) noexcept -> bool;
// Returns a PSCI status code (nova/abi/psci.h) so the emulated
// CPU_ON can hand it straight back to the guest.
[[nodiscard]] auto cpu_on(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> std::int32_t;

// Run `fn(vm)` on the boot vCPU's affinity core: here when it is this core, otherwise through its
// mailbox. A caller keeps at most one call queued per VM; the callee reads the state it acts on.
[[nodiscard]] auto invoke_vm_owner(VmId vm, VmOwnerCall fn) noexcept -> bool;

// How a VM-wide reset or stop request ended.
enum class LifecycleResult : std::uint8_t {
  kAccepted, // this request owns the VM's lifecycle now
  kBusy,     // another lifecycle owns the VM; nothing changed
  kOff,      // the VM is not running; nothing to do
  kRefused,  // the coordinator could not take it now; nothing changed
};

// VM-wide power operations route through the boot owner and share one quiesce protocol: DMA is drained
// and detached before a reset restores memory, and the new generation is attached before vcpu 0 becomes
// runnable (DmaQuiesceService, exported here, subscribed by a device stack if one is composed). Host
// commands, watchdog, DMA fault, SYSTEM_RESET: a caller resident in `vm` retires and its trap exit switches.
[[nodiscard]] auto reset_vm(VmId vm) noexcept -> LifecycleResult;
[[nodiscard]] auto stop_vm(VmId vm) noexcept -> LifecycleResult;
// SYSTEM_OFF and EXIT: the calling vCPU retires first and never resumes; a lifecycle already in flight
// concludes as a stop.
void stop_current(VcpuSlot self) noexcept;
void cpu_off(VcpuSlot slot) noexcept;

} // namespace nova::smp

namespace nova {

struct smp_component {
  // Claims HVC_VM_START (affinity-routed).
  static void handle_hvc(HvcCall* call) noexcept;

  // Recovers a VM whose faulting vCPU core_vcpu already retired: a bounded warm reset, while unrelated
  // VMs keep running.
  static void handle_vm_fault(VmFaultCall* call) noexcept;

  // Routes an isolated DMA fault to the VM owner. A generation check
  // prevents delayed notices from resetting a newer VM instance.
  static void handle_dma_fault(DmaFaultCall* call) noexcept;

  // Claims the cross-call SGI: executes queued foreign requests.
  static void handle_irq(IrqCall* call) noexcept;

  // Remote half of the reevaluate fan-out: marks the slot dirty on its owner core and kicks it once
  // per batch (core_vcpu refills targets on this core).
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
      cib::extend<HvcService>(&smp_component::handle_hvc), cib::extend<VmFaultService>(&smp_component::handle_vm_fault),
      cib::extend<DmaFaultService>(&smp_component::handle_dma_fault),
      cib::extend<IrqService>(&smp_component::handle_irq),
      cib::extend<VirqReevaluateService>(&smp_component::handle_virq_reevaluate),
      cib::extend<CommandService>(&smp_component::commands), cib::extend<TelemetryService>(&smp_component::telemetry));
};

} // namespace nova
