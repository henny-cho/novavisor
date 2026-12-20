#pragma once

#include "nova/abi/guest.hpp"

#include <nexus/callback.hpp>

namespace nova {

// Fired on a vCPU's affinity core when its life ends (retire) or restarts (reseed): owners of per-vCPU state
// drop what belonged to the previous life.
struct VcpuResetCall {
  VcpuSlot slot;
};

struct VcpuResetService : public callback::service<VcpuResetCall*> {};

} // namespace nova
