#pragma once

// EL2's publisher of the telemetry region over the nova/abi/telemetry.h layout, host-tested under real threads.
// It never interprets a slot; it guarantees that bytes a reader accepts are one reading and that a sequence
// leaves 0 at the first copy and then moves exactly when its bytes do.

#include "nova/abi/telemetry.h"
#include "nova/sync.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace nova::telemetry {

// Mirrors of the ABI layouts: a moved #define stops the build at these static_asserts.
struct Descriptor {
  std::uint64_t source = 0;
  std::uint64_t seq    = 0;
  std::uint64_t stamp  = 0;
  std::uint32_t at     = 0;
  std::uint32_t bytes  = 0;
};

static_assert(sizeof(Descriptor) == NOVA_TLM_DESC_SIZE);
static_assert(offsetof(Descriptor, source) == NOVA_TLM_DESC_SOURCE_OFF);
static_assert(offsetof(Descriptor, seq) == NOVA_TLM_DESC_SEQ_OFF);
static_assert(offsetof(Descriptor, stamp) == NOVA_TLM_DESC_STAMP_OFF);
static_assert(offsetof(Descriptor, at) == NOVA_TLM_DESC_AT_OFF);
static_assert(offsetof(Descriptor, bytes) == NOVA_TLM_DESC_BYTES_OFF);

struct Header {
  std::uint64_t magic     = 0;
  std::uint32_t version   = 0;
  std::uint32_t slots     = 0;
  std::uint32_t max_slots = 0;
  std::uint32_t desc_size = 0;
  std::uint32_t period_us = 0;
  std::uint32_t budget    = 0;
  std::uint32_t bytes     = 0;
  std::uint32_t freq      = 0;
};

static_assert(offsetof(Header, magic) == NOVA_TLM_MAGIC_OFF);
static_assert(offsetof(Header, version) == NOVA_TLM_VERSION_OFF);
static_assert(offsetof(Header, slots) == NOVA_TLM_SLOTS_OFF);
static_assert(offsetof(Header, max_slots) == NOVA_TLM_MAXSLOTS_OFF);
static_assert(offsetof(Header, desc_size) == NOVA_TLM_DESCSIZE_OFF);
static_assert(offsetof(Header, period_us) == NOVA_TLM_PERIOD_OFF);
static_assert(offsetof(Header, budget) == NOVA_TLM_BUDGET_OFF);
static_assert(offsetof(Header, bytes) == NOVA_TLM_BYTES_OFF);
static_assert(offsetof(Header, freq) == NOVA_TLM_FREQ_OFF);
static_assert(sizeof(Header) <= NOVA_TLM_HEADER_SIZE);

// The table cannot reach the payloads, and the payloads start where a word copy can begin.
static_assert(NOVA_TLM_HEADER_SIZE + (NOVA_TLM_MAX_SLOTS * NOVA_TLM_DESC_SIZE) <= NOVA_TLM_PAYLOAD_OFF,
              "the descriptor table overruns the payload area");
static_assert(NOVA_TLM_PAYLOAD_OFF % NOVA_TLM_ALIGN == 0);
static_assert(NOVA_TLM_REGION_SIZE == NOVA_TLM_PAYLOAD_OFF + NOVA_TLM_PAYLOAD_BYTES);

// Copy `bytes` from `source` over `destination` and report whether any byte differed, in one pass: the
// destination holds the previous reading. Words while both sides are aligned, then the tail in bytes.
[[nodiscard]] inline auto copy_changed(void* destination, const void* source, std::size_t bytes) noexcept -> bool {
  auto*                 out   = static_cast<unsigned char*>(destination);
  const auto*           in    = static_cast<const unsigned char*>(source);
  bool                  moved = false;
  std::size_t           index = 0;
  constexpr std::size_t kWord = sizeof(std::uint64_t);
  if ((reinterpret_cast<std::uintptr_t>(out) % kWord) == 0 && (reinterpret_cast<std::uintptr_t>(in) % kWord) == 0) {
    for (; index + kWord <= bytes; index += kWord) {
      auto*               word  = reinterpret_cast<std::uint64_t*>(out + index);
      const std::uint64_t value = *reinterpret_cast<const std::uint64_t*>(in + index);
      moved |= (*word != value);
      *word = value;
    }
  }
  for (; index < bytes; ++index) {
    moved |= (out[index] != in[index]);
    out[index] = in[index];
  }
  return moved;
}

// One publisher over one region. Default-constructed it is inert: a turn copies nothing rather than faulting.
class Publisher {
public:
  Publisher() = default;

  // Bind to a region and lay out its geometry with an empty slot table; open() releases the magic once the
  // slots are declared. A method, not a constructor: the lock makes this object unassignable.
  void bind(void* base, std::uint32_t period_us, std::uint32_t budget, std::uint32_t freq) noexcept {
    base_  = static_cast<unsigned char*>(base);
    slots_ = used_ = copied_ = cursor_ = 0;
    // Payloads are not cleared: no descriptor points at one until its first turn writes it whole.
    std::fill_n(base_, NOVA_TLM_PAYLOAD_OFF, std::uint8_t{0});
    *reinterpret_cast<Header*>(base_) = Header{.version   = NOVA_TLM_VERSION,
                                               .max_slots = NOVA_TLM_MAX_SLOTS,
                                               .desc_size = NOVA_TLM_DESC_SIZE,
                                               .period_us = period_us,
                                               .budget    = budget,
                                               .freq      = freq};
  }

  [[nodiscard]] auto placed() const noexcept -> bool { return base_ != nullptr; }
  [[nodiscard]] auto slots() const noexcept -> std::size_t { return slots_; }
  [[nodiscard]] auto bytes() const noexcept -> std::size_t { return copied_; }

  // Register one span, identified by the address of the global it copies. False when the region cannot hold
  // it: the slot is not published, which a reader sees as a symbol it cannot find.
  [[nodiscard]] auto declare(const void* source, std::size_t bytes) noexcept -> bool {
    if (!placed() || slots_ >= NOVA_TLM_MAX_SLOTS || bytes == 0) {
      return false;
    }
    // Padded so the next payload starts word-aligned; the descriptor keeps the object's own size.
    const std::size_t stride = (bytes + NOVA_TLM_ALIGN - 1) & ~(static_cast<std::size_t>(NOVA_TLM_ALIGN) - 1);
    if (used_ + stride > NOVA_TLM_PAYLOAD_BYTES) {
      return false;
    }
    Descriptor& descriptor = table()[slots_];
    descriptor.source      = reinterpret_cast<std::uintptr_t>(source);
    descriptor.at          = static_cast<std::uint32_t>(NOVA_TLM_PAYLOAD_OFF + used_);
    descriptor.bytes       = static_cast<std::uint32_t>(bytes);
    used_ += stride;
    copied_ += bytes;
    ++slots_;
    return true;
  }

  // Release the magic last: a reader that finds it finds every declared slot, already sized and placed.
  void open() noexcept {
    if (!placed()) {
      return;
    }
    Header& header = *reinterpret_cast<Header*>(base_);
    header.slots   = static_cast<std::uint32_t>(slots_);
    header.bytes   = static_cast<std::uint32_t>(copied_);
    std::atomic_ref{header.magic}.store(NOVA_TLM_MAGIC, std::memory_order_release);
  }

  // Copy from where the last turn stopped until the budget is spent, bounding a turn's cost however many
  // slots exist. A slot is never split, so a turn's last slot may overrun the budget.
  auto publish(std::uint64_t stamp) noexcept -> std::size_t {
    if (!placed() || slots_ == 0) {
      return 0;
    }
    const sync::Guard held{turn_};
    const std::size_t budget = reinterpret_cast<const Header*>(base_)->budget;
    std::size_t       spent  = 0;
    for (std::size_t visited = 0; visited < slots_ && spent < budget; ++visited) {
      spent += publish_slot(cursor_, stamp);
      cursor_ = (cursor_ + 1) % slots_;
    }
    return spent;
  }

  // Every slot once, ignoring the budget: at halt there is no next turn, so the final state is published here.
  auto publish_all(std::uint64_t stamp) noexcept -> std::size_t {
    if (!placed()) {
      return 0;
    }
    const sync::Guard held{turn_};
    std::size_t       spent = 0;
    for (std::size_t index = 0; index < slots_; ++index) {
      spent += publish_slot(index, stamp);
    }
    return spent;
  }

private:
  [[nodiscard]] auto table() noexcept -> Descriptor* {
    return reinterpret_cast<Descriptor*>(base_ + NOVA_TLM_HEADER_SIZE);
  }

  // One slot, under the sequence that guards it.
  auto publish_slot(std::size_t index, std::uint64_t stamp) noexcept -> std::size_t {
    Descriptor&         descriptor = table()[index];
    const std::uint64_t start      = std::atomic_ref{descriptor.seq}.load(std::memory_order_relaxed);
    // Odd first, so a reader arriving mid-copy retries instead of mixing two readings.
    std::atomic_ref{descriptor.seq}.store(start + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    const bool differs =
        copy_changed(base_ + descriptor.at, reinterpret_cast<const void*>(descriptor.source), descriptor.bytes);
    // An all-zero value lands on an all-zero region; its first copy still has to leave 0, "never copied".
    const bool moved = differs || start == 0;
    if (moved) {
      descriptor.stamp = stamp;
    }
    std::atomic_thread_fence(std::memory_order_release);
    // Back where it was when nothing moved: the bytes were rewritten with their own values, so the sequence
    // keeps meaning "the value moved" rather than "a period elapsed".
    std::atomic_ref{descriptor.seq}.store(moved ? start + 2 : start, std::memory_order_relaxed);
    return descriptor.bytes;
  }

  // Keeps each sequence single-writer between the periodic turn (primary) and the final turn (whichever core
  // finds the machine empty). Bounded: a turn never blocks and no core holds it into the scheduler.
  sync::SpinLock turn_{};

  unsigned char* base_   = nullptr;
  std::size_t    slots_  = 0;
  std::size_t    used_   = 0; // payload watermark, padded
  std::size_t    copied_ = 0; // what a full sweep moves
  std::size_t    cursor_ = 0;
};

// Aligned to the payload boundary so the region is whole pages: a host maps exactly this much read-only.
struct alignas(NOVA_TLM_PAYLOAD_OFF) Region {
  std::array<unsigned char, NOVA_TLM_REGION_SIZE> byte{};
};

} // namespace nova::telemetry
