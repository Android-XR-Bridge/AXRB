# The HLE runtime's sources that are the same on every host: axrb-direct on
# Windows (which has the ART mode besides) and axrb-hle elsewhere.
set(AXRB_HLE_SOURCES
  src/log.cpp
  src/memory.cpp
  src/cpu.cpp
  src/code_areas.cpp
  src/cpu_engine.cpp
  src/code_store.cpp
  src/jit_warm.cpp
  src/fallback.cpp
  src/kernel.cpp
  src/vfs.cpp
  src/files.cpp
  src/file_watch.cpp
  src/binder.cpp
  src/threads.cpp
  src/signals.cpp
  src/net.cpp
  src/sysroot.cpp
  src/props.cpp
  src/session.cpp
  src/audio.cpp
  src/vk_host.cpp
  src/vk_pipelines.cpp
  src/vk_texture.cpp
  src/hle/hle.cpp
  src/hle/loader.cpp
  src/hle/entry.cpp
  src/hle/runtime.cpp
  src/hle/native_libs.cpp
  src/hle/asset_stream.cpp
  src/hle/libc.cpp
  src/hle/libc_format.cpp
  src/hle/libc_memory.cpp
  src/hle/libc_misc.cpp
  src/hle/libc_net.cpp
  src/hle/libc_pthread.cpp
  src/hle/libc_stdio.cpp
  src/hle/libc_string.cpp
  src/hle/libc_sys.cpp
  src/hle/libc_time.cpp
  src/hle/libc_wchar.cpp
  src/hle/libm.cpp
  src/hle/libz.cpp
  src/hle/libstdcxx.cpp
  src/hle/libandroid.cpp
  src/hle/libandroid_input.cpp
  src/hle/libandroid_more.cpp
  src/hle/libgles.cpp
  src/hle/gles_buffers.cpp
  src/hle/libvulkan.cpp
  src/hle/module_libraries.cpp
  src/hle/display.cpp
  src/hle/ui_frame.cpp
  src/hle/jvm.cpp
  src/hle/jni_guest.cpp
  src/hle/framework_natives.cpp
  src/hle/graphics_natives.cpp
  src/hle/view_natives.cpp
  src/hle/os_natives.cpp
  src/hle/sqlite_natives.cpp
  src/hle/media/codec_session.cpp
  src/hle/media/hardware_buffer.cpp
  src/hle/media/hardware_buffer_vulkan.cpp
  src/hle/media/java_stream.cpp
  src/hle/media/libmediandk.cpp
  src/hle/media/media_natives.cpp
  src/hle/media/pcm_recorder.cpp
  src/hle/media/pcm_track.cpp
  src/hle/media/surface_queue.cpp)

# Which device, modules, display and audio an app gets, shared with the
# container tool and the tests (axrb-container-core).
set(AXRB_CONTAINER_CORE_SOURCES
  src/hle/app_traits.cpp
  src/hle/container_plan.cpp
  src/hle/container_store.cpp
  src/hle/device_profile.cpp
  src/hle/module.cpp)

# The XR module (OpenXR, Meta Quest); with it AXRB_RINCAST_SOURCES (src/hle/xr/rincast).
set(AXRB_XR_SOURCES
  src/hle/xr/xr_libraries.cpp
  src/hle/xr/libopenxr.cpp
  src/hle/xr/graphics_vulkan.cpp
  src/hle/xr/gles_session.cpp
  src/hle/xr/layers.cpp
  src/hle/xr/mixed_reality.cpp
  src/hle/xr/surface_swapchain.cpp
  src/hle/xr/libovrplatform.cpp
  src/hle/xr/libvrapi.cpp
  src/hle/xr/vrapi_input.cpp
  src/hle/xr/vrapi_textures.cpp)

# The host C library's own files, by the target that uses them. The bundled
# ones are the same everywhere.
macro(axrb_add_bundled_libraries)
  # The HLE runtime's guest heap.
  set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
  set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
  set(MI_WIN_REDIRECT OFF CACHE BOOL "" FORCE)
  add_subdirectory("${AXRB_ROOT}/third_party/mimalloc" mimalloc EXCLUDE_FROM_ALL)
  # libz.so of the HLE runtime, and what it unpacks APKs with (vm/package).
  set(_zlib "${AXRB_ROOT}/third_party/zlib")
  add_library(axrb_zlib STATIC ${_zlib}/adler32.c ${_zlib}/compress.c ${_zlib}/crc32.c ${_zlib}/deflate.c ${_zlib}/infback.c
    ${_zlib}/inffast.c ${_zlib}/inflate.c ${_zlib}/inftrees.c ${_zlib}/trees.c ${_zlib}/uncompr.c ${_zlib}/zutil.c)
  target_include_directories(axrb_zlib PUBLIC "${_zlib}")
endmacro()
