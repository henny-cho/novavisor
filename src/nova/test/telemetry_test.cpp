// EL2's telemetry publisher against the host's reader, under real thread concurrency: a reading is never two
// readings mixed, and a sequence moves only when the value does.

#include "nova/telemetry.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

namespace {

using nova::telemetry::Descriptor;
using nova::telemetry::Header;
using nova::telemetry::Publisher;
using nova::telemetry::Region;

// What one attempt at a slot came back with; `stable` false means the writer was inside the window or crossed
// it, so the bytes are not a reading and the caller retries.
struct Reading {
  bool          stable = false;
  std::uint64_t seq    = 0;
  std::uint64_t stamp  = 0;
  std::size_t   bytes  = 0;
};

// The host's reader (the Python one mirrors it); EL2 only publishes.
[[nodiscard]] auto read_slot(void* base, std::size_t index, void* out, std::size_t capacity) -> Reading {
  Reading     reading{};
  auto*       bytes      = static_cast<unsigned char*>(base);
  Descriptor& descriptor = reinterpret_cast<Descriptor*>(bytes + NOVA_TLM_HEADER_SIZE)[index];

  const std::uint64_t before = std::atomic_ref{descriptor.seq}.load(std::memory_order_acquire);
  if ((before & 1U) != 0U || descriptor.bytes > capacity) {
    return reading;
  }
  std::memcpy(out, bytes + descriptor.at, descriptor.bytes);
  const std::uint64_t stamp = descriptor.stamp;
  std::atomic_thread_fence(std::memory_order_acquire);

  reading.stable = std::atomic_ref{descriptor.seq}.load(std::memory_order_relaxed) == before;
  reading.seq    = before;
  reading.stamp  = stamp;
  reading.bytes  = descriptor.bytes;
  return reading;
}

constexpr std::uint32_t kPeriodUs = 10'000;
constexpr std::uint32_t kBudget   = NOVA_TLM_PAYLOAD_BYTES;
constexpr std::uint32_t kFreq     = 62'500'000;

// Every word carries the same generation, so a reading with two different words is a torn copy.
constexpr std::size_t kWords = 64;

struct Source {
  std::array<std::uint64_t, kWords> word{};

  void set(std::uint64_t generation) noexcept {
    for (auto& value : word) {
      value = generation;
    }
  }
};

// One bound region with the descriptor table reachable by offset, as the Python reader sees it.
struct Fixture {
  Region    region{};
  Publisher publisher{};

  Fixture() { publisher.bind(region.byte.data(), kPeriodUs, kBudget, kFreq); }

  auto base() noexcept -> void* { return region.byte.data(); }

  auto header() noexcept -> Header& { return *reinterpret_cast<Header*>(region.byte.data()); }

  auto descriptor(std::size_t index) noexcept -> Descriptor& {
    return reinterpret_cast<Descriptor*>(region.byte.data() + NOVA_TLM_HEADER_SIZE)[index];
  }
};

TEST(TelemetryRegion, GeometryTravelsAndTheMagicComesLast) {
  Fixture fixture;
  Source  source{};

  // Before open() a reader sees no region, not a slot table still being filled.
  EXPECT_EQ(fixture.header().magic, 0U);
  EXPECT_EQ(fixture.header().version, NOVA_TLM_VERSION);
  EXPECT_EQ(fixture.header().period_us, kPeriodUs);
  EXPECT_EQ(fixture.header().budget, kBudget);
  EXPECT_EQ(fixture.header().freq, kFreq);
  EXPECT_EQ(fixture.header().slots, 0U);

  ASSERT_TRUE(fixture.publisher.declare(&source, sizeof source));
  fixture.publisher.open();

  EXPECT_EQ(fixture.header().magic, NOVA_TLM_MAGIC);
  EXPECT_EQ(fixture.header().slots, 1U);
  EXPECT_EQ(fixture.header().bytes, sizeof source);
  EXPECT_EQ(fixture.header().max_slots, NOVA_TLM_MAX_SLOTS);
  EXPECT_EQ(fixture.header().desc_size, NOVA_TLM_DESC_SIZE);
}

TEST(TelemetryRegion, ASlotIsFoundByTheAddressItCopies) {
  Fixture fixture;
  Source  first{};
  Source  second{};

  ASSERT_TRUE(fixture.publisher.declare(&first, sizeof first));
  ASSERT_TRUE(fixture.publisher.declare(&second, sizeof second));
  fixture.publisher.open();

  // The identity is the address the host resolves from symbols; no name table exists.
  EXPECT_EQ(fixture.descriptor(0).source, reinterpret_cast<std::uintptr_t>(&first));
  EXPECT_EQ(fixture.descriptor(1).source, reinterpret_cast<std::uintptr_t>(&second));
  // And payloads do not overlap.
  EXPECT_GE(fixture.descriptor(1).at, fixture.descriptor(0).at + fixture.descriptor(0).bytes);
}

TEST(TelemetryRegion, TheSequenceMovesWhenTheValueDoes) {
  Fixture fixture;
  Source  source{};
  source.set(1);
  ASSERT_TRUE(fixture.publisher.declare(&source, sizeof source));
  fixture.publisher.open();

  std::array<std::uint64_t, kWords> out{};
  const auto                        read = [&] { return read_slot(fixture.base(), 0, out.data(), sizeof out); };

  fixture.publisher.publish(100);
  const Reading first = read();
  ASSERT_TRUE(first.stable);
  EXPECT_EQ(out[0], 1U);
  EXPECT_EQ(first.stamp, 100U);

  // A turn over an unchanged value leaves the sequence and the stamp alone.
  fixture.publisher.publish(200);
  fixture.publisher.publish(300);
  const Reading quiet = read();
  ASSERT_TRUE(quiet.stable);
  EXPECT_EQ(quiet.seq, first.seq);
  EXPECT_EQ(quiet.stamp, 100U);

  source.set(2);
  fixture.publisher.publish(400);
  const Reading moved = read();
  ASSERT_TRUE(moved.stable);
  EXPECT_NE(moved.seq, first.seq);
  EXPECT_EQ(moved.stamp, 400U);
  EXPECT_EQ(out[0], 2U);
}

TEST(TelemetryRegion, AValueOfZerosIsToldFromOneNeverCopied) {
  Fixture fixture;
  Source  source{};
  ASSERT_TRUE(fixture.publisher.declare(&source, sizeof source));
  fixture.publisher.open();
  EXPECT_EQ(fixture.descriptor(0).seq, 0U);

  fixture.publisher.publish(100);
  const std::uint64_t copied = fixture.descriptor(0).seq;
  EXPECT_NE(copied, 0U);
  EXPECT_EQ(fixture.descriptor(0).stamp, 100U);

  fixture.publisher.publish(200);
  EXPECT_EQ(fixture.descriptor(0).seq, copied);
  EXPECT_EQ(fixture.descriptor(0).stamp, 100U);
}

TEST(TelemetryRegion, AReaderInsideTheWindowIsToldToRetry) {
  Fixture fixture;
  Source  source{};
  ASSERT_TRUE(fixture.publisher.declare(&source, sizeof source));
  fixture.publisher.open();
  fixture.publisher.publish(1);

  // What a reader arriving mid-copy sees, set by hand: the publisher never returns with the window open.
  fixture.descriptor(0).seq += 1;

  std::array<std::uint64_t, kWords> out{};
  EXPECT_FALSE(read_slot(fixture.base(), 0, out.data(), sizeof out).stable);
}

TEST(TelemetryRegion, ASlotTooBigForTheCallerIsRefusedNotTruncated) {
  Fixture fixture;
  Source  source{};
  ASSERT_TRUE(fixture.publisher.declare(&source, sizeof source));
  fixture.publisher.open();
  fixture.publisher.publish(1);

  std::array<std::uint64_t, kWords / 2> small{};
  // Half a struct would decode as a plausible reading of fields never read.
  EXPECT_FALSE(read_slot(fixture.base(), 0, small.data(), sizeof small).stable);
}

TEST(TelemetryRegion, SpansThatAreNotWholeWordsTravelWhole) {
  Fixture             fixture;
  std::uint16_t       narrow = 0;
  std::array<char, 3> odd{};

  // Spans narrower than a word, or of odd length, exercise only the copy's byte tail.
  ASSERT_TRUE(fixture.publisher.declare(&narrow, sizeof narrow));
  ASSERT_TRUE(fixture.publisher.declare(&odd, sizeof odd));
  fixture.publisher.open();

  narrow = 0xBEEF;
  odd    = {'a', 'b', 'c'};
  fixture.publisher.publish(7);

  std::uint16_t       out_narrow = 0;
  std::array<char, 3> out_odd{};
  ASSERT_TRUE(read_slot(fixture.base(), 0, &out_narrow, sizeof out_narrow).stable);
  ASSERT_TRUE(read_slot(fixture.base(), 1, out_odd.data(), sizeof out_odd).stable);
  EXPECT_EQ(out_narrow, 0xBEEF);
  EXPECT_EQ(out_odd, (std::array<char, 3>{'a', 'b', 'c'}));
}

TEST(TelemetryRegion, ABudgetSpreadsOneSweepOverSeveralTurns) {
  Region    region{};
  Source    first{};
  Source    second{};
  Publisher publisher{};
  publisher.bind(region.byte.data(), kPeriodUs, sizeof(Source), kFreq);

  ASSERT_TRUE(publisher.declare(&first, sizeof first));
  ASSERT_TRUE(publisher.declare(&second, sizeof second));
  publisher.open();

  first.set(1);
  second.set(1);

  // One slot fits the budget, so a turn takes one and the cursor holds its place.
  EXPECT_EQ(publisher.publish(10), sizeof(Source));
  std::array<std::uint64_t, kWords> out{};
  EXPECT_TRUE(read_slot(region.byte.data(), 0, out.data(), sizeof out).stable);
  EXPECT_EQ(out[0], 1U);
  EXPECT_EQ(read_slot(region.byte.data(), 1, out.data(), sizeof out).stamp, 0U);

  EXPECT_EQ(publisher.publish(20), sizeof(Source));
  EXPECT_EQ(read_slot(region.byte.data(), 1, out.data(), sizeof out).stamp, 20U);
}

TEST(TelemetryRegion, TheRegionRefusesWhatItCannotHold) {
  Region    region{};
  Publisher publisher{};
  publisher.bind(region.byte.data(), kPeriodUs, kBudget, kFreq);
  Source source{};

  std::vector<Source> filler(NOVA_TLM_MAX_SLOTS);
  std::size_t         accepted = 0;
  for (auto& item : filler) {
    if (publisher.declare(&item, sizeof item)) {
      ++accepted;
    }
  }
  // Whichever ceiling is reached first, the answer is no, never a payload over a neighbour's.
  EXPECT_EQ(publisher.slots(), accepted);
  const bool room = accepted < NOVA_TLM_MAX_SLOTS && (accepted + 1) * sizeof(Source) <= NOVA_TLM_PAYLOAD_BYTES;
  EXPECT_EQ(publisher.declare(&source, sizeof source), room);
  EXPECT_FALSE(publisher.declare(&source, 0));
}

TEST(TelemetryRegion, AnUnplacedPublisherIsInert) {
  Publisher publisher{};
  Source    source{};
  EXPECT_FALSE(publisher.placed());
  EXPECT_FALSE(publisher.declare(&source, sizeof source));
  EXPECT_EQ(publisher.publish(1), 0U);
  publisher.open();
}

// A writer keeps bumping a generation while a reader reads; every accepted reading is one generation.
TEST(TelemetryRegion, NoAcceptedReadingIsEverAMixOfTwo) {
  Fixture           fixture;
  Source            source{};
  std::atomic<bool> running{true};

  ASSERT_TRUE(fixture.publisher.declare(&source, sizeof source));
  fixture.publisher.open();

  std::thread writer([&] {
    for (std::uint64_t generation = 1; running.load(std::memory_order_relaxed); ++generation) {
      source.set(generation);
      fixture.publisher.publish(generation);
    }
  });

  std::size_t accepted = 0;
  std::size_t retried  = 0;
  for (int attempt = 0; attempt < 200'000; ++attempt) {
    std::array<std::uint64_t, kWords> out{};
    const Reading                     reading = read_slot(fixture.base(), 0, out.data(), sizeof out);
    if (!reading.stable) {
      ++retried;
      continue;
    }
    ++accepted;
    for (const auto value : out) {
      ASSERT_EQ(value, out[0]) << "attempt " << attempt << " assembled two readings";
    }
  }
  running.store(false, std::memory_order_relaxed);
  writer.join();

  // Not vacuous: a seqlock that always said "retry" would pass the loop above.
  EXPECT_GT(accepted, 0U);
  EXPECT_EQ(accepted + retried, 200'000U);
}

// The periodic and final turns at once, as a halt makes them: unordered, two turns would lose an increment
// and move a sequence backwards, which only the sequence (not the payload) can witness.
TEST(TelemetryRegion, TwoWritersDoNotLoseEachOthersSequence) {
  Fixture           fixture;
  Source            source{};
  std::atomic<bool> running{true};

  ASSERT_TRUE(fixture.publisher.declare(&source, sizeof source));
  fixture.publisher.open();

  std::thread periodic([&] {
    for (std::uint64_t generation = 1; running.load(std::memory_order_relaxed); ++generation) {
      source.set(generation);
      fixture.publisher.publish(generation);
    }
  });
  std::thread final_turn([&] {
    while (running.load(std::memory_order_relaxed)) {
      fixture.publisher.publish_all(0);
    }
  });

  // The sequence alone, in a tight loop: copying a payload would leave the reader too far behind to see a step back.
  const std::atomic_ref<std::uint64_t> sequence{fixture.descriptor(0).seq};
  std::uint64_t                        highest = 0;
  std::uint64_t                        undone  = 0;
  for (int attempt = 0; attempt < 20'000'000 && undone == 0; ++attempt) {
    const std::uint64_t seen = sequence.load(std::memory_order_relaxed);
    // Only completed (even) turns are comparable.
    if (seen % 2 != 0) {
      continue;
    }
    if (seen < highest) {
      undone = highest;
    }
    highest = seen;
  }
  running.store(false, std::memory_order_relaxed);
  periodic.join();
  final_turn.join();

  // After the joins, so a failure cannot leave threads running into their destructors.
  EXPECT_EQ(undone, 0U) << "a turn put back a number another had moved past";
  // Not vacuous: the number moved.
  EXPECT_GT(highest, 0U);
}

} // namespace
