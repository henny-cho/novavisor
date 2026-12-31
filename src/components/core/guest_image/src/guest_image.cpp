// What each guest window holds when its VM starts: written at boot, and again in bounded steps between two instances.

#include "guest_image/guest_image.hpp"

#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/mem.hpp"
#include "hal/panic.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/crc32.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>

namespace nova::guest_image {
namespace {

// Advanced on the boot core until the VMs start, then only on the VM boot vCPU's owner core.
DomainArray<VmId, RestoreCursor> g_restore;

// What a run without a source is restored from.
alignas(16) constinit std::array<std::uint8_t, kRestoreBlock> g_zeros{};

// Rewrite whatever in `block` differs from a fresh window; the bytes it wrote.
[[nodiscard]] auto restore_block(const GuestDescriptor& guest, RestoreBlock block) noexcept -> std::uint64_t {
  std::uint64_t written = 0;
  for (std::uint64_t done = 0; done < block.size;) {
    const WindowRun     run  = fresh_run(guest, block.offset + done);
    const std::uint64_t size = std::min(run.size, block.size - done);
    // Zeros from the same place in their block, so both sides keep one alignment.
    const std::uint8_t* source = run.source != nullptr ? run.source : &g_zeros[done];
    written += memory::restore_changed(reinterpret_cast<void*>(guest.load_pa + block.offset + done), source,
                                       static_cast<std::size_t>(size));
    done += size;
  }
  return written;
}

} // namespace

void load() noexcept {
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    static_cast<void>(restore_until(*vm, std::numeric_limits<std::uint64_t>::max()));
    const GuestDescriptor& guest = guest_of(*vm);
    if (crc32({reinterpret_cast<const std::uint8_t*>(guest.load_pa), static_cast<std::size_t>(guest.payload_size)}) !=
        guest.payload_checksum) {
      panic::fail("embedded payload invalid for guest ", console::Dec{i});
    }
  }
  // No VM owns the shared page, so it is written once here and left to its guests from then on.
  std::memset(reinterpret_cast<void*>(memory::kIvcShmPa), 0, NOVA_IVC_SHM_SIZE);
  cache::sync_guest_data(memory::kIvcShmPa, NOVA_IVC_SHM_SIZE);
}

auto restore_until(VmId vm, std::uint64_t deadline) noexcept -> std::optional<RestoreTotals> {
  const GuestDescriptor& guest  = guest_of(vm);
  RestoreCursor&         cursor = g_restore[vm];
  for (;;) {
    const RestoreBlock block = cursor.next(guest.ipa_size);
    const auto         pa    = static_cast<std::uintptr_t>(guest.load_pa + block.offset);
    const auto         size  = static_cast<std::size_t>(block.size);
    // The last instance may have written past the caches: a line EL2 still holds would compare as never changed.
    cache::sync_guest_data(pa, size);
    const std::uint64_t written = restore_block(guest, block);
    // Every block, not only a rewritten one: the guest may have fetched code here that it has since put back.
    cache::sync_guest_code(pa, size);
    if (const std::optional<RestoreTotals> totals = cursor.advance(guest.ipa_size, written)) {
      return totals;
    }
    if (hyp_timer::now() >= deadline) {
      return std::nullopt;
    }
  }
}

} // namespace nova::guest_image
