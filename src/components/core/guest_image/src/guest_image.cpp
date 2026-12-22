// Guest windows: loading them, keeping their pristine copies, and restoring one in bounded steps.

#include "guest_image/guest_image.hpp"

#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/mem.hpp"
#include "hal/panic.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/payload.hpp"
#include "nova/range.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace nova::guest_image {
namespace {

// Advanced only on the VM boot vCPU's owner core.
DomainArray<VmId, RestoreCursor> g_restore;

// Where a window's pristine copy sits: copies pack by the rule the live windows pack by.
auto pristine_offset(std::span<const GuestDescriptor> guests, std::size_t index) noexcept -> std::uint64_t {
  std::uint64_t offset = 0;
  for (std::size_t i = 0; i < index; ++i) {
    offset = align_up_pa(offset + guests[i].ipa_size);
  }
  return offset;
}

auto pristine_pa(std::size_t index) noexcept -> std::uint64_t {
  return memory::kGuestPristinePa + pristine_offset(guest_table(), index);
}

[[noreturn]] void panic_payload(std::size_t guest_index) noexcept {
  panic::fail("embedded payload invalid for guest ", console::Dec{guest_index});
}

[[noreturn]] void panic_reservation(std::size_t guest_index) noexcept {
  panic::fail("guest window exceeds board reservation at guest ", console::Dec{guest_index});
}

void validate_payloads(std::span<const GuestDescriptor> guests) noexcept {
  // The copies below would otherwise silently clobber whatever lies beyond the reserved regions.
  const std::uint64_t window_limit = memory::kGuestPaBase + memory::kGuestPaSize;
  for (std::size_t i = 0; i < guests.size(); ++i) {
    if (!range_well_formed(guests[i].load_pa, guests[i].ipa_size) || guests[i].load_pa < memory::kGuestPaBase ||
        guests[i].load_pa + guests[i].ipa_size > window_limit) {
      panic_reservation(i);
    }
  }
  if (pristine_span(guests) > memory::kPristineSize) {
    panic_reservation(guests.size() - 1);
  }

  for (std::size_t i = 0; i < guests.size(); ++i) {
    const GuestDescriptor& guest = guests[i];
    const payload::Layout  layout{
         .source     = reinterpret_cast<std::uintptr_t>(guest.payload),
         .image_size = guest.payload_size,
         .load_pa    = guest.load_pa,
         .ipa_base   = guest.ipa_base,
         .ipa_size   = guest.ipa_size,
         .entry      = guest.entry_pc,
         .dtb_ipa    = guest.dtb_ipa,
         .checksum   = guest.payload_checksum,
    };
    if (!payload::layout_valid(layout)) {
      panic_payload(i);
    }
    if (guest.payload_size != 0) {
      const std::span<const std::uint8_t> image{guest.payload, static_cast<std::size_t>(guest.payload_size)};
      if (!payload::contents_valid(layout, image)) {
        panic_payload(i);
      }
    }
    for (std::size_t other = 0; other < i; ++other) {
      if (ranges_overlap(guest.load_pa, guest.ipa_size, guests[other].load_pa, guests[other].ipa_size)) {
        panic_payload(i);
      }
    }
  }
}

} // namespace

void load() noexcept {
  const auto guests = guest_table();
  validate_payloads(guests);

  // Copy embedded binaries before the DTB and pristine snapshot.
  for (std::size_t i = 0; i < guests.size(); ++i) {
    const GuestDescriptor& guest = guests[i];
    if (guest.payload_size != 0) {
      void* destination = reinterpret_cast<void*>(guest.load_pa);
      std::memcpy(destination, guest.payload, static_cast<std::size_t>(guest.payload_size));
      const std::span<const std::uint8_t> copied{static_cast<const std::uint8_t*>(destination),
                                                 static_cast<std::size_t>(guest.payload_size)};
      if (payload::checksum32(copied) != guest.payload_checksum) {
        panic_payload(i);
      }
      cache::sync_guest_code(guest.load_pa, static_cast<std::size_t>(guest.payload_size));
    }
    if (guest.dtb_size != 0) {
      std::memcpy(reinterpret_cast<void*>(guest.to_pa(guest.dtb_ipa)), guest.dtb, guest.dtb_size);
      cache::clean_guest_data(guest.to_pa(guest.dtb_ipa), static_cast<std::size_t>(guest.dtb_size));
    }
  }

  // The whole window: an external loader's image has no recorded size, and the zeroed RAM around it is part of
  // what the next instance must find.
  for (std::size_t i = 0; i < guests.size(); ++i) {
    std::memcpy(reinterpret_cast<void*>(pristine_pa(i)), reinterpret_cast<const void*>(guests[i].load_pa),
                static_cast<std::size_t>(guests[i].ipa_size));
  }
}

auto restore_until(VmId vm, std::uint64_t deadline) noexcept -> std::optional<RestoreTotals> {
  const GuestDescriptor& guest    = guest_table()[vm.raw()];
  const std::uint64_t    pristine = pristine_pa(vm.raw());
  RestoreCursor&         cursor   = g_restore[vm];
  for (;;) {
    const RestoreBlock  block = cursor.next(guest.ipa_size);
    const std::uint64_t pa    = guest.load_pa + block.offset;
    const std::size_t   written =
        memory::restore_changed(reinterpret_cast<void*>(pa), reinterpret_cast<const void*>(pristine + block.offset),
                                static_cast<std::size_t>(block.size));
    // Every block, not only a rewritten one: a line the guest left dirty compares equal here, while the next
    // instance starts with its caches off and reads the PoC.
    cache::sync_guest_code(pa, static_cast<std::size_t>(block.size));
    if (const std::optional<RestoreTotals> totals = cursor.advance(guest.ipa_size, written)) {
      return totals;
    }
    if (hyp_timer::now() >= deadline) {
      return std::nullopt;
    }
  }
}

} // namespace nova::guest_image
