#pragma once

// What a component offers the S layer: the spans of its own state the telemetry turn copies. The owning
// translation unit is the only place a TU-private global's address can be taken, and the published set
// follows the composition. Refusals are counted, not returned, and reported once.

#include "nova/telemetry.hpp"

#include <cstdint>
#include <nexus/callback.hpp>
#include <span>
#include <type_traits>

namespace nova {

struct TelemetryCall {
  telemetry::Publisher* publisher = nullptr;
  std::uint32_t         refused   = 0;

  // One object that outlives the call; a pointer would publish the address, not what it points at.
  template <typename T>
    requires(!std::is_pointer_v<T>)
  void declare(T& object) noexcept {
    refused += publisher->declare(&object, sizeof object) ? 0U : 1U;
  }
  // The objects a view covers, not the view.
  template <typename T>
  void declare(std::span<T> objects) noexcept {
    refused += publisher->declare(objects.data(), objects.size_bytes()) ? 0U : 1U;
  }
};

struct TelemetryService : public callback::service<TelemetryCall*> {};

namespace telemetry {

// Instant of the last published turn (0 before the first); shadows of hardware state refresh against it
// and are stamped with it. Defined by the telemetry component, which every composition places.
[[nodiscard]] auto last_turn() noexcept -> std::uint64_t;

} // namespace telemetry
} // namespace nova
