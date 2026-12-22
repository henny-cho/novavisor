#pragma once

#include "dma_device/dma_device.hpp"
#include "guest_image/guest_image.hpp"
#include "nova/abi/guest.hpp"
#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>

namespace nova::dma_probe {

void               run() noexcept;
[[nodiscard]] auto inject_runtime_fault(VmId vm, std::uint64_t generation) noexcept -> bool;

} // namespace nova::dma_probe

namespace nova {

struct dma_probe_component {
  constexpr static auto INIT = flow::action<"dma_probe">([]() noexcept { dma_probe::run(); });

  // HVC_DMA_FAULT_INJECT: the caller's own VM, at its current generation.
  static void handle_hvc(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  // Drives the configured device against its owner VM's image, which guest_image loads.
  constexpr static auto config =
      cib::config(cib::extend<cib::RuntimeInit>((dma_device_component::INIT && guest_image_component::INIT) >> *INIT),
                  cib::extend<HvcRouteService>(&dma_probe_component::hvc_routes));
};

} // namespace nova
