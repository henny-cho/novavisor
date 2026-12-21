cmake_minimum_required(VERSION 3.25)
project(NovaVisor LANGUAGES C CXX ASM)

# ==============================================================================
# Global C++ Configuration
# ==============================================================================
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Enable exporting of compile_commands.json for clang-tidy/clangd via VSCode
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Opportunistic ccache: transparently reused across all build trees and CI
# runs; a plain compiler invocation when ccache is absent.
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
    set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
endif()

# Warning and codegen flags for NovaVisor's own targets. An INTERFACE target
# instead of directory-wide add_compile_options so fetched third-party code
# never inherits -Werror — a dep warning must not break our build on
# toolchain upgrades.
add_library(nova_warnings INTERFACE)
target_compile_options(nova_warnings INTERFACE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-Werror>
)
if(CMAKE_CROSSCOMPILING)
    # Zero-cost abstraction rules: No RTTI, No Exceptions (bare-metal only)
    target_compile_options(nova_warnings INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti;-fno-exceptions>
    )
    # Debug builds bounds-check std::array/string_view subscripts into the
    # composition root's __glibcxx_assert_fail panic sink; release stays unchecked.
    target_compile_definitions(nova_warnings INTERFACE
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Debug>>:_GLIBCXX_ASSERTIONS>
    )
    # STDX freestanding: bypass the {fmt} dependency in cpp-std-extensions.
    # On the shared interface target (not just the ELF) so every cross TU
    # compiles the stdx headers the same way.
    target_compile_definitions(nova_warnings INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:STDX_FREESTANDING>
    )
    # EL2 must never touch FP/SIMD registers: CPTR_EL2.TFP would self-trap
    # the hypervisor, and any use clobbers lazily-switched guest FP state.
    # Directory-wide (not per-target) so every cross TU is covered; .S files
    # are exempt — the FP bank save/restore itself is hand-written asm.
    # Enforced post-link by novakit/image/fp_free.sh on novavisor.elf.
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-mgeneral-regs-only>)
    # Every image describes itself, whatever it is optimized for: the
    # observation manifest resolves against the linked ELF. Costs disk
    # only — debug sections are not allocated. Here rather than in the
    # toolchain file, whose FLAGS_INIT seeds the cache once.
    add_compile_options(-g)
endif()

# Clang-Tidy retarget args for `./nova lint` (cross builds only).
include(cmake/clang_tidy.cmake)

# Target-definition helpers (nova_add_component, nova_add_test).
include(cmake/nova_helpers.cmake)
include(cmake/nova_platform_contract.cmake)

# CMake Package Manager (CPM) — v0.42.1. Must be included before any CPM
# dependency so CIB's bundled get_cpm.cmake (pinned at v0.40.2) finds CPM
# already loaded and skips its own download. All CPMAddPackage sources land
# in CPM_SOURCE_CACHE (external/cache/cpm, exported by ./nova) and are
# shared across build trees.
include(cmake/get_cpm.cmake)
include(cmake/cib_cpm_pin.cmake)

if(CMAKE_CROSSCOMPILING)
    # ===========================================================================
    # Bare-metal ELF (aarch64-none-elf cross build)
    # ===========================================================================

    set(NOVA_ARCH "aarch64" CACHE STRING "Architecture HAL")
    set(NOVA_BOARD "qemu_virt" CACHE STRING "Board HAL")
    set(NOVA_PROJECT "qemu_virt_arm64" CACHE STRING "Composition project")
    option(NOVA_DIAG "Compose guest-reachable diagnostics and fault injection onto the chosen tier" OFF)
    foreach(selection IN ITEMS NOVA_ARCH NOVA_BOARD NOVA_PROJECT)
        if(NOT "${${selection}}" MATCHES "^[A-Za-z0-9_]+$")
            message(FATAL_ERROR "${selection} must be an identifier: '${${selection}}'")
        endif()
    endforeach()

    set(NOVA_ARCH_DIR "${CMAKE_SOURCE_DIR}/src/hal/arch/${NOVA_ARCH}")
    set(NOVA_BOARD_DIR "${CMAKE_SOURCE_DIR}/src/hal/board/${NOVA_BOARD}")
    set(NOVA_PROJECT_DIR "${CMAKE_SOURCE_DIR}/src/projects/${NOVA_PROJECT}")
    set(NOVA_BOARD_INCLUDE_DIR "${NOVA_BOARD_DIR}/include")
    nova_validate_selection_paths()
    include("${NOVA_BOARD_DIR}/board.cmake")
    nova_resolve_board_dirs()
    include("${CMAKE_SOURCE_DIR}/src/projects/tiers.cmake")
    include("${NOVA_PROJECT_DIR}/project.cmake")
    nova_validate_platform_manifest()
    nova_resolve_components()
    message(STATUS "Nova platform: arch=${NOVA_ARCH}, board=${NOVA_BOARD}, project=${NOVA_PROJECT}, "
                   "tier=${NOVA_PROJECT_TIER}, diag=${NOVA_DIAG}")

    # Silence CPM version-mismatch warnings from CIB's transitive deps.
    nova_pin_cib_transitive_packages()

    # Intel compile-time-init-build (cib)
    # Pinned to the commit before cib main adopted add_versioned_package(URI ...)
    # keyword syntax, which the bundled cicd-repo-infrastructure@3e2bef0 does not
    # yet forward to CPM — causing CPM NAME inference to fail for boost_mp11.
    message(STATUS "Fetching Intel cib library...")
    CPMAddPackage(
        NAME cib
        GITHUB_REPOSITORY intel/compile-time-init-build
        GIT_TAG 488d892
    )

    # cib transitively adds {fmt} as a CPM dependency. We never link it
    # (STDX_FREESTANDING bypasses the stdx::cts_string → fmt path) but its
    # format.cc still ends up in the default build graph, where bare-metal
    # libstdc++ headers fail at -O0 because __throw_bad_cast/__throw_length_error
    # are referenced from template bodies that only survive dead-code elimination
    # at -O1+. Excluding fmt from the default build avoids this entirely.
    if(TARGET fmt)
        set_target_properties(fmt PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()

    # Only the selected architecture and board enter the build graph.
    nova_add_board_target()
    add_subdirectory("${NOVA_ARCH_DIR}" "${CMAKE_BINARY_DIR}/platform/arch")
    nova_validate_platform_targets()
    # What hal and components share: nova/ and hal/ from the src root plus the selected board's and arch's
    # facade backends. A component's <name>/ headers resolve only through its owner's include/.
    add_library(nova_foundation INTERFACE)
    target_include_directories(nova_foundation INTERFACE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(nova_foundation INTERFACE nova_board nova_arch_active)
    add_library(nova_platform INTERFACE)
    target_link_libraries(nova_platform INTERFACE nova_foundation)
    # The profile name for the boot identity line. Every component links nova_platform, so it enters the
    # build once here.
    target_compile_definitions(nova_platform INTERFACE NOVA_PROFILE_NAME="${NOVA_PROJECT}")
    # cib as components and the composition root link it: stdx binds its panic handler per TU, so every TU that
    # can instantiate stdx::panic sees the specialization first. The assembly root defines the sink it calls.
    add_library(nova_cib INTERFACE)
    target_link_libraries(nova_cib INTERFACE cib)
    target_compile_options(nova_cib INTERFACE
        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_SOURCE_DIR}/src/components/infra/cib_binding/stdx_panic.hpp>")

    # Only the composed components are built.
    foreach(component IN LISTS NOVA_COMPONENTS)
        nova_component_dir(component_dir "${component}")
        add_subdirectory("${component_dir}" "${CMAKE_BINARY_DIR}/components/${component}")
    endforeach()
    nova_validate_capabilities()

    # Composition root: generated nexus + guest table + the novavisor.elf target.
    include(cmake/nova_guest_project.cmake)
    nova_add_guest_project()

    # Oracle fixture for the ELF structure analyser: a hand-written call
    # graph the analyser is checked against. Cross-only — the host lane has
    # no toolchain and skips the oracle case.
    add_subdirectory(tests/fixtures/elf "${CMAKE_BINARY_DIR}/tests/fixtures/elf")

else()
    # ===========================================================================
    # Host GTest suite (native build) — header-only utilities that depend
    # only on <cstdint>, so the bare-metal dependency (cib) is not fetched.
    # ===========================================================================
    enable_testing()

    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        CPMAddPackage(
            NAME googletest
            GITHUB_REPOSITORY google/googletest
            GIT_TAG v1.14.0
            OPTIONS "INSTALL_GTEST OFF" "BUILD_GMOCK OFF"
        )
    endif()

    # Every host test lives under src/**/test/ beside the code it exercises and is registered here by
    # name; a test of guest code adds that code's include directory.
    nova_add_test(esr_parse_test)       # nova/arch/esr.hpp + sysreg_trap.hpp
    nova_add_test(data_abort_test)      # nova/arch/data_abort.hpp MMIO decode
    nova_add_test(spin_lock_test)       # nova/sync.hpp mutual exclusion
    nova_add_test(index_test)           # bounded index domains + guest-table parsers
    nova_add_test(bounded_vec_test)     # fixed-capacity storage whose count is the only record
    nova_add_test(bound_call_test)      # a function and its typed argument, stored inline
    nova_add_test(dma_policy_test)      # Stream ID ownership and DMA windows
    nova_add_test(gic_spi_test)         # arbitrary physical SPI banks
    nova_add_test(payload_test)         # embedded image metadata and checksum
    nova_add_test(el2_stage1_test)      # EL2 Stage-1 identity map + W^X
    nova_add_test(timebase_test)        # CNTFRQ contract + overflow-safe ms conversion
    nova_add_test(cpu_features_test)    # speculation-barrier ID fields → SMCCC verdict
    nova_add_test(trace_ring_test)      # overwriting trace ring: loss is counted, never torn
    nova_add_test(command_ring_test)    # refusing command ring: accepted means delivered once
    nova_add_test(telemetry_test)       # publishing region: a reading is one moment, a sequence one change
    nova_add_test(route_test)           # init-time route table: one owner per key, refusals counted
    nova_add_test(fdt_test)             # FDT walker + guest extraction
    nova_add_test(stage2_builder_test)  # Stage 2 identity-map builder
    nova_add_test(vgic_model_test)      # GICD/GICR register model
    nova_add_test(vgic_delivery_test)   # pending → LR multiplexing
    nova_add_test(line_model_test)      # line assembly + focus cycling
    nova_add_test(diag_model_test)      # per-VM diagnostic budget
    nova_add_test(timer_queue_test)     # intrusive deadline queue: order, ownership, re-entrancy
    nova_add_test(sched_model_test)     # scheduler pick/predicates
    nova_add_test(power_model_test)     # vCPU power state: who carries the VM, which start runs
    nova_add_test(smccc_model_test)     # SMCCC arch service + FEATURES gate
    nova_add_test(device_lifecycle_model_test) # per-device lifecycle registry
    nova_add_test(lifecycle_model_test) # VM quiesce tracker, restart budget, finish decision
    nova_add_test(claim_model_test)     # VM lifecycle claim word: owner, stop, epoch
    nova_add_test(guest_ring_test)      # the guests' SPSC ring (threads)
    target_include_directories(guest_ring_test PRIVATE ${CMAKE_SOURCE_DIR}/demo/common/include)
    nova_add_test(vuart_model_test)     # PL011 register model
    nova_add_test(queue_model_test)     # CMDQ/EVTQ phase transitions
    nova_add_test(fault_model_test)     # SID/address fault records
    nova_add_test(runtime_model_test PEERS core_mmu) # runtime capabilities and layout
    nova_add_test(domain_model_test PEERS core_mmu) # guest DMA context lifecycle
    nova_add_test(hw_driver_test PEERS core_mmu) # register protocol vs. fake device
    nova_add_test(dma_table_model_test PEERS core_mmu) # DMA-only Stage-2 mappings

endif() # CMAKE_CROSSCOMPILING
