# Demo guests: EL1 bare-metal C programs, a CMake project separate from the hypervisor that shares its
# aarch64-none-elf toolchain but none of its cib or C++ flags. Driven by ./nova demo build and verify.

cmake_minimum_required(VERSION 3.25)
project(novavisor_demos LANGUAGES C ASM)

# Verify that the shared bootstrap or toolchain image supplied the compiler.
if(NOT CMAKE_C_COMPILER MATCHES "aarch64-none-elf")
    message(FATAL_ERROR
        "Demo guests require the aarch64-none-elf cross toolchain. "
        "Run ./bootstrap, then ./nova demo build.")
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
# The hypervisor headers a guest may include: the ABI it calls and the registers of the devices it drives.
# Guests get this root instead of src/, so no other hypervisor header resolves.
set(GUEST_ABI_ROOT ${CMAKE_CURRENT_BINARY_DIR}/guest_abi)
file(REMOVE_RECURSE ${GUEST_ABI_ROOT})
foreach(header IN ITEMS
        nova/abi/edu.h
        nova/abi/guest_layout.h
        nova/abi/hvc_abi.h
        nova/abi/ivc_ring.h
        nova/abi/psci.h
        nova/abi/smccc.h
        nova/arch/gicv3/regs.h
        nova/arch/pl011/regs.h)
    cmake_path(GET header PARENT_PATH header_dir)
    file(MAKE_DIRECTORY ${GUEST_ABI_ROOT}/${header_dir})
    file(CREATE_LINK ${CMAKE_CURRENT_SOURCE_DIR}/../src/${header} ${GUEST_ABI_ROOT}/${header} SYMBOLIC)
endforeach()

# Shared startup and include roots. Every demo links against this.
add_library(demo_common OBJECT
    ${DEMO_COMMON_DIR}/startup.S
)
target_include_directories(demo_common PUBLIC ${DEMO_COMMON_DIR}/include ${GUEST_ABI_ROOT})

# The guest linker script is preprocessed from a template so its memory
# window comes from nova/abi/guest_layout.h — the same single source the
# hypervisor's Stage 2 map uses. -P strips linemarkers; -x c treats the
# .ld.S template as C for the preprocessor only; the depfile lists every header read.
set(DEMO_LINKER_SCRIPT ${CMAKE_CURRENT_BINARY_DIR}/linker.ld)
add_custom_command(
    OUTPUT ${DEMO_LINKER_SCRIPT}
    COMMAND ${CMAKE_C_COMPILER} -E -P -x c -I${GUEST_ABI_ROOT}
            -MD -MF ${DEMO_LINKER_SCRIPT}.d -MT ${DEMO_LINKER_SCRIPT}
            ${DEMO_COMMON_DIR}/linker.ld.S -o ${DEMO_LINKER_SCRIPT}
    DEPENDS ${DEMO_COMMON_DIR}/linker.ld.S
    DEPFILE ${DEMO_LINKER_SCRIPT}.d
    COMMENT "Preprocessing demo guest linker script"
)
add_custom_target(demo_linker_script DEPENDS ${DEMO_LINKER_SCRIPT})

# add_demo_guest(<name> [FPSIMD] <sources...>)
#   <name> (ELF) and <name>.bin, the raw image a manifest names. Guests build GP-only unless
#   FPSIMD is given, so a demo's FP use is deliberate rather than -O2 vectorization.
function(add_demo_guest name)
    cmake_parse_arguments(ARG "FPSIMD" "" "" ${ARGN})
    add_executable(${name} ${ARG_UNPARSED_ARGUMENTS})
    target_link_libraries(${name} PRIVATE demo_common)
    if(NOT ARG_FPSIMD)
        target_compile_options(${name} PRIVATE -mgeneral-regs-only)
    endif()
    add_dependencies(${name} demo_linker_script)
    target_link_options(${name} PRIVATE
        -T ${DEMO_LINKER_SCRIPT}
    )
    set_target_properties(${name} PROPERTIES LINK_DEPENDS ${DEMO_LINKER_SCRIPT})
    # Produce raw binary next to the ELF. The demo runner reads
    # build/demo/<manifest-dir>/<binary> where <binary> is one its manifest's guests name.
    # Use an explicit output path — mixing a generator expression with a
    # ".bin" suffix in BYPRODUCTS trips the Ninja generator.
    set(_bin_path ${CMAKE_CURRENT_BINARY_DIR}/${name}.bin)
    add_custom_command(TARGET ${name} POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${name}> ${_bin_path}
        BYPRODUCTS ${_bin_path}
        COMMENT "objcopy ${name} -> ${name}.bin"
    )
endfunction()

# Building a guest does not enable its demo: manifest.yml's `enabled` decides whether it runs.
add_subdirectory(01_hello)
add_subdirectory(02_timer)
add_subdirectory(03_ivc_pingpong)
add_subdirectory(04_native_gic)
add_subdirectory(05_preempt)
add_subdirectory(06_el1_mmu_fp)
add_subdirectory(07_lifecycle)
add_subdirectory(08_smp_pingpong)
add_subdirectory(09_guest_smp)
add_subdirectory(10_console_mux)
add_subdirectory(11_configurable)
add_subdirectory(15_dma_isolation)
add_subdirectory(16_edu_passthrough)
add_subdirectory(17_edu_dma)
add_subdirectory(18_panic_smoke)
add_subdirectory(19_irq_latency) # measurement workload
add_subdirectory(20_containment)
add_subdirectory(21_unbound_service)
add_subdirectory(22_vm_restart)
add_subdirectory(23_vm_restore)
add_subdirectory(24_boot_vcpu_fault)
add_subdirectory(25_spi_outlives_vcpu)
add_subdirectory(26_sibling_vcpus)
add_subdirectory(27_stack_overflow)
add_subdirectory(28_cross_core_flood)
# Real-OS demos (Zephyr/Linux) reference external images and need no cmake subdir.
