# Build-time contract for selectable architecture, board, and project profiles.

# Included here rather than left to the caller: this file calls into it, and
# a load order that happens to work is not a contract.
include("${CMAKE_CURRENT_LIST_DIR}/nova_cpu_profiles.cmake")

function(nova_validate_selection_paths)
    foreach(kind IN ITEMS ARCH BOARD)
        if(NOT EXISTS "${NOVA_${kind}_DIR}/CMakeLists.txt")
            message(FATAL_ERROR "Unsupported NOVA_${kind}: '${NOVA_${kind}}'")
        endif()
    endforeach()
    if(NOT EXISTS "${NOVA_PROJECT_DIR}/project.cmake")
        message(FATAL_ERROR "Unsupported NOVA_PROJECT: '${NOVA_PROJECT}'")
    endif()
    if(NOT EXISTS "${NOVA_BOARD_DIR}/board.cmake")
        message(FATAL_ERROR "Board '${NOVA_BOARD}' does not provide its manifest")
    endif()
    if(NOT EXISTS "${NOVA_BOARD_DIR}/device_inventory.yml")
        message(FATAL_ERROR "Board '${NOVA_BOARD}' does not provide a device inventory")
    endif()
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

    if(NOVA_BOARD_HARDWARE)
        foreach(variable IN ITEMS
                NOVA_BOARD_FIRMWARE_CHAIN
                NOVA_BOARD_BL33_BASE
                NOVA_BOARD_SERIAL_AUTOMATION
                NOVA_BOARD_POWER_AUTOMATION)
            if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "")
                message(FATAL_ERROR "Hardware board '${NOVA_BOARD}' requires ${variable}")
            endif()
        endforeach()
        file(STRINGS "${NOVA_BOARD_INCLUDE_DIR}/hal/board/active/board_layout.h" ram_base_line
            REGEX "^#define[ \t]+NOVA_BOARD_RAM_BASE[ \t]+")
        if(NOT ram_base_line MATCHES
           "^#define[ \t]+NOVA_BOARD_RAM_BASE[ \t]+${NOVA_BOARD_BL33_BASE}([ \t]|$)")
            message(FATAL_ERROR
                "Board '${NOVA_BOARD}' BL33 base must match NOVA_BOARD_RAM_BASE")
        endif()
    endif()
endfunction()

# The composition: the project's tier, then the diagnostic axis. Guest-reachable diagnostics and fault
# injection never ship in a tier; NOVA_DIAG adds them to whichever tier was chosen.
function(nova_resolve_components)
    set(components ${NOVA_TIER_${NOVA_PROJECT_TIER}})
    if(NOVA_DIAG)
        if(dma_device IN_LIST components)
            list(APPEND components dma_probe) # the passthrough device's boot self-test and fault injection
        endif()
        list(APPEND components diag_hvc)
    endif()
    set(NOVA_COMPONENTS ${components} PARENT_SCOPE)
endfunction()

# The composition needs what its components require; the board must offer each, with its facade.
function(nova_validate_capabilities)
    set(capabilities "")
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
            list(APPEND capabilities ${capability})
        endforeach()
    endforeach()

    set(required_facades board.hpp board_layout.h gicv3.hpp uart.hpp)
    if(smmuv3 IN_LIST capabilities)
        list(APPEND required_facades smmuv3.hpp)
    endif()
    if(dma IN_LIST capabilities)
        list(APPEND required_facades dma_device.hpp)
    endif()
    foreach(facade IN LISTS required_facades)
        if(NOT EXISTS "${NOVA_BOARD_INCLUDE_DIR}/hal/board/active/${facade}")
            message(FATAL_ERROR
                "Board '${NOVA_BOARD}' is missing active facade '${facade}'")
        endif()
    endforeach()
endfunction()

function(nova_validate_platform_targets)
    foreach(target IN ITEMS nova_board nova_arch nova_arch_active nova_arch_linker_script)
        if(NOT TARGET ${target})
            message(FATAL_ERROR "Selected platform is missing target '${target}'")
        endif()
    endforeach()
    if(NOT NOVA_LINKER_SCRIPT)
        message(FATAL_ERROR "Selected architecture did not export NOVA_LINKER_SCRIPT")
    endif()
endfunction()
