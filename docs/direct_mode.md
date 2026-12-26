# Direct mode

Releases of the launcher do not contain this mode. On Windows they play games
through its replacement, the HLE runtime (`hle_runtime.md`, `windows_container.md`).
This mode stays in the source for development and is packaged only when
`artDirectEnabled` in `launcher/core/build-profile.mjs` is set. What this page
says about the launcher applies to such a build.

Direct mode runs an Android VR game in `axrb-direct.exe` on Windows, without an
Android emulator or guest kernel. Dynarmic translates the game's ARM64 code and
the real AOSP ART runtime. Java executes against the matched Android framework,
core libraries and APEX modules, rather than the former custom DEX interpreter.
The Windows runner implements the required Linux syscall and Binder boundary.

Vulkan uses the Windows driver; OpenGL ES uses the image's ANGLE on that
Vulkan driver (below). The existing OpenXR host bridge presents frames
and supplies headset/controller tracking. Android service adapters implement
application/activity lifecycle, package lookup, settings, connectivity,
broadcasts and host surfaces using AOSP classes. Media Foundation decodes video;
AAudio and OpenSL ES PCM output use the host WASAPI backend.

## Launcher installation

The existing **Play in direct mode** action continues to use the OVRPort-patched
APK and the library's content files. No SDK, Android build tools, JDK or system
Python installation is required to import and start a patched game. Python,
AAPT2, the bootstrap DEX and native bridge libraries are bundled. An external
OVRPort patcher may have separate requirements.

On first use, the launcher downloads the pinned official Android 16 ARM64 image
(`arm64-v8a-36_r02.zip`, 810,736,863 bytes, SHA-1
`62ad6714df790f89c8a8ad32552ffe20bb16fe87`) under the Android SDK license accepted
in setup. `make_sysroot.py --art` extracts its matched ART, framework, fonts,
configuration and APEX modules. Existing smaller Direct roots migrate to format
2; a receipt alone cannot make an incomplete root ready. The archive is removed
after installation. A Windows Vulkan driver and working OpenXR runtime/headset
remain required.

`prepare_art_session.py` prepares the same native arguments for the launcher and
developer game probes. It extracts ARM64 APK libraries once per library manifest,
including CRCs so equal-size updates do not keep stale code, and mounts code and
content read-only. Game assets stay at their original host locations. App data
and saves are ordinary files under `<runtime folder>/direct/data` and
`<runtime folder>/direct/sdcard`, separate from emulator saves.

Stop requests pause, stop and destroy activities on the Android main thread.
The launcher waits for shutdown before terminating an unresponsive process.
Engines may deliberately kill their process in `onDestroy`; the session records
whether pause/stop completed before that. Logs are in
`<runtime folder>/output/logs/game` (`direct.out`, `direct.err`, `direct.log`,
`host.err`, `session.json`).

## ARM64 translation

Each guest thread has its own Dynarmic translator. A block is translated when a
thread first reaches it, so new code costs the thread time once; a game engine's
main thread translates hundreds of thousands of blocks while it loads.

- Translation itself: the register allocator finds a value's host location from
  a hint instead of searching every register and spill slot, releases only the
  locations an instruction used, and copies no candidate lists; Release builds
  skip the IR verification pass and the perf-map names. Measured on Unity and
  Unreal libraries (`libunity.so`, `libil2cpp.so`, `libUnreal.so`), a block
  takes 8 to 11 µs instead of 17 to 26 µs.
- A thread's code cache reserves 1 GiB (it was 256 MiB) and commits what is
  used; a full cache discards every translation at once. A JIT's 16 MiB
  dispatch table and its constant pool only use memory where they are touched:
  about 1.3 MiB of memory a thread instead of 19 MiB, before any code.
- Translation ahead of execution (`direct/src/jit_warm.cpp`): one to three
  translator threads at below-normal priority compile blocks into a thread's
  translator while it runs (Dynarmic `Jit::Precompile`; the running thread links
  them at its next lookup, and has priority for the compiler). Threads of the
  same name, digits ignored (an engine's job workers), get the blocks that two
  of them executed. The blocks a game executes are recorded by library and
  offset in `<data>/jit-profiles/<package>.axrbjit`; in the next runs a thread
  gets those of its name from the last two runs, in the order they were first
  needed, up to 30,000 ahead of its progress, for as many threads of the name as
  executed them. A block compiled ahead reports its first execution (a 5-byte
  jump that becomes a nop), so the profile keeps code that is actually used.
  Speculation stops while less than 512 MiB of a thread's cache is free.

On Pinball FX VR's start (Unreal), with the profile of earlier runs, the game's
threads spent about half as long translating during the first 35 seconds. Set
`AXRB_DIRECT_JIT_WARM=0` to disable translation ahead of execution,
`AXRB_DIRECT_JIT_REPORT=<seconds>` to log translation statistics per thread
name more often (they are logged every 30 seconds as `I/jit`), and
`AXRB_DIRECT_JIT_THREADS=n` to choose the number of translator threads.

With Digitalis, the translator threads make first-tier regions
(`digitalis::precompile`); a region waits outside the code arena until its
thread reaches it, so unused code costs no arena space, and invalidations drop
those waiting from changed memory. Its profile is
`<package>.digitalis.axrbjit`. On Pinball FX VR's start with the profile, the
game's threads spent 0.5 s translating in the first 25 seconds instead of 3.1 s.
Digitalis already masks address tags only where needed and sizes its cache to
the machine; the code generation changes below are Dynarmic's.

The translated code itself (`direct/patches/dynarmic-translation.patch`):

- Scalar floating point stays in XMM registers. An S or D register is read as
  the vector's low lane where it is, and written with one `insertps`; Dynarmic
  moved every operand and result through a general-purpose register.
- A register the allocator must vacate moves to a free callee-saved register
  instead of a stack slot that is reloaded later.
- A conditional branch or select right after the flags were set (`cmp; b.cond`,
  `cmp; csel`) tests the host flags instead of reloading the stored NZCV with
  `sahf`.
- Loads and stores have no address range check (`fastmem_address_space_bits =
  64`: x86-64 faults on non-canonical addresses, and Dynarmic's fastmem handler
  takes the slow path), and the tag mask is kept in R14 instead of a 10-byte
  constant at each access.
- Only links to a block at or before the current one test for a halt: a loop of
  linked blocks always contains such a link.

Main-thread CPU time per frame at 120 Hz (SteamVR null driver,
`AXRB_TEST_SYNTHETIC_HMD=2`): North Star 7.0-7.5 ms before, 4.2-4.9 ms after;
Manta 5.2-5.4 ms, 4.1-4.3 ms; Pinball FX VR's game thread 7.0-7.5 ms, 5.1-5.9 ms
and its render thread about 7.0 ms, 5.0-5.7 ms. `AXRB_DIRECT_PROFILE_JIT=1` with
`AXRB_DIRECT_PROFILE` records the samples of translated code with their blocks'
host code, for an instruction-level profile.

## OpenGL ES

The Android 16 image ships ANGLE, which implements OpenGL ES 3.2 with Vulkan.
Direct sessions select it as the EGL driver (`ro.hardware.egl=angle`), so it
renders through the same Vulkan host bridge as Vulkan games. Without it, EGL
has no display and engines that can choose use Vulkan. The launcher setting
**OpenGL ES games** (on by default) and the compatibility profile option
`vulkanOnly` decide; `prepare_art_session.py --gles` enables it. Unity and
Unreal games that offer both APIs may then pick OpenGL ES, as they do on a
Quest; North Star, Batman: Arkham Shadow and Pinball FX VR keep Vulkan.

The OpenXR runtime finds ANGLE's Vulkan device behind a GLES session
(`EGL_ANGLE_device_vulkan`; Android's EGL loader hides ANGLE's extensions, so
the runtime calls ANGLE's own entry points in the loaded `libEGL_angle.so`).
Swapchain images are Vulkan images on that device: a 2D image is the
application's GL texture itself (`EGL_ANGLE_vulkan_image`); ANGLE imports only
one layer, so for texture arrays the application gets a GL array that is
copied on the GPU, layer by layer, into Vulkan images when it releases the
image. The frames then take the Vulkan path (GPU export, scaling, readback)
instead of `glReadPixels`; `glAcquireTexturesANGLE`/`glReleaseTexturesANGLE`
hand the images over and report their layouts, and the runtime's queue
submissions hold ANGLE's queue lock. GL rows start at the bottom, so these
images are flipped like `XR_FB_composition_layer_image_layout` requests. Depth
swapchains stay GL textures. `debug.axrb.gles_vulkan=0` restores the
`glReadPixels` path.

A `NativeActivity` (or any activity using `Window.takeSurface`) receives its
window surface from `HostWindow`, as `SurfaceView`s do, for
`eglCreateWindowSurface`. With `--host-bridges`, `direct/tools/test_art.py`
runs `gles_selftest.c` (a context, shaders, a framebuffer, read back) and
`gles_xr_selftest.c`, an OpenXR GLES session whose frames
`gles_xr_receiver.py` checks pixel by pixel.

Video textures: `MediaPlayer` and `AMediaCodec` decode with Media Foundation
on the host into RGBA frames per surface. A `Surface` made from an
application's `SurfaceTexture` is named after it, so both sides find the same
frames (`HostMedia.handleForName`); `direct/art/art_video.c` takes over the
consumer natives of `SurfaceTexture` (`updateTexImage`, `getTransformMatrix`,
`getTimestamp`, attach and detach). `updateTexImage` uploads the newest frame
into a 2D texture that an EGLImage makes the storage of the application's
`GL_TEXTURE_EXTERNAL_OES` texture, and leaves that texture bound as Android
does; the transform matrix is the usual vertical flip. `nativeInit` still runs
the platform's implementation (its function is taken from the ArtMethod and
must lie in `libandroid_runtime.so`; otherwise video in SurfaceTextures stays
off), because `Surface(SurfaceTexture)` needs its buffer queue. Frames are
copied on the CPU, which suits video sizes up to about 4K at 30 fps. Not
covered: Java `MediaCodec` (ExoPlayer), hardware buffers from
`AImageReader`/`EGL_ANDROID_image_native_buffer` (Vulkan engines import video
that way), and 32-bit (armeabi-v7a) games.

## Compatibility boundaries

This integrates real AOSP userspace and ART, but does not boot a complete Android
`system_server`, SurfaceFlinger or vendor service stack. Unsupported hardware and
platform services are still compatibility work. In particular, Meta/Ubisoft
account services, Play services, hardware DRM, split APK installation and full
Android multi-process execution are not supplied by this backend. OpenGL ES
runs through ANGLE on Vulkan (above). Host MediaPlayer currently decodes video, with game audio
handled separately through native audio APIs. Startup verification is not a
claim that every title, online feature or gameplay path works.

## Build and verification

`scripts/build/build_direct.ps1` builds and stages `out/direct/axrb-direct.exe`,
`art/axrb-bootstrap.dex`, `art/lib64` and `guest/lib64`. Build machines need an
NDK, `build-tools;35.0.0`, `platforms;android-36` and a JDK 21. The script downloads
and verifies the matched AOSP image for its NDK forwarding adapter, or accepts
`-ArtSysroot` pointing to a developer extraction of that image. Build the ARM64
OpenXR runtime first with `runtime/apk/build_apk.ps1 -Abi arm64-v8a`.
`scripts/build/installer.ps1` includes these files in launcher builds with
`artDirectEnabled` or `emulatorEnabled`.

The older managed interpreter remains in the source tree; its boot DEX is an
optional developer target (`AXRB_BUILD_LEGACY_BOOT=ON`) and is not the launcher
execution path. `direct_deps.ps1` supplies the pinned sources of Digitalis,
Dynarmic, mimalloc and zlib and the Boost and OpenXR headers. bc7e uses the prebuilt Windows objects in
`runtime/vulkan/texture/bc7e/win64` (`scripts/build/build_bc7e.py` regenerates them).

Run `direct/tools/test_art.py --help` for the native Linux/Binder, real ART/JNI
and framework regression probes. `--host-bridges out/direct` adds real Vulkan
image/memory tests and OpenSL ES buffer-queue/audio tests.
`python -m unittest discover -s direct/tests -p test_art_session.py` verifies
safe APK extraction and library-cache invalidation without an SDK.

Packaging validates payload hashes and round-trips the entire Direct payload
through the installer's actual NSIS extractor. The pinned 7-Zip BCJ filter avoids
unsupported ARM64 compression that previously omitted guest libraries silently.
The packaged reader and preparation script are also exercised with SDK, Java
and system Python removed from PATH. Launcher version is **2.0.0**.


## AXRB-Emulatorless build

The launcher is version 2.0.0. It installs as **AXRB-Emulatorless** with
application ID `org.axrb.emulatorless`, independently of AXRB:

- Program: `%LOCALAPPDATA%\Programs\axrb-emulatorless-launcher` (per-user installer).
- Launcher profile/library: `%APPDATA%\AXRB-Emulatorless`.
- Runtime and Android app data: `%LOCALAPPDATA%\AXRB-Emulatorless Runtime` by default.
- Downloads: `Downloads\AXRB-Emulatorless`.

The installer allows a custom program folder.

`launcher/core/build-profile.mjs` contains two build-time flags, both false in a
release, which then plays games through the HLE runtime. Installed user settings
and IPC requests cannot change them.

| Flag | What the build plays games with |
|---|---|
| none | the HLE runtime |
| `artDirectEnabled` | this direct mode |
| `emulatorEnabled` | the Android Emulator, with this direct mode beside it; adds its setup, UI, launch scripts and clock helpers |

Set one and rebuild with `scripts/build/installer.ps1 -Setup`. A package has the
files of one way only: a release contains no part of the ART-based mode, and
`launcher/core/hle-release-files.cjs` makes the build fail if one gets in. All
configurations keep the independent AXRB-Emulatorless identity. Automatic updates
from the original AXRB repository are disabled; configure a separate release
channel before enabling updates.

Someone who used a build with this mode and then installs a release keeps the
library and the downloads. The games have to be installed once, into containers.
Saves are not taken over: they stay in `direct\data` and `direct\sdcard` of the
runtime data folder, and the system root beside them can be deleted by hand.

The rest of this section describes a build with `artDirectEnabled`. Its first-run
screen accepts the system-library license and lets users browse for exact runtime-data and
game-download folders, prefilled with recommended defaults and reset controls.
It performs no emulator, SDK, AVD or hypervisor setup.
The Direct setup requires at least 6 GB of system RAM and states the GPU
requirement as Vulkan support, with no AMD/NVIDIA vendor gate. RAM is allocated
as needed; the 6 GB minimum does not reserve memory. The build profile selects
the Direct screen even if stale setup metadata contains an emulator phase.
The existing AXRB profile and saves are not migrated automatically. Direct APK
launches retain the existing patch/import and Windows graphics integration.
The Android system libraries still download on first launch; no developer SDK,
JDK or system Python installation is needed to run the packaged launcher.

The developer storage regression is `direct/tools/test_storage.py`. It builds
a small APK, launches it through the production AOSP bootstrap, then launches
a second process to verify private files, UTF-8 bytes, atomic rename, fsync,
SharedPreferences, a SQLite WAL transaction, and external app files. It also
checks cache writes/deletion and verifies the saved bytes from Windows. Use a
fresh `--work` directory, `--direct out/direct`, an extracted AOSP `--sysroot`,
and developer `--android-jar` / `--build-tools` paths. This verifies storage
APIs and restart persistence, not every game's save logic or power-loss recovery.

The regression also signals the launcher's real Direct stop event, writes
preferences with asynchronous `apply()` from `Activity.onStop`, and checks them
after restart. Shutdown drains AOSP `QueuedWork` after stop and destroy, matching
Android's handling of pending preference writes before the process exits.
