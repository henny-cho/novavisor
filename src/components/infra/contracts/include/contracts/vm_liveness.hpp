#pragma once

#include "nova/abi/guest.hpp"

#include <nexus/callback.hpp>

namespace nova {

// Asked by a component below the scheduler: does this VM still run a vCPU? The owner of that state sets `live`.
struct VmLivenessCall {
  VmId vm;
  bool live = false;
};

struct VmLivenessService : public callback::service<VmLivenessCall*> {};

} // namespace nova
