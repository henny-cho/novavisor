#pragma once

#include "nova/sync.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>

namespace nova {

// An index into one bounded domain. Every way to build one checks the bound, at run or compile time.
template <typename Tag, std::size_t Bound>
class Index {
public:
  static constexpr std::size_t kBound = Bound;

  [[nodiscard]] static constexpr auto from(std::size_t raw) noexcept -> std::optional<Index> {
    return raw < Bound ? std::optional<Index>{Index{raw}} : std::nullopt;
  }

  // Constants, and maps from a domain whose bound proves every result lands in this one.
  template <std::size_t Raw>
    requires(Raw < Bound)
  [[nodiscard]] static constexpr auto at() noexcept -> Index {
    return Index{Raw};
  }
  template <std::size_t Divisor, typename T, std::size_t B>
    requires(Divisor != 0 && (B == 0 || (B - 1) / Divisor < Bound))
  [[nodiscard]] static constexpr auto quotient(Index<T, B> index) noexcept -> Index {
    return Index{index.raw() / Divisor};
  }
  template <std::size_t Factor, typename T, std::size_t B>
    requires(Factor != 0 && Bound != 0 && (B == 0 || B - 1 <= (Bound - 1) / Factor))
  [[nodiscard]] static constexpr auto scaled(Index<T, B> index) noexcept -> Index {
    return Index{index.raw() * Factor};
  }

  [[nodiscard]] constexpr auto raw() const noexcept -> std::size_t { return raw_; }

  friend constexpr auto operator==(Index, Index) noexcept -> bool = default;

private:
  constexpr explicit Index(std::size_t raw) noexcept : raw_(raw) {}

  std::size_t raw_{};
};

// An array addressed only by its own index domain; its size is the domain's bound. Entries may be written
// from different cores (a core's, a vCPU's, a VM's), so each owns a cache line and no write evicts a neighbour.
template <typename Key, typename T>
class DomainArray {
public:
  [[nodiscard]] constexpr auto operator[](Key key) noexcept -> T& { return cells_[key.raw()].value; }
  [[nodiscard]] constexpr auto operator[](Key key) const noexcept -> const T& { return cells_[key.raw()].value; }

private:
  struct alignas(std::max(sync::kCacheLine, alignof(T))) Cell {
    T value{};
  };
  std::array<Cell, Key::kBound> cells_{};
};

} // namespace nova
