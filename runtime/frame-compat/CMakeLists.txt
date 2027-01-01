# Host (Linux) build of XR_APILAYER_AXRB_frame_compat plus its tests.
# The Android build is scripts/build/build_frame_compat.ps1.
cmake_minimum_required(VERSION 3.16)
project(axrb_frame_compat C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(FRAME_COMPAT_OPENXR_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../build/host/_deps/openxr_headers-src/include"
    CACHE PATH "Directory containing openxr/openxr.h and openxr/openxr_loader_negotiation.h")

add_library(axrb_frame_compat SHARED frame_compat.c)
target_include_directories(axrb_frame_compat PRIVATE "${FRAME_COMPAT_OPENXR_INCLUDE}")
target_compile_options(axrb_frame_compat PRIVATE -Wall -Wextra -Wno-unused-parameter -fvisibility=hidden)
target_link_options(axrb_frame_compat PRIVATE -Wl,--no-undefined
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
find_package(Threads REQUIRED)
target_link_libraries(axrb_frame_compat PRIVATE Threads::Threads)

option(FRAME_COMPAT_TESTS "Build the Monado test app and the Frame simulation layer" ON)
if(FRAME_COMPAT_TESTS)
    add_library(axrb_test_frame_sim SHARED tests/frame_sim_layer.c)
    target_include_directories(axrb_test_frame_sim PRIVATE "${FRAME_COMPAT_OPENXR_INCLUDE}")
    target_compile_options(axrb_test_frame_sim PRIVATE -fvisibility=hidden)

    # Links the system loader (libopenxr-dev); headers from the same include dir.
    find_library(OPENXR_LOADER NAMES openxr_loader REQUIRED)
    add_executable(frame_compat_test tests/frame_compat_test.c)
    target_include_directories(frame_compat_test PRIVATE "${FRAME_COMPAT_OPENXR_INCLUDE}")
    target_link_libraries(frame_compat_test PRIVATE "${OPENXR_LOADER}" m)
endif()
