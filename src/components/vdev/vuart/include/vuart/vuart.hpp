#pragma once

// Emulated PL011: emulates the frame IPA for VMs carrying UartKind::kVuart, drains guest TX into
// console_mux, and routes host RX by input focus into the VM's FIFO, posting the SPI on a MIS edge.
// RX injection and guest MMIO run on different cores, so one lock per VM serializes the model.

#include "contracts/telemetry.hpp"
#include "contracts/vm_reset.hpp"
#include "core_gic/core_gic.hpp"
#include "trap_handler/mmio.hpp"

#include <cib/top.hpp>
#include <flow/flow.hpp>

namespace nova::vuart {

// Physical bring-up: unmask the console RX interrupt and route the
// UART SPI to the primary core (the single input consumer).
void init() noexcept;

} // namespace nova::vuart

namespace nova {

struct vuart_component {
  // The PL011 frame; refused for a VM that carries no vuart.
  static auto handle_mmio(MmioCall& call) noexcept -> Emulation;
  static void mmio_routes(RouteCall<MmioRoutes>* call) noexcept;

  // The physical UART SPI: drain RX, route by focus, inject.
  static void handle_irq(const IrqCall& call) noexcept;
  static void irq_routes(RouteCall<IrqRoutes>* call) noexcept;

  // Drops the VM's UART model (RX FIFO, IMSC) so a new instance never inherits its bytes or masks.
  static void on_vm_reset(VmResetCall* call) noexcept;

  // enable_spi programs the distributor, so the physical GIC bring-up must have run first — the project
  // nexus orders it.
  constexpr static auto INIT = flow::action<"vuart_init">([]() noexcept { vuart::init(); });

  // What this component offers the S layer.
  static void telemetry(TelemetryCall* call) noexcept;

  constexpr static auto config =
      cib::config(cib::extend<cib::RuntimeStart>(*INIT), cib::extend<MmioRouteService>(&vuart_component::mmio_routes),
                  cib::extend<IrqRouteService>(&vuart_component::irq_routes),
                  cib::extend<VmResetService>(&vuart_component::on_vm_reset),
                  cib::extend<TelemetryService>(&vuart_component::telemetry));
};

} // namespace nova
