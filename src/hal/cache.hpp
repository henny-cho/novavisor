#pragma once

// Cache-maintenance facade. Guest memory changes hands at the Point of Coherency: a guest enters with its MMU
// and caches off.

#include "hal/arch/active/cache.hpp"

namespace nova {

namespace cache = arch::cache;

} // namespace nova
