#pragma once

// Host command registration: every component that carries out an opcode declares it once, at init; the
// command ring dispatches through what it collected and publishes the same table, so a host offers exactly
// what this build accepts. Refusals are counted, not returned, and reported once.

#include "nova/abi/guest.hpp"
#include "nova/command.hpp"

#include <cstdint>
#include <nexus/callback.hpp>
#include <optional>
#include <utility>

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

// An argument word naming a VM: its band is exactly the configured ones and the dispatcher refuses any other,
// so a handler reads the word back as one.
[[nodiscard]] inline auto vm_argument() noexcept -> command::Arg {
  return {.kind = NOVA_CMD_ARG_VM, .lo = 0, .hi = static_cast<std::uint32_t>(guest_table().size() - 1)};
}
[[nodiscard]] inline auto argument_vm(std::uint64_t word) noexcept -> VmId {
  const std::optional<VmId> vm = vm_id(word);
  if (!vm) {
    std::unreachable();
  }
  return *vm;
}

} // namespace nova
