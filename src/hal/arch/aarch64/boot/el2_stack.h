#ifndef NOVA_EL2_STACK_H
#define NOVA_EL2_STACK_H

#include "nova/arch/granule.h"

/* Two EL2 stacks per core, stacked down from __stack_top:
 *
 *   __stack_top - core * STRIDE   +-------------+
 *                                 | stack       |  SIZE        boot, and every trap from a guest
 *                                 +-------------+
 *                                 | guard       |  GUARD       unmapped
 *                 - FATAL_OFFSET  +-------------+
 *                                 | fatal stack |  FATAL_SIZE  an exception with no way back
 *                 - STRIDE        +-------------+
 */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_EL2_STACK_SIZE         0x4000
#define NOVA_EL2_STACK_GUARD        NOVA_PAGE_SIZE
#define NOVA_EL2_STACK_FATAL_SIZE   NOVA_PAGE_SIZE
#define NOVA_EL2_STACK_FATAL_OFFSET (NOVA_EL2_STACK_SIZE + NOVA_EL2_STACK_GUARD)
#define NOVA_EL2_STACK_STRIDE       (NOVA_EL2_STACK_FATAL_OFFSET + NOVA_EL2_STACK_FATAL_SIZE)

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_EL2_STACK_H */
