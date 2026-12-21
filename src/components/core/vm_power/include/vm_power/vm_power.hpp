#pragma once

// VM power: cold start, warm reset, stop and vCPU power transitions. Each runs on the VM boot vCPU's owner
// core, serialized by that VM's claim word; reset and stop retire every live vCPU and drain the VM's DMA
// before memory is restored. core_vcpu keeps the per-vCPU primitives, smp the cross-core transport.

#include "contracts/command.hpp"
#include "contracts/dma_fault.hpp"
#include "contracts/halt.hpp"
#include "contracts/phase.hpp"
#include "contracts/telemetry.hpp"
#include "contracts/vm_fault.hpp"
#include "nova/abi/guest.hpp"
#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::vm_power {

// How a VM-wide reset or stop request ended.
enum class LifecycleResult : std::uint8_t {
  kAccepted, // this request owns the VM's lifecycle now
  kBusy,     // another lifecycle owns the VM; nothing changed
  kOff,      // the VM is not running; nothing to do
};

// VM_START and CPU_ON; kAccepted is final for a target on this core and "queued" for one elsewhere.
enum class StartResult : std::uint8_t { kAccepted, kAlreadyOn, kOnPending, kDenied, kFailed };

[[nodiscard]] auto start(VmId vm) noexcept -> StartResult;
// Watchdog, DMA fault, SYSTEM_RESET, host command. A caller resident in `vm` retires; its exit switches.
[[nodiscard]] auto reset(VmId vm) noexcept -> LifecycleResult;
// SYSTEM_OFF and EXIT: the calling vCPU retires and never resumes; a lifecycle in flight ends as a stop.
void               stop_current(VcpuSlot self) noexcept;
[[nodiscard]] auto cpu_on(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> StartResult;
void               cpu_off(VcpuSlot self) noexcept; // the last vCPU out stops the VM
// Before MainLoop only: replace the seeded boot instance with a fresh one; 0 when refused.
[[nodiscard]] auto renew_preboot(VmId vm) noexcept -> std::uint64_t;
// Boot core, before MainLoop: attach VM 0's devices to the instance core_vcpu booted, then boot the VMs
// configured to start on their own.
void autostart() noexcept;

} // namespace nova::vm_power

namespace nova {

struct vm_power_component {
  // HVC_VM_START: x1 = a VM the caller's `manages` names.
  static void handle_hvc(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;
  // Warm-resets the VM a faulting vCPU belongs to; core_vcpu retires that vCPU after this returns.
  static void handle_vm_fault(VmFaultCall* call) noexcept;
  // Resets the owner of a quarantined stream; a generation check drops notices about an older instance.
  static void handle_dma_fault(DmaFaultCall* call) noexcept;
  // Host START, STOP and RESET.
  static void commands(CommandCall* call) noexcept;
  static void telemetry(TelemetryCall* call) noexcept;
  // A claimed VM may have every vCPU off while its restart is still coming.
  static void veto_halt(HaltCall* call) noexcept;

  constexpr static auto AUTOSTART = flow::action<"vm_power_autostart">([]() noexcept { vm_power::autostart(); });

  // Wait for every core and telemetry before booting VMs or attaching VM 0's devices.
  constexpr static auto config = cib::config(cib::extend<cib::RuntimeStart>(boot::kObservable >> *AUTOSTART),
                                             cib::extend<HvcRouteService>(&vm_power_component::hvc_routes),
                                             cib::extend<VmFaultService>(&vm_power_component::handle_vm_fault),
                                             cib::extend<DmaFaultService>(&vm_power_component::handle_dma_fault),
                                             cib::extend<CommandService>(&vm_power_component::commands),
                                             cib::extend<TelemetryService>(&vm_power_component::telemetry),
                                             cib::extend<HaltVetoService>(&vm_power_component::veto_halt));
};

} // namespace nova
