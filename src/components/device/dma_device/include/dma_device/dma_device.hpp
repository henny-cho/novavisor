#pragma once

#include "contracts/dma_quiesce.hpp"
#include "contracts/telemetry.hpp"
#include "core_gic/core_gic.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "nova/abi/guest.hpp"
#include "smmu/smmu.hpp"
#include "vgic/vgic.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::dma_device {

// The protocol's own result type: this side fills it in, VM power reads
// it, and there is one definition.
using QuiesceResult = DmaQuiesceResult;

void init() noexcept;

// quiesce() and resume_vm() are lifecycle steps, run on the VM's boot core one at a time, and have nothing to do
// for a VM that owns no device; start_dma() runs on the caller's core, whichever it is.

// Stop new requests, drain the device, then block its SMMU streams; kPending asks to be called again.
[[nodiscard]] auto quiesce(VmId vm) noexcept -> QuiesceResult;

// What the boot check attaches under, before any VM has run: no claim epoch reaches it.
inline constexpr std::uint64_t kProbeInstance = ~std::uint64_t{0};

// Install the new Stage-2 context before allowing device requests.
[[nodiscard]] auto resume_vm(VmId vm, std::uint64_t instance) noexcept -> bool;
[[nodiscard]] auto start_dma(VmId vm, std::uint64_t source, std::uint64_t destination, std::uint64_t count,
                             bool to_ram) noexcept -> bool;

} // namespace nova::dma_device

namespace nova {

struct dma_device_component {
  static void handle_irq(const IrqCall& call) noexcept;
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept;
  static void handle_virtual_eoi(const VirtualEoiCall* call) noexcept;

  constexpr static auto INIT = flow::action<"dma_device_init">([]() noexcept { dma_device::init(); });

  // Serves the DMA half of VM power. Subscribing rather than being
  // called means a composition without this component simply has no
  // DMA to drain, instead of no VM power at all.
  static void handle_quiesce(DmaQuiesceCall* call) noexcept;

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  // A device is configured only behind live SMMU isolation, and routes its SPI to the owner's boot core.
  constexpr static auto config =
      cib::config(cib::extend<cib::RuntimeInit>((smmu_component::INIT && core_vcpu_component::INIT) >> *INIT),
                  cib::extend<IrqRouteService>(&dma_device_component::irq_routes),
                  cib::extend<VirtualEoiService>(&dma_device_component::handle_virtual_eoi),
                  cib::extend<DmaQuiesceService>(&dma_device_component::handle_quiesce),
                  cib::extend<TelemetryService>(&dma_device_component::telemetry));
};

} // namespace nova
