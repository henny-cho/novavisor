#pragma once

#include <nexus/callback.hpp>

namespace nova {

// Asked once every vCPU is off: a subscriber that may still start one sets `vetoed` and the core keeps idling.
struct HaltCall {
  bool vetoed = false;
};

struct HaltVetoService : public callback::service<HaltCall*> {};

// Fired once the halt is final, before the core stops: the last moment to leave state readable.
struct HaltService : public callback::service<> {};

} // namespace nova
