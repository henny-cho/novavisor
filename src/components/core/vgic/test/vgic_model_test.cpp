// GICD/GICR emulation: dist/redist read and write, reset values, identification words and the frame decoders.

#include "vgic/vgic_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>

using namespace nova::vgic;

// ---------------------------------------------------------------------------
// Distributor frame
// ---------------------------------------------------------------------------

TEST(VgicDist, CtlrRoundTripsWithDsAlwaysSet) {
  DistState d{};
  EXPECT_TRUE(dist_write(d, kGicdCtlr, 4, 0x12));
  const auto r = dist_read(d, kGicdCtlr, 4);
  EXPECT_TRUE(r);
  EXPECT_EQ(r, 0x12U | kGicdCtlrDs);

  // DS is RO-set: a zero write cannot clear it.
  EXPECT_TRUE(dist_write(d, kGicdCtlr, 4, 0));
  EXPECT_EQ(dist_read(d, kGicdCtlr, 4), kGicdCtlrDs);
}

TEST(VgicDist, UnknownOffsetReported) {
  DistState d{};
  EXPECT_FALSE(dist_read(d, 0x0080, 4));       // GICD_IGROUPR0: RES0 under ARE
  EXPECT_FALSE(dist_write(d, 0x0100, 4, ~0U)); // GICD_ISENABLER0: redistributor's job
}

TEST(VgicDist, SpiEnableSetAndClearAreOneSided) {
  DistState d{};
  EXPECT_TRUE(dist_write(d, kGicdIsenabler1, 4, 1U << 1U)); // INTID 33
  EXPECT_EQ(dist_read(d, kGicdIsenabler1, 4), 1U << 1U);

  // Writing zeros through ISENABLER must not clear anything.
  EXPECT_TRUE(dist_write(d, kGicdIsenabler1, 4, 0));
  EXPECT_EQ(d.spi_enabled, 1U << 1U);

  EXPECT_TRUE(dist_write(d, kGicdIcenabler1, 4, 1U << 1U));
  EXPECT_EQ(d.spi_enabled, 0U);
}

TEST(VgicDist, SpiPendingSetAndClear) {
  DistState d{};
  EXPECT_TRUE(dist_write(d, kGicdIspendr1, 4, 1U << 3U));
  EXPECT_EQ(d.spi_pending, 1U << 3U);
  EXPECT_EQ(dist_read(d, kGicdIcpendr1, 4), 1U << 3U);
  EXPECT_TRUE(dist_write(d, kGicdIcpendr1, 4, 1U << 3U));
  EXPECT_EQ(d.spi_pending, 0U);
}

TEST(VgicDist, SpiPriorityByteAndWordAccess) {
  DistState d{};
  // Word write covering INTIDs 32..35 (offset 0x420).
  EXPECT_TRUE(dist_write(d, kGicdIpriorityrSpi, 4, 0xA0'80'40'20U));
  EXPECT_EQ(d.spi_prio[0], 0x20U);
  EXPECT_EQ(d.spi_prio[3], 0xA0U);

  // Single-byte access to INTID 33.
  EXPECT_TRUE(dist_write(d, kGicdIpriorityrSpi + 1, 1, 0x60));
  EXPECT_EQ(dist_read(d, kGicdIpriorityrSpi + 1, 1), 0x60U);
}

TEST(VgicDist, IrouterKeepsAff0AndRoutesDelivery) {
  DistState d{};
  // IROUTER(33) = 0x6108: Aff0 stored, IRM/upper affinities dropped.
  const std::uint64_t off = kGicdIrouterSpi + 8U * (33U - kNumPrivate);
  EXPECT_TRUE(dist_write(d, off, 8, (1ULL << 31U) | 0x01U));
  EXPECT_EQ(dist_read(d, off, 8), 1U);
  EXPECT_EQ(dist_read(d, off + 4, 4), 0U); // high word RES0

  EXPECT_EQ(spi_target(d, 33, /*vcpus=*/2), 1U);
  EXPECT_EQ(spi_target(d, 33, /*vcpus=*/1), 0U); // clamp to the VM's width
  EXPECT_EQ(spi_target(d, 32, 2), 0U);           // reset route
}

// The list is the model's; what this covers is that both directions
// honour it — a write lands nowhere and the read that follows still
// answers zero.
TEST(VgicDist, EveryIgnoredOffsetAcceptsAWriteAndReadsZero) {
  DistState d{};
  for (const auto off : kDistIgnored) {
    EXPECT_TRUE(dist_write(d, off, 4, ~0U));
    EXPECT_EQ(dist_read(d, off, 4), 0U);
  }
}

TEST(VgicDist, Typer2ReadsAsZero) {
  const DistState d{};
  EXPECT_TRUE(dist_read(d, kGicdTyper2, 4)); // no extended features
  EXPECT_EQ(dist_read(d, kGicdTyper2, 4), 0U);
}

// The read path to the identification words: a driver binds on these three offsets, so answering from a
// neighbour's constant mis-identifies the GIC while every header constant still reads correctly.
TEST(VgicDist, IdentificationWordsComeFromTheirOwnRegisters) {
  const DistState d{};

  const auto typer = dist_read(d, kGicdTyper, 4);
  const auto iidr  = dist_read(d, kGicdIidr, 4);
  const auto pidr2 = dist_read(d, kGicdPidr2, 4);

  ASSERT_TRUE(typer);
  ASSERT_TRUE(iidr);
  ASSERT_TRUE(pidr2);
  EXPECT_EQ(typer, kGicdTyperValue);
  EXPECT_EQ(iidr, kGicIidrValue);
  EXPECT_EQ(pidr2, kPidr2GicV3);
}

// ---------------------------------------------------------------------------
// Redistributor frame
// ---------------------------------------------------------------------------

// The frame identity a guest walks the redistributor space by. The two
// copies of the vCPU index are not redundant: the driver matches the
// affinity word against its own MPIDR to find its frame, and stops at
// the one flagged Last — a walk that never sees Last runs off the end.
TEST(VgicModel, TyperNamesTheFramesVcpuAndMarksTheLast) {
  constexpr std::uint64_t first = redist_typer({.number = 0, .last = false});
  constexpr std::uint64_t last  = redist_typer({.number = 1, .last = true});
  static_assert(first == 0U);
  static_assert((first & kGicrTyperLast) == 0U);
  static_assert(((last >> 8U) & 0xFFFFU) == 1U); // Processor_Number
  static_assert((last >> 32U) == 1U);            // Aff0
  static_assert((last & kGicrTyperLast) != 0U);
  static_assert(redist_typer({}) == kGicrTyperLast); // a single-frame VM's only frame is its last
}

// Frame selection by stride, including the SGI_base half — it sits
// inside the same stride, so an access there must resolve to the same
// vCPU as the RD_base half rather than to the next frame's registers.
TEST(VgicModel, AnAccessResolvesToTheVcpuOwningItsStride) {
  constexpr RedistFrameRef first = decode_redist_frame(0, 4).value();
  constexpr RedistFrameRef mid   = decode_redist_frame((2 * kGicrFrameSize) + kGicrIsenabler0, 4).value();
  constexpr RedistFrameRef last  = decode_redist_frame((3 * kGicrFrameSize) + kGicrTyper, 4).value();
  constexpr RedistFrameRef only  = decode_redist_frame(kGicrWaker, 1).value();
  constexpr RedistFrameRef sgi   = decode_redist_frame(kGicrFrameSize + kGicrIspendr0, 2).value();
  static_assert(first.vcpu == 0U);
  static_assert(first.offset == 0U);
  static_assert(first.id.number == 0U);
  static_assert(!first.id.last);
  static_assert(mid.vcpu == 2U);
  static_assert(mid.offset == kGicrIsenabler0);
  static_assert(mid.id.number == 2U);
  static_assert(!mid.id.last);
  static_assert(last.vcpu == 3U);
  static_assert(last.offset == kGicrTyper);
  static_assert(last.id.last);
  static_assert(only.vcpu == 0U);
  static_assert(only.id.last); // a single-vCPU VM has one frame, and it is the last
  static_assert(sgi.vcpu == 1U);
  static_assert(sgi.offset == kGicrIspendr0);
  static_assert(sgi.offset >= kGicrSgiFrame);
  static_assert(!decode_redist_frame(kGicrFrameSize, 1));
  static_assert(!decode_redist_frame(2 * kGicrFrameSize, 2));
  static_assert(!decode_redist_frame((8 * kGicrFrameSize) + kGicrCtlr, 2));
  static_assert(!decode_redist_frame(0, 0)); // no vCPU owns any frame
}

// Reset state as the guest finds it. The SGI half of the enable word is
// the one that must already be set: a doorbell SGI sent before the guest
// has touched its redistributor would otherwise be undeliverable, and
// nothing re-derives it once the guest enables the bit.
TEST(VgicModel, ARedistributorResetsWithOnlyTheSgisEnabled) {
  constexpr RedistState reset{};
  static_assert(reset.isenabler0 == 0xFFFFU); // SGIs 0..15 enabled, PPIs off until the guest asks
  static_assert(reset.igroupr0 == ~0U);       // all private interrupts in Group 1
  static_assert(reset.pending == 0U);
  static_assert(reset.asleep);
}

// The read path to GICR_TYPER: a 64-bit register the guest reaches as two words, whose halves must not come back
// swapped or duplicated.
TEST(VgicRedist, TyperIsReadableAsTwoWords) {
  RedistState        c{};
  constexpr RedistId kId{.number = 1, .last = true};

  const auto low  = redist_read(c, kGicrTyper, 4, kId);
  const auto high = redist_read(c, kGicrTyperHi, 4, kId);

  ASSERT_TRUE(low);
  ASSERT_TRUE(high);
  EXPECT_EQ(low, redist_typer(kId));
  EXPECT_EQ(high, redist_typer(kId) >> 32U);
}

TEST(VgicRedist, WakerHandshake) {
  RedistState c{};
  auto        r = redist_read(c, kGicrWaker, 4);
  EXPECT_EQ(r, kWakerProcessorSleep | kWakerChildrenAsleep);

  EXPECT_TRUE(redist_write(c, kGicrWaker, 4, 0));
  r = redist_read(c, kGicrWaker, 4);
  EXPECT_EQ(r, 0U); // ChildrenAsleep clears with ProcessorSleep
}

TEST(VgicRedist, EnableSetAndClearAreOneSided) {
  RedistState c{};
  EXPECT_TRUE(redist_write(c, kGicrIsenabler0, 4, 1U << 27U));
  EXPECT_EQ(redist_read(c, kGicrIsenabler0, 4), 0xFFFFU | (1U << 27U));

  // Writing zeros through ISENABLER must not clear anything.
  EXPECT_TRUE(redist_write(c, kGicrIsenabler0, 4, 0));
  EXPECT_EQ(c.isenabler0, 0xFFFFU | (1U << 27U));

  EXPECT_TRUE(redist_write(c, kGicrIcenabler0, 4, 1U << 27U));
  EXPECT_EQ(c.isenabler0, 0xFFFFU);
}

TEST(VgicRedist, PendingSetAndClear) {
  RedistState c{};
  EXPECT_TRUE(redist_write(c, kGicrIspendr0, 4, 1U << 5U));
  EXPECT_EQ(c.pending, 1U << 5U);
  EXPECT_TRUE(redist_write(c, kGicrIcpendr0, 4, 1U << 5U));
  EXPECT_EQ(c.pending, 0U);
}

TEST(VgicRedist, PriorityByteAndWordAccess) {
  RedistState c{};
  // Word write covering INTIDs 24..27 (offset 0x418).
  EXPECT_TRUE(redist_write(c, kGicrIpriorityr + 24, 4, 0xA0'80'40'20U));
  EXPECT_EQ(c.prio[24], 0x20U);
  EXPECT_EQ(c.prio[27], 0xA0U);

  // Single-byte access to INTID 27.
  EXPECT_TRUE(redist_write(c, kGicrIpriorityr + 27, 1, 0x60));
  EXPECT_EQ(redist_read(c, kGicrIpriorityr + 27, 1), 0x60U);
}

TEST(VgicRedist, EveryIgnoredOffsetAcceptsAWriteAndReadsZero) {
  RedistState c{};
  for (const auto off : kRedistIgnored) {
    EXPECT_TRUE(redist_write(c, off, 4, ~0U));
    EXPECT_EQ(redist_read(c, off, 4), 0U);
  }
}

TEST(VgicRedist, UnknownOffsetReported) {
  RedistState c{};
  EXPECT_FALSE(redist_read(c, 0x1F000, 4));
  EXPECT_FALSE(redist_write(c, 0x1F000, 4, 1));
}

// ---------------------------------------------------------------------------
// Delivery-effect classification (gates the component's reevaluate fan-out)
// ---------------------------------------------------------------------------

TEST(VgicDist, DeliveryEffectOnlyForEnablePendingRoute) {
  DistState d{};
  EXPECT_TRUE(dist_write(d, kGicdIsenabler1, 4, 1U).delivery);
  EXPECT_TRUE(dist_write(d, kGicdIcenabler1, 4, 1U).delivery);
  EXPECT_TRUE(dist_write(d, kGicdIspendr1, 4, 1U).delivery);
  EXPECT_TRUE(dist_write(d, kGicdIcpendr1, 4, 1U).delivery);
  EXPECT_TRUE(dist_write(d, kGicdIrouterSpi, 8, 1U).delivery); // aligned low word: route moves

  EXPECT_FALSE(dist_write(d, kGicdIrouterSpi + 4U, 4, 1U).delivery); // high word is WI
  EXPECT_FALSE(dist_write(d, kGicdCtlr, 4, 1U).delivery);
  EXPECT_FALSE(dist_write(d, kGicdIgroupr1, 4, ~0U).delivery);
  EXPECT_FALSE(dist_write(d, kGicdIpriorityrSpi, 4, 0x20U).delivery);
  EXPECT_FALSE(dist_write(d, kGicdIcfgr2, 4, ~0U).delivery);
  EXPECT_FALSE(dist_write(d, kGicdIsactiver1, 4, ~0U).delivery);
  EXPECT_FALSE(dist_write(d, 0xF000, 4, 1U).delivery); // unknown: no effect at all
}

TEST(VgicRedist, DeliveryEffectOnlyForEnableAndPending) {
  RedistState r{};
  EXPECT_TRUE(redist_write(r, kGicrIsenabler0, 4, 1U).delivery);
  EXPECT_TRUE(redist_write(r, kGicrIcenabler0, 4, 1U).delivery);
  EXPECT_TRUE(redist_write(r, kGicrIspendr0, 4, 1U).delivery);
  EXPECT_TRUE(redist_write(r, kGicrIcpendr0, 4, 1U).delivery);

  EXPECT_FALSE(redist_write(r, kGicrWaker, 4, 0U).delivery);
  EXPECT_FALSE(redist_write(r, kGicrIgroupr0, 4, ~0U).delivery);
  EXPECT_FALSE(redist_write(r, kGicrIpriorityr, 4, 0x20U).delivery);
  EXPECT_FALSE(redist_write(r, kGicrIcfgr1, 4, ~0U).delivery);
}

TEST(VgicDist, IcpendrClearKeepsSourcedSpis) {
  DistState d{};
  ASSERT_TRUE(dist_write(d, kGicdIspendr1, 4, 0b0111U));

  // A physical interrupt waits for an EOI behind bits 0 and 2: a full clear may drop only bit 1.
  d.spi_source[0] = 100;
  d.spi_source[2] = 102;
  EXPECT_TRUE(dist_write(d, kGicdIcpendr1, 4, ~0U));
  EXPECT_EQ(d.spi_pending, 0b0101U);

  // Without a source the clear behaves architecturally.
  d.spi_source[0] = 0;
  EXPECT_TRUE(dist_write(d, kGicdIcpendr1, 4, 0b0001U));
  EXPECT_EQ(d.spi_pending, 0b0100U);
}

// ---------------------------------------------------------------------------
// SGI targets
// ---------------------------------------------------------------------------

// Every path is clamped to the VM's own width rather than wrapping onto a sibling.
TEST(VgicModel, AnSgiReachesExactlyTheSiblingsItNames) {
  using nova::arch::gicv3::decode_sgi1r;
  using nova::arch::gicv3::encode_sgi1r;
  constexpr nova::arch::gicv3::Sgi1r to_sibling = decode_sgi1r(encode_sgi1r({.intid = 3, .targets = 0b10})); // vCPU 1
  static_assert(to_sibling.intid == 3U);
  static_assert(sgi1r_targets(to_sibling, 0, 2) == 0b10U);
  static_assert(sgi1r_targets({.targets = 0xFFFF}, 0, 2) == 0b11U);              // slots past the VM's vCPUs drop
  static_assert(sgi1r_targets({.targets = 0b01}, 0, 2) == 0b01U);                // self-targeting is architectural
  static_assert(sgi1r_targets({.targets = 0xFFFF, .irm = true}, 0, 2) == 0b10U); // IRM: every sibling but the sender
  static_assert(sgi1r_targets({.irm = true}, 1, 2) == 0b01U);
  static_assert(sgi1r_targets({.targets = 1, .aff1 = 1}, 0, 2) == 0U);
  static_assert(sgi1r_targets({.targets = 1, .aff2 = 1}, 0, 2) == 0U);
  static_assert(sgi1r_targets({.targets = 1, .aff3 = 1}, 0, 2) == 0U);
  static_assert(sgi1r_targets({.targets = 1, .rs = 1}, 0, 2) == 0U);
}
