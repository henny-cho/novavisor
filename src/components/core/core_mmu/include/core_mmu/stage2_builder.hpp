#pragma once

// Pure Stage 2 table population (ARM ARM DDI0487 §D5.2), host-tested. Maps page-aligned IPA->PA ranges:
// a chunk whose IPA slot and PA are both 2 MiB-aligned becomes an L2 Block, the rest L3 Pages from a pool.
//
// Level strides (4 KiB granule):
//   L1  bits 38:30   (entry covers 1 GiB)
//   L2  bits 29:21   (entry covers 2 MiB; Block or Table)
//   L3  bits 20:12   (entry covers 4 KiB, always a Page)

#include "core_mmu/stage2_descriptor.hpp"
#include "nova/arch/granule.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nova::mmu {

inline constexpr std::size_t kTableEntries = 512;

// IPA bit positions where each level's index field starts (4 KiB granule).
inline constexpr std::uint64_t kL1Shift = 30U;              // entry covers 1 GiB
inline constexpr std::uint64_t kL2Shift = 21U;              // entry covers 2 MiB
inline constexpr std::uint64_t kL3Shift = arch::kPageShift; // entry covers one page
// 9-bit index field — one entry per table slot.
inline constexpr std::uint64_t kIndexMask = kTableEntries - 1;

inline constexpr std::uint64_t k1GiB = 1ULL << kL1Shift;
inline constexpr std::uint64_t k2MiB = 1ULL << kL2Shift;

using Table = std::array<std::uint64_t, kTableEntries>;

// Table set for one Stage 2 address space: the L1 root plus L2/L3 pools consumed on demand. Each
// *_pool_pas entry is the page-aligned PA written into descriptors (link-time addresses, or test sentinels).
struct Stage2Tables {
  Table*                         l1;
  std::span<Table>               l2_pool;
  std::span<const std::uint64_t> l2_pool_pas;
  std::span<Table>               l3_pool;
  std::span<const std::uint64_t> l3_pool_pas;
  std::size_t                    l2_used = 0;
  std::size_t                    l3_used = 0; // builder-internal cursor
};

// --- Index extractors -------------------------------------------------------

[[nodiscard]] constexpr auto l1_index(std::uint64_t ipa) noexcept -> std::size_t {
  return static_cast<std::size_t>((ipa >> kL1Shift) & kIndexMask);
}

[[nodiscard]] constexpr auto l2_index(std::uint64_t ipa) noexcept -> std::size_t {
  return static_cast<std::size_t>((ipa >> kL2Shift) & kIndexMask);
}

[[nodiscard]] constexpr auto l3_index(std::uint64_t ipa) noexcept -> std::size_t {
  return static_cast<std::size_t>((ipa >> kL3Shift) & kIndexMask);
}

// Each level reads its own 9-bit slice of the IPA and nothing below it.
// A slice that leaked lower bits would send two addresses in the same
// slot to different entries, and the walk would resolve to a frame the
// caller never mapped.
static_assert(
    [] {
      const std::uint64_t base = 0x5000'0000ULL; // 1.25 GiB → L1 1, L2 128, L3 0
      return l1_index(0) == 0U && l1_index(k1GiB) == 1U && l1_index(2 * k1GiB) == 2U && l1_index(base) == 1U &&
             l1_index(0x4FFF'FFFFULL) == 1U && l1_index(0x7FFF'FFFFULL) == 1U && // both ends of the same 1 GiB slot
             l2_index(0) == 0U && l2_index(k2MiB) == 1U && l2_index(base) == 128U && l3_index(0) == 0U &&
             l3_index(arch::kPageSize) == 1U && l3_index(base) == 0U && // base is 2 MiB-aligned
             l3_index(base + arch::kPageSize) == 1U && l3_index(base + (255U * arch::kPageSize)) == 255U;
    }(),
    "each level indexes its own slice of the IPA: bits 38:30, 29:21 and 20:12");

// --- Builder ----------------------------------------------------------------

// Reset every table to kInvalid and rewind the L3 pool.
inline void init_tables(Stage2Tables& t) noexcept {
  t.l1->fill(kInvalid);
  for (Table& l2 : t.l2_pool) {
    l2.fill(kInvalid);
  }
  for (Table& l3 : t.l3_pool) {
    l3.fill(kInvalid);
  }
  t.l2_used = 0;
  t.l3_used = 0;
}

namespace detail {

inline auto find_l2(Stage2Tables& t, std::uint64_t table_pa) noexcept -> Table* {
  for (std::size_t i = 0; i < t.l2_used; ++i) {
    if ((t.l2_pool_pas[i] & desc::kOutputAddrMask) == table_pa) {
      return &t.l2_pool[i];
    }
  }
  return nullptr;
}

// Locate the pool table backing an existing L2 Table descriptor.
inline auto find_l3(Stage2Tables& t, std::uint64_t table_pa) noexcept -> Table* {
  for (std::size_t i = 0; i < t.l3_used; ++i) {
    if ((t.l3_pool_pas[i] & desc::kOutputAddrMask) == table_pa) {
      return &t.l3_pool[i];
    }
  }
  return nullptr;
}

} // namespace detail

// Map IPA [ipa_base, +size) onto PA [pa_base, +size) with the given leaf attributes, once per disjoint range
// after init_tables(). False, leaving tables that must not be activated, when a bound is unaligned or past
// the IPA/PA width, a pool runs out, or the range overlaps an existing mapping.
[[nodiscard]] inline auto map_range(Stage2Tables& t, std::uint64_t ipa_base, std::uint64_t pa_base, std::uint64_t size,
                                    std::uint64_t leaf_attrs) noexcept -> bool {
  if (t.l1 == nullptr || t.l2_pool.size() != t.l2_pool_pas.size() || t.l3_pool.size() != t.l3_pool_pas.size() ||
      size == 0 || ((ipa_base | pa_base | size) & arch::kPageMask) != 0 || ipa_base >= kStage2IpaLimit ||
      size > kStage2IpaLimit - ipa_base || pa_base >= kStage2PaLimit || size > kStage2PaLimit - pa_base) {
    return false;
  }
  // Constant IPA→PA displacement; well-defined under unsigned wraparound
  // even when pa_base < ipa_base.
  const std::uint64_t pa_off = pa_base - ipa_base;

  Table&              l1  = *t.l1;
  const std::uint64_t end = ipa_base + size;

  std::uint64_t addr = ipa_base;
  while (addr < end) {
    const std::size_t i1 = l1_index(addr);
    Table*            l2 = nullptr;
    if (!is_valid(l1[i1])) {
      if (t.l2_used >= t.l2_pool.size()) {
        return false;
      }
      l1[i1] = make_table(t.l2_pool_pas[t.l2_used]);
      l2     = &t.l2_pool[t.l2_used++];
    } else {
      if (descriptor_type(l1[i1]) != desc::kTypeTable) {
        return false;
      }
      l2 = detail::find_l2(t, output_addr(l1[i1]));
      if (l2 == nullptr) {
        return false;
      }
    }
    const std::uint64_t l1_end     = ((addr >> kL1Shift) + 1U) << kL1Shift;
    const std::uint64_t region_end = end < l1_end ? end : l1_end;

    while (addr < region_end) {
      const std::size_t i2 = l2_index(addr);

      // Whole free 2 MiB slot with a Block-alignable PA → Block
      // descriptor, no L3 spent.
      if ((addr % k2MiB) == 0 && ((addr + pa_off) % k2MiB) == 0 && region_end - addr >= k2MiB && !is_valid((*l2)[i2])) {
        (*l2)[i2] = make_block(addr + pa_off, leaf_attrs);
        addr += k2MiB;
        continue;
      }

      // Partial slot (or one already backed by pages) → L3 Pages.
      Table* l3 = nullptr;
      if (!is_valid((*l2)[i2])) {
        if (t.l3_used >= t.l3_pool.size()) {
          return false; // pool exhausted
        }
        (*l2)[i2] = make_table(t.l3_pool_pas[t.l3_used]);
        l3        = &t.l3_pool[t.l3_used];
        ++t.l3_used;
      } else {
        if (descriptor_type((*l2)[i2]) == desc::kTypeBlock) {
          return false; // overlaps an existing Block mapping
        }
        l3 = detail::find_l3(t, output_addr((*l2)[i2]));
        if (l3 == nullptr) {
          return false;
        }
      }

      const std::uint64_t slot_end  = (addr & ~(k2MiB - 1)) + k2MiB;
      const std::uint64_t chunk_end = (region_end < slot_end) ? region_end : slot_end;
      for (; addr < chunk_end; addr += arch::kPageSize) {
        const std::size_t i3 = l3_index(addr);
        if (is_valid((*l3)[i3])) {
          return false;
        }
        (*l3)[i3] = make_page(addr + pa_off, leaf_attrs);
      }
    }
  }
  return true;
}

} // namespace nova::mmu
