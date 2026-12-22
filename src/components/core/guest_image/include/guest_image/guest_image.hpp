#pragma once

// What each guest window holds. RuntimeInit loads every window and keeps a pristine copy; between two instances
// of a VM its window is restored from that copy in bounded steps. The IVC shared page lies outside the windows
// and is never touched.

#include "guest_image/restore_model.hpp"
#include "nova/abi/guest.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>
#include <optional>

namespace nova::guest_image {

// Load every configured window and keep its pristine copy (boot core, once).
void load() noexcept;

// Boot vCPU's owner core, every vCPU of `vm` off and its DMA detached: go on restoring its window until
// `deadline`, at least one block. The totals once the window is pristine; nothing while blocks remain, and the
// next call goes on from there.
[[nodiscard]] auto restore_until(VmId vm, std::uint64_t deadline) noexcept -> std::optional<RestoreTotals>;

} // namespace nova::guest_image

namespace nova {

struct guest_image_component {
  constexpr static auto INIT = flow::action<"guest_image_load">([]() noexcept { guest_image::load(); });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeInit>(*INIT));
};

} // namespace nova
