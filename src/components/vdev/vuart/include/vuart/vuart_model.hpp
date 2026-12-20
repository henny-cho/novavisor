#pragma once

// Pure PL011 model, one per VM: an RX FIFO host input is pushed into, and a stateless TX whose DR writes
// the caller drains into the console mux. RIS.RX follows FIFO occupancy and MIS = RIS & IMSC; the
// component posts the SPI on a MIS rising edge and a guest consumes the level by draining DR.

#include "nova/abi/guest_layout.h"
#include "nova/arch/pl011/regs.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace nova::vuart {

inline constexpr std::uint64_t kUartFrameSize = NOVA_VUART_IPA_SIZE;

inline constexpr std::uint64_t kUartDr    = NOVA_PL011_DR;
inline constexpr std::uint64_t kUartRsr   = NOVA_PL011_RSR;
inline constexpr std::uint64_t kUartFr    = NOVA_PL011_FR;
inline constexpr std::uint64_t kUartIbrd  = NOVA_PL011_IBRD;
inline constexpr std::uint64_t kUartFbrd  = NOVA_PL011_FBRD;
inline constexpr std::uint64_t kUartLcrH  = NOVA_PL011_LCR_H;
inline constexpr std::uint64_t kUartCr    = NOVA_PL011_CR;
inline constexpr std::uint64_t kUartIfls  = NOVA_PL011_IFLS;
inline constexpr std::uint64_t kUartImsc  = NOVA_PL011_IMSC;
inline constexpr std::uint64_t kUartRis   = NOVA_PL011_RIS;
inline constexpr std::uint64_t kUartMis   = NOVA_PL011_MIS;
inline constexpr std::uint64_t kUartIcr   = NOVA_PL011_ICR;
inline constexpr std::uint64_t kUartDmacr = NOVA_PL011_DMACR;
inline constexpr std::uint64_t kUartIds   = NOVA_PL011_PERIPHID0;

// Line, baud, flow and DMA configuration change nothing a byte does on its way to the console mux, so the
// model keeps none of it. Reads and writes ask this one predicate about which registers exist.
[[nodiscard]] constexpr auto is_config_reg(std::uint64_t off) noexcept -> bool {
  switch (off) {
  case kUartRsr:
  case kUartIbrd:
  case kUartFbrd:
  case kUartLcrH:
  case kUartCr:
  case kUartIfls:
  case kUartDmacr:
    return true;
  default:
    return false;
  }
}

inline constexpr std::uint32_t kFrRxfe   = NOVA_PL011_FR_RXFE;
inline constexpr std::uint32_t kFrTxfe   = NOVA_PL011_FR_TXFE;
inline constexpr std::uint32_t kIntRx    = NOVA_PL011_INT_RX;
inline constexpr std::uint32_t kImscMask = NOVA_PL011_INT_ALL; // every bit a guest may set in IMSC

inline constexpr std::size_t kFifoDepth = 16;

struct UartState {
  std::array<std::uint8_t, kFifoDepth> fifo{};
  std::uint8_t                         head  = 0; // next pop
  std::uint8_t                         count = 0;
  std::uint32_t                        imsc  = 0;
};

[[nodiscard]] constexpr auto rx_empty(const UartState& u) noexcept -> bool {
  return u.count == 0;
}

// False when the FIFO is full: the byte is dropped, like a hardware overrun.
[[nodiscard]] constexpr auto rx_push(UartState& u, std::uint8_t b) noexcept -> bool {
  if (u.count == kFifoDepth) {
    return false;
  }
  u.fifo[(u.head + u.count) % kFifoDepth] = b;
  ++u.count;
  return true;
}

[[nodiscard]] constexpr auto rx_pop(UartState& u) noexcept -> std::uint8_t {
  if (u.count == 0) {
    return 0; // architecturally UNPREDICTABLE — a driver checks RXFE first
  }
  const std::uint8_t b = u.fifo[u.head];
  u.head               = (u.head + 1) % kFifoDepth;
  --u.count;
  return b;
}

// Level views. TX never raises: DR writes drain synchronously.
[[nodiscard]] constexpr auto ris(const UartState& u) noexcept -> std::uint32_t {
  return rx_empty(u) ? 0U : kIntRx;
}
[[nodiscard]] constexpr auto mis(const UartState& u) noexcept -> std::uint32_t {
  return ris(u) & u.imsc;
}

struct RegRead {
  bool          known = false;
  std::uint64_t value = 0;
};

struct WriteEffect {
  bool         known   = false;
  bool         tx      = false; // caller forwards tx_byte to the console mux
  std::uint8_t tx_byte = 0;
};

// QEMU's PL011 identification block (PeriphID0..3, CellID0..3).
inline constexpr std::array<std::uint8_t, 8> kUartIdValues{0x11, 0x10, 0x14, 0x00, 0x0D, 0xF0, 0x05, 0xB1};

// How a guest decides what this device is: Linux's AMBA bus matches the driver by this periphid, and the
// PrimeCell cell ID says a periphid is there to read. Pinned to values, not to the array holding them.
static_assert(kUartIdValues[0] == 0x11 && kUartIdValues[1] == 0x10 && // part number 0x011
                  kUartIdValues[2] == 0x14 &&                         // designer 0x41 (Arm), revision 1
                  kUartIdValues[3] == 0x00 &&                         // no configuration options
                  kUartIdValues[4] == 0x0D && kUartIdValues[5] == 0xF0 && kUartIdValues[6] == 0x05 &&
                  kUartIdValues[7] == 0xB1, // PrimeCell 0xB105F00D, low byte first
              "the identification block reads back the PL011 periphid a guest driver binds on");

[[nodiscard]] constexpr auto reg_read(UartState& u, std::uint64_t off) noexcept -> RegRead {
  if (off >= kUartIds && off < kUartFrameSize && (off % 4U) == 0U) {
    return {.known = true, .value = kUartIdValues[(off - kUartIds) / 4U]};
  }
  if (is_config_reg(off)) {
    return {.known = true, .value = 0}; // RAZ
  }
  switch (off) {
  case kUartDr:
    return {.known = true, .value = rx_pop(u)};
  case kUartFr:
    return {.known = true, .value = kFrTxfe | (rx_empty(u) ? kFrRxfe : 0U)};
  case kUartImsc:
    return {.known = true, .value = u.imsc};
  case kUartRis:
    return {.known = true, .value = ris(u)};
  case kUartMis:
    return {.known = true, .value = mis(u)};
  default:
    return {};
  }
}

[[nodiscard]] constexpr auto reg_write(UartState& u, std::uint64_t off, std::uint64_t value) noexcept -> WriteEffect {
  // ICR is ignored on writes only: RX is a level the FIFO asserts, so draining DR is the clear, and the
  // register is write-only in the TRM.
  if (is_config_reg(off) || off == kUartIcr) {
    return {.known = true};
  }
  switch (off) {
  case kUartDr:
    return {.known = true, .tx = true, .tx_byte = static_cast<std::uint8_t>(value)};
  case kUartImsc:
    u.imsc = static_cast<std::uint32_t>(value) & kImscMask;
    return {.known = true};
  default:
    return {};
  }
}

// The identification block is one table indexed by its own offset; an address the model does not cover
// stays unknown both ways, so the trap handler reports it instead of inventing an answer.
static_assert(
    [] {
      UartState  u{};
      const auto first = reg_read(u, kUartIds);
      const auto last  = reg_read(u, kUartIds + ((kUartIdValues.size() - 1) * 4U));
      return first.known && first.value == kUartIdValues.front() && //
             last.known && last.value == kUartIdValues.back() &&    //
             !reg_read(u, kUartIds + 2U).known &&                   // misaligned inside the block
             !reg_read(u, kUartFrameSize).known &&                  // past the frame
             !reg_read(u, kUartDmacr + 4U).known && !reg_write(u, kUartDmacr + 4U, 1).known; // past the last register
    }(),
    "the identification block reads out of its table, and an unmodeled offset is answered by nobody");

} // namespace nova::vuart
