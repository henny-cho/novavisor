# NovaVisor AArch64 Bare-metal CMake Toolchain File
# This file tells CMake to cross-compile using the ARM none-elf toolchain.

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

# The PATH decides (./nova puts the chosen toolchain first); this checkout's own is for a build started without it.
get_filename_component(TOOLCHAIN_BIN_DIR "${CMAKE_CURRENT_LIST_DIR}/../.toolchain/current/bin" ABSOLUTE)

# REQUIRED: fail at configure with a clear message if the toolchain is
# missing, instead of an obscure error later (run ./bootstrap).
find_program(CMAKE_C_COMPILER aarch64-none-elf-gcc PATHS "${TOOLCHAIN_BIN_DIR}" REQUIRED)
find_program(CMAKE_CXX_COMPILER aarch64-none-elf-g++ PATHS "${TOOLCHAIN_BIN_DIR}" REQUIRED)
find_program(CMAKE_ASM_COMPILER aarch64-none-elf-gcc PATHS "${TOOLCHAIN_BIN_DIR}" REQUIRED)
find_program(CMAKE_OBJCOPY aarch64-none-elf-objcopy PATHS "${TOOLCHAIN_BIN_DIR}" REQUIRED)
find_program(CMAKE_OBJDUMP aarch64-none-elf-objdump PATHS "${TOOLCHAIN_BIN_DIR}" REQUIRED)
find_program(CMAKE_READELF aarch64-none-elf-readelf PATHS "${TOOLCHAIN_BIN_DIR}" REQUIRED)
find_program(CMAKE_NM aarch64-none-elf-nm PATHS "${TOOLCHAIN_BIN_DIR}" REQUIRED)

# Codegen flags for C/C++/ASM. -O and -g come from the build type and the root CMakeLists; -ffreestanding is
# left out because cib's fmt path needs hosted headers. -f*-sections feed --gc-sections, and -mcpu comes from
# the selected CPU build profile (the board's unless a preset names one), never a free string.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES NOVA_BOARD NOVA_CPU_BUILD_PROFILE)
include("${CMAKE_CURRENT_LIST_DIR}/nova_cpu_profiles.cmake")
if(NOT DEFINED NOVA_CPU_BUILD_PROFILE AND DEFINED NOVA_BOARD)
    include("${CMAKE_CURRENT_LIST_DIR}/../src/hal/board/${NOVA_BOARD}/board.cmake" OPTIONAL)
    set(NOVA_CPU_BUILD_PROFILE "${NOVA_BOARD_BUILD_CPU_PROFILE}")
endif()
if(NOT NOVA_CPU_BUILD_PROFILE)
    message(FATAL_ERROR "No build CPU profile for board '${NOVA_BOARD}'")
endif()
nova_cpu_profile_field(build "${NOVA_CPU_BUILD_PROFILE}" mcpu NOVA_CPU_MCPU)

set(COMMON_FLAGS "-mcpu=${NOVA_CPU_MCPU} -mstrict-align -ffunction-sections -fdata-sections")

set(CMAKE_C_FLAGS_INIT   "${COMMON_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${COMMON_FLAGS}")
set(CMAKE_ASM_FLAGS_INIT "${COMMON_FLAGS}")

# Bare-metal try_compile needs STATIC_LIBRARY since we have no runtime to link.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Tell CMake not to look for host environment dependencies (like /usr/lib)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
