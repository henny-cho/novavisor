# clang-tidy for the cross build: GCC's compile commands replayed for aarch64-none-elf with GCC's implicit
# include dirs, its builtin headers taken from Clang's resource dir instead. The arguments are written at
# configure time, so ./nova lint reuses this build's compile commands instead of a tree of its own.

if(NOT (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64"))
    return()
endif()

# Single-dash -extra-arg: run-clang-tidy's argparse rejects the
# double-dash spelling.
set(_tidy_args "-extra-arg=--target=aarch64-none-elf")
foreach(inc_path ${CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES})
    if(inc_path MATCHES ".*lib/gcc.*")
        continue()
    endif()
    list(APPEND _tidy_args "-extra-arg=-isystem${inc_path}")
endforeach()

list(JOIN _tidy_args "\n" _tidy_lines)
file(WRITE "${CMAKE_BINARY_DIR}/clang_tidy_extra_args.txt" "${_tidy_lines}\n")
message(STATUS "Clang-Tidy retarget args written to clang_tidy_extra_args.txt")
