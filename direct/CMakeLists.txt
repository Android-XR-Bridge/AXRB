cmake_minimum_required(VERSION 3.24)
if(NOT CMAKE_HOST_WIN32)
  # macOS, and Linux for tests: the HLE runtime alone.
  project(axrb_direct LANGUAGES C CXX ASM)
  include(cmake/unix.cmake)
  return()
endif()
project(axrb_direct LANGUAGES C CXX ASM_MASM)

# AXRB Direct: runs an Android ARM64 application in an ordinary Windows
# process. Guest code executes through Dynarmic; the Android userspace is the
# unmodified AOSP arm64 bionic/linker from the SDK system image, with Linux
# system calls answered here.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

get_filename_component(AXRB_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(DYNARMIC_SOURCE "${AXRB_ROOT}/third_party/dynarmic" CACHE PATH "Pinned Dynarmic checkout")
set(BOOST_ROOT "${AXRB_ROOT}/third_party/boost_1_84_0" CACHE PATH "Boost headers for Dynarmic")
set(Boost_INCLUDE_DIR "${BOOST_ROOT}" CACHE PATH "")
set(Boost_NO_BOOST_CMAKE ON CACHE BOOL "")

set(DYNARMIC_FRONTENDS A64 CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_POLICY_DEFAULT_CMP0167 OLD)
add_subdirectory("${DYNARMIC_SOURCE}" dynarmic EXCLUDE_FROM_ALL)

set(AXRB_NDK "$ENV{ANDROID_NDK_HOME}" CACHE PATH "Android NDK used to build the guest-side helpers")
if(NOT AXRB_NDK)
  file(GLOB _ndks "$ENV{LOCALAPPDATA}/Android/Sdk/ndk/*")
  list(SORT _ndks COMPARE NATURAL ORDER DESCENDING)
  list(GET _ndks 0 AXRB_NDK)
endif()
set(NDK_HOST windows-x86_64)
set(NDK_EXE .exe)
set(NDK_BIN "${AXRB_NDK}/toolchains/llvm/prebuilt/${NDK_HOST}/bin")
if(NOT EXISTS "${NDK_BIN}/clang.exe")
  message(FATAL_ERROR "AXRB_NDK must name an installed Android NDK (found '${AXRB_NDK}')")
endif()

# Vulkan headers only (never the Android C library headers on the host).
set(_ndk_include "${AXRB_NDK}/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include")
file(COPY "${_ndk_include}/vulkan" "${_ndk_include}/vk_video" DESTINATION "${CMAKE_BINARY_DIR}/vulkan-headers")

add_subdirectory(guest)

include(cmake/sources.cmake)
axrb_add_bundled_libraries()
target_compile_definitions(axrb_zlib PRIVATE _CRT_SECURE_NO_WARNINGS)
# What the runtime needs of the host's operating system (src/platform). Sources
# rather than a library: the tests are built with other C runtimes.
set(AXRB_PLATFORM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/text.cpp")
foreach(_part os host_fs pages faults sockets)
  list(APPEND AXRB_PLATFORM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/${_part}_windows.cpp")
endforeach()
enable_testing()
add_executable(axrb-time-math-test tests/time_math.cpp)
target_include_directories(axrb-time-math-test PRIVATE src)
add_test(NAME time-math COMMAND axrb-time-math-test)
# A guest jump on its own that is changed after a block was put in its place.
add_executable(axrb-jit-lone-jump-test tests/jit_lone_jump.cpp)
target_compile_definitions(axrb-jit-lone-jump-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-jit-lone-jump-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-lone-jump-test PRIVATE dynarmic)
add_test(NAME jit-lone-jump COMMAND axrb-jit-lone-jump-test)
set_tests_properties(jit-lone-jump PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "JIT_LONE_JUMP_PASS")
# The signal mask and the deadline of ppoll, pselect6 and epoll_pwait, and the
# rule on which signals are ignored (src/sigmask_wait.h).
add_executable(axrb-sigmask-wait-test tests/sigmask_wait.cpp)
target_include_directories(axrb-sigmask-wait-test PRIVATE src)
add_test(NAME sigmask-wait COMMAND axrb-sigmask-wait-test)
# The bytes waiting in a pipe, in a block and in a deque (src/pipe_bytes.h).
add_executable(axrb-pipe-bytes-test tests/pipe_bytes.cpp)
target_include_directories(axrb-pipe-bytes-test PRIVATE src)
add_test(NAME pipe-bytes COMMAND axrb-pipe-bytes-test)
# The asset cookies of an application's packages (src/hle/package_cookies.h).
add_executable(axrb-package-cookies-test tests/hle/package_cookies.cpp)
target_include_directories(axrb-package-cookies-test PRIVATE src)
add_test(NAME package-cookies COMMAND axrb-package-cookies-test)
add_executable(axrb-spirv-init-test tests/spirv_init.cpp)
target_include_directories(axrb-spirv-init-test PRIVATE src)
add_test(NAME spirv-init COMMAND axrb-spirv-init-test)
# How many uploads the GPU's ASTC transcoder takes at a time (runtime/vulkan/texture/gpu_astc.h).
add_executable(axrb-gpu-astc-test tests/gpu_astc.cpp)
target_include_directories(axrb-gpu-astc-test PRIVATE "${CMAKE_BINARY_DIR}/vulkan-headers" "${AXRB_ROOT}/runtime/vulkan")
target_compile_options(axrb-gpu-astc-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME gpu-astc COMMAND axrb-gpu-astc-test)
# The OpenXR frame helpers of the HLE runtime (src/hle/xr/xr_frame.h).
add_executable(axrb-xr-frame-test tests/xr_frame.cpp)
target_include_directories(axrb-xr-frame-test PRIVATE src "${AXRB_ROOT}/third_party/openxr-headers/include")
add_test(NAME xr-frame COMMAND axrb-xr-frame-test)
# When the GPU's ASTC transcoder has its shader (runtime/vulkan/texture/gpu_astc.h), on a device made by the test.
add_executable(axrb-astc-shader-thread-test tests/astc_shader_thread.cpp)
target_include_directories(axrb-astc-shader-thread-test PRIVATE "${CMAKE_BINARY_DIR}/vulkan-headers" "${AXRB_ROOT}/runtime/vulkan")
target_compile_options(axrb-astc-shader-thread-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME astc-shader-thread COMMAND axrb-astc-shader-thread-test)
# VrApi's layers and hands in OpenXR's terms (src/hle/xr/vrapi_layers.h, vrapi_hands.h).
add_executable(axrb-vrapi-layers-test tests/vrapi_layers.cpp)
target_include_directories(axrb-vrapi-layers-test PRIVATE src "${AXRB_ROOT}/third_party/openxr-headers/include")
target_compile_definitions(axrb-vrapi-layers-test PRIVATE NOMINMAX)
target_compile_options(axrb-vrapi-layers-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME vrapi-layers COMMAND axrb-vrapi-layers-test)
# Graphics pipelines compiled in the background (src/vk_pipelines.h), on a driver that checks every call.
add_executable(axrb-vk-pipelines-test tests/vk_pipelines.cpp src/vk_pipelines.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-vk-pipelines-test PRIVATE src "${CMAKE_BINARY_DIR}/vulkan-headers")
target_compile_definitions(axrb-vk-pipelines-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE
  "AXRB_VULKAN_HEADERS=\"${CMAKE_BINARY_DIR}/vulkan-headers\"" "AXRB_VULKAN_COMMANDS=\"${CMAKE_CURRENT_SOURCE_DIR}/src/vk_entries.inc\"")
target_compile_options(axrb-vk-pipelines-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-vk-pipelines-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME vk-pipelines COMMAND axrb-vk-pipelines-test)
# The same with this PC's drivers: a picture drawn with and without it.
add_executable(axrb-gpu-pipelines-test tests/gpu_pipelines.cpp src/vk_pipelines.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-gpu-pipelines-test PRIVATE src "${CMAKE_BINARY_DIR}/vulkan-headers")
target_compile_definitions(axrb-gpu-pipelines-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-gpu-pipelines-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-gpu-pipelines-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME gpu-pipelines COMMAND axrb-gpu-pipelines-test)
set_tests_properties(gpu-pipelines PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL ON)  # it keeps the GPU's compiler busy
# Meta's OpenXR extensions on runtimes that lack them (src/hle/xr/meta_extensions.h, haptic_player.h).
add_executable(axrb-meta-extensions-test tests/meta_extensions.cpp)
target_include_directories(axrb-meta-extensions-test PRIVATE src "${AXRB_ROOT}/third_party/openxr-headers/include")
target_compile_definitions(axrb-meta-extensions-test PRIVATE NOMINMAX)
target_compile_options(axrb-meta-extensions-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME meta-extensions COMMAND axrb-meta-extensions-test)
# The demuxer, the decoders and the picture conversion (src/media_engine.h, media_picture.h).
add_executable(axrb-media-engine-test tests/media_engine.cpp src/hle/video_layer_windows.cpp)
target_compile_definitions(axrb-media-engine-test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-media-engine-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-media-engine-test PRIVATE ole32)
add_test(NAME media-engine COMMAND axrb-media-engine-test)
# ETC2 and EAC textures transcoded by this PC's GPUs (runtime/vulkan/texture/gpu_etc2.h).
add_executable(axrb-gpu-etc2-test tests/gpu_etc2.cpp src/bc7_portable.cpp)
target_include_directories(axrb-gpu-etc2-test PRIVATE src/compat "${CMAKE_BINARY_DIR}/vulkan-headers" "${AXRB_ROOT}/runtime/vulkan")
target_compile_definitions(axrb-gpu-etc2-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-gpu-etc2-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME gpu-etc2 COMMAND axrb-gpu-etc2-test)
set_tests_properties(gpu-etc2 PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL ON)  # it keeps the GPU busy, rincast-runtime measures frame times
# Which types have a decoder, asked at once and one by one (src/hle/media/decoder_list.h).
add_executable(axrb-decoder-list-test tests/hle/decoder_list_test.cpp)
target_include_directories(axrb-decoder-list-test PRIVATE src)
target_compile_definitions(axrb-decoder-list-test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-decoder-list-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-decoder-list-test PRIVATE ole32)
add_test(NAME decoder-list COMMAND axrb-decoder-list-test)
# The Vulkan dispatch caches (src/vk_cache.h).
add_executable(axrb-vk-cache-test tests/vk_cache.cpp)
target_include_directories(axrb-vk-cache-test PRIVATE src)
add_test(NAME vk-cache COMMAND axrb-vk-cache-test)
# Reading the game's mapped upload memory (runtime/vulkan/texture/mapped_copy.h).
add_executable(axrb-mapped-copy-test tests/mapped_copy.cpp)
target_include_directories(axrb-mapped-copy-test PRIVATE "${AXRB_ROOT}/runtime/vulkan")
target_compile_definitions(axrb-mapped-copy-test PRIVATE NOMINMAX)
target_compile_options(axrb-mapped-copy-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME mapped-copy COMMAND axrb-mapped-copy-test)
# printf formats with numbered arguments against the same without numbers.
add_executable(axrb-printf-test tests/hle/printf_test.cpp src/hle/libc_format.cpp)
target_include_directories(axrb-printf-test PRIVATE src)
target_compile_definitions(axrb-printf-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-printf-test PRIVATE /W3 /utf-8 /EHa)
add_test(NAME printf COMMAND axrb-printf-test)
# AudioTrack's player on a made-up sound device (src/hle/media/pcm_track.h).
add_executable(axrb-pcm-track-test tests/hle/pcm_track_test.cpp src/hle/media/pcm_track.cpp)
target_include_directories(axrb-pcm-track-test PRIVATE src)
target_compile_definitions(axrb-pcm-track-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-pcm-track-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME pcm-track COMMAND axrb-pcm-track-test)
# The HLE call ABI, libm and the guest heap against a fake HostCall: the real
# sources, with no translator and no guest.
add_executable(axrb-host-abi-test tests/hle/host_abi_test.cpp src/hle/libm.cpp src/hle/libc_memory.cpp)
target_include_directories(axrb-host-abi-test PRIVATE src)
target_compile_definitions(axrb-host-abi-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-host-abi-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-host-abi-test PRIVATE mimalloc-static advapi32 bcrypt)
add_test(NAME host-abi COMMAND axrb-host-abi-test)
# The scanf family's parsing: a text and a stream of the same characters must
# give the same, for many made-up ones; the second run copies the text for each
# number, as AXRB_DIRECT_SCANF=0 does. "scanf" below compares with Android.
add_executable(axrb-scan-test tests/hle/scan_test.cpp src/hle/libc_format.cpp)
target_include_directories(axrb-scan-test PRIVATE src)
target_compile_definitions(axrb-scan-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-scan-test PRIVATE /W3 /utf-8 /EHa)
add_test(NAME scan COMMAND axrb-scan-test)
add_test(NAME scan-copying COMMAND axrb-scan-test 20000)
set_tests_properties(scan-copying PROPERTIES ENVIRONMENT "AXRB_DIRECT_SCANF=0")
# Guest scheduling on plain host threads: the futex table, the pthread
# primitives on it (libc_pthread.cpp, included by the test) and signals sent
# to threads. Built as the test's header says (the DLL runtime).
add_executable(axrb-sched-test tests/hle/sched_test.cpp src/threads.cpp src/signals.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-sched-test PRIVATE src)
target_compile_definitions(axrb-sched-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-sched-test PRIVATE /W3 /utf-8 /EHa)
set_target_properties(axrb-sched-test PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
target_link_libraries(axrb-sched-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32)
add_test(NAME sched COMMAND axrb-sched-test)
# Stress tests under a watchdog of five minutes (SCHED_HANG).
set_tests_properties(sched PROPERTIES TIMEOUT 600 FAIL_REGULAR_EXPRESSION "SCHED_HANG;SCHED_FATAL")
add_subdirectory(digitalis)
option(AXRB_BUILD_LEGACY_BOOT "Build the former experimental managed interpreter boot DEX" OFF)
add_subdirectory(vm)
# Translation ahead of execution: its stateless parts (mappings, profile keys).
add_executable(axrb-jit-warm-test tests/jit_warm.cpp)
target_include_directories(axrb-jit-warm-test PRIVATE src)
add_test(NAME jit-warm COMMAND axrb-jit-warm-test)
# The translator's compact tables of the code it made (compact_tables), alone and
# under translated code (tests/jit_tables.cpp). Dynarmic's src
# directory and the libraries it keeps private, as for the test below.
add_executable(axrb-jit-tables-test tests/jit_tables.cpp)
target_include_directories(axrb-jit-tables-test PRIVATE "${DYNARMIC_SOURCE}/src")
target_compile_definitions(axrb-jit-tables-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(axrb-jit-tables-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-tables-test PRIVATE dynarmic fmt::fmt merry::mcl tsl::robin_map)
add_test(NAME jit-tables COMMAND axrb-jit-tables-test)
set_tests_properties(jit-tables PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "JIT_TABLES_PASS")
# Code that is changed again and again (forget_dead_links, tests/jit_dead_links.cpp).
add_executable(axrb-jit-dead-links-test tests/jit_dead_links.cpp)
target_compile_definitions(axrb-jit-dead-links-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-jit-dead-links-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-dead-links-test PRIVATE dynarmic)
add_test(NAME jit-dead-links COMMAND axrb-jit-dead-links-test)
set_tests_properties(jit-dead-links PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "JIT_DEAD_LINKS_PASS")
# The queue of flushed code a thread has still to discard (src/code_ranges.h).
add_executable(axrb-code-ranges-test tests/hle/code_ranges_test.cpp)
target_include_directories(axrb-code-ranges-test PRIVATE src)
target_compile_options(axrb-code-ranges-test PRIVATE /W3 /utf-8 /EHsc)
add_test(NAME code-ranges COMMAND axrb-code-ranges-test)
# Blocks that continue behind an unconditional B (block_follow_jumps,
# AXRB_DIRECT_BLOCK_JUMPS): the translator alone, then programs run with the
# option off and on in child processes of the test (tests/jit_block_jumps.cpp).
# It uses Dynarmic's internal headers, so it takes the include path and the
# libraries Dynarmic keeps private: its src directory, Boost, fmt and mcl.
add_executable(axrb-jit-block-jumps-test tests/jit_block_jumps.cpp)
target_include_directories(axrb-jit-block-jumps-test PRIVATE "${DYNARMIC_SOURCE}/src" "${Boost_INCLUDE_DIR}")
target_compile_definitions(axrb-jit-block-jumps-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-jit-block-jumps-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-block-jumps-test PRIVATE dynarmic fmt::fmt merry::mcl)
# Once as AXRB Direct runs (no cycle counting) and once with it. The test sets
# AXRB_DIRECT_BLOCK_JUMPS for its children itself; neither that variable nor
# JUMPS_CYCLES (read as set or not set) may come from the caller's environment.
add_test(NAME jit-block-jumps COMMAND axrb-jit-block-jumps-test)
add_test(NAME jit-block-jumps-cycles COMMAND axrb-jit-block-jumps-test)
set_tests_properties(jit-block-jumps jit-block-jumps-cycles PROPERTIES TIMEOUT 600
  PASS_REGULAR_EXPRESSION "JIT_BLOCK_JUMPS_PASS")
set_tests_properties(jit-block-jumps PROPERTIES
  ENVIRONMENT_MODIFICATION "AXRB_DIRECT_BLOCK_JUMPS=unset:;JUMPS_CYCLES=unset:")
set_tests_properties(jit-block-jumps-cycles PROPERTIES
  ENVIRONMENT_MODIFICATION "AXRB_DIRECT_BLOCK_JUMPS=unset:;JUMPS_CYCLES=set:1")
# The decoder's table, built with copies and by reference (tests/jit_decoder.cpp).
add_executable(axrb-jit-decoder-test tests/jit_decoder.cpp)
target_include_directories(axrb-jit-decoder-test PRIVATE "${DYNARMIC_SOURCE}/src" "${Boost_INCLUDE_DIR}")
target_compile_definitions(axrb-jit-decoder-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(axrb-jit-decoder-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-decoder-test PRIVATE dynarmic fmt::fmt merry::mcl)
add_test(NAME jit-decoder COMMAND axrb-jit-decoder-test)
set_tests_properties(jit-decoder PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "JIT_DECODER_PASS")
# The translator's calls of the memory callbacks for accesses that fault, made
# when a block needs them (tests/jit_fallbacks.cpp).
add_executable(axrb-jit-fallbacks-test tests/jit_fallbacks.cpp)
target_compile_definitions(axrb-jit-fallbacks-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(axrb-jit-fallbacks-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-fallbacks-test PRIVATE dynarmic)
add_test(NAME jit-fallbacks COMMAND axrb-jit-fallbacks-test)
set_tests_properties(jit-fallbacks PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "JIT_FALLBACKS_PASS")
# The file translated code is kept in, damaged in every way (src/code_store_file.h).
add_executable(axrb-code-store-file-test tests/code_store_file.cpp)
target_include_directories(axrb-code-store-file-test PRIVATE src)
target_compile_definitions(axrb-code-store-file-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-code-store-file-test PRIVATE /W3 /utf-8)
add_test(NAME code-store-file COMMAND axrb-code-store-file-test)
set_tests_properties(code-store-file PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "CODE_STORE_FILE_PASS")
# A new thread that goes on with an ended thread's translator (src/jit_recycle.h),
# against the same thread with a new one: `jitfuzz recycle`.
add_executable(axrb-jit-recycle-test tests/jitfuzz/jitfuzz.cpp)
target_compile_definitions(axrb-jit-recycle-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
  JITFUZZ_HAS_TBI_OPTION JITFUZZ_HAS_CALL_STACK JITFUZZ_HAS_DEAD_FLAGS JITFUZZ_HAS_ATOMIC_LOOPS
  JITFUZZ_HAS_FALLBACKS_ON_DEMAND JITFUZZ_HAS_SIDE_EXITS JITFUZZ_HAS_SITE_DISPATCH JITFUZZ_HAS_LSE)
target_compile_options(axrb-jit-recycle-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-recycle-test PRIVATE dynarmic)
add_test(NAME jit-recycle COMMAND axrb-jit-recycle-test recycle 3000 1)
set_tests_properties(jit-recycle PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "RECYCLE_PASS")
# Rounding, narrowing and estimate instructions (inline_slow_forms,
# AXRB_DIRECT_INLINE_FORMS) against a model of them (tests/jit_forms.cpp).
add_executable(axrb-jit-forms-test tests/jit_forms.cpp)
target_compile_definitions(axrb-jit-forms-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-jit-forms-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-forms-test PRIVATE dynarmic)
add_test(NAME jit-forms COMMAND axrb-jit-forms-test)
set_tests_properties(jit-forms PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "JIT_FORMS_PASS")
# LD2 to LD4 and ST2 to ST4 around pages that cannot be accessed, with whole
# vectors (whole_structure_accesses, AXRB_DIRECT_STRUCTURES) and element by
# element, against a model of them (tests/jit_structures.cpp).
add_executable(axrb-jit-structures-test tests/jit_structures.cpp)
target_compile_definitions(axrb-jit-structures-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-jit-structures-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-structures-test PRIVATE dynarmic)
add_test(NAME jit-structures COMMAND axrb-jit-structures-test)
set_tests_properties(jit-structures PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "JIT_STRUCTURES_PASS")
# Saturating instructions that Dynarmic did not translate
# (all_saturating_instructions) against a model of them (tests/jit_saturating.cpp).
add_executable(axrb-jit-saturating-test tests/jit_saturating.cpp)
target_compile_definitions(axrb-jit-saturating-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-jit-saturating-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-saturating-test PRIVATE dynarmic)
add_test(NAME jit-saturating COMMAND axrb-jit-saturating-test)
set_tests_properties(jit-saturating PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "JIT_SATURATING_PASS")
# The sampling profiler's units, cadence, block cache and guest address mapping.
add_executable(axrb-profiler-support-test tests/profiler_support.cpp)
target_include_directories(axrb-profiler-support-test PRIVATE src)
add_test(NAME profiler-support COMMAND axrb-profiler-support-test)
# Loads whose result nobody uses, such as null checks (keep_unused_loads), in
# the translator alone (tests/jit_unused_loads.cpp).
add_executable(axrb-jit-unused-loads-test tests/jit_unused_loads.cpp)
target_compile_definitions(axrb-jit-unused-loads-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-jit-unused-loads-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-jit-unused-loads-test PRIVATE dynarmic)
add_test(NAME jit-unused-loads COMMAND axrb-jit-unused-loads-test)
set_tests_properties(jit-unused-loads PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "UNUSED_LOADS_PASS")
# The cache of an APK's extracted arm64 libraries, against APKs the test makes.
add_executable(axrb-native-libs-test tests/hle/native_libs_test.cpp src/hle/native_libs.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-native-libs-test PRIVATE src)
target_compile_definitions(axrb-native-libs-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-native-libs-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-native-libs-test PRIVATE arun_package bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME native-libs COMMAND axrb-native-libs-test)
# How assets are read out of an APK, against APKs the test makes.
add_executable(axrb-asset-stream-test tests/hle/asset_stream_test.cpp src/hle/asset_stream.cpp)
target_include_directories(axrb-asset-stream-test PRIVATE src)
target_compile_definitions(axrb-asset-stream-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-asset-stream-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-asset-stream-test PRIVATE arun_package axrb_zlib)
add_test(NAME asset-stream COMMAND axrb-asset-stream-test)
# What src/platform promises of the host's operating system, the same everywhere,
# and the guest paths on top of it.
add_executable(axrb-platform-test tests/hle/platform_test.cpp src/log.cpp src/vfs.cpp ${AXRB_PLATFORM_SOURCES} src/platform/dir_watch_windows.cpp)
target_include_directories(axrb-platform-test PRIVATE src)
target_compile_definitions(axrb-platform-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-platform-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-platform-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME platform COMMAND axrb-platform-test)
# Which translations of an app's generated code are discarded (src/code_areas.h).
add_executable(axrb-code-areas-test tests/hle/code_areas_test.cpp src/code_areas.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-code-areas-test PRIVATE src)
target_compile_definitions(axrb-code-areas-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-code-areas-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-code-areas-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME code-areas COMMAND axrb-code-areas-test)
# Shared mappings of files (src/memory.cpp) against a model of Linux's.
add_executable(axrb-shared-files-test tests/hle/shared_files_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-shared-files-test PRIVATE src)
target_compile_definitions(axrb-shared-files-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-shared-files-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-shared-files-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME shared-files COMMAND axrb-shared-files-test)
set_tests_properties(shared-files PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "SHARED_FILES_PASS")
# The guest's mappings (src/memory.cpp) against a model page by page.
add_executable(axrb-address-space-test tests/hle/address_space_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-address-space-test PRIVATE src)
target_compile_definitions(axrb-address-space-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-address-space-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-address-space-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME address-space COMMAND axrb-address-space-test)
set_tests_properties(address-space PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "ADDRESS_SPACE_PASS")
# mremap and madvise (src/memory.cpp) against a model of Linux's.
add_executable(axrb-remap-test tests/hle/remap_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-remap-test PRIVATE src)
target_compile_definitions(axrb-remap-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-remap-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-remap-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME remap COMMAND axrb-remap-test)
set_tests_properties(remap PROPERTIES TIMEOUT 60 PASS_REGULAR_EXPRESSION "REMAP_PASS")

add_executable(axrb-first-touch-test tests/hle/first_touch_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-first-touch-test PRIVATE src)
target_compile_definitions(axrb-first-touch-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-first-touch-test PRIVATE /W3 /utf-8 /EHa)
target_link_libraries(axrb-first-touch-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME first-touch COMMAND axrb-first-touch-test)
set_tests_properties(first-touch PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "FIRST_TOUCH_PASS")
# What android.graphics draws (vm/framework-host/src/render.h), pixel by pixel.
add_executable(axrb-canvas-test tests/canvas/canvas_test.cpp vm/framework-host/src/render.cc)
target_include_directories(axrb-canvas-test PRIVATE vm/framework-host/src)
target_compile_definitions(axrb-canvas-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-canvas-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-canvas-test PRIVATE user32 gdi32 ole32 windowscodecs d2d1 dwrite)
add_test(NAME canvas COMMAND axrb-canvas-test)
add_test(NAME canvas-one-lock COMMAND axrb-canvas-test --one-lock)
add_test(NAME canvas-late-free COMMAND axrb-canvas-test --late-free)
add_test(NAME canvas-exit-busy COMMAND axrb-canvas-test --exit-busy)
set_tests_properties(canvas canvas-one-lock PROPERTIES RESOURCE_LOCK canvas_files)
# The picture of an app's views when only what differs is drawn (src/hle/ui_frame.h).
add_executable(axrb-ui-frame-test tests/ui_frame_test.cpp src/hle/ui_frame.cpp vm/framework-host/src/render.cc)
target_include_directories(axrb-ui-frame-test PRIVATE vm/framework-host/src)
target_compile_definitions(axrb-ui-frame-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-ui-frame-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-ui-frame-test PRIVATE user32 gdi32 ole32 windowscodecs d2d1 dwrite)
add_test(NAME ui-frame COMMAND axrb-ui-frame-test)
# The arguments of an arm64 IFUNC resolver (src/hle/ifunc_arg.h).
add_executable(axrb-ifunc-arg-test tests/hle/ifunc_arg_test.cpp)
target_include_directories(axrb-ifunc-arg-test PRIVATE src)
add_test(NAME ifunc-arg COMMAND axrb-ifunc-arg-test)
# Which buffers of OpenGL ES apps count as written anew for every batch (src/hle/gles_streams.h).
add_executable(axrb-gles-streams-test tests/hle/gles_streams_test.cpp)
target_include_directories(axrb-gles-streams-test PRIVATE src)
add_test(NAME gles-streams COMMAND axrb-gles-streams-test)
# dlopen, dlsym, dlclose and dlerror over a fake loader (src/hle/dl_api.h): the
# handle of dlopen(NULL), the pseudo handles and what dlerror reports.
add_executable(axrb-dl-api-test tests/hle/dl_api_test.cpp)
target_include_directories(axrb-dl-api-test PRIVATE src)
add_test(NAME dl-api COMMAND axrb-dl-api-test)
# Scattered reads of databases from a mapping (src/hle/sqlite_mapping.h), with
# the system's SQLite and disk errors made by the test.
add_executable(axrb-sqlite-mapping-test tests/hle/sqlite_mapping_test.cpp src/hle/sqlite_mapping.cpp)
target_include_directories(axrb-sqlite-mapping-test PRIVATE src)
target_compile_definitions(axrb-sqlite-mapping-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(axrb-sqlite-mapping-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-sqlite-mapping-test PRIVATE winsqlite3 psapi)
add_test(NAME sqlite-mapping COMMAND axrb-sqlite-mapping-test)

# The opt-in advertisement of the LSE atomics (src/hle/lse_advertise.h) and the
# fallback interpreter's side of it, with the CPU stubbed by the test.
add_executable(axrb-lse-advertise-test tests/hle/lse_advertise_test.cpp src/fallback.cpp ${AXRB_PLATFORM_SOURCES})
target_include_directories(axrb-lse-advertise-test PRIVATE src)
target_compile_definitions(axrb-lse-advertise-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb-lse-advertise-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-lse-advertise-test PRIVATE bcrypt psapi iphlpapi ws2_32 advapi32 synchronization onecore)
add_test(NAME lse-advertise COMMAND axrb-lse-advertise-test)
# What ANGLE keeps of the driver's pipeline data (src/hle/pipeline_data.h), over a
# fake driver.
add_executable(axrb-pipeline-data-test tests/hle/pipeline_data_test.cpp)
target_include_directories(axrb-pipeline-data-test PRIVATE src "${CMAKE_BINARY_DIR}/vulkan-headers")
add_test(NAME pipeline-data COMMAND axrb-pipeline-data-test)

# Which device, modules, display and audio an app gets (src/hle/container_plan.h):
# the declarative half of the HLE runtime, without guest or JVM, shared with
# the container tool and the tests. Modules are optional parts of the runtime;
# AXRB_HLE_XR=OFF leaves the XR one (Quest, OpenXR, Meta's SDKs) out.
option(AXRB_HLE_XR "The HLE runtime's XR module (OpenXR, Meta Quest)" ON)
add_library(axrb-container-core STATIC ${AXRB_CONTAINER_CORE_SOURCES})
if(AXRB_HLE_XR)
  target_sources(axrb-container-core PRIVATE src/hle/xr/xr_module.cpp)
  target_compile_definitions(axrb-container-core PUBLIC AXRB_HLE_XR=1)
  list(APPEND AXRB_XR_SOURCES src/hle/xr/gles_share_vulkan.cpp)
  # Its own OpenXR runtime for RinCast (AXRB_XR_BACKEND=rincast).
  include(src/hle/xr/rincast/sources.cmake)
  list(APPEND AXRB_XR_SOURCES ${AXRB_RINCAST_SOURCES})
  add_subdirectory(tests/rincast)
else()
  set(AXRB_XR_SOURCES)
endif()
target_include_directories(axrb-container-core PUBLIC src)
target_compile_definitions(axrb-container-core PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-container-core PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-container-core PUBLIC arun_manifest arun_resources arun_package)
# connect(2) with AF_UNSPEC (tests/hle/udp_disconnect_test.cpp).
set(_udp_disconnect_so "${CMAKE_BINARY_DIR}/tests/libaxrb_udp_disconnect_test.so")
add_custom_command(OUTPUT "${_udp_disconnect_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_udp_disconnect_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/udp_disconnect_test.cpp" -o "${_udp_disconnect_so}"
  DEPENDS tests/hle/udp_disconnect_test.cpp VERBATIM)
add_custom_target(axrb-udp-disconnect-test ALL DEPENDS "${_udp_disconnect_so}")
add_dependencies(axrb-udp-disconnect-test axrb-direct)
add_test(NAME udp-disconnect COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/udp-disconnect-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_udp_disconnect_so}" --hle-entry axrb_udp_disconnect_test)
set_tests_properties(udp-disconnect PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "udp disconnect test: 0 failure")

# The command line for people and the launcher: install, run, stop (container_tool.cpp).
add_executable(axrb-container src/hle/container_tool.cpp src/hle/container_host_windows.cpp)
target_compile_definitions(axrb-container PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-container PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-container PRIVATE axrb-container-core)
add_executable(axrb-container-core-test tests/hle/container_core_test.cpp)
target_compile_options(axrb-container-core-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-container-core-test PRIVATE axrb-container-core)
add_test(NAME container-core COMMAND axrb-container-core-test)

# getaddrinfo(3), every combination of hints (tests/hle/address_info_test.cpp).
set(_address_info_so "${CMAKE_BINARY_DIR}/tests/libaxrb_address_info_test.so")
add_custom_command(OUTPUT "${_address_info_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_address_info_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/address_info_test.cpp" -o "${_address_info_so}"
  DEPENDS tests/hle/address_info_test.cpp VERBATIM)
add_custom_target(axrb-address-info-test ALL DEPENDS "${_address_info_so}")
add_dependencies(axrb-address-info-test axrb-direct)
add_test(NAME address-info COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/address-info-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_address_info_so}" --hle-entry axrb_address_info_test)
set_tests_properties(address-info PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "address info test: 0 failure")

add_executable(axrb-direct
  src/main.cpp
  src/axrb-direct.manifest
  ${AXRB_HLE_SOURCES}
  ${AXRB_XR_SOURCES}
  ${AXRB_PLATFORM_SOURCES}
  src/platform/dir_watch_windows.cpp
  src/audio_windows.cpp
  src/crash.cpp
  src/profiler.cpp
  src/hle/angle_vulkan.cpp
  src/hle/display_windows.cpp
  src/hle/java_selectors_windows.cpp
  src/hle/java_sockets_windows.cpp
  src/hle/question.cpp
  src/hle/sqlite_mapping.cpp
  src/hle/native_entry.asm
  src/hle/video_layer_windows.cpp
  src/hle/video_texture_windows.cpp
  # The ART mode's.
  src/exec.cpp
  src/app.cpp
  src/jni.cpp
  src/java_vfs.cpp
  src/natives.cpp
  src/ndk_android.cpp
  src/media.cpp
  src/media_codec.cpp
  src/window.cpp
)
target_include_directories(axrb-direct PRIVATE src "${CMAKE_BINARY_DIR}/vulkan-headers" "${AXRB_ROOT}/protocol")
set_source_files_properties(src/hle/native_entry.asm PROPERTIES LANGUAGE ASM_MASM)
# IPv6 sockets and IPv4 clients (tests/hle/dual_stack_test.cpp).
set(_dual_stack_so "${CMAKE_BINARY_DIR}/tests/libaxrb_dual_stack_test.so")
add_custom_command(OUTPUT "${_dual_stack_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_dual_stack_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/dual_stack_test.cpp" -o "${_dual_stack_so}"
  DEPENDS tests/hle/dual_stack_test.cpp VERBATIM)
add_custom_target(axrb-dual-stack-test ALL DEPENDS "${_dual_stack_so}")
add_dependencies(axrb-dual-stack-test axrb-direct)
add_test(NAME dual-stack COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/dual-stack-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_dual_stack_so}" --hle-entry axrb_dual_stack_test)
set_tests_properties(dual-stack PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "dual stack test: 0 failure")

# The addresses of sockets (tests/hle/socket_address_test.cpp).
set(_socket_address_so "${CMAKE_BINARY_DIR}/tests/libaxrb_socket_address_test.so")
add_custom_command(OUTPUT "${_socket_address_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_socket_address_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/socket_address_test.cpp" -o "${_socket_address_so}"
  DEPENDS tests/hle/socket_address_test.cpp VERBATIM)
add_custom_target(axrb-socket-address-test ALL DEPENDS "${_socket_address_so}")
add_dependencies(axrb-socket-address-test axrb-direct)
add_test(NAME socket-address COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/socket-address-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_socket_address_so}" --hle-entry axrb_socket_address_test)
set_tests_properties(socket-address PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "socket address test: 0 failure")

# Direct2D drawing (render.h), shared with the managed framework host.
target_include_directories(axrb-direct PRIVATE vm/framework-host/src)
if(AXRB_HLE_XR)
  # OpenXR headers for the XR module's libopenxr_loader.so (third_party/openxr-headers, 1.1.60).
  target_include_directories(axrb-direct PRIVATE "${AXRB_ROOT}/third_party/openxr-headers/include")
  target_link_libraries(axrb-direct PRIVATE ${AXRB_RINCAST_LIBRARIES})
  # The Khronos loader it calls the PC's OpenXR runtime through.
  set(AXRB_OPENXR_LOADER_DLL "${AXRB_ROOT}/build/host/bin/Release/openxr_loader.dll" CACHE FILEPATH "Windows openxr_loader.dll")
  if(EXISTS "${AXRB_OPENXR_LOADER_DLL}")
    add_custom_command(TARGET axrb-direct POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AXRB_OPENXR_LOADER_DLL}" "$<TARGET_FILE_DIR:axrb-direct>/openxr_loader.dll")
  endif()
endif()
# What the peer gets after close(2) (tests/hle/socket_close_test.cpp).
set(_socket_close_so "${CMAKE_BINARY_DIR}/tests/libaxrb_socket_close_test.so")
add_custom_command(OUTPUT "${_socket_close_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_socket_close_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/socket_close_test.cpp" -o "${_socket_close_so}"
  DEPENDS tests/hle/socket_close_test.cpp VERBATIM)
add_custom_target(axrb-socket-close-test ALL DEPENDS "${_socket_close_so}")
add_dependencies(axrb-socket-close-test axrb-direct)
add_test(NAME socket-close COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/socket-close-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_socket_close_so}" --hle-entry axrb_socket_close_test)
set_tests_properties(socket-close PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "socket close test: 0 failure")

# Writing when the other side is gone (tests/hle/closed_peer_test.cpp).
set(_closed_peer_so "${CMAKE_BINARY_DIR}/tests/libaxrb_closed_peer_test.so")
add_custom_command(OUTPUT "${_closed_peer_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_closed_peer_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/closed_peer_test.cpp" -o "${_closed_peer_so}"
  DEPENDS tests/hle/closed_peer_test.cpp VERBATIM)
add_custom_target(axrb-closed-peer-test ALL DEPENDS "${_closed_peer_so}")
add_dependencies(axrb-closed-peer-test axrb-direct)
add_test(NAME closed-peer COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/closed-peer-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_closed_peer_so}" --hle-entry axrb_closed_peer_test)
set_tests_properties(closed-peer PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "closed peer test: 0 failure")

# JNI headers of the JDK the HLE runtime embeds (headers only; jvm.dll is loaded at run time).
set(AXRB_JDK "$ENV{AXRB_JDK}" CACHE PATH "JDK 21 for the HLE runtime's JNI headers")
if(NOT AXRB_JDK)
  file(GLOB _jdks "C:/Program Files/Java/jdk-21*" "C:/Program Files/Eclipse Adoptium/jdk-21*")
  list(GET _jdks 0 AXRB_JDK)
endif()
target_include_directories(axrb-direct BEFORE PRIVATE "${AXRB_JDK}/include" "${AXRB_JDK}/include/win32")
# The JDK's sockets with the runtime's natives (tests/hle/JavaSocketsTest.java).
add_library(axrb-java-sockets-test MODULE tests/hle/java_sockets_test.cpp src/hle/java_sockets_windows.cpp src/hle/java_selectors_windows.cpp)
target_include_directories(axrb-java-sockets-test PRIVATE "${AXRB_JDK}/include" "${AXRB_JDK}/include/win32" src)
target_compile_definitions(axrb-java-sockets-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(axrb-java-sockets-test PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(axrb-java-sockets-test PRIVATE ws2_32)
add_test(NAME java-sockets COMMAND "${AXRB_JDK}/bin/java" -Xlog:jni+resolve=off
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/JavaSocketsTest.java" $<TARGET_FILE:axrb-java-sockets-test>)
set_tests_properties(java-sockets PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "java sockets test: 0 failure")
add_test(NAME java-selector COMMAND "${AXRB_JDK}/bin/java" -Xlog:jni+resolve=off
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/JavaSelectorTest.java" $<TARGET_FILE:axrb-java-sockets-test>)
set_tests_properties(java-selector PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "java selector test: 0 failure")
# The emulator layer's texture transcoding (runtime/vulkan/texture), built for the
# host with Android header shims. bc7e links the prebuilt Windows objects ISPC
# makes from bc7e.ispc (scripts/build/build_bc7e.py), so no ISPC is needed here.
set_source_files_properties(src/vk_texture.cpp PROPERTIES INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_LIST_DIR}/src/compat;${AXRB_ROOT}/runtime/vulkan")
set(_bc7e_dir "${AXRB_ROOT}/runtime/vulkan/texture/bc7e/win64")
target_sources(axrb-direct PRIVATE "${_bc7e_dir}/bc7e.obj" "${_bc7e_dir}/bc7e_sse4.obj" "${_bc7e_dir}/bc7e_avx2.obj")
target_compile_definitions(axrb-direct PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(axrb-direct PRIVATE /W3 /utf-8 /EHa /Zi /MP)
target_link_options(axrb-direct PRIVATE /DEBUG /OPT:REF /OPT:ICF /STACK:16777216)
target_link_libraries(axrb-direct PRIVATE axrb-container-core arun_framework_host arun_managed arun_resources arun_manifest arun_package arun_vfs arun_diagnostics dynarmic axrb-digitalis mimalloc-static axrb_zlib iphlpapi ws2_32 bcrypt ntdll synchronization winmm dbghelp onecore psapi shell32 ole32 mfplat mfreadwrite mfuuid shlwapi)
add_dependencies(axrb-direct axrb_guest)

# Threads that start and end while a library is loaded, and constructors that wait
# for them (tests/hle/loader_threads_test.cpp).
set(_loader_threads_so "${CMAKE_BINARY_DIR}/tests/libaxrb_loader_threads_test.so")
add_custom_command(OUTPUT "${_loader_threads_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_loader_threads_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/loader_threads_test.cpp"
    -o "${_loader_threads_so}"
  DEPENDS tests/hle/loader_threads_test.cpp VERBATIM)
add_custom_target(axrb-loader-threads-test ALL DEPENDS "${_loader_threads_so}")
add_dependencies(axrb-loader-threads-test axrb-direct)
add_test(NAME loader-threads COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/loader-threads-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_loader_threads_so}" --hle-entry axrb_loader_threads_test)
set_tests_properties(loader-threads PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "loader threads test: 0 failure")

if(AXRB_BUILD_LEGACY_BOOT)
  add_dependencies(axrb-direct arun_boot_dex)
endif()

# connect(2) to the same PC, generated cases (tests/hle/local_connect_test.cpp).
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set(_local_connect_so "${CMAKE_BINARY_DIR}/tests/libaxrb_local_connect_test.so")
add_custom_command(OUTPUT "${_local_connect_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_local_connect_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/local_connect_test.cpp" -o "${_local_connect_so}"
  DEPENDS tests/hle/local_connect_test.cpp VERBATIM)
add_custom_target(axrb-local-connect-test ALL DEPENDS "${_local_connect_so}")
add_dependencies(axrb-local-connect-test axrb-direct)
add_test(NAME local-connect COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/local-connect-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_local_connect_so}" --hle-entry axrb_local_connect_test)
set_tests_properties(local-connect PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "local connect test: 0 failure")

# Threads that come and go while code changes: a new one goes on with an ended
# one's translator (tests/hle/thread_reuse_test.cpp). With eight kept, with one
# (a thread then gets the last one, whatever it ran), and with none.
set(_thread_reuse_so "${CMAKE_BINARY_DIR}/tests/libaxrb_thread_reuse_test.so")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_custom_command(OUTPUT "${_thread_reuse_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_thread_reuse_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/thread_reuse_test.cpp"
    -o "${_thread_reuse_so}"
  DEPENDS tests/hle/thread_reuse_test.cpp VERBATIM)
add_custom_target(axrb-thread-reuse-test ALL DEPENDS "${_thread_reuse_so}")
add_dependencies(axrb-thread-reuse-test axrb-direct)
foreach(_kept 8 1 0)
  set(_name thread-reuse)
  set(_took_over "new threads take over the translators.*")
  if(_kept EQUAL 1)
    set(_name thread-reuse-1)
  elseif(_kept EQUAL 0)
    set(_name thread-reuse-off)
    set(_took_over "")
  endif()
  add_test(NAME ${_name} COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/${_name}-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_thread_reuse_so}" --hle-entry axrb_thread_reuse_test)
  set_tests_properties(${_name} PROPERTIES TIMEOUT 300 ENVIRONMENT "AXRB_DIRECT_KEEP_TRANSLATORS=${_kept}"
    PASS_REGULAR_EXPRESSION "${_took_over}thread reuse test: 0 failure")
endforeach()

# syscall(2) from guest code in the HLE runtime, under each translator: which
# calls stay in translated code and which go to the run loop, futex wakes
# against waits, and signals around both (tests/hle/syscall_gate_test.cpp, an
# arm64 library the runtime loads with the libc companion, as games run).
set(_syscall_gate_so "${CMAKE_BINARY_DIR}/tests/libaxrb_syscall_gate_test.so")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_custom_command(OUTPUT "${_syscall_gate_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_syscall_gate_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/syscall_gate_test.cpp"
    -o "${_syscall_gate_so}"
  DEPENDS tests/hle/syscall_gate_test.cpp VERBATIM)
add_custom_target(axrb-syscall-gate-test ALL DEPENDS "${_syscall_gate_so}")
add_dependencies(axrb-syscall-gate-test axrb-direct)
foreach(_translator dynarmic digitalis)
  set(_name syscall-gate)
  if(NOT _translator STREQUAL "dynarmic")
    set(_name syscall-gate-${_translator})
  endif()
  add_test(NAME ${_name} COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/${_name}-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_syscall_gate_so}" --hle-entry axrb_syscall_gate_test)
  set_tests_properties(${_name} PROPERTIES TIMEOUT 300 ENVIRONMENT "AXRB_DIRECT_TRANSLATOR=${_translator}"
    PASS_REGULAR_EXPRESSION "syscall gate test: 0 failure")
  # An app that crashes, with a crash handler of its own: it ends with a report
  # (exit code 139), and the 5,000 faults it repaired before are not all in the log.
  string(REPLACE syscall-gate crash-handler _name ${_name})
  add_test(NAME ${_name} COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/${_name}-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_syscall_gate_so}" --hle-entry axrb_crash_handler_test)
  set_tests_properties(${_name} PROPERTIES TIMEOUT 60 ENVIRONMENT "AXRB_DIRECT_TRANSLATOR=${_translator}"
    PASS_REGULAR_EXPRESSION "fatal signal 11" FAIL_REGULAR_EXPRESSION "FAIL;addr 12ee0,")
  # abort() with a SIGABRT handler of the app's own, which returns or calls abort() again.
  foreach(_way returns again)
    string(REPLACE crash-handler abort-handler-${_way} _abort ${_name})
    add_test(NAME ${_abort} COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/${_abort}-data"
      --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
      --hle "${_syscall_gate_so}" --hle-entry axrb_abort_test ${_way})
    set_tests_properties(${_abort} PROPERTIES TIMEOUT 60 ENVIRONMENT "AXRB_DIRECT_TRANSLATOR=${_translator}"
      PASS_REGULAR_EXPRESSION "abort handler ran, 1 time.s., 0 failure" FAIL_REGULAR_EXPRESSION "FAIL")
  endforeach()
endforeach()

# Local sockets of every type (tests/hle/local_message_test.cpp).
set(_local_message_so "${CMAKE_BINARY_DIR}/tests/libaxrb_local_message_test.so")
add_custom_command(OUTPUT "${_local_message_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_local_message_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/local_message_test.cpp" -o "${_local_message_so}"
  DEPENDS tests/hle/local_message_test.cpp VERBATIM)
add_custom_target(axrb-local-message-test ALL DEPENDS "${_local_message_so}")
add_dependencies(axrb-local-message-test axrb-direct)
add_test(NAME local-message COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/local-message-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_local_message_so}" --hle-entry axrb_local_message_test)
set_tests_properties(local-message PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "local message test: 0 failure")

# Descriptors sent through them (tests/hle/descriptor_passing_test.cpp).
set(_descriptor_passing_so "${CMAKE_BINARY_DIR}/tests/libaxrb_descriptor_passing_test.so")
add_custom_command(OUTPUT "${_descriptor_passing_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_descriptor_passing_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/descriptor_passing_test.cpp" -o "${_descriptor_passing_so}"
  DEPENDS tests/hle/descriptor_passing_test.cpp VERBATIM)
add_custom_target(axrb-descriptor-passing-test ALL DEPENDS "${_descriptor_passing_so}")
add_dependencies(axrb-descriptor-passing-test axrb-direct)
add_test(NAME descriptor-passing COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/descriptor-passing-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_descriptor_passing_so}" --hle-entry axrb_descriptor_passing_test)
set_tests_properties(descriptor-passing PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "descriptor passing test: 0 failure")

# shutdown(2) and the threads that wait on the socket (tests/hle/socket_shutdown_test.cpp),
# and the shutdown of the ART-based mode, which wakes nobody.
set(_socket_shutdown_so "${CMAKE_BINARY_DIR}/tests/libaxrb_socket_shutdown_test.so")
add_custom_command(OUTPUT "${_socket_shutdown_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_socket_shutdown_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/socket_shutdown_test.cpp" -o "${_socket_shutdown_so}"
  DEPENDS tests/hle/socket_shutdown_test.cpp VERBATIM)
add_custom_target(axrb-socket-shutdown-test ALL DEPENDS "${_socket_shutdown_so}")
add_dependencies(axrb-socket-shutdown-test axrb-direct)
foreach(_name socket-shutdown socket-shutdown-host)
  set(_arguments)
  if(_name STREQUAL "socket-shutdown-host")
    set(_arguments -- host)
  endif()
  add_test(NAME ${_name} COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/${_name}-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_socket_shutdown_so}" --hle-entry axrb_socket_shutdown_test ${_arguments})
  set_tests_properties(${_name} PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "socket shutdown test: 0 failure")
endforeach()
set_tests_properties(socket-shutdown-host PROPERTIES ENVIRONMENT "AXRB_DIRECT_LINUX_SHUTDOWN=0")

# Translated code kept between starts (src/code_store.h): one guest program
# (tests/hle/code_store_test.cpp) started again and again, with blocks from the
# file, killed while it is written, with damaged files and so on.
set(_code_store_so "${CMAKE_BINARY_DIR}/tests/libaxrb_code_store_test.so")
add_custom_command(OUTPUT "${_code_store_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_code_store_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/code_store_test.cpp"
    -o "${_code_store_so}"
  DEPENDS tests/hle/code_store_test.cpp VERBATIM)
add_custom_target(axrb-code-store-test ALL DEPENDS "${_code_store_so}")
add_dependencies(axrb-code-store-test axrb-direct)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME code-store COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/test_code_store.py"
  --program "$<TARGET_FILE:axrb-direct>" --companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --library "${_code_store_so}" --work "${CMAKE_BINARY_DIR}/tests/code-store-data")
set_tests_properties(code-store PROPERTIES TIMEOUT 600 PASS_REGULAR_EXPRESSION "CODE_STORE_PASS")

# LD2 to LD4 and ST2 to ST4 that fault, with the guest's SIGSEGV handler
# (tests/hle/structure_faults_test.cpp): in whole vectors and by element.
set(_structure_faults_so "${CMAKE_BINARY_DIR}/tests/libaxrb_structure_faults_test.so")
add_custom_command(OUTPUT "${_structure_faults_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_structure_faults_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/structure_faults_test.cpp"
    -o "${_structure_faults_so}"
  DEPENDS tests/hle/structure_faults_test.cpp VERBATIM)
add_custom_target(axrb-structure-faults-test ALL DEPENDS "${_structure_faults_so}")
add_dependencies(axrb-structure-faults-test axrb-direct)
foreach(_structures 1 0)
  set(_name structure-faults)
  if(NOT _structures)
    set(_name structure-faults-elements)
  endif()
  add_test(NAME ${_name} COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/${_name}-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_structure_faults_so}" --hle-entry axrb_structure_faults_test)
  set_tests_properties(${_name} PROPERTIES TIMEOUT 300
    ENVIRONMENT "AXRB_DIRECT_TRANSLATOR=dynarmic;AXRB_DIRECT_STRUCTURES=${_structures}"
    PASS_REGULAR_EXPRESSION "STRUCTURE_FAULTS_PASS")
endforeach()

# The same instructions in guest code of the HLE runtime (tests/jit_saturating.cpp).
set(_saturating_so "${CMAKE_BINARY_DIR}/tests/libaxrb_saturating_instructions_test.so")
add_custom_command(OUTPUT "${_saturating_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -DJIT_SATURATING_NATIVE -Wl,-soname,libaxrb_saturating_instructions_test.so
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/jit_saturating.cpp" -o "${_saturating_so}"
  DEPENDS tests/jit_saturating.cpp VERBATIM)
add_custom_target(axrb-saturating-instructions-test ALL DEPENDS "${_saturating_so}")
add_dependencies(axrb-saturating-instructions-test axrb-direct)
add_test(NAME saturating-instructions COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/saturating-instructions-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_saturating_so}" --hle-entry axrb_saturating_instructions_test)
set_tests_properties(saturating-instructions PROPERTIES TIMEOUT 300 ENVIRONMENT "AXRB_DIRECT_TRANSLATOR=dynarmic"
  PASS_REGULAR_EXPRESSION "JIT_SATURATING_PASS")

# Code the guest generates, changes and runs from several threads, against an
# interpreter (tests/hle/generated_code_test.cpp): with only what changed
# translated anew (src/code_areas.h), with everything, and with jit_warm on.
set(_generated_code_so "${CMAKE_BINARY_DIR}/tests/libaxrb_generated_code_test.so")
add_custom_command(OUTPUT "${_generated_code_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_generated_code_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/generated_code_test.cpp"
    -o "${_generated_code_so}"
  DEPENDS tests/hle/generated_code_test.cpp VERBATIM)
add_custom_target(axrb-generated-code-test ALL DEPENDS "${_generated_code_so}")
add_dependencies(axrb-generated-code-test axrb-direct)
foreach(_variant "generated-code=AXRB_DIRECT_CODE_AREAS=1" "generated-code-off=AXRB_DIRECT_CODE_AREAS=0" "generated-code-warm=AXRB_DIRECT_HLE_JIT_WARM=1")
  string(REGEX MATCH "^([^=]+)=(.*)$" _ "${_variant}")
  set(_name "${CMAKE_MATCH_1}")
  set(_environment "${CMAKE_MATCH_2}")
  add_test(NAME ${_name} COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/${_name}-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_generated_code_so}" --hle-entry axrb_generated_code_test)
  set_tests_properties(${_name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${_environment}"
    PASS_REGULAR_EXPRESSION "generated code test: 0 failure")
endforeach()

# Memory shared by several mappings of one file or memfd, and code written
# through one of them and run through another (tests/hle/shared_memory_test.cpp).
set(_shared_memory_so "${CMAKE_BINARY_DIR}/tests/libaxrb_shared_memory_test.so")
add_custom_command(OUTPUT "${_shared_memory_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_shared_memory_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/shared_memory_test.cpp"
    -landroid -o "${_shared_memory_so}"
  DEPENDS tests/hle/shared_memory_test.cpp VERBATIM)
add_custom_target(axrb-shared-memory-test ALL DEPENDS "${_shared_memory_so}")
add_dependencies(axrb-shared-memory-test axrb-direct)
add_test(NAME shared-memory COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/shared-memory-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_shared_memory_so}" --hle-entry axrb_shared_memory_test)
set_tests_properties(shared-memory PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "shared memory test: 0 failure")

# POLLRDHUP and POLLHUP (tests/hle/poll_hangup_test.cpp).
set(_poll_hangup_so "${CMAKE_BINARY_DIR}/tests/libaxrb_poll_hangup_test.so")
add_custom_command(OUTPUT "${_poll_hangup_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_poll_hangup_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/poll_hangup_test.cpp" -o "${_poll_hangup_so}"
  DEPENDS tests/hle/poll_hangup_test.cpp VERBATIM)
add_custom_target(axrb-poll-hangup-test ALL DEPENDS "${_poll_hangup_so}")
add_dependencies(axrb-poll-hangup-test axrb-direct)
add_test(NAME poll-hangup COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/poll-hangup-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_poll_hangup_so}" --hle-entry axrb_poll_hangup_test)
set_tests_properties(poll-hangup PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "poll hangup test: 0 failure")

# The rarely used functions of libc, libm, libz and libandroid, called from
# guest code (tests/hle/extra_libc_test.cpp).
set(_extra_libc_so "${CMAKE_BINARY_DIR}/tests/libaxrb_extra_libc_test.so")
add_custom_command(OUTPUT "${_extra_libc_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android35 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_extra_libc_test.so -Wl,--no-undefined "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/extra_libc_test.cpp"
    -landroid -lz -lm -o "${_extra_libc_so}"
  DEPENDS tests/hle/extra_libc_test.cpp VERBATIM)
add_custom_target(axrb-extra-libc-test ALL DEPENDS "${_extra_libc_so}")
add_dependencies(axrb-extra-libc-test axrb-direct)
add_test(NAME extra-libc COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/extra-libc-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_extra_libc_so}" --hle-entry axrb_extra_libc_test)
add_test(NAME extra-libc-pipe-deque COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/extra-libc-pipe-deque-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_extra_libc_so}" --hle-entry axrb_extra_libc_test)
set_tests_properties(extra-libc extra-libc-pipe-deque PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "extra libc test: 0 failure")
set_tests_properties(extra-libc PROPERTIES ENVIRONMENT "AXRB_DIRECT_THREAD_LIMIT=40")
set_tests_properties(extra-libc-pipe-deque PROPERTIES ENVIRONMENT "AXRB_DIRECT_PIPE_BLOCKS=0;AXRB_DIRECT_THREAD_LIMIT=40")

# Edge-triggered epoll, for every kind of descriptor (tests/hle/epoll_edge_test.cpp),
# and the epoll of the ART-based mode, which has none.
set(_epoll_edge_so "${CMAKE_BINARY_DIR}/tests/libaxrb_epoll_edge_test.so")
add_custom_command(OUTPUT "${_epoll_edge_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_epoll_edge_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/epoll_edge_test.cpp" -o "${_epoll_edge_so}"
  DEPENDS tests/hle/epoll_edge_test.cpp VERBATIM)
add_custom_target(axrb-epoll-edge-test ALL DEPENDS "${_epoll_edge_so}")
add_dependencies(axrb-epoll-edge-test axrb-direct)
add_test(NAME epoll-edge COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/epoll-edge-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_epoll_edge_so}" --hle-entry axrb_epoll_edge_test)
add_test(NAME epoll-level COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/epoll-level-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_epoll_edge_so}" --hle-entry axrb_epoll_edge_test -- level ignored)
set_tests_properties(epoll-edge epoll-level PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "epoll edge test: 0 failure"
  FAIL_REGULAR_EXPRESSION "(signals|events) are missing")
set_tests_properties(epoll-level PROPERTIES ENVIRONMENT "AXRB_DIRECT_LINUX_EPOLL=0")

# Random use of epoll against a model of Linux's (tests/hle/epoll_random_test.cpp),
# also with every signal of the host's sockets lost.
set(_epoll_random_so "${CMAKE_BINARY_DIR}/tests/libaxrb_epoll_random_test.so")
add_custom_command(OUTPUT "${_epoll_random_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_epoll_random_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/epoll_random_test.cpp" -o "${_epoll_random_so}"
  DEPENDS tests/hle/epoll_random_test.cpp VERBATIM)
add_custom_target(axrb-epoll-random-test ALL DEPENDS "${_epoll_random_so}")
add_dependencies(axrb-epoll-random-test axrb-direct)
add_test(NAME epoll-random COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/epoll-random-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_epoll_random_so}" --hle-entry axrb_epoll_random_test)
add_test(NAME epoll-random-lost COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/epoll-random-lost-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_epoll_random_so}" --hle-entry axrb_epoll_random_test -- 60 1 lost)
set_tests_properties(epoll-random PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "epoll random test: 0 failure"
  FAIL_REGULAR_EXPRESSION "(signals|events) are missing")
set_tests_properties(epoll-random-lost PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "signals are missing.*epoll random test: 0 failure"
  ENVIRONMENT "AXRB_TEST_LOSE_SOCKET_SIGNALS=1")

# The same loads in guest code of the HLE runtime, from a page nobody may read:
# the app's SIGSEGV handler has to run (tests/jit_unused_loads.cpp).
set(_unused_loads_so "${CMAKE_BINARY_DIR}/tests/libaxrb_unused_loads_test.so")
add_custom_command(OUTPUT "${_unused_loads_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -DJIT_UNUSED_LOADS_NATIVE -Wl,-soname,libaxrb_unused_loads_test.so
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/jit_unused_loads.cpp" -o "${_unused_loads_so}"
  DEPENDS tests/jit_unused_loads.cpp VERBATIM)
add_custom_target(axrb-unused-loads-test ALL DEPENDS "${_unused_loads_so}")
add_dependencies(axrb-unused-loads-test axrb-direct)
add_test(NAME unused-loads COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/unused-loads-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_unused_loads_so}" --hle-entry axrb_unused_loads_test)
set_tests_properties(unused-loads PROPERTIES TIMEOUT 120 ENVIRONMENT "AXRB_DIRECT_TRANSLATOR=dynarmic"
  PASS_REGULAR_EXPRESSION "UNUSED_LOADS_PASS")

# SO_RCVTIMEO and SO_SNDTIMEO (tests/hle/socket_timeout_test.cpp).
set(_socket_timeout_so "${CMAKE_BINARY_DIR}/tests/libaxrb_socket_timeout_test.so")
add_custom_command(OUTPUT "${_socket_timeout_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_socket_timeout_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/socket_timeout_test.cpp" -o "${_socket_timeout_so}"
  DEPENDS tests/hle/socket_timeout_test.cpp VERBATIM)
add_custom_target(axrb-socket-timeout-test ALL DEPENDS "${_socket_timeout_so}")
add_dependencies(axrb-socket-timeout-test axrb-direct)
add_test(NAME socket-timeout COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/socket-timeout-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_socket_timeout_so}" --hle-entry axrb_socket_timeout_test)
set_tests_properties(socket-timeout PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "socket timeout test: 0 failure")

# The scanf family against Android's own, both called from guest code
# (tests/hle/scanf_test.cpp).
set(_scanf_so "${CMAKE_BINARY_DIR}/tests/libaxrb_scanf_test.so")
set(_bionic_stdio "${CMAKE_BINARY_DIR}/guest-objects/libbionic_stdio.a")  # guest/CMakeLists.txt
add_custom_command(OUTPUT "${_scanf_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android35 -O2 -Wall -Werror -fPIC -shared -static-libstdc++ -fvisibility=hidden
    -Wl,-soname,libaxrb_scanf_test.so -Wl,--no-undefined -Wl,--exclude-libs,ALL "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/scanf_test.cpp"
    "${_bionic_stdio}" -o "${_scanf_so}"
  DEPENDS tests/hle/scanf_test.cpp tests/hle/scan_cases.h axrb_bionic_stdio VERBATIM)
add_custom_target(axrb-scanf-test ALL DEPENDS "${_scanf_so}")
add_dependencies(axrb-scanf-test axrb-direct axrb_bionic_stdio)
add_test(NAME scanf COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/scanf-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_scanf_so}" --hle-entry axrb_scanf_test)
set_tests_properties(scanf PROPERTIES TIMEOUT 300 PASS_REGULAR_EXPRESSION "scanf test: 0 failure")

# inotify against Linux's events, from guest code (tests/hle/inotify_test.cpp).
set(_inotify_so "${CMAKE_BINARY_DIR}/tests/libaxrb_inotify_test.so")
add_custom_command(OUTPUT "${_inotify_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_inotify_test.so -Wl,--no-undefined "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/inotify_test.cpp"
    -landroid -o "${_inotify_so}"
  DEPENDS tests/hle/inotify_test.cpp VERBATIM)
add_custom_target(axrb-inotify-test ALL DEPENDS "${_inotify_so}")
add_dependencies(axrb-inotify-test axrb-direct)
add_test(NAME inotify COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/inotify-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_inotify_so}" --hle-entry axrb_inotify_test)
set_tests_properties(inotify PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "inotify test: 0 failure")

# Libraries that need each other in every shape, circles included: which one an
# import and dlsym find (tests/hle/library_graph_test.cpp).
set(_library_graph_so "${CMAKE_BINARY_DIR}/tests/libaxrb_library_graph_test.so")
add_custom_command(OUTPUT "${_library_graph_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_library_graph_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/library_graph_test.cpp"
    -o "${_library_graph_so}"
  DEPENDS tests/hle/library_graph_test.cpp VERBATIM)
add_custom_target(axrb-library-graph-test ALL DEPENDS "${_library_graph_so}")
add_dependencies(axrb-library-graph-test axrb-direct)
add_test(NAME library-graph COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/library-graph-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_library_graph_so}" --hle-entry axrb_library_graph_test)
set_tests_properties(library-graph PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "library graph test: 0 failure")

# AXRB's OpenXR runtime (arm64, built with the NDK) and the host GPU-share layer,
# installed beside the runner when they have been built.
set(AXRB_OPENXR_RUNTIME_SO "${AXRB_ROOT}/build/runtime-arm64/runtime/src/libopenxr_runtime.so" CACHE FILEPATH
    "arm64 libopenxr_runtime.so for the guest")
set(AXRB_GPU_LAYER_DLL "${AXRB_ROOT}/build/gpu/Release/axrb_gpu_layer.dll" CACHE FILEPATH
    "Host GPU-share Vulkan layer")
if(EXISTS "${AXRB_OPENXR_RUNTIME_SO}")
  add_custom_command(TARGET axrb-direct POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AXRB_OPENXR_RUNTIME_SO}" "${CMAKE_BINARY_DIR}/guest/lib64/libopenxr_runtime.so")
endif()
if(EXISTS "${AXRB_GPU_LAYER_DLL}")
  file(WRITE "${CMAKE_BINARY_DIR}/axrb_gpu_layer.json"
    "{\"file_format_version\":\"1.2.0\",\"layer\":{\"name\":\"VK_LAYER_AXRB_gpu_share\",\"type\":\"GLOBAL\",\"library_path\":\".\\\\axrb_gpu_layer.dll\",\"api_version\":\"1.3.0\",\"implementation_version\":\"1\",\"description\":\"AXRB Windows shared eye textures\"}}
")
  add_custom_command(TARGET axrb-direct POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:axrb-direct>/gpu"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AXRB_GPU_LAYER_DLL}" "$<TARGET_FILE_DIR:axrb-direct>/gpu/axrb_gpu_layer.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_BINARY_DIR}/axrb_gpu_layer.json" "$<TARGET_FILE_DIR:axrb-direct>/gpu/axrb_gpu_layer.json")
endif()

# poll() and select() for writing (tests/hle/poll_writable_test.cpp).
set(_poll_writable_so "${CMAKE_BINARY_DIR}/tests/libaxrb_poll_writable_test.so")
add_custom_command(OUTPUT "${_poll_writable_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_poll_writable_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/poll_writable_test.cpp" -o "${_poll_writable_so}"
  DEPENDS tests/hle/poll_writable_test.cpp VERBATIM)
add_custom_target(axrb-poll-writable-test ALL DEPENDS "${_poll_writable_so}")
add_dependencies(axrb-poll-writable-test axrb-direct)
add_test(NAME poll-writable COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/poll-writable-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_poll_writable_so}" --hle-entry axrb_poll_writable_test)
set_tests_properties(poll-writable PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "poll writable test: 0 failure")

# What a dlopen that fails leaves behind (tests/hle/failed_load_test.cpp).
set(_failed_load_so "${CMAKE_BINARY_DIR}/tests/libaxrb_failed_load_test.so")
add_custom_command(OUTPUT "${_failed_load_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_failed_load_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/failed_load_test.cpp"
    -o "${_failed_load_so}"
  DEPENDS tests/hle/failed_load_test.cpp VERBATIM)
add_custom_target(axrb-failed-load-test ALL DEPENDS "${_failed_load_so}")
add_dependencies(axrb-failed-load-test axrb-direct)
add_test(NAME failed-load COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/failed-load-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_failed_load_so}" --hle-entry axrb_failed_load_test)
set_tests_properties(failed-load PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "failed load test: 0 failure")

# Developer-only embedding of the proven ARM userspace for native x86 ART.
# Kept out of normal launcher/runtime builds until mixed-ISA game tests pass.
option(AXRB_BUILD_ARM_SERVICE "Build experimental embedded ARM service" OFF)
if(AXRB_BUILD_ARM_SERVICE)
  get_target_property(_arm_sources axrb-direct SOURCES)
  list(REMOVE_ITEM _arm_sources src/main.cpp src/axrb-direct.manifest)
  add_library(axrb-arm-service SHARED ${_arm_sources} x64/arm_service.cpp)
  get_target_property(_arm_includes axrb-direct INCLUDE_DIRECTORIES)
  get_target_property(_arm_libraries axrb-direct LINK_LIBRARIES)
  target_include_directories(axrb-arm-service PRIVATE ${_arm_includes})
  target_compile_definitions(axrb-arm-service PRIVATE AXRB_ARM_SERVICE_EMBEDDED WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
  target_compile_options(axrb-arm-service PRIVATE /W3 /utf-8 /EHa /Zi /MP)
  target_link_options(axrb-arm-service PRIVATE /DEBUG /OPT:REF /OPT:ICF)
  target_link_libraries(axrb-arm-service PRIVATE ${_arm_libraries})
  add_executable(arm-service-test x64/tests/arm_service_test.cpp)
  target_link_libraries(arm-service-test PRIVATE axrb-arm-service)
  target_link_options(arm-service-test PRIVATE /STACK:16777216)
  add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/native-arm-helper"
    COMMAND "${NDK_BIN}/clang.exe" --target=aarch64-linux-android29 -O2 -Wall -Werror
      "${CMAKE_CURRENT_SOURCE_DIR}/x64/arm_service_guest.c" -ldl -o "${CMAKE_BINARY_DIR}/native-arm-helper"
    DEPENDS x64/arm_service_guest.c VERBATIM)
  add_custom_target(native-arm-helper ALL DEPENDS "${CMAKE_BINARY_DIR}/native-arm-helper")
endif()

# UDP to a port where nobody listens (tests/hle/udp_refused_test.cpp).
set(_udp_refused_so "${CMAKE_BINARY_DIR}/tests/libaxrb_udp_refused_test.so")
add_custom_command(OUTPUT "${_udp_refused_so}"
  COMMAND "${NDK_BIN}/clang++.exe" --target=aarch64-linux-android29 -std=c++20 -O2 -Wall -Werror -fPIC -shared -static-libstdc++
    -Wl,-soname,libaxrb_udp_refused_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/udp_refused_test.cpp" -o "${_udp_refused_so}"
  DEPENDS tests/hle/udp_refused_test.cpp VERBATIM)
add_custom_target(axrb-udp-refused-test ALL DEPENDS "${_udp_refused_so}")
add_dependencies(axrb-udp-refused-test axrb-direct)
add_test(NAME udp-refused COMMAND axrb-direct --data "${CMAKE_BINARY_DIR}/tests/udp-refused-data"
  --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
  --hle "${_udp_refused_so}" --hle-entry axrb_udp_refused_test)
set_tests_properties(udp-refused PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "udp refused test: 0 failure")
