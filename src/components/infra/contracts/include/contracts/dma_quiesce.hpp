#pragma once

// The DMA half of VM power: memory is not restored while a device can still write into it, and a new instance is
// attached before vcpu 0 runs. VM power publishes each step and a device stack subscribes; without one there is
// nothing to drain or attach, so the answer the call starts with stands.

#include "nova/abi/guest.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

enum class DmaQuiesceOp : std::uint8_t {
  kQuiesce, // stop new requests and drain this VM's device; again while kPending
  kResume,  // attach the instance's Stage-2 context before requests resume
};

enum class DmaQuiesceResult : std::uint8_t {
  kComplete,
  kPending, // the drain needs more time (kQuiesce only)
  kFailed,  // the device could not be quiesced or resumed: the VM must not run again
};

struct DmaQuiesceCall {
  DmaQuiesceOp     op = DmaQuiesceOp::kQuiesce;
  VmId             vm;
  std::uint64_t    instance = 0; // kResume only
  DmaQuiesceResult result   = DmaQuiesceResult::kComplete;
};

struct DmaQuiesceService : public callback::service<DmaQuiesceCall*> {};

} // namespace nova
