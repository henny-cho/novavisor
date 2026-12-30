#include "nova/arch/pci/config_space.hpp"

#include <gtest/gtest.h>

namespace {

using namespace nova::arch::pci;

// A BDF names one 4 KiB configuration frame; one outside the addressable fields names none.
TEST(PciConfigSpace, ABdfNamesOneFrame) {
  constexpr Bdf dev = {.bus = 0, .device = 2, .function = 0};
  static_assert(ecam_offset(dev, 0x10) == 0x1'0010U);        // device stride 32 KiB, register byte-addressed
  static_assert(ecam_offset({.bus = 1}, 0) == 0x10'0000U);   // bus stride 1 MiB
  static_assert(ecam_offset({.function = 1}, 0) == 0x1000U); // one 4 KiB frame per function
  static_assert(!valid({.device = 32}));                     // a 5-bit field
  static_assert(!valid({.function = 8}));                    // a 3-bit field
}

// An unaddressable BDF, or a register past the frame, must not fold into another function's frame.
TEST(PciConfigSpace, AnUnaddressableBdfIsRefusedRatherThanAliased) {
  static_assert(ecam_offset({.device = 32}, 0) == 0);
  static_assert(ecam_offset({.function = 8}, 0) == 0);
  static_assert(ecam_offset({.bus = 0, .device = 2}, 4096) == 0); // the register field is 12 bits wide
}

} // namespace
