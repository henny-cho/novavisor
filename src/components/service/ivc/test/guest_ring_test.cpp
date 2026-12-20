// The guests' IVC ring itself, compiled as C++, under real thread concurrency.

#include "guest_ring.h"

#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <thread>

namespace {

// One ring's header and slots, at the alignment the shared page gives it.
struct alignas(64) RingStorage {
  std::array<unsigned char, NOVA_IVC_RING_SLOTS_OFF + (NOVA_IVC_RING_SLOTS * sizeof(std::uint64_t))> bytes{};

  auto base() noexcept -> std::uintptr_t { return reinterpret_cast<std::uintptr_t>(bytes.data()); }
};

TEST(GuestRing, PushPopRoundTrips) {
  RingStorage mem;
  ASSERT_EQ(ring_push(mem.base(), 0xABCDULL), 1);
  std::uint64_t v = 0;
  ASSERT_EQ(ring_pop(mem.base(), &v), 1);
  EXPECT_EQ(v, 0xABCDULL);
  EXPECT_EQ(ring_pop(mem.base(), &v), 0); // drained
}

TEST(GuestRing, FullRingRejectsUntilPopped) {
  RingStorage mem;
  for (std::uint64_t i = 0; i < NOVA_IVC_RING_SLOTS; ++i) {
    ASSERT_EQ(ring_push(mem.base(), i), 1);
  }
  EXPECT_EQ(ring_push(mem.base(), 999), 0);
  std::uint64_t v = 0;
  ASSERT_EQ(ring_pop(mem.base(), &v), 1);
  EXPECT_EQ(v, 0U);
  EXPECT_EQ(ring_push(mem.base(), 999), 1); // one slot freed
}

TEST(GuestRing, IndicesSurviveU32Wraparound) {
  RingStorage mem;
  // Monotonic indices preloaded near the u32 limit must keep working across the wrap.
  const std::uint32_t near_wrap                                                = ~0U - 3;
  *reinterpret_cast<std::uint32_t*>(mem.bytes.data() + NOVA_IVC_RING_WIDX_OFF) = near_wrap;
  *reinterpret_cast<std::uint32_t*>(mem.bytes.data() + NOVA_IVC_RING_RIDX_OFF) = near_wrap;
  for (std::uint64_t i = 0; i < 8; ++i) {
    ASSERT_EQ(ring_push(mem.base(), i), 1);
    std::uint64_t v = ~0ULL;
    ASSERT_EQ(ring_pop(mem.base(), &v), 1);
    EXPECT_EQ(v, i);
  }
}

TEST(GuestRing, SpscConcurrentSequenceIntact) {
  RingStorage mem;

  constexpr std::uint64_t kCount = 200'000;

  std::thread producer{[&] {
    for (std::uint64_t i = 0; i < kCount; ++i) {
      while (ring_push(mem.base(), i) == 0) {
        // full — consumer is behind
      }
    }
  }};

  std::uint64_t received = 0;
  bool          in_order = true;
  while (received < kCount) {
    std::uint64_t v = 0;
    if (ring_pop(mem.base(), &v) != 0) {
      in_order = in_order && v == received;
      ++received;
    }
  }
  producer.join();

  EXPECT_TRUE(in_order); // every value arrived exactly once, in order
}

} // namespace
