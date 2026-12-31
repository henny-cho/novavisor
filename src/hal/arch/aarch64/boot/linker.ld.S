/* Linker script template for the EL2 image, preprocessed with `cc -E -P -x c`: the RAM window comes from
 * the active board's board_layout.h, the granule and stack geometry from the shared headers. */
#include "hal/arch/aarch64/boot/el2_stack.h"
#include "hal/board/active/board_layout.h"

ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = NOVA_BOARD_RAM_BASE, LENGTH = NOVA_BOARD_RAM_SIZE
}

SECTIONS
{
    /* The EL2 Stage-1 map applies W^X per section range, so the boundaries are page-aligned. */
    .text : {
         __text_start = .;
         KEEP(*(.text.boot))   /* boot.S: _start entry point, must be first */
         . = ALIGN(2048);      /* VBAR_EL2 requires 2^11-byte alignment */
         KEEP(*(.text.vec))    /* vec.S: EL2 exception vector table */
         *(.text*)
         . = ALIGN(NOVA_PAGE_SIZE);
         __text_end = .;
    } > RAM

    .rodata : {
        *(.rodata*)
        . = ALIGN(NOVA_PAGE_SIZE);
        __rodata_end = .;
    } > RAM

    /* boot.S runs no .init_array, so a global that needs one must not link. Without KEEP, --gc-sections
     * drops the entry first and the global silently stays zero. */
    .init_array : {
        KEEP(*(.init_array*))
    } > RAM
    ASSERT(SIZEOF(.init_array) == 0, "a global needs startup code: give it a constinit value and a trivial destructor")

    .data : {
        . = ALIGN(8);
        *(.data*)
    } > RAM

    .bss (NOLOAD) : {
        . = ALIGN(8);
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(8);   /* keep __bss_end 8-byte aligned for boot.S's word loop */
        __bss_end = .;
    } > RAM

    /* Core i runs on [top - i*STRIDE - SIZE, top - i*STRIDE); its guard page stays unmapped. */
    . = ALIGN(NOVA_PAGE_SIZE);
    . = . + NOVA_EL2_STACK_STRIDE * NOVA_BOARD_SMP_CPUS;
    __stack_top = .;
}
