cmake_minimum_required(VERSION 3.24)
project(axrb_nullxr LANGUAGES CXX)
# The headless OpenXR runtime for measurements (nullxr.cpp).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
get_filename_component(AXRB_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(AXRB_VULKAN_HEADERS "${AXRB_ROOT}/build/direct/vulkan-headers" CACHE PATH "Directory containing vulkan/vulkan.h")
add_library(axrb_nullxr SHARED nullxr.cpp)
target_include_directories(axrb_nullxr PRIVATE "${AXRB_ROOT}/third_party/openxr-headers/include" "${AXRB_VULKAN_HEADERS}")
target_compile_definitions(axrb_nullxr PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb_nullxr PRIVATE /W3 /utf-8)
# Its tests, run against the library next to them (nullxr_test.cpp).
add_executable(axrb_nullxr_test nullxr_test.cpp)
target_include_directories(axrb_nullxr_test PRIVATE "${AXRB_ROOT}/third_party/openxr-headers/include" "${AXRB_VULKAN_HEADERS}")
target_compile_definitions(axrb_nullxr_test PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(axrb_nullxr_test PRIVATE /W3 /utf-8)
add_dependencies(axrb_nullxr_test axrb_nullxr)
# ctest -C Release: from the library's directory, against that library.
enable_testing()
add_test(NAME axrb_nullxr_test COMMAND axrb_nullxr_test "$<TARGET_FILE:axrb_nullxr>"
  WORKING_DIRECTORY "$<TARGET_FILE_DIR:axrb_nullxr>")
set_tests_properties(axrb_nullxr_test PROPERTIES TIMEOUT 300)
file(WRITE "${CMAKE_BINARY_DIR}/axrb_nullxr.json"
  "{\"file_format_version\":\"1.0.0\",\"runtime\":{\"name\":\"AXRB null runtime\",\"library_path\":\"./axrb_nullxr.dll\"}}\n")
add_custom_command(TARGET axrb_nullxr POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_BINARY_DIR}/axrb_nullxr.json" "$<TARGET_FILE_DIR:axrb_nullxr>/axrb_nullxr.json")
