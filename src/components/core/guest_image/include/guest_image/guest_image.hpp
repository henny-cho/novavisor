#pragma once

// The first contents of guest memory. RuntimeInit writes every window and the IVC shared page; between two
// instances of a VM its window is rewritten in bounded steps, while the page goes on as its guests left it.

#include "guest_image/restore_model.hpp"
#include "nova/abi/guest.hpp"

#include <cib/top.hpp>
#include <cstdint>
#include <flow/flow.hpp>
#include <optional>

namespace nova::guest_image {

// Write every configured window and the IVC shared page (boot core, once).
void load() noexcept;

// Boot vCPU's owner core, every vCPU of `vm` off and its DMA detached: go on restoring its window until
// `deadline`, at least one block. The totals once the window is fresh; nothing while blocks remain, and the
// next call goes on from there.
[[nodiscard]] auto restore_until(VmId vm, std::uint64_t deadline) noexcept -> std::optional<RestoreTotals>;

} // namespace nova::guest_image

namespace nova {

struct guest_image_component {
  constexpr static auto INIT = flow::action<"guest_image_load">([]() noexcept { guest_image::load(); });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeInit>(*INIT));
};

} // namespace nova
