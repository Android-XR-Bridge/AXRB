# Tests of the RinCast backend (direct/src/hle/xr/rincast). Part of
# direct/CMakeLists.txt, and a project of its own for machines without the NDK:
#
#   cmake -S direct/tests/rincast -B <build> && cmake --build <build> && ctest --test-dir <build>
#
# VULKAN_HEADERS: a directory with vulkan/vulkan.h, if the system has none.
cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(axrb-rincast-tests LANGUAGES CXX)
  if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
  endif()
  enable_testing()
endif()
get_filename_component(_direct "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(_root "${_direct}/.." ABSOLUTE)
include("${_direct}/src/hle/xr/rincast/sources.cmake")
find_package(Threads REQUIRED)

if(EXISTS "${CMAKE_BINARY_DIR}/vulkan-headers/vulkan/vulkan.h")
  set(VULKAN_HEADERS "${CMAKE_BINARY_DIR}/vulkan-headers" CACHE PATH "Directory with vulkan/vulkan.h")  # direct/CMakeLists.txt made them
endif()
find_path(VULKAN_HEADERS vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/include" "$ENV{VULKAN_SDK}/Include")
if(NOT VULKAN_HEADERS)
  message(FATAL_ERROR "No vulkan/vulkan.h: set VULKAN_HEADERS")
endif()

add_library(axrb-rincast-options INTERFACE)
target_compile_features(axrb-rincast-options INTERFACE cxx_std_20)
target_include_directories(axrb-rincast-options INTERFACE "${_direct}/src" "${_root}/third_party/openxr-headers/include" "${VULKAN_HEADERS}")
target_link_libraries(axrb-rincast-options INTERFACE Threads::Threads ${AXRB_RINCAST_LIBRARIES})
if(MSVC)
  target_compile_options(axrb-rincast-options INTERFACE /W3 /utf-8 /EHsc)
  target_compile_definitions(axrb-rincast-options INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(axrb-rincast-options INTERFACE -Wall -Wextra)
endif()

# The whole backend, with the log of log_capture.cpp instead of AXRB's.
add_library(axrb-rincast STATIC ${AXRB_RINCAST_SOURCES} log_capture.cpp)
target_link_libraries(axrb-rincast PUBLIC axrb-rincast-options)
add_library(axrb-rincast-fake STATIC fake_server.cpp)
target_link_libraries(axrb-rincast-fake PUBLIC axrb-rincast-options)

add_executable(axrb-rincast-protocol-test protocol_test.cpp)
target_link_libraries(axrb-rincast-protocol-test PRIVATE axrb-rincast)
add_test(NAME rincast-bridge-protocol COMMAND axrb-rincast-protocol-test)

add_executable(axrb-rincast-client-test client_test.cpp)
target_link_libraries(axrb-rincast-client-test PRIVATE axrb-rincast)
add_test(NAME rincast-bridge-client COMMAND axrb-rincast-client-test)

add_executable(axrb-rincast-link-test link_test.cpp)
target_link_libraries(axrb-rincast-link-test PRIVATE axrb-rincast axrb-rincast-fake)
add_test(NAME rincast-bridge-socket COMMAND axrb-rincast-link-test)

# A RinCast server for tests by hand and for test_rincast_xr.py.
add_executable(axrb-rincast-fake-server fake_server_main.cpp)
target_link_libraries(axrb-rincast-fake-server PRIVATE axrb-rincast-fake)

# Needs a Vulkan device: exits with 77 without one.
add_executable(axrb-rincast-runtime-test runtime_test.cpp)
target_link_libraries(axrb-rincast-runtime-test PRIVATE axrb-rincast axrb-rincast-fake)
add_test(NAME rincast-runtime COMMAND axrb-rincast-runtime-test)
set_tests_properties(rincast-runtime PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
set_tests_properties(rincast-bridge-protocol rincast-bridge-client rincast-bridge-socket PROPERTIES TIMEOUT 60)
