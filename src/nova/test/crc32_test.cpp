#include "nova/crc32.hpp"

#include <array>
#include <cstdint>
#include <gtest/gtest.h>

namespace {

using namespace nova;

// The CRC-32 check value: the image builder (Python zlib) and this agree on the algorithm.
TEST(Crc32, IsTheStandardCrc32) {
  constexpr std::array<std::uint8_t, 9> check{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  static_assert(crc32(check) == 0xCBF4'3926U);
}

} // namespace
