# NovaVisor demo guests — EL1 bare-metal programs loaded by the hypervisor.
#
# This is an independent CMake project (not part of the hypervisor build).
# It uses the same aarch64-none-elf cross toolchain but targets EL1
# (no hypervisor cib dependency, no -fno-rtti/-fno-exceptions since
# all demos are C).
#
# Invoked by ./nova demo build and verify.

cmake_minimum_required(VERSION 3.25)
project(novavisor_demos LANGUAGES C ASM)

# Verify that the shared bootstrap or toolchain image supplied the compiler.
if(NOT CMAKE_C_COMPILER MATCHES "aarch64-none-elf")
    message(FATAL_ERROR
        "Demo guests require the aarch64-none-elf cross toolchain. "
        "Run ./bootstrap, then source .toolchain/env.sh.")
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

# EL1 bare-metal: no libc startup, no stack protector (no runtime).
# -fno-builtin prevents gcc from lowering memcpy/memset into libc calls
# we don't link.
add_compile_options(
    -ffreestanding
    -nostdlib
    -fno-builtin
    -fno-stack-protector
    -Wall -Wextra
    -O2
    -g
)
add_link_options(-nostdlib -static -Wl,--build-id=none)

set(DEMO_COMMON_DIR ${CMAKE_CURRENT_SOURCE_DIR}/common)
# Hypervisor source root, for the ABI headers shared with the
# hypervisor (nova/abi/hvc_abi.h, nova/abi/guest_layout.h).
set(NOVA_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../src)

# Shared startup + linker fragments. Every demo links against these.
add_library(demo_common OBJECT
    ${DEMO_COMMON_DIR}/startup.S
)
target_include_directories(demo_common PUBLIC ${DEMO_COMMON_DIR}/include ${NOVA_ROOT})

# The guest linker script is preprocessed from a template so its memory
# window comes from nova/abi/guest_layout.h — the same single source the
# hypervisor's Stage 2 map uses. -P strips linemarkers; -x c treats the
# .ld.S template as C for the preprocessor only; the depfile lists every header read.
set(DEMO_LINKER_SCRIPT ${CMAKE_CURRENT_BINARY_DIR}/linker.ld)
add_custom_command(
    OUTPUT ${DEMO_LINKER_SCRIPT}
    COMMAND ${CMAKE_C_COMPILER} -E -P -x c -I${NOVA_ROOT}
            -MD -MF ${DEMO_LINKER_SCRIPT}.d -MT ${DEMO_LINKER_SCRIPT}
            ${DEMO_COMMON_DIR}/linker.ld.S -o ${DEMO_LINKER_SCRIPT}
    DEPENDS ${DEMO_COMMON_DIR}/linker.ld.S
    DEPFILE ${DEMO_LINKER_SCRIPT}.d
    COMMENT "Preprocessing demo guest linker script"
)
add_custom_target(demo_linker_script DEPENDS ${DEMO_LINKER_SCRIPT})

# add_demo_guest(<name> [FPSIMD] <sources...>)
#   Produces <name> (ELF) and <name>.bin (raw binary for QEMU -device loader).
#   The binary is what the hypervisor actually consumes at the manifest's
#   load_addr.
#   The hypervisor switches FP/SIMD state lazily, so guests MAY use it —
#   but GP-only stays the default so a demo's use of FP is a deliberate,
#   visible choice (FPSIMD keyword), not an artifact of -O2 vectorization.
function(add_demo_guest name)
    cmake_parse_arguments(ARG "FPSIMD" "" "" ${ARGN})
    add_executable(${name} ${ARG_UNPARSED_ARGUMENTS} $<TARGET_OBJECTS:demo_common>)
    if(NOT ARG_FPSIMD)
        target_compile_options(${name} PRIVATE -mgeneral-regs-only)
    endif()
    target_include_directories(${name} PRIVATE ${DEMO_COMMON_DIR}/include ${NOVA_ROOT})
    add_dependencies(${name} demo_linker_script)
    target_link_options(${name} PRIVATE
        -T ${DEMO_LINKER_SCRIPT}
    )
    set_target_properties(${name} PROPERTIES LINK_DEPENDS ${DEMO_LINKER_SCRIPT})
    # Produce raw binary next to the ELF. The demo runner reads
    # build/demo/<manifest-dir>/<binary> where <binary> is manifest.guests[i].binary.
    # Use an explicit output path — mixing a generator expression with a
    # ".bin" suffix in BYPRODUCTS trips the Ninja generator.
    set(_bin_path ${CMAKE_CURRENT_BINARY_DIR}/${name}.bin)
    add_custom_command(TARGET ${name} POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${name}> ${_bin_path}
        BYPRODUCTS ${_bin_path}
        COMMENT "objcopy ${name} -> ${name}.bin"
    )
endfunction()

# Enable demos phase-by-phase. A demo's add_subdirectory line is added
# when its phase starts; the demo itself is marked enabled=true in
# manifest.yml only once the hypervisor features pass its manifest checks.
add_subdirectory(01_hello)
add_subdirectory(02_timer)            # Phase 6
add_subdirectory(03_ivc_pingpong)     # Phase 7
add_subdirectory(04_native_gic)       # Phase 8
add_subdirectory(05_preempt)          # Phase 9
add_subdirectory(06_el1_mmu_fp)       # Phase 10
add_subdirectory(07_lifecycle)        # Phase 11
add_subdirectory(08_smp_pingpong)     # Phase 12
add_subdirectory(09_guest_smp)        # Phase 13
add_subdirectory(10_console_mux)      # Phase 14
add_subdirectory(11_configurable)     # Phase 15
add_subdirectory(15_dma_isolation)
add_subdirectory(16_edu_passthrough)
add_subdirectory(17_edu_dma)
add_subdirectory(18_panic_smoke)      # Phase 25
add_subdirectory(19_irq_latency)      # measurement workload
add_subdirectory(20_containment)
add_subdirectory(21_unbound_service)
# Real-OS demos (Zephyr/Linux, Phase 16+) reference external images and
# need no cmake subdir.
