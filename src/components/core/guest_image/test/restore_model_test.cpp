// Host tests for a fresh window's contents, and for the restore cursor: a window is covered once, block by block,
// and the next restore starts over.

#include "guest_image/restore_model.hpp"

#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <optional>

namespace {

using namespace nova::guest_image;

TEST(FreshRun, IsTheImageThenZerosThenTheDtbThenZeros) {
  constexpr std::array<std::uint8_t, 3> kImage{1, 2, 3};
  constexpr std::array<std::uint8_t, 2> kDtb{8, 9};
  const nova::GuestDescriptor           guest{.ipa_base     = 0x1000,
                                              .ipa_size     = 16,
                                              .dtb          = kDtb.data(),
                                              .dtb_size     = kDtb.size(),
                                              .dtb_ipa      = 0x100A,
                                              .payload      = kImage.data(),
                                              .payload_size = kImage.size()};
  std::array<std::uint8_t, 16>          window{};
  for (std::uint64_t offset = 0; offset < guest.ipa_size;) {
    const WindowRun run = fresh_run(guest, offset);
    ASSERT_GT(run.size, 0U);
    for (std::uint64_t i = 0; i < run.size; ++i) {
      window.at(offset + i) = run.source != nullptr ? run.source[i] : 0;
    }
    offset += run.size;
  }
  EXPECT_EQ(window, (std::array<std::uint8_t, 16>{1, 2, 3, 0, 0, 0, 0, 0, 0, 0, 8, 9, 0, 0, 0, 0}));
  EXPECT_EQ(fresh_run(guest, 2).size, 1U); // from inside a run, only what is left of it
}

TEST(RestoreCursor, CoversTheWindowOnceInOrderAndReportsItsTotals) {
  constexpr std::uint64_t      kWindow = 2 * kRestoreBlock + 4096;
  RestoreCursor                cursor;
  std::uint64_t                expected = 0;
  std::optional<RestoreTotals> totals;
  while (!totals) {
    const RestoreBlock block = cursor.next(kWindow);
    ASSERT_EQ(block.offset, expected);
    ASSERT_GT(block.size, 0U);
    expected += block.size;
    totals = cursor.advance(kWindow, /*written=*/16);
  }
  EXPECT_EQ(expected, kWindow);
  EXPECT_EQ(totals->examined_bytes, kWindow);
  EXPECT_EQ(totals->written_bytes, 3 * 16U);
}

TEST(RestoreCursor, AFinishedRestoreLeavesTheNextOneAtTheWindowsStart) {
  RestoreCursor cursor;
  ASSERT_TRUE(cursor.advance(kRestoreBlock, 0).has_value());
  EXPECT_EQ(cursor.next(kRestoreBlock).offset, 0U);
  EXPECT_FALSE(cursor.advance(2 * kRestoreBlock, 0).has_value());
  EXPECT_EQ(cursor.next(2 * kRestoreBlock).offset, kRestoreBlock); // and an unfinished one goes on
}

} // namespace
