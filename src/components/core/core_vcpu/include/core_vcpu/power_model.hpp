#pragma once

// A vCPU's published power state and the two decisions that read it, host-testable: whether a sibling carries
// its VM on, and whether a reserved start runs. Both read a reservation as the vCPU it will be (PSCI CPU_ON).

#include <cstdint>

namespace nova::vcpu {

// Cross-core-visible PSCI power state. kOnPending is reserved by the requesting core before a start becomes
// visible, so concurrent callers cannot both report success. kOffPending is a CPU_OFF deciding its VM's fate
// before it retires; both pending states read as on (vcpu_on, AFFINITY_INFO, halt).
enum class PowerState : std::uint8_t { kOff, kOnPending, kOn, kOffPending };

// A sibling that runs or holds a start reservation carries the VM on; one leaving with its own CPU_OFF does not.
[[nodiscard]] constexpr auto carries_vm(PowerState sibling) noexcept -> bool {
  return sibling == PowerState::kOn || sibling == PowerState::kOnPending;
}

// A reserved start runs whatever its siblings did since; only a lifecycle cancels the reservation.
[[nodiscard]] constexpr auto may_start(PowerState published) noexcept -> bool {
  return published == PowerState::kOnPending;
}

} // namespace nova::vcpu
