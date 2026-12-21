/* Demo EL1 guest linker script; demo/CMakeLists.txt preprocesses it into the guest window. */

#include "nova/abi/guest_layout.h"

ENTRY(_start)

MEMORY {
    RAM (rwx) : ORIGIN = NOVA_GUEST_IPA_BASE, LENGTH = NOVA_GUEST_IPA_SIZE
}

SECTIONS {
    . = ORIGIN(RAM);

    .text : ALIGN(4K) {
        KEEP(*(.text.start))
        *(.text*)
    } > RAM

    .rodata : ALIGN(4K) {
        *(.rodata*)
    } > RAM

    .data : ALIGN(4K) {
        *(.data*)
    } > RAM

    __bss_start = .;
    .bss : ALIGN(16) {
        *(.bss*)
        *(COMMON)
    } > RAM
    __bss_end = .;

    /* Stack grows down from below the guest DTB reservation at the
     * window top (the hypervisor places the configuration blob there
     * and passes its address in x0). A demo can override __stack_top
     * via --defsym if it needs a different location. */
    __stack_top = ORIGIN(RAM) + LENGTH(RAM) - NOVA_GUEST_DTB_SIZE;

    /DISCARD/ : {
        *(.note*)
        *(.comment*)
        *(.eh_frame*)
    }
}
