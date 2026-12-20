#pragma once

// What a component offers the S layer: the spans of its own state the telemetry turn copies. The owning
// translation unit is the only place a TU-private global's address can be taken, and the published set
// follows the composition. Refusals are counted, not returned, and reported once.

#include "nova/telemetry.hpp"

#include <cstddef>
#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

struct TelemetryCall {
  telemetry::Publisher* publisher = nullptr;
  std::uint32_t         refused   = 0;

  void declare(const void* source, std::size_t bytes) noexcept {
    if (publisher == nullptr || !publisher->declare(source, bytes)) {
      ++refused;
    }
  }
};

struct TelemetryService : public callback::service<TelemetryCall*> {};

namespace telemetry {

// Instant of the last published turn (0 before the first); shadows of hardware state refresh against it
// and are stamped with it. Defined by the telemetry component, which every composition places.
[[nodiscard]] auto last_turn() noexcept -> std::uint64_t;

} // namespace telemetry
} // namespace nova
