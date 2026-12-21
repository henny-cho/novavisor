// Host tests for the init-time route table: inclusive ranges, one owner per key, every malformed or
// overflowing claim refused, and the collector keeping the first refusal.

#include "nova/route.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <utility>

namespace {

using Handler = int (*)() noexcept;
auto one() noexcept -> int {
  return 1;
}
auto two() noexcept -> int {
  return 2;
}
using Table = nova::RouteTable<std::uint32_t, Handler, 4>;

TEST(RouteTable, InclusiveEndsAndEveryOverlapRefused) {
  Table table;
  ASSERT_TRUE(table.declare(0x10, 0x1F, &one));
  EXPECT_EQ(table.find(0x10), &one);
  EXPECT_EQ(table.find(0x1F), &one);
  EXPECT_EQ(table.find(0x0F), nullptr);
  EXPECT_EQ(table.find(0x20), nullptr);
  // identical, touching either end, inside, around
  constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 5> kOverlaps{
      {{0x10, 0x1F}, {0x08, 0x10}, {0x1F, 0x30}, {0x12, 0x14}, {0x00, 0xFF}}};
  for (const auto& [lo, hi] : kOverlaps) {
    EXPECT_FALSE(table.declare(lo, hi, &two)) << lo << ".." << hi;
  }
  EXPECT_TRUE(table.declare(0x20, 0x20, &two)); // adjacency is not overlap
  EXPECT_EQ(table.find(0x20), &two);
  EXPECT_EQ(table.routes().size(), 2U);
}

TEST(RouteTable, MalformedAndOverflowRefused) {
  Table table;
  EXPECT_FALSE(table.declare(2, 1, &one));
  EXPECT_FALSE(table.declare(1, 1, nullptr));
  for (std::uint32_t key = 0; key < 4; ++key) {
    ASSERT_TRUE(table.declare(key, key, &one));
  }
  EXPECT_FALSE(table.declare(9, 9, &one));
  EXPECT_EQ(table.find(9), nullptr);
}

TEST(RouteTable, FindsEveryKeyWhateverOrderItWasDeclaredIn) {
  Table table;
  ASSERT_TRUE(table.declare(0x40, 0x4F, &two));
  ASSERT_TRUE(table.declare(0x30, 0x30, &one));
  ASSERT_TRUE(table.declare(0x10, 0x1F, &one));
  ASSERT_TRUE(table.declare(0x20, 0x2F, &two)); // adjacent to both neighbours
  EXPECT_EQ(table.find(0x10), &one);
  EXPECT_EQ(table.find(0x2F), &two);
  EXPECT_EQ(table.find(0x30), &one);
  EXPECT_EQ(table.find(0x4F), &two);
  EXPECT_EQ(table.find(0x0F), nullptr);
  EXPECT_EQ(table.find(0x50), nullptr);
  const auto routes = table.routes();
  for (std::size_t at = 1; at < routes.size(); ++at) {
    EXPECT_GT(routes[at].lo, routes[at - 1].hi); // kept in key order, disjoint
  }
}

TEST(RouteTable, AGapBetweenRoutesBelongsToNobody) {
  Table table;
  ASSERT_TRUE(table.declare(0x30, 0x3F, &two));
  ASSERT_TRUE(table.declare(0x10, 0x1F, &one));
  EXPECT_EQ(table.find(0x25), nullptr);
  EXPECT_FALSE(table.declare(0x18, 0x32, &one)); // spans the gap into both neighbours
  EXPECT_TRUE(table.declare(0x20, 0x2F, &one));
  EXPECT_EQ(table.find(0x25), &one);
}

TEST(RouteCall, CountsRefusalsAndKeepsTheFirst) {
  Table                  table;
  nova::RouteCall<Table> call{.table = &table};
  call.declare(5, &one);
  call.declare(5, &two);
  call.declare(4, 6, &two);
  EXPECT_EQ(call.refused, 2U);
  EXPECT_EQ(call.first_refused, 5U);
  EXPECT_EQ(table.find(5), &one); // a refused claim changes nothing
}

} // namespace
