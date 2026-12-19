#pragma once

// Isolated DMA fault notification: the SMMU quarantines the stream and publishes, VM lifecycle
// recovers. Declared here so a profile with VM power but no device stack still has an exporter.

#include "nova/abi/dma.hpp"

#include <nexus/callback.hpp>

namespace nova {

struct DmaFaultCall {
  dma::FaultNotice notice;
  bool             handled = false;
};

struct DmaFaultService : public callback::service<DmaFaultCall*> {};

} // namespace nova
