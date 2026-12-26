cmake_minimum_required(VERSION 3.24)
project(axrb_jit_arm64 LANGUAGES C CXX ASM)
# Dynarmic's arm64 host backend, tested with AXRB's configuration on Linux and
# macOS (see run.sh for the whole of it, with qemu-aarch64 on an x64 host):
#   cmake -S direct/tests/jit_arm64 -B <build> -DCMAKE_BUILD_TYPE=Release
#   cmake --build <build>
#   ctest --test-dir <build> --output-on-failure
# To build for arm64 on another machine, pass a toolchain file; CTest then runs
# the programs with CMAKE_CROSSCOMPILING_EMULATOR.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(AXRB_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(DYNARMIC_SOURCE "${AXRB_ROOT}/third_party/dynarmic" CACHE PATH "Dynarmic tree under test")
set(BOOST_ROOT "${AXRB_ROOT}/third_party/boost_1_84_0" CACHE PATH "Boost headers for Dynarmic")
set(Boost_INCLUDE_DIR "${BOOST_ROOT}" CACHE PATH "")
set(Boost_NO_BOOST_CMAKE ON CACHE BOOL "")
set(DYNARMIC_FRONTENDS A64 CACHE STRING "")
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_POSIX_SIGNALS_ON_MACOS ON CACHE BOOL "")  # as AXRB builds it
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_POLICY_DEFAULT_CMP0167 OLD)
# (The bundled fmt's compile-time format strings do not build with Clang 21.)
add_compile_definitions(FMT_CONSTEVAL=)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/compat/x64_linux.h>")
endif()
include_directories(BEFORE "${CMAKE_CURRENT_LIST_DIR}/../../cmake/compat")  # as cmake/unix.cmake: for the x64 backend and new Clangs
add_subdirectory("${DYNARMIC_SOURCE}" dynarmic EXCLUDE_FROM_ALL)
find_package(Threads REQUIRED)
enable_testing()

# The random programs, exclusives, LSE atomics and indirect branches of
# direct/tests/jitfuzz, unchanged but for one constant: unsigned long long is
# not uint64_t on 64-bit Linux.
file(READ ../jitfuzz/jitfuzz.cpp _jitfuzz)
string(REPLACE "(0x5aull << 56)" "(uint64_t{0x5a} << 56)" _jitfuzz "${_jitfuzz}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/jitfuzz.cpp" CONTENT "${_jitfuzz}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ../jitfuzz/jitfuzz.cpp)
add_executable(jitfuzz "${CMAKE_CURRENT_BINARY_DIR}/jitfuzz.cpp")
target_include_directories(jitfuzz PRIVATE compat)
target_compile_definitions(jitfuzz PRIVATE JITFUZZ_HAS_TBI_OPTION JITFUZZ_HAS_CALL_STACK JITFUZZ_HAS_DEAD_FLAGS
  JITFUZZ_HAS_ATOMIC_LOOPS JITFUZZ_HAS_FALLBACKS_ON_DEMAND JITFUZZ_HAS_SIDE_EXITS JITFUZZ_HAS_SITE_DISPATCH JITFUZZ_HAS_LSE JITFUZZ_HAS_INLINE_FORMS JITFUZZ_HAS_STRUCTURES)
target_link_libraries(jitfuzz PRIVATE dynarmic Threads::Threads)
target_compile_definitions(jitfuzz PRIVATE JITFUZZ_HAS_COMPACT_TABLES)

# Blocks that follow jumps, and code that rewrites itself.
add_executable(jit_block_jumps ../jit_block_jumps.cpp)
target_include_directories(jit_block_jumps PRIVATE compat "${DYNARMIC_SOURCE}/src" "${Boost_INCLUDE_DIR}")
target_compile_options(jit_block_jumps PRIVATE "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/compat/msvc.h")
target_link_libraries(jit_block_jumps PRIVATE dynarmic fmt::fmt merry::mcl Threads::Threads)

# Accesses that fault, from every register.
add_executable(jit_fallbacks ../jit_fallbacks.cpp)
target_link_libraries(jit_fallbacks PRIVATE dynarmic Threads::Threads)

# Code that is changed again and again.
add_executable(jit_dead_links ../jit_dead_links.cpp)
target_link_libraries(jit_dead_links PRIVATE dynarmic Threads::Threads)

# Saturating instructions that upstream does not translate, against a model.
add_executable(jit_saturating ../jit_saturating.cpp)
target_link_libraries(jit_saturating PRIVATE dynarmic Threads::Threads)

# Everything else AXRB relies on, and every instruction on its own.
add_executable(jit_arm64 jit_arm64.cpp)
target_include_directories(jit_arm64 PRIVATE "${DYNARMIC_SOURCE}/src" "${DYNARMIC_SOURCE}/externals/oaknut/include")
target_link_libraries(jit_arm64 PRIVATE dynarmic Threads::Threads)

# Loads whose result nobody uses: they can be null checks.
add_executable(jit_unused_loads ../jit_unused_loads.cpp)
target_link_libraries(jit_unused_loads PRIVATE dynarmic Threads::Threads)

# Each on its own, so that `ctest -j` runs them side by side.
foreach(_test registers supervisor interpreter control-registers halt invalidate faults precompile cache large-cache threads)
  add_test(NAME jit_arm64.${_test} COMMAND jit_arm64 ${_test})
endforeach()
add_test(NAME jit_arm64.ops COMMAND jit_arm64 ops 1 20)
add_test(NAME jit_unused_loads COMMAND jit_unused_loads)
add_test(NAME jitfuzz.exclusive COMMAND jitfuzz exclusive strict)
add_test(NAME jitfuzz.exclusive-callbacks COMMAND jitfuzz exclusive strict-callbacks)
add_test(NAME jitfuzz.exclusive-stress COMMAND jitfuzz exclusive-stress strict 4 20000)
add_test(NAME jitfuzz.exclusive-stress-callbacks COMMAND jitfuzz exclusive-stress strict-callbacks 4 20000)
add_test(NAME jitfuzz.lse-stress COMMAND jitfuzz lse-stress 4 20000)
add_test(NAME jitfuzz.indirect COMMAND jitfuzz indirect)
add_test(NAME jit_fallbacks COMMAND jit_fallbacks)
add_test(NAME jit_saturating COMMAND jit_saturating)
add_test(NAME jit_block_jumps COMMAND jit_block_jumps)
add_test(NAME jit_dead_links COMMAND jit_dead_links 1 300)
add_test(NAME jit_block_jumps.cycles COMMAND jit_block_jumps)
# It starts itself again for each configuration.
string(REPLACE ";" " " _emulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
set_tests_properties(jit_block_jumps PROPERTIES ENVIRONMENT "JIT_EMULATOR=${_emulator}")
set_tests_properties(jit_block_jumps.cycles PROPERTIES ENVIRONMENT "JIT_EMULATOR=${_emulator};JUMPS_CYCLES=1")
get_property(_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${_tests} PROPERTIES TIMEOUT 600)
# Started first: these take longest (minutes under qemu).
set_tests_properties(jitfuzz.indirect jit_arm64.large-cache PROPERTIES COST 100)
