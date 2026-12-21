#include "nova/bounded_vec.hpp"
#include "nova/index.hpp"

#include <cstdint>
#include <gtest/gtest.h>

using nova::BoundedVec;

namespace {

using Small = nova::Index<struct SmallTag, 8>;

// An element with no default constructor, the case plain fixed arrays cannot hold.
struct Entry {
  Small         slot;
  std::uint64_t word = 0;
};

TEST(BoundedVec, StartsEmpty) {
  const BoundedVec<Entry, 2> items;
  EXPECT_EQ(items.size(), 0U);
  EXPECT_TRUE(items.span().empty());
}

TEST(BoundedVec, KeepsPushOrderUpToCapacity) {
  BoundedVec<Entry, 2> items;
  EXPECT_TRUE(items.push({.slot = Small::at<3>(), .word = 30}));
  EXPECT_TRUE(items.push({.slot = Small::at<5>(), .word = 50}));
  EXPECT_FALSE(items.push({.slot = Small::at<7>(), .word = 70})); // full: refused, nothing overwritten
  ASSERT_EQ(items.size(), 2U);
  EXPECT_EQ(items.span()[0].slot, Small::at<3>());
  EXPECT_EQ(items.span()[1].word, 50U);
}

TEST(BoundedVec, ClearForgetsEveryEntry) {
  BoundedVec<Entry, 2> items;
  ASSERT_TRUE(items.push({.slot = Small::at<1>()}));
  items.clear();
  EXPECT_TRUE(items.span().empty());
  ASSERT_TRUE(items.push({.slot = Small::at<2>(), .word = 9}));
  EXPECT_EQ(items.span()[0].word, 9U);
}

TEST(BoundedVec, CopiesTheFilledEntries) {
  BoundedVec<Entry, 3> items;
  ASSERT_TRUE(items.push({.slot = Small::at<4>(), .word = 1}));
  BoundedVec<Entry, 3> copy = items;
  items.clear();
  ASSERT_EQ(copy.size(), 1U);
  EXPECT_EQ(copy.span()[0].slot, Small::at<4>());
}

TEST(BoundedVec, TakeFrontReturnsValuesInArrivalOrder) {
  BoundedVec<Entry, 3> items;
  ASSERT_TRUE(items.push({.slot = Small::at<1>(), .word = 1}));
  ASSERT_TRUE(items.push({.slot = Small::at<2>(), .word = 2}));
  ASSERT_TRUE(items.push({.slot = Small::at<3>(), .word = 3}));
  for (std::uint64_t word = 1; word <= 3; ++word) {
    const auto front = items.take_front();
    ASSERT_TRUE(front.has_value());
    EXPECT_EQ(front->word, word);
  }
  EXPECT_FALSE(items.take_front().has_value());
}

TEST(BoundedVec, TakeFrontMakesRoomForANewValue) {
  BoundedVec<Entry, 2> items;
  ASSERT_TRUE(items.push({.slot = Small::at<1>(), .word = 1}));
  ASSERT_TRUE(items.push({.slot = Small::at<2>(), .word = 2}));
  ASSERT_TRUE(items.take_front().has_value());
  EXPECT_TRUE(items.push({.slot = Small::at<3>(), .word = 3}));
  ASSERT_EQ(items.size(), 2U);
  EXPECT_EQ(items.span()[0].word, 2U);
  EXPECT_EQ(items.span()[1].word, 3U);
}

} // namespace
