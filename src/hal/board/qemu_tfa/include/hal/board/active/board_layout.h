#ifndef NOVA_BOARD_LAYOUT_H
#define NOVA_BOARD_LAYOUT_H

/* QEMU virt under TF-A: BL33 loads at NS_IMAGE_OFFSET and QEMU's -bios mode puts the firmware DTB at the
 * base of RAM, so the image moves up and guest windows, the IVC page and pristine images pack below it. */
#include "hal/board/qemu_virt/machine.h"

// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_BOARD_NAME "qemu_tfa"

#define NOVA_BOARD_RAM_BASE      0x60000000 /* TF-A loads BL33 here */
#define NOVA_BOARD_RAM_SIZE      0x08000000
#define NOVA_BOARD_GUEST_PA_BASE 0x50000000
#define NOVA_BOARD_GUEST_PA_SIZE 0x10000000 /* windows end at the EL2 image */
#define NOVA_BOARD_IVC_SHM_PA    0x48000000 /* above the firmware DTB region */
/* Trace rings: 133k records/s/core at peak over a 1 s horizon gives each of two cores 2^18 records
 * (1.97 s). EL2-mapped, never in a guest's Stage 2. */
#define NOVA_BOARD_TRACE_PA      0x48001000
#define NOVA_BOARD_TRACE_SIZE    0x01010000 /* 16 MiB + 64 KiB */
#define NOVA_BOARD_PRISTINE_PA   0x49100000
#define NOVA_BOARD_PRISTINE_SIZE 0x06F00000 /* up to the guest windows */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_BOARD_LAYOUT_H */
