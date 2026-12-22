// Guest windows: loading them, keeping their pristine copies, and restoring one in bounded steps.

#include "guest_image/guest_image.hpp"

#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/mem.hpp"
#include "hal/panic.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest.hpp"
#include "nova/crc32.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace nova::guest_image {
namespace {

// Advanced only on the VM boot vCPU's owner core.
DomainArray<VmId, RestoreCursor> g_restore;

[[noreturn]] void panic_payload(std::size_t guest_index) noexcept {
  panic::fail("embedded payload invalid for guest ", console::Dec{guest_index});
}

} // namespace

void load() noexcept {
  const auto guests = guest_table();

  // Copy embedded binaries before the DTB and pristine snapshot.
  for (std::size_t i = 0; i < guests.size(); ++i) {
    const GuestDescriptor& guest = guests[i];
    if (guest.payload_size != 0) {
      void* destination = reinterpret_cast<void*>(guest.load_pa);
      std::memcpy(destination, guest.payload, static_cast<std::size_t>(guest.payload_size));
      const std::span<const std::uint8_t> copied{static_cast<const std::uint8_t*>(destination),
                                                 static_cast<std::size_t>(guest.payload_size)};
      if (crc32(copied) != guest.payload_checksum) {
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
  for (const GuestDescriptor& guest : guests) {
    std::memcpy(reinterpret_cast<void*>(guest.pristine_pa), reinterpret_cast<const void*>(guest.load_pa),
                static_cast<std::size_t>(guest.ipa_size));
  }
}

auto restore_until(VmId vm, std::uint64_t deadline) noexcept -> std::optional<RestoreTotals> {
  const GuestDescriptor& guest  = guest_table()[vm.raw()];
  RestoreCursor&         cursor = g_restore[vm];
  for (;;) {
    const RestoreBlock  block   = cursor.next(guest.ipa_size);
    const std::uint64_t pa      = guest.load_pa + block.offset;
    const std::size_t   written = memory::restore_changed(reinterpret_cast<void*>(pa),
                                                          reinterpret_cast<const void*>(guest.pristine_pa + block.offset),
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
