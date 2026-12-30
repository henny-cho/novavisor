#pragma once

// Per-CPU overwriting trace rings over the nova/abi/trace_ring.h layout; the base is injected, so the
// protocol is host-tested under real threads. A core owns its ring: emit() never fails, blocks or reads the
// reader, and a reader that stops costs only overwritten history.

#include "nova/abi/trace_ring.h"

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace nova::trace {

// Mirrors of the ABI layouts: a moved #define stops the build at these static_asserts.
struct Record {
  std::uint64_t ts    = 0;
  std::uint16_t type  = 0;
  std::uint8_t  cpu   = 0;
  std::uint8_t  flags = 0;
  std::uint32_t a     = 0;
  std::uint64_t b     = 0;
  std::uint64_t c     = 0;
};

static_assert(sizeof(Record) == NOVA_TRACE_REC_SIZE);
// Indexing is a mask, and a record sized this way never straddles a
// cache line: emit() writes one line, and a reader copies one.
static_assert(std::has_single_bit(std::size_t{NOVA_TRACE_REC_SIZE}), "a record size must be a power of two");
static_assert(offsetof(Record, ts) == NOVA_TRACE_TS_OFF);
static_assert(offsetof(Record, type) == NOVA_TRACE_TYPE_OFF);
static_assert(offsetof(Record, cpu) == NOVA_TRACE_CPU_OFF);
static_assert(offsetof(Record, flags) == NOVA_TRACE_FLAG_OFF);
static_assert(offsetof(Record, a) == NOVA_TRACE_A_OFF);
static_assert(offsetof(Record, b) == NOVA_TRACE_B_OFF);
static_assert(offsetof(Record, c) == NOVA_TRACE_C_OFF);

// Each mask is exactly what fits below its shift and all a half can hold, so the halves of a word cannot overlap.
static_assert(NOVA_TRACE_PAIR_A_MASK == (1ULL << NOVA_TRACE_PAIR_A_SHIFT) - 1);
static_assert(NOVA_TRACE_PAIR_A_MASK == std::numeric_limits<std::uint16_t>::max());
static_assert(NOVA_TRACE_PAIR_MASK == (1ULL << NOVA_TRACE_PAIR_SHIFT) - 1);
static_assert(NOVA_TRACE_PAIR_MASK == std::numeric_limits<std::uint32_t>::max());

// Two values in a record's first word, and in either of the other two. A total is broken down by `low`.
[[nodiscard]] constexpr auto pair_a(std::uint16_t low, std::uint16_t high) noexcept -> std::uint32_t {
  return static_cast<std::uint32_t>(low) | static_cast<std::uint32_t>(high) << NOVA_TRACE_PAIR_A_SHIFT;
}

[[nodiscard]] constexpr auto pair(std::uint32_t low, std::uint32_t high) noexcept -> std::uint64_t {
  return static_cast<std::uint64_t>(low) | static_cast<std::uint64_t>(high) << NOVA_TRACE_PAIR_SHIFT;
}

struct Header {
  std::uint64_t magic       = 0;
  std::uint32_t version     = 0;
  std::uint32_t record_size = 0;
  std::uint32_t stride      = 0;
  std::uint32_t rings       = 0;
  std::uint32_t capacity    = 0;
  std::uint32_t freq_hz     = 0;
  std::uint32_t early       = 0;
};

static_assert(offsetof(Header, magic) == NOVA_TRACE_MAGIC_OFF);
static_assert(offsetof(Header, version) == NOVA_TRACE_VERSION_OFF);
static_assert(offsetof(Header, record_size) == NOVA_TRACE_RECSIZE_OFF);
static_assert(offsetof(Header, stride) == NOVA_TRACE_STRIDE_OFF);
static_assert(offsetof(Header, rings) == NOVA_TRACE_RINGS_OFF);
static_assert(offsetof(Header, capacity) == NOVA_TRACE_CAP_OFF);
static_assert(offsetof(Header, freq_hz) == NOVA_TRACE_FREQ_OFF);
static_assert(offsetof(Header, early) == NOVA_TRACE_EARLY_OFF);
static_assert(sizeof(Header) <= NOVA_TRACE_HEADER_SIZE);

// The least a board may reserve: one ring's peak fill over the host stall the design survives. The peak is a
// per-second ceiling above measured boots (Linux ~42k/s/ring, mixed recovery ~35k), and each run publishes its
// own figure through the bridge's budget.
inline constexpr std::size_t kPeakPerSec  = 133'000;
inline constexpr std::size_t kMinCapacity = kPeakPerSec * NOVA_TRACE_HORIZON_MS / 1000;

// Bytes one ring occupies, header included.
[[nodiscard]] constexpr auto ring_stride(std::size_t capacity) noexcept -> std::size_t {
  return NOVA_TRACE_RECORDS_OFF + capacity * NOVA_TRACE_REC_SIZE;
}

[[nodiscard]] constexpr auto region_size(std::size_t rings, std::size_t capacity) noexcept -> std::size_t {
  return NOVA_TRACE_HEADER_SIZE + rings * ring_stride(capacity);
}

// Ring depth from the region size and ring count (the inverse of region_size()), floored to a power of two so
// indexing stays a mask: a region one record short of a boundary halves every ring.
[[nodiscard]] constexpr auto records_per_ring(std::size_t size, std::size_t rings) noexcept -> std::size_t {
  if (rings == 0 || size < NOVA_TRACE_HEADER_SIZE) {
    return 0;
  }
  const std::size_t per_ring = (size - NOVA_TRACE_HEADER_SIZE) / rings;
  if (per_ring <= NOVA_TRACE_RECORDS_OFF) {
    return 0;
  }
  return std::bit_floor((per_ring - NOVA_TRACE_RECORDS_OFF) / NOVA_TRACE_REC_SIZE);
}

// One core's ring. Default-constructed it is unplaced and takes nothing.
class Ring {
public:
  Ring() = default;

  // The mask travels with the ring: the depth belongs to the region this ring was cut from.
  Ring(void* base, std::size_t capacity) noexcept
      : head_(reinterpret_cast<std::uint64_t*>(static_cast<char*>(base) + NOVA_TRACE_HEAD_OFF)),
        records_(reinterpret_cast<Record*>(static_cast<char*>(base) + NOVA_TRACE_RECORDS_OFF)), mask_(capacity - 1) {}

  [[nodiscard]] auto placed() const noexcept -> bool { return head_ != nullptr; }

  // Records produced since the region was formatted; monotonic, so a reader tells a lap from a rewind.
  [[nodiscard]] auto head() const noexcept -> std::uint64_t {
    return placed() ? std::atomic_ref{*head_}.load(std::memory_order_acquire) : 0;
  }

  // `head` is core-private, so its load is relaxed; the release store publishes the record. A reader that
  // the writer laps mid-copy detects it by re-reading `head`. False when there is no ring to hold it.
  [[nodiscard]] auto emit(std::uint64_t ts, std::uint16_t type, std::uint8_t cpu, std::uint32_t a, std::uint64_t b,
                          std::uint64_t c) noexcept -> bool {
    if (!placed()) {
      return false;
    }
    const std::uint64_t index = std::atomic_ref{*head_}.load(std::memory_order_relaxed);
    records_[index & mask_]   = Record{.ts = ts, .type = type, .cpu = cpu, .flags = 0, .a = a, .b = b, .c = c};
    std::atomic_ref{*head_}.store(index + 1, std::memory_order_release);
    return true;
  }

private:
  std::uint64_t* head_    = nullptr;
  Record*        records_ = nullptr;
  std::uint64_t  mask_    = 0;
};

// Where ring `index` begins inside a region at `base`.
[[nodiscard]] inline auto ring_at(void* base, std::size_t index, std::size_t capacity) noexcept -> void* {
  return static_cast<char*>(base) + NOVA_TRACE_HEADER_SIZE + index * ring_stride(capacity);
}

// Lay out the region: geometry and every head back to zero. Not the magic: `early` is final only once the
// rings are bound, so publish() writes it and then releases the magic.
inline void format(void* base, std::uint32_t rings, std::uint32_t capacity, std::uint32_t freq_hz) noexcept {
  auto* header        = reinterpret_cast<Header*>(base);
  header->version     = NOVA_TRACE_VERSION;
  header->record_size = NOVA_TRACE_REC_SIZE;
  header->stride      = static_cast<std::uint32_t>(ring_stride(capacity));
  header->rings       = rings;
  header->capacity    = capacity;
  header->freq_hz     = freq_hz;
  header->early       = 0;
  // Heads only: a reader's window starts at head - capacity, so a previous boot's records never fall inside it.
  for (std::uint32_t index = 0; index < rings; ++index) {
    auto* head =
        reinterpret_cast<std::uint64_t*>(static_cast<char*>(ring_at(base, index, capacity)) + NOVA_TRACE_HEAD_OFF);
    std::atomic_ref{*head}.store(0, std::memory_order_relaxed);
  }
}

// Record the early-event count and release the magic last, so a region caught mid-format reads as absent.
inline void publish(void* base, std::uint32_t early) noexcept {
  auto* header  = reinterpret_cast<Header*>(base);
  header->early = early;
  std::atomic_ref{header->magic}.store(NOVA_TRACE_MAGIC, std::memory_order_release);
}

// Every core's ring. An event emitted before place() is lost but counted, so early boot does not read as silent.
class Rings {
public:
  // Split `size` bytes into `rings` rings, bind each core's, then publish. Heads are zeroed before any ring is
  // bound and `early` is read after the last, so no event lands where the zeroing discards it and `early` cannot
  // grow once read. Boot context, primary core, before any secondary starts.
  void place(void* base, std::size_t size, std::size_t rings, std::uint32_t freq_hz) noexcept {
    const std::size_t count    = rings < NOVA_TRACE_MAX_RINGS ? rings : NOVA_TRACE_MAX_RINGS;
    const std::size_t capacity = records_per_ring(size, count);
    if (capacity == 0) {
      // No room for one record: left unpublished, so readers see no region and drops keep being counted.
      return;
    }
    format(base, static_cast<std::uint32_t>(count), static_cast<std::uint32_t>(capacity), freq_hz);
    for (std::size_t index = 0; index < count; ++index) {
      ring_[index] = Ring{ring_at(base, index, capacity), capacity};
    }
    publish(base, early_.load(std::memory_order_relaxed));
  }

  // On core `cpu`, below NOVA_TRACE_MAX_RINGS: a core writes only its own ring.
  void emit(std::size_t cpu, std::uint64_t ts, std::uint16_t type, std::uint32_t a, std::uint64_t b,
            std::uint64_t c) noexcept {
    if (!ring_[cpu].emit(ts, type, static_cast<std::uint8_t>(cpu), a, b, c)) {
      early_.fetch_add(1, std::memory_order_relaxed);
    }
  }

private:
  std::array<Ring, NOVA_TRACE_MAX_RINGS> ring_{};
  std::atomic<std::uint32_t>             early_{};
};

} // namespace nova::trace
