#pragma once

// A DMA fault the SMMU has isolated: every stream of the VM is blocked before this is published, and the VM's
// lifecycle recovers the instance it names.

#include "nova/abi/guest.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

struct DmaFaultCall {
  VmId          vm;
  std::uint64_t instance  = 0;
  std::uint32_t stream_id = 0;
  bool          handled   = false;
};

struct DmaFaultService : public callback::service<DmaFaultCall*> {};

} // namespace nova
