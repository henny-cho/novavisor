# Facade backends, selected as hal/arch/active/* the way a board's are as hal/board/active/*.
add_library(nova_arch_active INTERFACE)
target_include_directories(nova_arch_active INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Low-level boot + vector table for ARMv8-A EL2. The selected
# architecture exports the canonical target consumed by the project.
add_library(nova_arch OBJECT
    boot/boot.S
    exception/vec.S
    vmsa/mmu.S
    vmsa/el2_mmu.cpp
    guest/vcpu_enter.S
    guest/fp.S
    lib/string.cpp
    lib/restore.cpp
)
# nova_warnings applies the mandatory C++ flags here too: the TUs implementing the mem* libcalls are not exempt.
target_link_libraries(nova_arch PRIVATE nova_foundation nova_warnings)

# string.cpp implements the mem* libcalls themselves: -fno-builtin keeps
# GCC from recognizing the loops and emitting recursive libcalls. Scoped
# to that one TU so no other source silently loses builtin lowering.
set_source_files_properties(lib/string.cpp PROPERTIES COMPILE_OPTIONS "-fno-builtin")

# The linker script is preprocessed from a template so the RAM window comes from the board's
# board_layout.h. -P strips linemarkers, -x c preprocesses it as C; the depfile lists every header read.
set(NOVA_LINKER_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/linker.ld")
list(TRANSFORM NOVA_BOARD_INCLUDE_DIRS PREPEND "-I" OUTPUT_VARIABLE board_include_flags)
add_custom_command(
    OUTPUT ${NOVA_LINKER_SCRIPT}
    COMMAND ${CMAKE_C_COMPILER} -E -P -x c
            ${board_include_flags}
            -I${CMAKE_SOURCE_DIR}/src
            -MD -MF ${NOVA_LINKER_SCRIPT}.d -MT ${NOVA_LINKER_SCRIPT}
            ${CMAKE_CURRENT_SOURCE_DIR}/boot/linker.ld.S -o ${NOVA_LINKER_SCRIPT}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/boot/linker.ld.S
    DEPFILE ${NOVA_LINKER_SCRIPT}.d
    COMMENT "Preprocessing hypervisor linker script"
)
add_custom_target(nova_arch_linker_script DEPENDS ${NOVA_LINKER_SCRIPT})
set(NOVA_LINKER_SCRIPT "${NOVA_LINKER_SCRIPT}" PARENT_SCOPE)
