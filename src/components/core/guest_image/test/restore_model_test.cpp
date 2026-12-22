// Host tests for the restore cursor: a window is covered once, block by block, and the next restore starts over.

#include "guest_image/restore_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>

namespace {

using namespace nova::guest_image;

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
