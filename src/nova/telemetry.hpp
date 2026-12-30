#pragma once

// The telemetry region's structs and EL2's publisher of it, host-tested under real threads. It never interprets
// a slot; it guarantees that bytes a reader accepts are one reading and that a sequence leaves 0 at the first
// copy and then moves exactly when its bytes do.

#include "nova/abi/telemetry.h"
#include "nova/sync.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace nova::telemetry {

// The wire layouts, which the host reads from these definitions: fixed-width members only. `seq` sits beside the
// fields it guards, so a change poll touches one line per slot.
struct Descriptor {
  std::uint64_t source = 0; // address of the global copied
  std::uint64_t seq    = 0; // odd while writing, else even; 0: never copied
  std::uint64_t stamp  = 0; // CNTPCT_EL0 when it last moved
  std::uint32_t at     = 0; // payload offset from region base
  std::uint32_t bytes  = 0;
};

struct Header {
  std::uint64_t magic     = 0;
  std::uint32_t version   = 0;
  std::uint32_t slots     = 0; // declared at init
  std::uint32_t desc_size = 0;
  std::uint32_t period_us = 0; // between turns
  std::uint32_t budget    = 0; // bytes one turn may copy
  std::uint32_t bytes     = 0; // all slots together
};

static_assert(sizeof(Header) <= NOVA_TLM_HEADER_SIZE);

// Where payloads go is the publisher's alone. The descriptor table shares the first page with the header; payloads
// start on the next, with room for today's spans (a little over 20 KiB) and margin: one that does not fit is not
// published.
inline constexpr std::size_t kMaxSlots     = 64;
inline constexpr std::size_t kPayloadOff   = 0x1000;
inline constexpr std::size_t kPayloadBytes = 0x8000;
inline constexpr std::size_t kPayloadAlign = 8; // copy_changed moves whole words while both sides are aligned
static_assert(NOVA_TLM_HEADER_SIZE + (kMaxSlots * sizeof(Descriptor)) <= kPayloadOff,
              "the descriptor table overruns the payload area");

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
  void bind(void* base, std::uint32_t period_us, std::uint32_t budget) noexcept {
    base_  = static_cast<unsigned char*>(base);
    slots_ = used_ = copied_ = cursor_ = 0;
    // Payloads are not cleared: no descriptor points at one until its first turn writes it whole.
    std::fill_n(base_, kPayloadOff, std::uint8_t{0});
    *reinterpret_cast<Header*>(base_) =
        Header{.version = NOVA_TLM_VERSION, .desc_size = sizeof(Descriptor), .period_us = period_us, .budget = budget};
  }

  [[nodiscard]] auto placed() const noexcept -> bool { return base_ != nullptr; }
  [[nodiscard]] auto slots() const noexcept -> std::size_t { return slots_; }
  [[nodiscard]] auto bytes() const noexcept -> std::size_t { return copied_; }

  // Register one span, identified by the address of the global it copies. False when the region cannot hold
  // it: the slot is not published, which a reader sees as a symbol it cannot find.
  [[nodiscard]] auto declare(const void* source, std::size_t bytes) noexcept -> bool {
    if (!placed() || slots_ >= kMaxSlots || bytes == 0) {
      return false;
    }
    // Padded so the next payload starts word-aligned; the descriptor keeps the object's own size.
    const std::size_t stride = (bytes + kPayloadAlign - 1) & ~(kPayloadAlign - 1);
    if (used_ + stride > kPayloadBytes) {
      return false;
    }
    Descriptor& descriptor = table()[slots_];
    descriptor.source      = reinterpret_cast<std::uintptr_t>(source);
    descriptor.at          = static_cast<std::uint32_t>(kPayloadOff + used_);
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
struct alignas(kPayloadOff) Region {
  std::array<unsigned char, kPayloadOff + kPayloadBytes> byte{};
};

} // namespace nova::telemetry
