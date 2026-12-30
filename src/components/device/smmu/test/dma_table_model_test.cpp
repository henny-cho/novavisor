#include "nova/abi/guest_layout.h"
#include "nova/arch/granule.hpp"
#include "smmu/dma_table_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using namespace nova;

// The guest's RAM and nothing else: the CPU's Stage 2 also maps the IVC page and the device window, which a
// device must not reach. Both halves are asserted, since an empty table satisfies the absences alone.
TEST(SmmuDmaTable, MapsOnlyGuestRam) {
  arch::stage2::TableSet<1, 2> tables{};
  arch::stage2::Stage2Tables   view = arch::stage2::tables_of(tables);
  constexpr GuestDescriptor    guest{
         .ipa_base = 0x5000'0000,
         .ipa_size = 0x10'0000,
         .load_pa  = 0x5200'0000,
         .vmid     = 1,
  };

  ASSERT_TRUE(smmu::build_dma_table(view, guest));

  // The window is under a block, so it is reached through one L3 table:
  // L1 slot, L2 slot, then a page per 4 KiB.
  EXPECT_EQ(view.l3_used, 1U);
  EXPECT_EQ(arch::stage2::descriptor_type(tables.l1[arch::stage2::l1_index(guest.ipa_base)]),
            arch::stage2::desc::kTypeTable);
  EXPECT_EQ(arch::stage2::descriptor_type(tables.l2_pool[0][arch::stage2::l2_index(guest.ipa_base)]),
            arch::stage2::desc::kTypeTable);

  // Both ends of the guest window, translated to the PA slot backing it.
  // A device that reached the tables but found the wrong output address
  // would read another guest's memory with this guest's StreamID.
  constexpr std::uint64_t kLastPage = guest.ipa_base + guest.ipa_size - arch::kPageSize;
  const std::uint64_t     first     = tables.l3_pool[0][arch::stage2::l3_index(guest.ipa_base)];
  const std::uint64_t     last      = tables.l3_pool[0][arch::stage2::l3_index(kLastPage)];
  EXPECT_EQ(arch::stage2::descriptor_type(first), arch::stage2::desc::kTypePage);
  EXPECT_EQ(arch::stage2::output_addr(first), guest.load_pa);
  EXPECT_EQ(arch::stage2::descriptor_type(last), arch::stage2::desc::kTypePage);
  EXPECT_EQ(arch::stage2::output_addr(last), guest.to_pa(kLastPage));
  // Data, not code: a device fetches nothing, and the CPU's executable
  // mapping of the same RAM is the CPU's alone.
  EXPECT_TRUE(arch::stage2::execute_never(first));

  // And it stops where the window does — one page further is absent.
  EXPECT_FALSE(arch::stage2::is_valid(tables.l3_pool[0][arch::stage2::l3_index(guest.ipa_base + guest.ipa_size)]));

  EXPECT_FALSE(arch::stage2::is_valid(tables.l2_pool[0][arch::stage2::l2_index(NOVA_IVC_SHM_IPA)]));
  // The assigned device's BAR: not merely unmapped, the whole 1 GiB slot
  // that would hold it was never given a table.
  EXPECT_FALSE(arch::stage2::is_valid(tables.l1[arch::stage2::l1_index(NOVA_EDU_BAR0_IPA)]));
}

} // namespace
