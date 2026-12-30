#pragma once

// Board-agnostic console facade: generic code binds to the active board's UART only here.

#include "hal/board/active/uart.hpp"
#include "hal/cpu.hpp"
#include "nova/fmt.hpp"
#include "nova/index.hpp"
#include "nova/sync.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace nova::console {

// Sets UARTEN/TXE/RXE if firmware left them clear, so the first line leaves the device.
inline void ensure_enabled() noexcept {
  board::active::Uart::ensure_enabled();
}

// First-failure ownership (hal/panic.hpp claims it): while set, the owning core writes raw, since the lock
// may be held by a core that is now parked, and every other core's output is dropped.
inline constexpr std::size_t    kNoPanicOwner = ~std::size_t{0};
inline std::atomic<std::size_t> g_panic_owner{kNoPanicOwner};

// Integer fragments for line(): Dec in base 10, Hex as 16 lowercase digits without "0x".
struct Dec {
  std::uint64_t v;
};
struct Hex {
  std::uint64_t v;
};

namespace detail {
// The UART is one shared FIFO; emit_line() holds this for a whole line.
inline sync::SpinLock g_lock;

enum class Route : std::uint8_t { kLocked, kRaw, kDrop };

[[nodiscard]] inline auto route() noexcept -> Route {
  const std::size_t owner = g_panic_owner.load(std::memory_order_relaxed);
  if (owner == kNoPanicOwner) {
    return Route::kLocked;
  }
  return owner == cpu::id().raw() ? Route::kRaw : Route::kDrop;
}

// One fragment of a console line; emit_line() formats it under the lock.
struct Part {
  enum class Kind : std::uint8_t { kText, kDec, kHex };
  Kind             kind = Kind::kText;
  std::string_view text{};
  std::uint64_t    value = 0;
};

[[nodiscard]] constexpr auto to_part(std::string_view text) noexcept -> Part {
  return {.kind = Part::Kind::kText, .text = text};
}
[[nodiscard]] constexpr auto to_part(Dec d) noexcept -> Part {
  return {.kind = Part::Kind::kDec, .value = d.v};
}
[[nodiscard]] constexpr auto to_part(Hex h) noexcept -> Part {
  return {.kind = Part::Kind::kHex, .value = h.v};
}
template <typename Tag, std::size_t Bound>
[[nodiscard]] constexpr auto to_part(Index<Tag, Bound> id) noexcept -> Part {
  return to_part(Dec{id.raw()});
}

inline void put(const Part& part) noexcept {
  switch (part.kind) {
  case Part::Kind::kText:
    board::active::Uart::write(part.text);
    return;
  case Part::Kind::kDec: {
    fmt::DecBuf buf{};
    board::active::Uart::write(fmt::to_dec64(part.value, buf));
    return;
  }
  case Part::Kind::kHex: {
    fmt::HexBuf buf{};
    board::active::Uart::write(fmt::to_hex64(part.value, buf));
    return;
  }
  }
}

// Route, lock and write once, out of line: a call site carries only its fragment array.
[[gnu::noinline]] inline void emit_line(std::span<const Part> parts) noexcept {
  const Route how = route();
  if (how == Route::kDrop) {
    return;
  }
  if (how == Route::kRaw) {
    for (const Part& part : parts) {
      put(part);
    }
    return;
  }
  const sync::Guard guard{g_lock};
  for (const Part& part : parts) {
    put(part);
  }
}
} // namespace detail

// One logical line from string_view/const char*/Dec/Hex/Index parts under one lock; there is no fragment API.
template <typename... Parts>
inline void line(Parts... parts) noexcept {
  const std::array<detail::Part, sizeof...(Parts)> fragments{detail::to_part(parts)...};
  detail::emit_line(fragments);
}

// One RX byte, or -1 when none waits. Single consumer (the UART interrupt goes to one core) and RX is its own
// FIFO, so the line lock is not involved.
[[nodiscard]] inline auto try_read() noexcept -> int {
  return board::active::Uart::try_read();
}

// The active board's console SPI, the INTID rx_irq_enable() arms.
inline constexpr std::uint32_t kRxIntid = board::active::kUartIntid;

// Unmask the console's RX interrupt at the device; GIC routing of the SPI stays with the caller.
inline void rx_irq_enable() noexcept {
  board::active::Uart::rx_irq_enable();
}

} // namespace nova::console
