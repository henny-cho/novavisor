#pragma once

// PL011 UART driver, parameterized on the register base a board supplies. Polled TX/RX only.

#include "hal/timer.hpp"
#include "nova/arch/pl011/regs.h"
#include "nova/poll.hpp"

#include <cstdint>
#include <span>
#include <string_view>

namespace nova::drivers {

template <std::uintptr_t Base>
struct Pl011 {
  // The one place the console can hang: a full FIFO drains in ~17 ms at 9600 baud, and the bound still
  // ends, since an unclocked UART never drains and a panic report must not stop on its first character.
  inline static constexpr std::uint64_t kTxTimeoutUs = 20'000;

  static auto reg(std::uintptr_t offset) noexcept -> volatile std::uint32_t* {
    return reinterpret_cast<volatile std::uint32_t*>(Base + offset);
  }

  // A UART firmware left disabled swallows every byte and looks like a dead board. Baud rate stays with
  // firmware (it needs a board clock), so this guarantees only that what we write leaves the device.
  static void ensure_enabled() noexcept {
    constexpr std::uint32_t kNeeded = NOVA_PL011_CR_UARTEN | NOVA_PL011_CR_TXE | NOVA_PL011_CR_RXE;
    auto* const             control = reg(NOVA_PL011_CR);
    if ((*control & kNeeded) != kNeeded) {
      *control = *control | kNeeded;
    }
  }

  static void write(std::span<const std::uint8_t> data) noexcept {
    for (const std::uint8_t byte : data) {
      // A FIFO that never drains costs this byte, not the caller.
      static_cast<void>(
          poll_until(timer::Budget{kTxTimeoutUs}, [] { return (*reg(NOVA_PL011_FR) & NOVA_PL011_FR_TXFF) == 0U; }));
      *reg(NOVA_PL011_DR) = byte;
    }
  }

  static void write(std::string_view text) noexcept {
    write(std::span<const std::uint8_t>{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
  }

  static void write(const char* text) noexcept { write(std::string_view{text}); }

  [[nodiscard]] static auto try_read() noexcept -> int {
    if ((*reg(NOVA_PL011_FR) & NOVA_PL011_FR_RXFE) != 0U) {
      return -1;
    }
    return static_cast<int>(*reg(NOVA_PL011_DR) & 0xFFU);
  }

  static void rx_irq_enable() noexcept {
    auto* const mask = reg(NOVA_PL011_IMSC);
    *mask            = *mask | NOVA_PL011_INT_RX;
  }
};

} // namespace nova::drivers
