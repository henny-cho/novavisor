// Stage 2: what each descriptor decodes to, and the identity-map builder (map_range over one window, 2 MiB L2
// blocks, multi-range composition, and its failures).

#include "nova/arch/el2_regs.hpp"
#include "nova/arch/vmsa/stage2_builder.hpp"
#include "nova/arch/vmsa/stage2_descriptor.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>

using namespace nova::arch::stage2;
using nova::arch::kPageSize;

namespace {

// Arbitrary distinct non-zero PAs. The hypervisor uses real link-time
// addresses; the builder treats these as opaque frame identifiers.
constexpr std::uint64_t kFakeL2Pa = 0x1'0000ULL;

constexpr std::size_t   kPoolSize = 4;
constexpr std::uint64_t kFakeL3Pa = 0x2'0000ULL;

// Identity mapping is the shape most cases below exercise. The
// hypervisor always states both addresses explicitly, so these
// shorthands live here rather than in the builder header.
[[nodiscard]] auto map_identity_range(Stage2Tables& t, std::uint64_t ipa_base, std::uint64_t size,
                                      std::uint64_t leaf_attrs) noexcept -> bool {
  return map_range(t, ipa_base, ipa_base, size, leaf_attrs);
}

[[nodiscard]] auto build_identity_map(Stage2Tables& t, std::uint64_t ipa_base, std::uint64_t size,
                                      std::uint64_t leaf_attrs) noexcept -> bool {
  init_tables(t);
  return map_identity_range(t, ipa_base, size, leaf_attrs);
}

// The demo guest window.
constexpr std::uint64_t kIpaBase = 0x5000'0000ULL;
constexpr std::uint64_t kIpaSize = 0x0010'0000ULL; // 1 MiB = 256 pages

// Each level reads its own 9-bit slice of the IPA and nothing below it.
// A slice that leaked lower bits would send two addresses in the same
// slot to different entries, and the walk would resolve to a frame the
// caller never mapped.
TEST(Stage2Builder, EachLevelIndexesItsOwnSliceOfTheIpa) {
  constexpr std::uint64_t base = 0x5000'0000ULL; // 1.25 GiB → L1 1, L2 128, L3 0
  static_assert(l1_index(0) == 0U);
  static_assert(l1_index(k1GiB) == 1U);
  static_assert(l1_index(2 * k1GiB) == 2U);
  static_assert(l1_index(base) == 1U);
  // Both ends of the same 1 GiB slot.
  static_assert(l1_index(0x4FFF'FFFFULL) == 1U);
  static_assert(l1_index(0x7FFF'FFFFULL) == 1U);
  static_assert(l2_index(0) == 0U);
  static_assert(l2_index(k2MiB) == 1U);
  static_assert(l2_index(base) == 128U);
  static_assert(l3_index(0) == 0U);
  static_assert(l3_index(kPageSize) == 1U);
  static_assert(l3_index(base) == 0U); // base is 2 MiB-aligned
  static_assert(l3_index(base + kPageSize) == 1U);
  static_assert(l3_index(base + (255U * kPageSize)) == 255U);
}

// Each preset read back through the extractors that decode it, so the
// combined word and the field definitions cannot drift apart.
TEST(Stage2Descriptor, EachPresetDecodesToWhatItsNameClaims) {
  static_assert(mem_attr(desc::kAttrNormalRwx) == desc::kMemAttrNormalWB);
  static_assert(s2ap(desc::kAttrNormalRwx) == desc::kS2apReadWrite);
  static_assert(shareability(desc::kAttrNormalRwx) == desc::kShInnerShareable);
  static_assert(access_flag(desc::kAttrNormalRwx));
  static_assert(!execute_never(desc::kAttrNormalRwx));
  // Data differs from code by exactly one bit: making a region
  // non-executable must not quietly change its memory type too.
  static_assert(execute_never(desc::kAttrNormalRwData));
  static_assert((desc::kAttrNormalRwData ^ desc::kAttrNormalRwx) == desc::kXnBit);
  static_assert(mem_attr(desc::kAttrDeviceRw) == desc::kMemAttrDeviceNGnRE);
  static_assert(s2ap(desc::kAttrDeviceRw) == desc::kS2apReadWrite);
  static_assert(shareability(desc::kAttrDeviceRw) == desc::kShOuterShareable);
  static_assert(access_flag(desc::kAttrDeviceRw));
  static_assert(execute_never(desc::kAttrDeviceRw));
}

// The VTCR_EL2 word for this geometry, pinned as a literal: the walk starts where the tables were built from.
TEST(Stage2Descriptor, VtcrNamesTheGeometryTheTablesAreBuiltTo) {
  static_assert(nova::arch::vtcr::encode(kT0sz, kSl0, kGranule4k, kPaSize) == 0x8002'3F59);
}

// Builders and extractors are inverses. The offset inside the caller's frame is dropped: the walk
// resolves it, so carrying it into the descriptor would double it.
TEST(Stage2Descriptor, EachBuilderEncodesTheFrameTheAttributesAndTheType) {
  constexpr std::uint64_t frame = 0x0000'0000'5000'0000ULL;
  constexpr std::uint64_t next  = 0x0000'0000'0100'0000ULL;
  constexpr std::uint64_t block = make_block(frame | 0xABCULL, desc::kAttrNormalRwx);
  constexpr std::uint64_t page  = make_page(frame + kPageSize, desc::kAttrNormalRwData);
  constexpr std::uint64_t table = make_table(next);
  static_assert(descriptor_type(block) == desc::kTypeBlock);
  static_assert(is_valid(block));
  static_assert(output_addr(block) == frame);
  static_assert(mem_attr(block) == desc::kMemAttrNormalWB);
  static_assert(s2ap(block) == desc::kS2apReadWrite);
  static_assert(descriptor_type(page) == desc::kTypePage);
  static_assert(is_valid(page));
  static_assert(output_addr(page) == frame + kPageSize);
  static_assert(execute_never(page));
  static_assert(descriptor_type(table) == desc::kTypeTable);
  static_assert(output_addr(table) == next);
  // A table carries no attributes.
  static_assert(mem_attr(table) == 0U);
  static_assert(s2ap(table) == 0U);
  static_assert(!access_flag(table));
  static_assert(kInvalid == 0U);
  static_assert(!is_valid(kInvalid));
  static_assert(descriptor_type(kInvalid) == desc::kTypeInvalid);
}

} // namespace

// ---------------------------------------------------------------------------
// Shared fixture
// ---------------------------------------------------------------------------

class IdentityMapFixture : public ::testing::Test {
protected:
  Table                        l1{};
  std::array<Table, 2>         l2_pool{};
  Table&                       l2 = l2_pool[0];
  std::array<Table, kPoolSize> pool{};
  Stage2Tables tables{.l1 = &l1, .l2_pool = l2_pool, .l2_pool_pa = kFakeL2Pa, .l3_pool = pool, .l3_pool_pa = kFakeL3Pa};

  [[nodiscard]] bool build(std::uint64_t base = kIpaBase, std::uint64_t size = kIpaSize,
                           std::uint64_t attrs = desc::kAttrNormalRwx) {
    return build_identity_map(tables, base, size, attrs);
  }
};

// ---------------------------------------------------------------------------
// build_identity_map — the demo guest's sub-2 MiB window
// ---------------------------------------------------------------------------

TEST_F(IdentityMapFixture, L1HasOnlyOneValidTableEntry) {
  ASSERT_TRUE(build());

  // L1[1] is the only non-zero entry.
  EXPECT_EQ(descriptor_type(l1[1]), desc::kTypeTable);
  EXPECT_EQ(output_addr(l1[1]), kFakeL2Pa);
  EXPECT_TRUE(is_valid(l1[1]));

  for (std::size_t i = 0; i < kTableEntries; ++i) {
    if (i == 1) {
      continue;
    }
    EXPECT_EQ(l1[i], kInvalid) << "L1[" << i << "] should be invalid";
  }
}

TEST_F(IdentityMapFixture, L2HasOnlyOneValidTableEntry) {
  ASSERT_TRUE(build());

  // 1 MiB < 2 MiB → pages via the first pool table, not a Block.
  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeTable);
  EXPECT_EQ(output_addr(l2[128]), kFakeL3Pa);
  EXPECT_EQ(tables.l3_used, 1U);

  for (std::size_t i = 0; i < kTableEntries; ++i) {
    if (i == 128) {
      continue;
    }
    EXPECT_EQ(l2[i], kInvalid) << "L2[" << i << "] should be invalid";
  }
}

TEST_F(IdentityMapFixture, L3HasTwoHundredFiftySixIdentityPages) {
  ASSERT_TRUE(build());

  // 256 pages [0..255] map IPA → PA identity, carry the leaf attrs.
  for (std::size_t i = 0; i < 256; ++i) {
    const std::uint64_t expected_pa = kIpaBase + (static_cast<std::uint64_t>(i) * kPageSize);
    SCOPED_TRACE("L3 page " + std::to_string(i));
    EXPECT_EQ(descriptor_type(pool[0][i]), desc::kTypePage);
    EXPECT_EQ(output_addr(pool[0][i]), expected_pa);
    EXPECT_TRUE(access_flag(pool[0][i]));
    EXPECT_FALSE(execute_never(pool[0][i])); // Rwx preset
    EXPECT_EQ(mem_attr(pool[0][i]), desc::kMemAttrNormalWB);
    EXPECT_EQ(s2ap(pool[0][i]), desc::kS2apReadWrite);
  }

  // Entries 256..511 are invalid (beyond the 1 MiB window).
  for (std::size_t i = 256; i < kTableEntries; ++i) {
    EXPECT_EQ(pool[0][i], kInvalid) << "L3[" << i << "] should be invalid";
  }
}

TEST_F(IdentityMapFixture, ZerosTablesBeforePopulating) {
  l1.fill(0xDEAD'BEEF'DEAD'BEEFULL);
  l2.fill(0xDEAD'BEEF'DEAD'BEEFULL);
  pool[0].fill(0xDEAD'BEEF'DEAD'BEEFULL);

  ASSERT_TRUE(build());

  // Spot check: entries that must be invalid really are zero, not
  // leftover sentinel.
  EXPECT_EQ(l1[0], 0ULL);
  EXPECT_EQ(l2[0], 0ULL);
  EXPECT_EQ(pool[0][256], 0ULL);
  EXPECT_EQ(pool[0][511], 0ULL);
}

TEST_F(IdentityMapFixture, AcceptsXnDataAttrs) {
  // Map a single 4 KiB page with XN data attributes.
  ASSERT_TRUE(build(kIpaBase, kPageSize, desc::kAttrNormalRwData));

  EXPECT_TRUE(execute_never(pool[0][0]));
  EXPECT_EQ(output_addr(pool[0][0]), kIpaBase);
  EXPECT_EQ(pool[0][1], kInvalid); // only one page mapped
}

// ---------------------------------------------------------------------------
// L2 Block path — 2 MiB-aligned chunks skip the L3 pool entirely
// ---------------------------------------------------------------------------

TEST_F(IdentityMapFixture, Exact2MibRangeBecomesOneBlock) {
  ASSERT_TRUE(build(kIpaBase, k2MiB));

  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeBlock);
  EXPECT_EQ(output_addr(l2[128]), kIpaBase);
  EXPECT_EQ(tables.l3_used, 0U); // no L3 spent
}

TEST_F(IdentityMapFixture, Large32MibRangeUsesSixteenBlocks) {
  // A 32 MiB, 2 MiB-aligned guest image.
  ASSERT_TRUE(build(kIpaBase, 16 * k2MiB)); // 32 MiB

  for (std::size_t i = 0; i < 16; ++i) {
    SCOPED_TRACE("L2 block " + std::to_string(128 + i));
    EXPECT_EQ(descriptor_type(l2[128 + i]), desc::kTypeBlock);
    EXPECT_EQ(output_addr(l2[128 + i]), kIpaBase + (i * k2MiB));
  }
  EXPECT_EQ(l2[144], kInvalid);
  EXPECT_EQ(tables.l3_used, 0U);
}

TEST_F(IdentityMapFixture, UnalignedTailFallsBackToPages) {
  // 3 MiB: one Block (2 MiB) + 256 pages via one pool table.
  ASSERT_TRUE(build(kIpaBase, k2MiB + kIpaSize));

  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeBlock);
  EXPECT_EQ(descriptor_type(l2[129]), desc::kTypeTable);
  EXPECT_EQ(output_addr(l2[129]), kFakeL3Pa);
  EXPECT_EQ(tables.l3_used, 1U);
  EXPECT_EQ(output_addr(pool[0][0]), kIpaBase + k2MiB);
  EXPECT_EQ(output_addr(pool[0][255]), kIpaBase + k2MiB + (255U * kPageSize));
  EXPECT_EQ(pool[0][256], kInvalid);
}

TEST_F(IdentityMapFixture, UnalignedHeadCrossesInto2MibSlots) {
  // Start 1 MiB into a 2 MiB slot, span 4 MiB total:
  // head 1 MiB pages + one Block + tail 1 MiB pages.
  const std::uint64_t base = kIpaBase + kIpaSize; // 0x5010_0000
  ASSERT_TRUE(build(base, 4 * kIpaSize));

  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeTable); // head pages
  EXPECT_EQ(descriptor_type(l2[129]), desc::kTypeBlock); // aligned middle
  EXPECT_EQ(descriptor_type(l2[130]), desc::kTypeTable); // tail pages
  EXPECT_EQ(tables.l3_used, 2U);
  // Head pages sit in the upper half of pool[0].
  EXPECT_EQ(pool[0][0], kInvalid);
  EXPECT_EQ(output_addr(pool[0][256]), base);
  // Tail pages [0x5040_0000, 0x5050_0000) fill the lower half of pool[1].
  EXPECT_EQ(output_addr(pool[1][0]), base + (3 * kIpaSize));
  EXPECT_EQ(pool[1][256], kInvalid);
}

// ---------------------------------------------------------------------------
// Multi-range composition
// ---------------------------------------------------------------------------

TEST_F(IdentityMapFixture, TwoDisjointRangesShareTables) {
  init_tables(tables);
  ASSERT_TRUE(map_identity_range(tables, kIpaBase, kIpaSize, desc::kAttrNormalRwx));
  ASSERT_TRUE(map_identity_range(tables, kIpaBase + (4 * k2MiB), k2MiB, desc::kAttrDeviceRw));

  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeTable); // first range: pages
  EXPECT_EQ(descriptor_type(l2[132]), desc::kTypeBlock); // second range: block
  EXPECT_TRUE(execute_never(l2[132]));                   // device attrs preserved
  EXPECT_EQ(mem_attr(l2[132]), desc::kMemAttrDeviceNGnRE);
  // First range untouched by the second call.
  EXPECT_EQ(output_addr(pool[0][0]), kIpaBase);
}

TEST_F(IdentityMapFixture, MapsDeviceBarInASeparateL1Region) {
  init_tables(tables);
  ASSERT_TRUE(map_identity_range(tables, kIpaBase, kIpaSize, desc::kAttrNormalRwx));
  ASSERT_TRUE(map_identity_range(tables, 0x1000'0000ULL, kIpaSize, desc::kAttrDeviceRw));

  EXPECT_EQ(tables.l2_used, 2U);
  const Table& device_l2 = l2_pool[1];
  Table* const page_table =
      detail::find(tables.l3_pool, tables.l3_used, tables.l3_pool_pa, output_addr(device_l2[l2_index(0x1000'0000ULL)]));
  ASSERT_NE(page_table, nullptr);
  EXPECT_EQ(mem_attr((*page_table)[0]), desc::kMemAttrDeviceNGnRE);
  EXPECT_TRUE(execute_never((*page_table)[0]));
}

TEST_F(IdentityMapFixture, SecondRangeInSameSlotReusesL3Table) {
  init_tables(tables);
  ASSERT_TRUE(map_identity_range(tables, kIpaBase, kIpaSize, desc::kAttrNormalRwx));
  // Upper half of the same 2 MiB slot.
  ASSERT_TRUE(map_identity_range(tables, kIpaBase + kIpaSize, kIpaSize, desc::kAttrNormalRwData));

  EXPECT_EQ(tables.l3_used, 1U); // same pool table serves both
  EXPECT_FALSE(execute_never(pool[0][0]));
  EXPECT_TRUE(execute_never(pool[0][256]));
}

// ---------------------------------------------------------------------------
// map_range — translated (non-identity) mappings
// ---------------------------------------------------------------------------

TEST_F(IdentityMapFixture, TranslatedPagesCarryPaOffset) {
  // Guest slot 1 layout: same IPA window, PA displaced by one 2 MiB stride.
  const std::uint64_t pa_base = kIpaBase + (2 * k2MiB);
  init_tables(tables);
  ASSERT_TRUE(map_range(tables, kIpaBase, pa_base, kIpaSize, desc::kAttrNormalRwx));

  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeTable);
  for (std::size_t i = 0; i < 256; i += 51) { // spot-check across the window
    SCOPED_TRACE("L3 page " + std::to_string(i));
    EXPECT_EQ(output_addr(pool[0][i]), pa_base + (static_cast<std::uint64_t>(i) * kPageSize));
  }
  EXPECT_EQ(pool[0][256], kInvalid);
}

TEST_F(IdentityMapFixture, TranslatedBlockKeepsPaAlignment) {
  const std::uint64_t pa_base = kIpaBase + (4 * k2MiB);
  init_tables(tables);
  ASSERT_TRUE(map_range(tables, kIpaBase, pa_base, k2MiB, desc::kAttrNormalRwx));

  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeBlock);
  EXPECT_EQ(output_addr(l2[128]), pa_base);
  EXPECT_EQ(tables.l3_used, 0U);
}

TEST_F(IdentityMapFixture, MisalignedPaOffsetFallsBackToPages) {
  // IPA slot is 2 MiB-aligned but the PA is displaced by 4 KiB — a Block
  // cannot encode that, so the whole 2 MiB goes through one L3 table.
  const std::uint64_t pa_base = kIpaBase + (2 * k2MiB) + kPageSize;
  init_tables(tables);
  ASSERT_TRUE(map_range(tables, kIpaBase, pa_base, k2MiB, desc::kAttrNormalRwx));

  EXPECT_EQ(descriptor_type(l2[128]), desc::kTypeTable);
  EXPECT_EQ(tables.l3_used, 1U);
  EXPECT_EQ(output_addr(pool[0][0]), pa_base);
  EXPECT_EQ(output_addr(pool[0][511]), pa_base + (511U * kPageSize));
}

TEST_F(IdentityMapFixture, PaBelowIpaTranslatesDownward) {
  // Negative displacement (pa < ipa) must work via modular arithmetic.
  const std::uint64_t pa_base = kIpaBase - (2 * k2MiB);
  init_tables(tables);
  ASSERT_TRUE(map_range(tables, kIpaBase, pa_base, kPageSize, desc::kAttrNormalRwx));

  EXPECT_EQ(output_addr(pool[0][0]), pa_base);
}

// ---------------------------------------------------------------------------
// Failure modes — builder must refuse, not corrupt
// ---------------------------------------------------------------------------

TEST_F(IdentityMapFixture, RejectsUnalignedBaseAndSizeAndZero) {
  EXPECT_FALSE(build(kIpaBase + 1, kIpaSize));
  EXPECT_FALSE(build(kIpaBase, kIpaSize + 1));
  EXPECT_FALSE(build(kIpaBase, 0));
}

TEST_F(IdentityMapFixture, RejectsUnalignedPa) {
  init_tables(tables);
  EXPECT_FALSE(map_range(tables, kIpaBase, kIpaBase + 1, kIpaSize, desc::kAttrNormalRwx));
}

TEST_F(IdentityMapFixture, MapsRangeCrossing1GiBWithTwoL2Tables) {
  // 0x7FF0_0000 + 2 MiB crosses the 2 GiB line (L1 index 1 → 2).
  ASSERT_TRUE(build(0x7FF0'0000ULL, k2MiB));
  EXPECT_EQ(tables.l2_used, 2U);
  EXPECT_EQ(output_addr(l1[1]), kFakeL2Pa);
  EXPECT_EQ(output_addr(l1[2]), kFakeL2Pa + kPageSize);
}

TEST_F(IdentityMapFixture, RejectsL2PoolExhaustion) {
  init_tables(tables);
  ASSERT_TRUE(map_identity_range(tables, 0x1000'0000ULL, kIpaSize, desc::kAttrNormalRwx));
  ASSERT_TRUE(map_identity_range(tables, 0x5000'0000ULL, kIpaSize, desc::kAttrNormalRwx));
  EXPECT_FALSE(map_identity_range(tables, 0x9000'0000ULL, kIpaSize, desc::kAttrNormalRwx));
}

TEST_F(IdentityMapFixture, RejectsPoolExhaustion) {
  init_tables(tables);
  // Five distinct sub-2 MiB fragments need five L3 tables; pool has four.
  for (std::size_t i = 0; i < kPoolSize; ++i) {
    ASSERT_TRUE(map_identity_range(tables, kIpaBase + (i * k2MiB), kPageSize, desc::kAttrNormalRwx));
  }
  EXPECT_FALSE(map_identity_range(tables, kIpaBase + (kPoolSize * k2MiB), kPageSize, desc::kAttrNormalRwx));
}

TEST_F(IdentityMapFixture, RejectsPageOverlapOnExistingBlock) {
  init_tables(tables);
  ASSERT_TRUE(map_identity_range(tables, kIpaBase, k2MiB, desc::kAttrNormalRwx));
  EXPECT_FALSE(map_identity_range(tables, kIpaBase + kPageSize, kPageSize, desc::kAttrNormalRwData));
}

TEST_F(IdentityMapFixture, RejectsPageOverlapOnExistingPage) {
  init_tables(tables);
  ASSERT_TRUE(map_identity_range(tables, kIpaBase, kPageSize, desc::kAttrNormalRwx));
  EXPECT_FALSE(map_identity_range(tables, kIpaBase, kPageSize, desc::kAttrNormalRwData));
}

TEST_F(IdentityMapFixture, RejectsAddressSpaceOverflow) {
  init_tables(tables);
  EXPECT_FALSE(map_range(tables, kIpaLimit - kPageSize, 0, 2 * kPageSize, desc::kAttrNormalRwx));
  EXPECT_FALSE(map_range(tables, 0, kPaLimit - kPageSize, 2 * kPageSize, desc::kAttrNormalRwx));
  EXPECT_FALSE(map_range(tables, 0, kPaLimit, kPageSize, desc::kAttrNormalRwx));
}

TEST_F(IdentityMapFixture, MapsTheLastPageBelowEachLimit) {
  init_tables(tables);
  EXPECT_TRUE(map_range(tables, kIpaLimit - kPageSize, kPaLimit - kPageSize, kPageSize, desc::kAttrNormalRwx));
}
