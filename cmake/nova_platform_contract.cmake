# Build-time contract for selectable architecture, board, and project profiles.

# Included here rather than left to the caller: this file calls into it, and
# a load order that happens to work is not a contract.
include("${CMAKE_CURRENT_LIST_DIR}/nova_cpu_profiles.cmake")

function(nova_validate_selection_paths)
    if(NOT EXISTS "${NOVA_ARCH_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "Unsupported NOVA_ARCH: '${NOVA_ARCH}'")
    endif()
    if(NOT EXISTS "${NOVA_BOARD_DIR}/board.cmake")
        message(FATAL_ERROR "Unsupported NOVA_BOARD: '${NOVA_BOARD}'")
    endif()
    if(NOT EXISTS "${NOVA_PROJECT_DIR}/project.cmake")
        message(FATAL_ERROR "Unsupported NOVA_PROJECT: '${NOVA_PROJECT}'")
    endif()
endfunction()

# Board include dirs, most specific first: the board, the machine it varies, the shared facades. A facade
# of the same name resolves to the most specific one, so a board only overrides what differs.
function(nova_resolve_board_dirs)
    set(machine_dir "${NOVA_BOARD_DIR}")
    if(NOVA_BOARD_VARIANT_OF)
        cmake_path(SET machine_dir NORMALIZE "${NOVA_BOARD_DIR}/../${NOVA_BOARD_VARIANT_OF}")
    endif()
    cmake_path(SET common_dir NORMALIZE "${NOVA_BOARD_DIR}/../common/include")
    set(dirs "${NOVA_BOARD_DIR}/include" "${machine_dir}/include" "${common_dir}")
    list(REMOVE_DUPLICATES dirs)
    set(NOVA_BOARD_MACHINE_DIR "${machine_dir}" PARENT_SCOPE)
    set(NOVA_BOARD_INCLUDE_DIRS "${dirs}" PARENT_SCOPE)
endfunction()

function(nova_add_board_target)
    add_library(nova_board INTERFACE)
    target_include_directories(nova_board INTERFACE ${NOVA_BOARD_INCLUDE_DIRS})
endfunction()

function(nova_validate_platform_manifest)
    foreach(variable IN ITEMS
            NOVA_BOARD_ARCH
            NOVA_BOARD_BUILD_CPU_PROFILE
            NOVA_BOARD_RUNTIME_CPU_PROFILE
            NOVA_PROJECT_ARCH
            NOVA_PROJECT_BOARD
            NOVA_PROJECT_TIER)
        if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "")
            message(FATAL_ERROR "${variable} is required by the selected manifest")
        endif()
    endforeach()

    if(NOT NOVA_BOARD_ARCH STREQUAL NOVA_ARCH)
        message(FATAL_ERROR "Board '${NOVA_BOARD}' requires arch=${NOVA_BOARD_ARCH}")
    endif()
    if(NOT NOVA_PROJECT_ARCH STREQUAL NOVA_ARCH OR
       NOT NOVA_PROJECT_BOARD STREQUAL NOVA_BOARD)
        message(FATAL_ERROR
            "Project '${NOVA_PROJECT}' requires arch=${NOVA_PROJECT_ARCH}, board=${NOVA_PROJECT_BOARD}")
    endif()
    if(NOT NOVA_TIER_${NOVA_PROJECT_TIER}) # undefined or empty
        message(FATAL_ERROR "Project '${NOVA_PROJECT}' selects unknown tier '${NOVA_PROJECT_TIER}'")
    endif()
    nova_resolve_cpu_profiles()
    nova_validate_cpu_profiles("${NOVA_CPU_BUILD_PROFILE}" "${NOVA_CPU_RUNTIME_PROFILE}")
    if(NOT EXISTS "${NOVA_BOARD_MACHINE_DIR}/device_inventory.yml")
        message(FATAL_ERROR "Board '${NOVA_BOARD}' does not provide a device inventory")
    endif()

    if(NOVA_BOARD_HARDWARE)
        foreach(variable IN ITEMS
                NOVA_BOARD_FIRMWARE_CHAIN
                NOVA_BOARD_SERIAL_AUTOMATION
                NOVA_BOARD_POWER_AUTOMATION)
            if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "")
                message(FATAL_ERROR "Hardware board '${NOVA_BOARD}' requires ${variable}")
            endif()
        endforeach()
    endif()
endfunction()

# The composition: the project's tier, then the diagnostic axis. Diagnostics and fault injection a guest or the
# host can reach never ship in a tier; NOVA_DIAG adds them to whichever tier was chosen.
function(nova_resolve_components)
    set(components ${NOVA_TIER_${NOVA_PROJECT_TIER}})
    if(NOVA_DIAG)
        if(dma_device IN_LIST components)
            list(APPEND components dma_probe) # the passthrough device's boot self-test and fault injection
        endif()
        list(APPEND components command diag_hvc) # the host's command ring, the guests' diagnostic hypercalls
    endif()
    set(NOVA_COMPONENTS ${components} PARENT_SCOPE)
endfunction()

# The composition needs what its components require, and the board must offer each. A missing facade
# fails the compile by its header name.
function(nova_validate_capabilities)
    foreach(component IN LISTS NOVA_COMPONENTS)
        get_target_property(required ${component} NOVA_REQUIRES)
        if(NOT required)
            continue()
        endif()
        foreach(capability IN LISTS required)
            if(NOT capability IN_LIST NOVA_BOARD_CAPABILITIES)
                message(FATAL_ERROR
                    "Component '${component}' requires capability '${capability}', which board '${NOVA_BOARD}' lacks")
            endif()
        endforeach()
    endforeach()
endfunction()

function(nova_validate_platform_targets)
    foreach(target IN ITEMS nova_arch nova_arch_active nova_arch_linker_script)
        if(NOT TARGET ${target})
            message(FATAL_ERROR "Selected platform is missing target '${target}'")
        endif()
    endforeach()
    if(NOT NOVA_LINKER_SCRIPT)
        message(FATAL_ERROR "Selected architecture did not export NOVA_LINKER_SCRIPT")
    endif()
endfunction()
