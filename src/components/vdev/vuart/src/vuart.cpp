// PL011 emulation glue: MMIO decode into the pure model, TX into the
// console mux, host RX into the focused VM plus SPI injection on the
// MIS rising edge.

#include "vuart/vuart.hpp"

#include "console_mux/console_mux.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/sync.hpp"
#include "vgic/vgic.hpp"
#include "vuart/vuart_model.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace nova::vuart {
namespace {

inline constexpr std::uint32_t kUartSpi         = NOVA_VUART_SPI;
inline constexpr std::uint32_t kPhysicalUartSpi = console::kRxIntid;

// Per-VM UART state. RX injection (primary core) races guest MMIO
// (owner core) — a per-VM lock covers every model mutation.
DomainArray<VmId, UartState>      g_uart;
DomainArray<VmId, sync::SpinLock> g_lock;

// Deliver the RX level as a vIRQ edge: the vGIC resolves IROUTER with
// the pending update and its reevaluate fan-out reaches the routed
// vCPU's core — no route pre-lookup or mailbox hop here.
void post_rx(VmId vm) noexcept {
  static_cast<void>(vgic::post_spi(vm, kUartSpi)); // a fixed in-band SPI: never refused
}

// Push one host byte into a VM's RX FIFO; post on the mask-gated
// rising edge. A full FIFO drops the byte (hardware overrun shape).
void inject(VmId vm, std::uint8_t byte) noexcept {
  bool raise = false;
  {
    sync::Guard guard{g_lock[vm]};
    UartState&  u   = g_uart[vm];
    const bool  was = mis(u) != 0U;
    static_cast<void>(rx_push(u, byte));
    raise = !was && mis(u) != 0U;
  }
  if (raise) {
    post_rx(vm);
  }
}

void log_raz_wi(VmId vm, std::uint64_t off) noexcept {
  console_mux::guest_diag(vm, "vuart", "RAZ/WI offset 0x", console::Hex{off});
}

} // namespace

void init() noexcept {
  console::rx_irq_enable();
  if (gic::enable_spi(kPhysicalUartSpi, cpu::kBootCpu)) {
    console::line("vuart: PL011 emulation active, host RX -> focus VM\n");
  } else {
    console::line("vuart: PL011 emulation active, host RX unavailable: console SPI not routable\n");
  }
}

} // namespace nova::vuart

namespace nova {

// Each guest's PL011 as the model holds it: what it has buffered and
// what it has unmasked.
void vuart_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&vuart::g_uart, sizeof vuart::g_uart);
}

void vuart_component::mmio_routes(RouteCall<MmioRoutes>* call) noexcept {
  call->declare(NOVA_VUART_IPA_BASE, NOVA_VUART_IPA_BASE + vuart::kUartFrameSize - 1U, &vuart_component::handle_mmio);
}

auto vuart_component::handle_mmio(MmioCall& call) noexcept -> Emulation {
  const VcpuSlot slot = call.self;
  const VmId     vm   = vm_of(slot);
  if (guest_of(vm).uart != UartKind::kVuart) {
    return Emulation::kUnclaimed; // no device behind this frame for this VM
  }

  const std::uint64_t off   = call.ipa - NOVA_VUART_IPA_BASE;
  bool                known = false;
  bool                raise = false;
  vuart::WriteEffect  effect{};
  {
    sync::Guard       guard{vuart::g_lock[vm]};
    vuart::UartState& u = vuart::g_uart[vm];
    if (call.write) {
      const bool was = vuart::mis(u) != 0U;
      effect         = vuart::reg_write(u, off, call.value);
      known          = effect.known;
      raise          = !was && vuart::mis(u) != 0U; // IMSC unmasking a waiting level
    } else {
      const std::optional<std::uint64_t> read = vuart::reg_read(u, off);
      known                                   = read.has_value();
      call.value                              = read.value_or(0);
    }
  }
  if (!known) {
    vuart::log_raz_wi(vm, off);
    return Emulation::kDone;
  }
  if (effect.tx) {
    console_mux::guest_putc(slot, static_cast<char>(effect.tx_byte));
  }
  if (raise) {
    vuart::post_rx(vm);
  }
  return Emulation::kDone;
}

void vuart_component::on_vm_reset(VmResetCall* call) noexcept {
  sync::Guard guard{vuart::g_lock[call->vm]};
  vuart::g_uart[call->vm] = vuart::UartState{};
}

void vuart_component::irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  call->declare(vuart::kPhysicalUartSpi, &vuart_component::handle_irq);
}

void vuart_component::handle_irq(const IrqCall& /*call*/) noexcept {
  for (int c = console::try_read(); c >= 0; c = console::try_read()) {
    if (const std::optional<VmId> vm = console_mux::input_route(static_cast<char>(c))) {
      vuart::inject(*vm, static_cast<std::uint8_t>(c));
    }
  }
}

} // namespace nova
