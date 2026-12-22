#pragma once

// CRC-32 as the image builder computes it, for checking what the loader copied.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nova {

namespace crc32_detail {

[[nodiscard]] consteval auto make_table() -> std::array<std::uint32_t, 256> {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0; i < table.size(); ++i) {
    std::uint32_t value = i;
    for (std::size_t bit = 0; bit < 8; ++bit) {
      value = (value >> 1U) ^ ((value & 1U) != 0U ? 0xEDB88320U : 0U);
    }
    table[i] = value;
  }
  return table;
}

inline constexpr auto kTable = make_table();

} // namespace crc32_detail

[[nodiscard]] constexpr auto crc32(std::span<const std::uint8_t> bytes) noexcept -> std::uint32_t {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const std::uint8_t byte : bytes) {
    crc = crc32_detail::kTable[(crc ^ byte) & 0xFFU] ^ (crc >> 8U);
  }
  return crc ^ 0xFFFFFFFFU;
}

// The CRC-32 check value: the image builder (Python zlib) and this agree on the algorithm.
static_assert(
    [] {
      const std::array<std::uint8_t, 9> check{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
      return crc32(check) == 0xCBF4'3926U;
    }(),
    "crc32 is standard CRC-32");

} // namespace nova
