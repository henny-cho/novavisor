// GICv3 encodings: SPI banks and the INTIDs a distributor accepts, SGI targets, list registers and what ICH_VTR_EL2
// implements.

#include "nova/arch/gicv3/ich.hpp"
#include "nova/arch/gicv3/sgi.hpp"
#include "nova/arch/gicv3/spi.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using namespace nova::arch::gicv3;

TEST(GicSpi, RejectsPrivateAndSpecialIntids) {
  EXPECT_FALSE(spi_registers(0));
  EXPECT_FALSE(spi_registers(31));
  EXPECT_TRUE(spi_registers(1019));
  EXPECT_FALSE(spi_registers(1020));
  EXPECT_FALSE(spi_registers(UINT32_MAX));
}

TEST(GicSpi, LimitsSelectionToImplementedIntids) {
  EXPECT_EQ(nova::arch::gicv3::implemented_intids(0), 32);
  EXPECT_FALSE(nova::arch::gicv3::spi_implemented(32, 0));

  EXPECT_EQ(nova::arch::gicv3::implemented_intids(1), 64);
  EXPECT_TRUE(nova::arch::gicv3::spi_implemented(63, 1));
  EXPECT_FALSE(nova::arch::gicv3::spi_implemented(64, 1));

  EXPECT_EQ(nova::arch::gicv3::implemented_intids(3), 128);
  EXPECT_TRUE(nova::arch::gicv3::spi_implemented(109, 3));
  EXPECT_EQ(nova::arch::gicv3::implemented_intids(31), 1020);
}

// An MPIDR affinity becomes exactly one target: the upper levels keep fields of their own, Aff0 becomes a
// bit in the target list.
TEST(GicSgi, OneIntidGoesToOneAffinitysTargetBit) {
  static_assert(sgi1r_value(0x0, 5) == ((5ULL << 24U) | 0b01ULL)); // Aff0 0 is target bit 0
  static_assert(sgi1r_value(0x1, 5) == ((5ULL << 24U) | 0b10ULL)); // Aff0 selects a bit, not a field
  static_assert(sgi1r_value(0x0000'0100, 7) == ((7ULL << 24U) | (1ULL << 16U) | 1ULL)); // Aff1 at [23:16]
  static_assert(sgi1r_value(0x0001'0000, 7) == ((1ULL << 32U) | (7ULL << 24U) | 1ULL)); // Aff2 at [39:32]
  // Aff3 at [55:48], with every other field set beside it.
  static_assert(sgi1r_value(0x01'0001'0102, 7) ==
                ((1ULL << 48U) | (1ULL << 32U) | (7ULL << 24U) | (1ULL << 16U) | (1ULL << 2U)));
  static_assert(sgi_target_supported(0x0F));  // an Aff0 the 16-bit target list can name
  static_assert(!sgi_target_supported(0x10)); // above it, targeting would need the range selector
}

TEST(GicSgi, DecodingInvertsEncoding) {
  constexpr Sgi1r every{.intid = 9, .targets = 0xA5A5, .aff1 = 1, .aff2 = 2, .aff3 = 3, .rs = 4, .irm = true};
  static_assert(decode_sgi1r(encode_sgi1r(every)) == every);
  static_assert(decode_sgi1r(0x0000'4100'0000'0000ULL) == Sgi1r{.rs = 4, .irm = true}); // IRM bit 40, RS [47:44]
}

// Bank arithmetic where the word changes: the first SPI is bit 0 of word 1 (word 0 is the redistributor's), the
// word's last INTID bit 31; ICFGR banks half as many (two bits each) and IROUTER one 64-bit entry each.
TEST(GicSpi, AnIntidSelectsOneBitOfOneBankWordInEveryArray) {
  constexpr SpiRegisters first = spi_registers(kSpiIntidBase).value();
  constexpr SpiRegisters last  = spi_registers(kSpiIntidBase + kIntidsPerBank - 1).value();
  constexpr SpiRegisters next  = spi_registers(kSpiIntidBase + kIntidsPerBank).value();
  // Two INTIDs sharing one ICFGR word, neither of them at its start:
  // the config bit is the odd bit of the INTID's own pair, and only
  // an INTID away from a word boundary tells that apart from the
  // pair index.
  constexpr SpiRegisters cfg_lo = spi_registers(106).value();
  constexpr SpiRegisters cfg_hi = spi_registers(109).value();
  static_assert(first.bit == 1U);
  static_assert(last.bit == 1U << 31U);
  static_assert(next.bit == 1U);
  static_assert(first.group_offset == NOVA_GICD_IGROUPR + kBankStride);
  static_assert(first.grpmod_offset == NOVA_GICD_IGRPMODR + kBankStride);
  static_assert(first.enable_offset == NOVA_GICD_ISENABLER + kBankStride);
  static_assert(first.disable_offset == NOVA_GICD_ICENABLER + kBankStride);
  static_assert(first.clear_offset == NOVA_GICD_ICPENDR + kBankStride);
  static_assert(first.deactive_offset == NOVA_GICD_ICACTIVER + kBankStride);
  static_assert(first.config_offset == NOVA_GICD_ICFGR + 2U * kBankStride);
  static_assert(first.edge_bit == 1U << 1U);
  static_assert(cfg_lo.config_offset == NOVA_GICD_ICFGR + 6U * kBankStride); // 106 / 16 = word 6
  static_assert(cfg_hi.config_offset == cfg_lo.config_offset);               // 109 lands in it too
  static_assert(cfg_lo.edge_bit == 1U << 21U);                               // (106 % 16) * 2 + 1
  static_assert(cfg_hi.edge_bit == 1U << 27U);                               // (109 % 16) * 2 + 1
  static_assert(first.route_offset == NOVA_GICD_IROUTER + kSpiIntidBase * kRouteStride);
  static_assert(last.enable_offset == first.enable_offset); // same word
  static_assert(last.route_offset == first.route_offset + (kIntidsPerBank - 1) * kRouteStride);
  static_assert(next.enable_offset == first.enable_offset + kBankStride); // next word
  static_assert(next.config_offset == first.config_offset + 2U * kBankStride);
  static_assert(next.edge_bit == first.edge_bit); // and its own bit 0
  static_assert(next.route_offset == first.route_offset + kIntidsPerBank * kRouteStride);
}

// The LR a refill writes, read back through its accessors. Group 1 is unconditional, and EOI maintenance is
// armed only on request: an unrequested one re-enters EL2 on every guest deactivate.
TEST(GicLr, AnInjectedListRegisterReadsBackWhatItWasBuiltFrom) {
  constexpr std::uint64_t injected = make_lr(27, 0x80);
  static_assert((injected & kLrStateMask) == kLrStatePending);
  static_assert(lr_in_flight(injected));
  static_assert((injected & kLrGroup1) != 0U);
  static_assert(((injected >> kLrPriorityShift) & 0xFFU) == 0x80U);
  static_assert(lr_vintid(injected) == 27U);
  static_assert((injected & kLrEoi) == 0U);
  static_assert((make_lr(27, 0x80, true) & kLrEoi) != 0U);
  static_assert(!lr_in_flight(0U)); // a zero slot is free
}

// Both derived views, against the interfaces the supported parts report. `vtr` lays out ICH_VTR_EL2:
// ListRegs [4:0], IDbits [25:23], PREbits [28:26], PRIbits [31:29].
TEST(GicVtr, TheEmulatedInterfaceReportsWhatTheHardwareImplements) {
  constexpr auto vtr = [](std::uint64_t list_regs, std::uint64_t id_bits, std::uint64_t pre_bits,
                          std::uint64_t pri_bits) {
    return list_regs | (id_bits << 23U) | (pre_bits << 26U) | (pri_bits << 29U);
  };
  static_assert(vtr_list_regs(vtr(3, 0, 6, 7)) == 4);   // the field is one less than the count
  static_assert(vtr_list_regs(vtr(15, 0, 6, 7)) == 16); // the widest interface the register can describe
  static_assert(vtr_active_regs(vtr(3, 0, 4, 4)) == 1);
  static_assert(vtr_active_regs(vtr(3, 0, 5, 5)) == 2);
  static_assert(vtr_active_regs(vtr(3, 0, 6, 7)) == 4);
  // 8 priority bits (field 7) and 24-bit INTIDs (field 1), placed at PRIbits [10:8], IDbits [13:11].
  static_assert(icc_ctlr_view(vtr(3, 1, 6, 7)) == ((1ULL << 11U) | (7ULL << 8U)));
  static_assert(icc_ctlr_view(vtr(3, 0, 4, 4)) == (4ULL << 8U)); // 5 priority bits, 16-bit INTIDs
  // 7 preemption bits (field 6): VBPR0 floors at 1, VBPR1 one above it.
  static_assert(vmcr_reset(vtr(3, 0, 6, 7)) == (kVmcrVpmrAll | kVmcrVeng1 | (1ULL << 21U) | (2ULL << 18U)));
  // 8 preemption bits: VBPR0 reaches zero, VBPR1 still cannot.
  static_assert(vmcr_reset(vtr(3, 0, 7, 7)) == (kVmcrVpmrAll | kVmcrVeng1 | (1ULL << 18U)));
  // 5 preemption bits: both floors rise with the narrower interface.
  static_assert(vmcr_reset(vtr(3, 0, 4, 4)) == (kVmcrVpmrAll | kVmcrVeng1 | (3ULL << 21U) | (4ULL << 18U)));
}

} // namespace
