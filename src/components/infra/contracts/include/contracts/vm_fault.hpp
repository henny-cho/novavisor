#pragma once

#include "nova/abi/guest.hpp"

#include <nexus/callback.hpp>

namespace nova {

// Fired after the faulting vCPU retired. At most one subscriber recovers the VM (a warm reset); with none
// the faulting vCPU stays off and the rest of the VM keeps running.
struct VmFaultCall {
  VmId vm;
};

struct VmFaultService : public callback::service<VmFaultCall*> {};

} // namespace nova
