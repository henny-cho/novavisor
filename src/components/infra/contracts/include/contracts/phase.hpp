#pragma once

// Boot phases a component places its own actions in, so no assembly root restates a component's order.

#include <cib/top.hpp>
#include <flow/flow.hpp>

namespace nova {

// Banked per-core bring-up, run by every core on itself once RuntimeInit built the shared state.
// Actions here write only their own core's registers, so they need no order among themselves.
struct PerCpuInit : public flow::service<> {};

// Runs on the same core right after PerCpuInit: what a core announces here, every banked init already did.
struct PerCpuOnline : public flow::service<> {};

// RuntimeStart going live, in order. A component places its action between two of these.
namespace boot {
inline constexpr auto kAnnounced   = flow::milestone<"boot_announced">();
inline constexpr auto kCoresOnline = flow::milestone<"boot_cores_online">();
inline constexpr auto kObservable  = flow::milestone<"boot_observable">();
} // namespace boot

} // namespace nova
