cmake_minimum_required(VERSION 3.20)
project(axrb_host_linux LANGUAGES CXX)

# Linux host bridge: an OpenXR application on Vulkan that serves poses and
# controller input on TCP 38490 and presents RGBA pixel frames received on
# TCP 38491 (see docs/linux_waydroid.md). The Windows host lives in host/.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(WIN32 OR APPLE)
  message(FATAL_ERROR "host-linux builds the Linux host bridge only; use host/ on Windows")
endif()

get_filename_component(AXRB_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# OpenXR headers: the system SDK (libopenxr-dev) if present, else the pinned
# Khronos release the Windows host also uses. The loader is opened at run time.
set(AXRB_OPENXR_HEADERS "" CACHE PATH "Directory containing openxr/openxr.h")
if(NOT AXRB_OPENXR_HEADERS)
  find_path(_axrb_system_openxr openxr/openxr.h)
  if(_axrb_system_openxr)
    set(AXRB_OPENXR_HEADERS "${_axrb_system_openxr}")
  else()
    include(FetchContent)
    FetchContent_Declare(openxr_headers
      GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
      GIT_TAG release-1.1.60
      GIT_SHALLOW TRUE
      SOURCE_SUBDIR axrb-headers-only)
    FetchContent_MakeAvailable(openxr_headers)
    set(AXRB_OPENXR_HEADERS "${openxr_headers_SOURCE_DIR}/include")
  endif()
endif()
message(STATUS "AXRB OpenXR headers: ${AXRB_OPENXR_HEADERS}")

find_package(Vulkan REQUIRED)
find_package(Threads REQUIRED)

# The shared wire protocol. Building it here also keeps it compiling on Linux.
add_subdirectory("${AXRB_ROOT}/protocol" "${CMAKE_CURRENT_BINARY_DIR}/protocol")

add_executable(axrb-host
  src/main.cpp
  src/net.cpp
  src/pose_server.cpp
  src/image_receiver.cpp
  src/xr_host.cpp
  src/xr_tracking.cpp
  src/xr_presentation.cpp
  src/vk_device.cpp
)

target_include_directories(axrb-host PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${AXRB_OPENXR_HEADERS}"
)
# Header-only helpers shared with the Windows host (menu_shortcut.h,
# frame_delivery_counter.h, adaptive_pickup_budget.h). They have no D3D11 or
# Win32 dependencies. Listed after src/ so this project's headers win.
target_include_directories(axrb-host PRIVATE "${AXRB_ROOT}/host/src")

target_compile_options(axrb-host PRIVATE -Wall -Wextra -Wno-missing-field-initializers
  # protocol/gpu_frame_packet.h copies a legacy prefix on purpose.
  $<$<CXX_COMPILER_ID:GNU>:-Wno-class-memaccess>)
target_link_libraries(axrb-host PRIVATE axrb_protocol Vulkan::Vulkan Threads::Threads ${CMAKE_DL_LIBS})

install(TARGETS axrb-host RUNTIME DESTINATION bin)
