#pragma once

// Isolated DMA fault notification: the SMMU quarantines the stream and publishes, VM lifecycle recovers.

#include "nova/abi/dma.hpp"

#include <nexus/callback.hpp>

namespace nova {

struct DmaFaultCall {
  dma::FaultNotice notice;
  bool             handled = false;
};

struct DmaFaultService : public callback::service<DmaFaultCall*> {};

} // namespace nova
