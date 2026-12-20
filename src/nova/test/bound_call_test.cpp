// Host tests for BoundCall: the argument a call was made with comes back with its own type, through copies.

#include "nova/bound_call.hpp"
#include "nova/index.hpp"

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <optional>

namespace {

using Slot = nova::Index<struct SlotTag, 8>;
using Call = nova::BoundCall<8>;

std::optional<Slot> g_seen;
int                 g_bare = 0;

void take_slot(Slot slot) noexcept {
  g_seen = slot;
}

void take_nothing() noexcept {
  ++g_bare;
}

TEST(BoundCall, ATypedArgumentComesBackWithItsType) {
  g_seen.reset();
  const Call call = Call::make<&take_slot>(Slot::at<5>());
  call();
  ASSERT_TRUE(g_seen.has_value());
  EXPECT_EQ(g_seen->raw(), 5U);
}

TEST(BoundCall, ACopyCarriesTheSameArgument) {
  g_seen.reset();
  Call copy;
  {
    const Call original = Call::make<&take_slot>(Slot::at<3>());
    copy                = original;
  }
  copy();
  ASSERT_TRUE(g_seen.has_value());
  EXPECT_EQ(g_seen->raw(), 3U);
}

TEST(BoundCall, ACallWithoutAnArgumentRunsItsFunction) {
  g_bare          = 0;
  const Call call = Call::make<&take_nothing>();
  call();
  call();
  EXPECT_EQ(g_bare, 2);
}

} // namespace
