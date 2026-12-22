#pragma once

// The DMA half of VM power: memory is not restored while a device can still write into it, and a new
// generation is attached before vcpu 0 runs. VM power publishes each step and a device stack subscribes;
// an unclaimed request means the composition has no DMA to isolate.

#include "contracts/dma_quiesce_model.hpp"
#include "nova/abi/guest.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

struct DmaQuiesceCall {
  DmaQuiesceOp     op = DmaQuiesceOp::kQuiesce;
  VmId             vm;
  std::uint64_t    generation = 0; // kResume only
  DmaQuiesceResult result     = DmaQuiesceResult::kComplete;
  bool             handled    = false;
};

struct DmaQuiesceService : public callback::service<DmaQuiesceCall*> {};

} // namespace nova
