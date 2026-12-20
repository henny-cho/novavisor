#pragma once

#include "nova/abi/guest.hpp"

#include <nexus/callback.hpp>

namespace nova {

// Fired while the faulting vCPU is still resident and on; core_vcpu retires it afterwards unless the recovery
// already did. At most one subscriber recovers the VM (a warm reset); with none the faulting vCPU stays off
// and the rest of the VM keeps running.
struct VmFaultCall {
  VmId vm;
};

struct VmFaultService : public callback::service<VmFaultCall*> {};

} // namespace nova
