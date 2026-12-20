#ifndef NOVA_BOARD_LAYOUT_H
#define NOVA_BOARD_LAYOUT_H

/* The QEMU virt memory map EL2 boots with, over the machine's own facts in machine.h. Plain #defines: the
 * linker script preprocesses it, and board.hpp gives the C++ view. */
#include "hal/board/qemu_virt/machine.h"

// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_BOARD_NAME "qemu_virt"

/* RAM starts at 1 GiB: the image and stacks fit in RAM_SIZE, guest windows (guest_layout.h) live above. */
#define NOVA_BOARD_RAM_BASE      0x40000000
#define NOVA_BOARD_RAM_SIZE      0x08000000 /* 128 MiB */
#define NOVA_BOARD_GUEST_PA_BASE 0x50000000
#define NOVA_BOARD_GUEST_PA_SIZE 0x10000000 /* windows end at the IVC page */
#define NOVA_BOARD_IVC_SHM_PA    0x60000000
/* Trace rings, EL2-mapped only: 2^18 records per core. */
#define NOVA_BOARD_TRACE_PA      0x60001000
#define NOVA_BOARD_TRACE_SIZE    0x01010000 /* 16 MiB + 64 KiB */
#define NOVA_BOARD_PRISTINE_PA   0x61100000
#define NOVA_BOARD_PRISTINE_SIZE 0x0EF00000 /* up to the end of physical RAM */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_BOARD_LAYOUT_H */
