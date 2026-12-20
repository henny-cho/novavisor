#pragma once

#include "contracts/dma_quiesce.hpp"
#include "contracts/telemetry.hpp"
#include "core_gic/core_gic.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "nova/abi/dma.hpp"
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

// Stop new requests, drain the device, then block its SMMU streams.
// VMs without an assigned board device are unaffected.
[[nodiscard]] auto begin_quiesce(VmId vm) noexcept -> QuiesceResult;
[[nodiscard]] auto poll_quiesce(VmId vm) noexcept -> QuiesceResult;

// Install the new Stage-2 context before allowing device requests.
[[nodiscard]] auto resume_vm(VmId vm, std::uint64_t generation) noexcept -> bool;
[[nodiscard]] auto can_start(VmId vm) noexcept -> bool;
[[nodiscard]] auto is_active(VmId vm, std::uint64_t generation) noexcept -> bool;
[[nodiscard]] auto start_dma(dma::DeviceId device_id, VmId vm, std::uint64_t generation, std::uint64_t source,
                             std::uint64_t destination, std::uint64_t count, bool to_ram) noexcept -> bool;

} // namespace nova::dma_device

namespace nova {

struct dma_device_component {
  static void handle_irq(const IrqCall& call) noexcept;
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept;
  static void handle_virtual_eoi(VirtualEoiCall* call) noexcept;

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
