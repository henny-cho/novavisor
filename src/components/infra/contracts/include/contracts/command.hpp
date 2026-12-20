#pragma once

// Host command registration: every component that carries out an opcode declares it once, at init; the
// command ring dispatches through what it collected and publishes the same table, so a host offers exactly
// what this build accepts. Refusals are counted, not returned, and reported once.

#include "nova/command.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

struct CommandCall {
  command::OpTable* table   = nullptr;
  std::uint32_t     refused = 0;

  void declare(const command::Op& entry) noexcept {
    if (table == nullptr || !table->declare(entry)) {
      ++refused;
    }
  }
};

struct CommandService : public callback::service<CommandCall*> {};

} // namespace nova
