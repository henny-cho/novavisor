// The data abort syndrome, the fault that reaches MMIO emulation, and read widening over access size, sign
// extension and register width.

#include "nova/arch/data_abort.hpp"

#include <cstdint>
#include <gtest/gtest.h>

using namespace nova::esr;

TEST(ExtendMmioRead, TruncatesToAccessSize) {
  EXPECT_EQ(extend_mmio_read(0xAABB'CCDDULL, 1, false, false), 0xDDULL);
  EXPECT_EQ(extend_mmio_read(0xAABB'CCDDULL, 2, false, false), 0xCCDDULL);
}

TEST(ExtendMmioRead, SignExtendsToRegisterWidth) {
  // ldrsb w0: byte 0x80 → 0xFFFFFF80 (W register clamps to 32 bits)
  EXPECT_EQ(extend_mmio_read(0x80ULL, 1, true, false), 0xFFFF'FF80ULL);
  // ldrsh x0: halfword 0x8000 → sign-extended through 64 bits
  EXPECT_EQ(extend_mmio_read(0x8000ULL, 2, true, true), 0xFFFF'FFFF'FFFF'8000ULL);
}

TEST(ExtendMmioRead, PositiveValueUnchangedBySse) {
  EXPECT_EQ(extend_mmio_read(0x7FULL, 1, true, true), 0x7FULL);
}

TEST(ExtendMmioRead, FullWidth64Bit) {
  EXPECT_EQ(extend_mmio_read(0x1122'3344'5566'7788ULL, 8, false, true), 0x1122'3344'5566'7788ULL);
}

TEST(ExtendMmioRead, WRegisterClampsWideValue) {
  EXPECT_EQ(extend_mmio_read(0x1122'3344'5566'7788ULL, 8, false, false), 0x5566'7788ULL);
}

// The syndrome the emulation path reads back, composed field by field and decoded again. The two shapes that
// matter are a register-width load and a store from the zero register.
TEST(DataAbort, TheSyndromeNamesTheAccessToReplay) {
  constexpr auto iss = [](bool isv, std::uint64_t sas, bool sse, std::uint64_t srt, bool sf, bool s1ptw, bool wnr,
                          std::uint64_t dfsc) {
    return (isv ? kDaIsvBit : 0U) | (sas << kDaSasShift) | (sse ? kDaSseBit : 0U) | (srt << kDaSrtShift) |
           (sf ? kDaSfBit : 0U) | (s1ptw ? kDaS1ptwBit : 0U) | (wnr ? kDaWnrBit : 0U) | dfsc;
  };
  // ldr w3, [x]: SAS 2 is a 4-byte access into a W register, translation fault at level 3.
  constexpr DataAbort load = parse_data_abort(iss(true, 2, false, 3, false, false, false, 0x07));
  // ldrsh x0: the same access sign-extended through a 64-bit register.
  constexpr DataAbort signed_load = parse_data_abort(iss(true, 1, true, 0, true, false, false, 0x07));
  // str xzr: SAS 3 is 8 bytes, and SRT 31 names the zero register rather than x31.
  constexpr DataAbort store = parse_data_abort(iss(true, 3, false, 31, true, false, true, 0x04));
  // A fault on a Stage 1 walk carries no transfer to reconstruct.
  constexpr DataAbort walk = parse_data_abort(iss(false, 0, false, 0, false, true, false, 0x05));
  static_assert(load.isv);
  static_assert(load.size == 4);
  static_assert(!load.sign_extend);
  static_assert(load.srt == 3);
  static_assert(!load.sixty_four);
  static_assert(!load.write);
  static_assert(!load.s1ptw);
  static_assert(is_translation_fault(load.dfsc));
  static_assert(signed_load.size == 2);
  static_assert(signed_load.sign_extend);
  static_assert(signed_load.sixty_four);
  static_assert(store.size == 8);
  static_assert(store.srt == kSrtZeroReg);
  static_assert(store.sixty_four);
  static_assert(store.write);
  static_assert(is_translation_fault(store.dfsc));
  static_assert(!walk.isv);
  static_assert(walk.s1ptw);
}

// DFSC 0b0001LL is a translation fault at level LL and nothing else is.
TEST(DataAbort, OnlyAnUnmappedIpaReachesMmioEmulation) {
  static_assert(is_translation_fault(0x04)); // level 0
  static_assert(is_translation_fault(0x05));
  static_assert(is_translation_fault(0x06));
  static_assert(is_translation_fault(0x07));  // level 3
  static_assert(!is_translation_fault(0x00)); // address size fault
  static_assert(!is_translation_fault(0x0D)); // permission fault, level 1
  static_assert(!is_translation_fault(0x21)); // alignment fault
}

// The page from HPFAR_EL2 and the offset from FAR_EL2, with everything
// each register carries outside its contribution discarded.
TEST(DataAbort, TheFaultingIpaTakesThePageFromHpfarAndTheOffsetFromFar) {
  constexpr auto hpfar_of = [](std::uint64_t ipa) { return (ipa >> kHpfarIpaShift) << kHpfarFipaShift; };
  static_assert(fault_ipa(hpfar_of(0x0800'0104), 0xFFFF'0000'0000'0104) ==
                0x0800'0104); // FAR contributes the offset only
  static_assert(fault_ipa((1ULL << 63U) | hpfar_of(0x080A'0000) | 0xF, 0) ==
                0x080A'0000); // HPFAR's reserved bits do not
}
