#pragma once

#include "nova/abi/guest.hpp"

#include <nexus/callback.hpp>

namespace nova {

// The VM's previous instance is gone: fired on its boot-owner core with every vCPU off, before the next one
// runs. Each per-VM device model drops that instance's state; the publisher names none of them.
struct VmResetCall {
  VmId vm;
};

struct VmResetService : public callback::service<VmResetCall*> {};

} // namespace nova
