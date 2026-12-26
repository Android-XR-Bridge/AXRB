# The HLE runtime on macOS (docs/macos_build.md), and on Linux, where the port
# is tested without a Mac: axrb-hle, axrb-container and their tests. The ART
# mode, Digitalis and the managed framework are Windows only.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

get_filename_component(AXRB_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")
find_package(Threads REQUIRED)
enable_testing()

# --- dependencies ----------------------------------------------------------------------

set(DYNARMIC_SOURCE "${AXRB_ROOT}/third_party/dynarmic" CACHE PATH "Pinned Dynarmic checkout")
set(BOOST_ROOT "${AXRB_ROOT}/third_party/boost_1_84_0" CACHE PATH "Boost headers for Dynarmic")
if(NOT EXISTS "${DYNARMIC_SOURCE}/CMakeLists.txt" OR NOT EXISTS "${BOOST_ROOT}/boost/version.hpp")
  message(FATAL_ERROR "Dependencies are missing: run scripts/build/direct_deps.sh")
endif()
set(Boost_INCLUDE_DIR "${BOOST_ROOT}" CACHE PATH "")
set(Boost_NO_BOOST_CMAKE ON CACHE BOOL "")
set(DYNARMIC_FRONTENDS A64 CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
if(APPLE)
  # Signals rather than a Mach exception port: the JVM and the runtime take
  # their faults that way (src/platform/faults_posix.cpp).
  set(DYNARMIC_USE_POSIX_SIGNALS_ON_MACOS ON CACHE BOOL "" FORCE)
endif()
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_POLICY_DEFAULT_CMP0167 OLD)
# Its fmt and mcl are older than Clang 19 and 21: see the header in compat;
# format strings are checked at run time instead of by the compiler.
include_directories(BEFORE "${CMAKE_CURRENT_LIST_DIR}/compat")
add_compile_definitions(FMT_CONSTEVAL=)
add_subdirectory("${DYNARMIC_SOURCE}" dynarmic EXCLUDE_FROM_ALL)
axrb_add_bundled_libraries()

# arm64 libraries of a build on another host: they are the same everywhere.
set(AXRB_GUEST_PREBUILT "" CACHE PATH "The guest directory of another build, instead of building it with the NDK")
set(AXRB_NDK "$ENV{ANDROID_NDK_HOME}" CACHE PATH "Android NDK, for the arm64 libraries and the Vulkan headers")
if(APPLE)
  set(NDK_HOST darwin-x86_64)  # universal binaries, in spite of the name
  set(_sdk "$ENV{HOME}/Library/Android/sdk")
else()
  set(NDK_HOST linux-x86_64)
  set(_sdk "$ENV{HOME}/Android/Sdk")
endif()
if(NOT AXRB_NDK)
  file(GLOB _ndks "${_sdk}/ndk/*" "$ENV{ANDROID_HOME}/ndk/*")
  list(SORT _ndks COMPARE NATURAL ORDER DESCENDING)
  if(_ndks)
    list(GET _ndks 0 AXRB_NDK)
  endif()
endif()
if(EXISTS "${AXRB_NDK}/source.properties")
  file(STRINGS "${AXRB_NDK}/source.properties" _revision REGEX "^Pkg.Revision")
  string(REGEX MATCH "[0-9]+" _revision "${_revision}")
  if(_revision LESS 29 AND NOT AXRB_GUEST_PREBUILT)  # guest/CMakeLists.txt takes objects out of its libc.a by name
    message(FATAL_ERROR "NDK 29 is needed, not ${AXRB_NDK}: sdkmanager \"ndk;29.0.14206865\"")
  endif()
endif()
set(NDK_BIN "${AXRB_NDK}/toolchains/llvm/prebuilt/${NDK_HOST}/bin")
set(NDK_EXE "")

set(AXRB_VULKAN_HEADERS "" CACHE PATH "Directory with vulkan/vulkan.h (default: the Vulkan SDK's, then the NDK's)")
foreach(_dir "$ENV{VULKAN_SDK}/include" "$ENV{VULKAN_SDK}/macOS/include" "/opt/homebrew/include" "/usr/local/include")
  if(NOT AXRB_VULKAN_HEADERS AND EXISTS "${_dir}/vulkan/vulkan_metal.h")
    set(AXRB_VULKAN_HEADERS "${_dir}")
  endif()
endforeach()
if(NOT AXRB_VULKAN_HEADERS AND EXISTS "${AXRB_NDK}/toolchains/llvm/prebuilt/${NDK_HOST}/sysroot/usr/include/vulkan/vulkan_metal.h")
  # Only these, never the Android C library's headers on the host.
  set(_ndk_include "${AXRB_NDK}/toolchains/llvm/prebuilt/${NDK_HOST}/sysroot/usr/include")
  file(COPY "${_ndk_include}/vulkan" "${_ndk_include}/vk_video" DESTINATION "${CMAKE_BINARY_DIR}/vulkan-headers")
  set(AXRB_VULKAN_HEADERS "${CMAKE_BINARY_DIR}/vulkan-headers")
endif()
if(NOT AXRB_VULKAN_HEADERS)
  message(FATAL_ERROR "No Vulkan headers: install the Android NDK or the Vulkan SDK, or set AXRB_VULKAN_HEADERS")
endif()
set(VULKAN_HEADERS "${AXRB_VULKAN_HEADERS}" CACHE PATH "" FORCE)  # tests/rincast

set(AXRB_JDK "$ENV{AXRB_JDK}" CACHE PATH "JDK 21, for jni.h (loaded at run time, not linked)")
if(NOT AXRB_JDK AND EXISTS "$ENV{JAVA_HOME}/include/jni.h")
  set(AXRB_JDK "$ENV{JAVA_HOME}")
endif()
if(NOT AXRB_JDK AND APPLE)
  execute_process(COMMAND /usr/libexec/java_home -v 21 OUTPUT_VARIABLE AXRB_JDK OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  foreach(_dir "/opt/homebrew/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home" "/usr/local/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home")
    if(NOT EXISTS "${AXRB_JDK}/include/jni.h" AND EXISTS "${_dir}/include/jni.h")
      set(AXRB_JDK "${_dir}")
    endif()
  endforeach()
elseif(NOT AXRB_JDK)
  file(GLOB _jdks "/usr/lib/jvm/*21*")
  if(_jdks)
    list(GET _jdks 0 AXRB_JDK)
  endif()
endif()
if(EXISTS "${AXRB_JDK}/Contents/Home/include/jni.h")
  set(AXRB_JDK "${AXRB_JDK}/Contents/Home")
endif()
if(NOT EXISTS "${AXRB_JDK}/include/jni.h")
  message(FATAL_ERROR "No JDK 21: set JAVA_HOME or AXRB_JDK (found '${AXRB_JDK}')")
endif()
if(NOT APPLE)  # part of the macOS SDK
  find_path(AXRB_SQLITE_INCLUDE sqlite3.h REQUIRED)
endif()
set(AXRB_JNI_INCLUDE "${AXRB_JDK}/include" "${AXRB_JDK}/include/$<IF:$<BOOL:${APPLE}>,darwin,linux>")

# --- what the targets share --------------------------------------------------------------

add_library(axrb-options INTERFACE)
target_include_directories(axrb-options INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(axrb-options INTERFACE -Wall -Wno-unknown-pragmas -Wno-unused-function -Wno-missing-field-initializers
  $<$<COMPILE_LANGUAGE:CXX>:-Wno-invalid-offsetof -Wno-sign-compare -Wno-ignored-attributes>)
target_link_libraries(axrb-options INTERFACE Threads::Threads ${CMAKE_DL_LIBS})
if(APPLE)
  target_link_libraries(axrb-options INTERFACE "-framework CoreFoundation")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  target_compile_options(axrb-options INTERFACE -mcx16)  # src/platform/atomics.h
endif()

# Of the host's operating system (src/platform). Sources, as on Windows.
set(AXRB_PLATFORM_SOURCES src/platform/text.cpp src/platform/os_posix.cpp src/platform/host_fs_posix.cpp src/platform/pages_posix.cpp
  src/platform/faults_posix.cpp src/platform/faults_copy.S src/platform/sockets_posix.cpp)
if(APPLE)
  list(APPEND AXRB_PLATFORM_SOURCES src/platform/os_macos.cpp)
else()
  list(APPEND AXRB_PLATFORM_SOURCES src/platform/os_linux.cpp)
endif()

# The parts of vm the runtime uses.
foreach(_part diagnostics package manifest resources)
  add_subdirectory(vm/${_part})
endforeach()

option(AXRB_HLE_XR "The HLE runtime's XR module (OpenXR, Meta Quest)" ON)
add_library(axrb-container-core STATIC ${AXRB_CONTAINER_CORE_SOURCES})
target_link_libraries(axrb-container-core PUBLIC axrb-options arun_manifest arun_resources arun_package)
if(AXRB_HLE_XR)
  target_sources(axrb-container-core PRIVATE src/hle/xr/xr_module.cpp)
  target_compile_definitions(axrb-container-core PUBLIC AXRB_HLE_XR=1)
  include(src/hle/xr/rincast/sources.cmake)
  list(APPEND AXRB_XR_SOURCES src/hle/xr/gles_share_metal.cpp ${AXRB_RINCAST_SOURCES})
  add_subdirectory(tests/rincast)
else()
  set(AXRB_XR_SOURCES src/hle/angle_none.cpp)
endif()

# --- the runtime ---------------------------------------------------------------------------

# android.graphics.Canvas and Bitmap: CoreGraphics and CoreText; on Linux the
# little that tests need.
add_library(axrb-canvas STATIC)
target_include_directories(axrb-canvas PUBLIC vm/framework-host/src)
target_link_libraries(axrb-canvas PRIVATE axrb-options)
if(APPLE)
  enable_language(OBJCXX)
  target_sources(axrb-canvas PRIVATE vm/framework-host/src/render_macos.mm)
  foreach(_framework CoreFoundation CoreGraphics CoreText ImageIO)
    target_link_libraries(axrb-canvas PUBLIC "-framework ${_framework}")
  endforeach()
  target_link_libraries(axrb-canvas PUBLIC objc)
else()
  target_sources(axrb-canvas PRIVATE vm/framework-host/src/render_linux.cc)
  target_link_libraries(axrb-canvas PRIVATE axrb_zlib)
endif()

add_executable(axrb-hle src/main_hle.cpp ${AXRB_HLE_SOURCES} ${AXRB_XR_SOURCES} ${AXRB_PLATFORM_SOURCES} src/platform/dir_watch_posix.cpp
  src/crash_posix.cpp src/digitalis_none.cpp src/bc7_portable.cpp src/hle/native_entry.S)
target_include_directories(axrb-hle PRIVATE "${AXRB_VULKAN_HEADERS}" ${AXRB_JNI_INCLUDE} "${AXRB_ROOT}/protocol"
  "${AXRB_ROOT}/third_party/openxr-headers/include")
set_source_files_properties(src/vk_texture.cpp src/bc7_portable.cpp PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/src/compat;${AXRB_ROOT}/runtime/vulkan")
if(AXRB_SQLITE_INCLUDE)
  target_include_directories(axrb-hle PRIVATE "${AXRB_SQLITE_INCLUDE}")
endif()
target_link_libraries(axrb-hle PRIVATE axrb-options axrb-container-core axrb-canvas dynarmic mimalloc-static axrb_zlib ${AXRB_RINCAST_LIBRARIES})
if(APPLE)
  target_sources(axrb-hle PRIVATE src/audio_macos.cpp src/hle/display_macos.mm src/hle/question_macos.mm)
  set_source_files_properties(src/hle/display_macos.mm src/hle/question_macos.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  foreach(_framework AppKit QuartzCore Metal IOSurface AudioToolbox CoreAudio)
    target_link_libraries(axrb-hle PRIVATE "-framework ${_framework}")
  endforeach()
else()
  target_sources(axrb-hle PRIVATE src/audio_none.cpp src/hle/display_headless.cpp)
endif()

add_executable(axrb-container src/hle/container_tool.cpp src/hle/container_host_posix.cpp ${AXRB_PLATFORM_SOURCES} src/log.cpp)
target_link_libraries(axrb-container PRIVATE axrb-container-core)

# --- the arm64 side --------------------------------------------------------------------------

if(AXRB_GUEST_PREBUILT)
  file(COPY "${AXRB_GUEST_PREBUILT}/lib64" DESTINATION "${CMAKE_BINARY_DIR}/guest")
elseif(EXISTS "${NDK_BIN}/clang")
  add_subdirectory(guest)
  add_dependencies(axrb-hle axrb_guest)
else()
  message(FATAL_ERROR "No Android NDK for ${NDK_HOST} (AXRB_NDK is '${AXRB_NDK}'), and AXRB_GUEST_PREBUILT is not set")
endif()

# --- tests --------------------------------------------------------------------------------------

function(axrb_test name)
  cmake_parse_arguments(T "" "" "SOURCES;LIBRARIES;INCLUDES;ARGUMENTS" ${ARGN})
  add_executable(axrb-${name}-test ${T_SOURCES})
  target_include_directories(axrb-${name}-test PRIVATE ${T_INCLUDES})
  target_link_libraries(axrb-${name}-test PRIVATE axrb-options ${T_LIBRARIES})
  add_test(NAME ${name} COMMAND axrb-${name}-test ${T_ARGUMENTS})
  set_tests_properties(${name} PROPERTIES TIMEOUT 300)
endfunction()
set(_openxr "${AXRB_ROOT}/third_party/openxr-headers/include")
axrb_test(time-math SOURCES tests/time_math.cpp)
axrb_test(sigmask-wait SOURCES tests/sigmask_wait.cpp)
axrb_test(pipe-bytes SOURCES tests/pipe_bytes.cpp)
axrb_test(package-cookies SOURCES tests/hle/package_cookies.cpp)
axrb_test(spirv-init SOURCES tests/spirv_init.cpp)
axrb_test(gpu-astc SOURCES tests/gpu_astc.cpp INCLUDES "${AXRB_VULKAN_HEADERS}" "${AXRB_ROOT}/runtime/vulkan")
axrb_test(xr-frame SOURCES tests/xr_frame.cpp INCLUDES ${_openxr})
axrb_test(astc-shader-thread SOURCES tests/astc_shader_thread.cpp INCLUDES "${AXRB_VULKAN_HEADERS}" "${AXRB_ROOT}/runtime/vulkan")
axrb_test(vrapi-layers SOURCES tests/vrapi_layers.cpp INCLUDES ${_openxr})
axrb_test(vk-pipelines SOURCES tests/vk_pipelines.cpp src/vk_pipelines.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES} INCLUDES "${AXRB_VULKAN_HEADERS}")
target_compile_definitions(axrb-vk-pipelines-test PRIVATE "AXRB_VULKAN_HEADERS=\"${AXRB_VULKAN_HEADERS}\""
  "AXRB_VULKAN_COMMANDS=\"${CMAKE_CURRENT_SOURCE_DIR}/src/vk_entries.inc\"")
axrb_test(gpu-pipelines SOURCES tests/gpu_pipelines.cpp src/vk_pipelines.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES} INCLUDES "${AXRB_VULKAN_HEADERS}")
set_tests_properties(gpu-pipelines PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL ON)  # it keeps the GPU's compiler busy
axrb_test(meta-extensions SOURCES tests/meta_extensions.cpp INCLUDES ${_openxr})
axrb_test(vk-cache SOURCES tests/vk_cache.cpp)
axrb_test(mapped-copy SOURCES tests/mapped_copy.cpp INCLUDES "${AXRB_ROOT}/runtime/vulkan")
axrb_test(printf SOURCES tests/hle/printf_test.cpp src/hle/libc_format.cpp)
axrb_test(pcm-track SOURCES tests/hle/pcm_track_test.cpp src/hle/media/pcm_track.cpp)
axrb_test(jit-warm SOURCES tests/jit_warm.cpp)
axrb_test(jit-fallbacks SOURCES tests/jit_fallbacks.cpp LIBRARIES dynarmic)
axrb_test(code-ranges SOURCES tests/hle/code_ranges_test.cpp)
axrb_test(profiler-support SOURCES tests/profiler_support.cpp)
axrb_test(ifunc-arg SOURCES tests/hle/ifunc_arg_test.cpp)
axrb_test(gpu-etc2 SOURCES tests/gpu_etc2.cpp src/bc7_portable.cpp LIBRARIES ${CMAKE_DL_LIBS}
  INCLUDES src/compat "${AXRB_VULKAN_HEADERS}" "${AXRB_ROOT}/runtime/vulkan")
target_compile_options(axrb-gpu-etc2-test PRIVATE -ffp-contract=off)  # the shader rounds every step, as x64 does
set_tests_properties(gpu-etc2 PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL ON)  # it keeps the GPU busy, rincast-runtime measures frame times
axrb_test(gles-streams SOURCES tests/hle/gles_streams_test.cpp)
axrb_test(dl-api SOURCES tests/hle/dl_api_test.cpp)
axrb_test(lse-advertise SOURCES tests/hle/lse_advertise_test.cpp src/fallback.cpp ${AXRB_PLATFORM_SOURCES})
axrb_test(jit-tables SOURCES tests/jit_tables.cpp LIBRARIES dynarmic fmt::fmt merry::mcl tsl::robin_map INCLUDES "${DYNARMIC_SOURCE}/src")
axrb_test(host-abi SOURCES tests/hle/host_abi_test.cpp src/hle/libm.cpp src/hle/libc_memory.cpp LIBRARIES mimalloc-static)
axrb_test(scan SOURCES tests/hle/scan_test.cpp src/hle/libc_format.cpp)
axrb_test(sched SOURCES tests/hle/sched_test.cpp src/threads.cpp src/signals.cpp ${AXRB_PLATFORM_SOURCES})
set_tests_properties(sched PROPERTIES TIMEOUT 600 FAIL_REGULAR_EXPRESSION "SCHED_HANG;SCHED_FATAL")
axrb_test(native-libs SOURCES tests/hle/native_libs_test.cpp src/hle/native_libs.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES} LIBRARIES arun_package)
axrb_test(asset-stream SOURCES tests/hle/asset_stream_test.cpp src/hle/asset_stream.cpp LIBRARIES arun_package axrb_zlib)
axrb_test(container-core SOURCES tests/hle/container_core_test.cpp LIBRARIES axrb-container-core)
if(APPLE)
  axrb_test(canvas SOURCES tests/canvas/canvas_test.cpp LIBRARIES axrb-canvas)
else()
  axrb_test(canvas SOURCES tests/canvas/canvas_test.cpp LIBRARIES axrb-canvas ARGUMENTS --basic)
endif()
axrb_test(platform SOURCES tests/hle/platform_test.cpp src/log.cpp src/vfs.cpp ${AXRB_PLATFORM_SOURCES})
axrb_test(code-areas SOURCES tests/hle/code_areas_test.cpp src/code_areas.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
axrb_test(shared-files SOURCES tests/hle/shared_files_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
axrb_test(address-space SOURCES tests/hle/address_space_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
axrb_test(remap SOURCES tests/hle/remap_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})
axrb_test(first-touch SOURCES tests/hle/first_touch_test.cpp src/memory.cpp src/log.cpp ${AXRB_PLATFORM_SOURCES})

# arm64 programs in the runtime, as on Windows.
set(_tests "${CMAKE_BINARY_DIR}/tests")
file(MAKE_DIRECTORY "${_tests}")
if(AXRB_GUEST_PREBUILT)
  file(GLOB _prebuilt "${AXRB_GUEST_PREBUILT}/../tests/libaxrb_*_test.so")
  file(COPY ${_prebuilt} DESTINATION "${_tests}")
endif()
if(EXISTS "${_tests}/libaxrb_syscall_gate_test.so" OR NOT AXRB_GUEST_PREBUILT)
  add_test(NAME crash-handler COMMAND axrb-hle --data "${_tests}/crash-handler-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_tests}/libaxrb_syscall_gate_test.so" --hle-entry axrb_crash_handler_test)
  set_tests_properties(crash-handler PROPERTIES TIMEOUT 60 PASS_REGULAR_EXPRESSION "fatal signal 11"
    FAIL_REGULAR_EXPRESSION "FAIL;addr 12ee0,")
  foreach(_way returns again)
    add_test(NAME abort-handler-${_way} COMMAND axrb-hle --data "${_tests}/abort-handler-${_way}-data"
      --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
      --hle "${_tests}/libaxrb_syscall_gate_test.so" --hle-entry axrb_abort_test ${_way})
    set_tests_properties(abort-handler-${_way} PROPERTIES TIMEOUT 60
      PASS_REGULAR_EXPRESSION "abort handler ran, 1 time.s., 0 failure" FAIL_REGULAR_EXPRESSION "FAIL")
  endforeach()
endif()
function(axrb_guest_test name library api)  # further arguments: flags
  set(_so "${_tests}/libaxrb_${library}_test.so")
  if(NOT AXRB_GUEST_PREBUILT)
    add_custom_command(OUTPUT "${_so}"
      COMMAND "${NDK_BIN}/clang++" --target=aarch64-linux-android${api} -O2 -Wall -Werror -fPIC -shared -static-libstdc++
        -Wl,-soname,libaxrb_${library}_test.so "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/${library}_test.cpp" ${ARGN} -o "${_so}"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/hle/${library}_test.cpp" VERBATIM)
    add_custom_target(axrb-${name}-guest ALL DEPENDS "${_so}")
  endif()
  if(EXISTS "${_so}" OR NOT AXRB_GUEST_PREBUILT)
    add_test(NAME ${name} COMMAND axrb-hle --data "${_tests}/${name}-data" --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
      --hle "${_so}" --hle-entry axrb_${library}_test)
    set_tests_properties(${name} PROPERTIES TIMEOUT 300)
  endif()
endfunction()
axrb_guest_test(local-message local_message 29 -std=c++20)
axrb_guest_test(descriptor-passing descriptor_passing 29 -std=c++20)
axrb_guest_test(socket-shutdown socket_shutdown 29 -std=c++20)
if(NOT APPLE)  # macOS has no 127.0.0.2, and refuses clients when the queue is full
  axrb_guest_test(socket-timeout socket_timeout 29 -std=c++20)
endif()
if(TEST socket-shutdown)  # and the ART-based mode's shutdown, see socket_shutdown_test.cpp
  add_test(NAME socket-shutdown-host COMMAND axrb-hle --data "${_tests}/socket-shutdown-host-data"
    --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_tests}/libaxrb_socket_shutdown_test.so" --hle-entry axrb_socket_shutdown_test -- host)
  set_tests_properties(socket-shutdown-host PROPERTIES TIMEOUT 300 ENVIRONMENT "AXRB_DIRECT_LINUX_SHUTDOWN=0")
  set_tests_properties(socket-shutdown socket-shutdown-host PROPERTIES PASS_REGULAR_EXPRESSION "socket shutdown test: 0 failure")
endif()
if(NOT APPLE)  # macOS has no POLLRDHUP
  axrb_guest_test(poll-hangup poll_hangup 29 -std=c++20)
endif()
axrb_guest_test(syscall-gate syscall_gate 29)
axrb_guest_test(generated-code generated_code 29)
axrb_guest_test(poll-writable poll_writable 29 -std=c++20)
axrb_guest_test(address-info address_info 29 -std=c++20)
axrb_guest_test(loader-threads loader_threads 29)
if(TEST loader-threads)
  set_tests_properties(loader-threads PROPERTIES PASS_REGULAR_EXPRESSION "loader threads test: 0 failure")
endif()
axrb_guest_test(extra-libc extra_libc 35 -Wl,--no-undefined -landroid -lz -lm)
axrb_guest_test(udp-refused udp_refused 29 -std=c++20)
axrb_guest_test(udp-disconnect udp_disconnect 29 -std=c++20)
if(NOT APPLE)  # host pages of 16 KiB: shared mappings are copies there (pages_posix.cpp)
  axrb_guest_test(shared-memory shared_memory 29 -landroid)
endif()
axrb_guest_test(scanf scanf 35 -fvisibility=hidden -Wl,--no-undefined -Wl,--exclude-libs,ALL "${CMAKE_BINARY_DIR}/guest-objects/libbionic_stdio.a")
if(TARGET axrb-scanf-guest)
  add_dependencies(axrb-scanf-guest axrb_bionic_stdio)
endif()
axrb_guest_test(library-graph library_graph 29)
foreach(_pair "syscall-gate;syscall gate test: 0 failure" "generated-code;generated code test: 0 failure" "extra-libc;extra libc test: 0 failure"
    "shared-memory;shared memory test: 0 failure" "scanf;scanf test: 0 failure"
    "library-graph;library graph test: 0 failure")
  list(GET _pair 0 _name)
  list(GET _pair 1 _pass)
  if(TEST ${_name})
    set_tests_properties(${_name} PROPERTIES PASS_REGULAR_EXPRESSION "${_pass}")
  endif()
endforeach()
if(TEST extra-libc)  # as on Windows: what happens when no more threads can run
  set_tests_properties(extra-libc PROPERTIES ENVIRONMENT "AXRB_DIRECT_THREAD_LIMIT=40")
endif()
axrb_guest_test(epoll-edge epoll_edge 29 -std=c++20)
if(TEST epoll-edge)  # the ART-based mode's epoll, see epoll_edge_test.cpp
  add_test(NAME epoll-level COMMAND axrb-hle --data "${_tests}/epoll-level-data" --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_tests}/libaxrb_epoll_edge_test.so" --hle-entry axrb_epoll_edge_test -- level ignored)
  set_tests_properties(epoll-level PROPERTIES TIMEOUT 300 ENVIRONMENT "AXRB_DIRECT_LINUX_EPOLL=0")
  set_tests_properties(epoll-edge epoll-level PROPERTIES PASS_REGULAR_EXPRESSION "epoll edge test: 0 failure"
    FAIL_REGULAR_EXPRESSION "(signals|events) are missing")
endif()
axrb_guest_test(epoll-random epoll_random 29 -std=c++20)
if(TEST epoll-random)  # and with every signal of the host's sockets lost
  set_tests_properties(epoll-random PROPERTIES PASS_REGULAR_EXPRESSION "epoll random test: 0 failure" FAIL_REGULAR_EXPRESSION "(signals|events) are missing")
  add_test(NAME epoll-random-lost COMMAND axrb-hle --data "${_tests}/epoll-random-lost-data" --hle-companion "${CMAKE_BINARY_DIR}/guest/lib64/libaxrb_libc.so"
    --hle "${_tests}/libaxrb_epoll_random_test.so" --hle-entry axrb_epoll_random_test -- 60 1 lost)
  set_tests_properties(epoll-random-lost PROPERTIES TIMEOUT 300 ENVIRONMENT "AXRB_TEST_LOSE_SOCKET_SIGNALS=1"
    PASS_REGULAR_EXPRESSION "signals are missing.*epoll random test: 0 failure")
endif()
axrb_guest_test(dual-stack dual_stack 29 -std=c++20)
axrb_guest_test(socket-close socket_close 29 -std=c++20)
axrb_guest_test(closed-peer closed_peer 29 -std=c++20)
axrb_guest_test(socket-address socket_address 29 -std=c++20)
axrb_guest_test(failed-load failed_load 29)
if(TEST failed-load)
  set_tests_properties(failed-load PROPERTIES PASS_REGULAR_EXPRESSION "failed load test: 0 failure")
endif()
