# The HLE runtime on macOS, streaming to a headset with RinCast

AXRB's HLE runtime (`hle_runtime.md`, `windows_container.md`) runs on macOS as
`axrb-hle`: Android apps in a window, and Quest games in a headset that RinCast
streams to. There is no emulator, no Android system image and no SteamVR.

```
 the game's arm64 libraries        host code                          RinCast on the same Mac
 ┌───────────────────────┐   ┌───────────────────────────┐        ┌──────────────────────┐
 │ translated (Dynarmic) │──►│ libc, JNI, Vulkan, GLES…  │        │                      │
 │ Java: HotSpot, JDK 21 │   │ OpenXR (hle/xr/rincast)   │ frames │ encodes, sends to    │
 └───────────────────────┘   │ MoltenVK ─► IOSurfaces    │───────►│ Quest or PICO        │
                             │ ANGLE (Metal) ─► the same │◄───────│ tracking, buttons    │
                             └───────────────────────────┘        └──────────────────────┘
```

> **Status (December 2026):** built and tested on two Macs: a virtual machine
> with macOS 26 on arm64, and a MacBook Pro with an M1 and 8 GB (macOS 27.2,
> built with `-j2`, the emulator's ANGLE). On the M1 the native tests pass; the
> container tests pass except `test_buffers_in_opengl_es` (this ANGLE has no
> `GL_EXT_multisampled_render_to_texture`, and a window surface read by an
> `AImageReader` comes back black; external textures as 2D work); the RinCast
> test passes with Vulkan, not with OpenGL ES (see "What is missing"). The XR
> test app ran from the launcher through RinCast's streamer to its simulated
> headset: HEVC from VideoToolbox, IOSurfaces by Mach port, about 22 ms from
> tracking to picture. Not tried yet: a real game, a real headset, an Intel Mac.
> "First run" below goes from the smallest test to a game in the headset.

## What it needs

macOS 13.3 or later, on Apple Silicon or Intel. 8 GB of memory are enough to
build with `-j3`; without a limit the translator's sources fill them.

```sh
xcode-select --install
brew install cmake ninja python openjdk@21 molten-vk
brew install --cask android-commandlinetools
export JAVA_HOME="$(brew --prefix openjdk@21)/libexec/openjdk.jdk/Contents/Home"
export ANDROID_HOME="$HOME/Library/Android/sdk"
sdkmanager --sdk_root="$ANDROID_HOME" "platforms;android-36" "build-tools;35.0.0" "ndk;29.0.14206865" "emulator"
```

| For | Taken from |
|---|---|
| Vulkan | MoltenVK |
| OpenGL ES | ANGLE's `libEGL.dylib` and `libGLESv2.dylib`, from the Android `emulator` package |
| Java | a JDK 21. Its `libjvm.dylib` is loaded at run time |
| AXRB's Android framework | the SDK's `platforms;android-36` and `build-tools;35.0.0` |
| the few arm64 libraries of AXRB's own | the NDK, version 29: the build takes parts of its C library by name |

None of it is part of AXRB, and AXRB ships none of it.

## Build

From the repository's root:

```sh
./scripts/build/direct_deps.sh                      # third_party: Dynarmic with AXRB's patches, Boost, mimalloc, zlib, OpenXR headers
cd direct
cmake --preset macos
cmake --build --preset macos -j3
cd ..
python3 direct/framework/build.py --out build/macos/framework
```

`build/macos/bin` then has `axrb-hle` (the runtime), `axrb-container` (installs
and starts apps) and the tests. Both find `build/macos/framework` and
`build/macos/guest` by themselves.

Run `framework/build.py` again after an update of the JDK: `java-base-patch.jar`
is made from that JDK's classes.

The programs are signed ad hoc by the linker, which is all a program run on the
Mac that built it needs. To give it to others with the hardened runtime it needs
the entitlements `com.apple.security.cs.allow-jit` and
`com.apple.security.cs.disable-library-validation` (MoltenVK, ANGLE and the JDK
have other signatures).

Useful CMake variables:

The preset targets macOS 13.3 because Apple's libc++ marks floating-point
`std::to_chars` (used by `std::format`) as available from that release.

| Variable | Meaning |
|---|---|
| `AXRB_GUEST_PREBUILT` | the `guest` directory of another build, a Windows one included, instead of building it with the NDK |
| `AXRB_NDK`, `AXRB_JDK`, `AXRB_VULKAN_HEADERS` | where they are, if not found |
| `AXRB_HLE_XR=OFF` | without the XR module |

The build is for the Mac's own processor. The preset `linux` builds the same
code without a window; it exists to test the port, not to play.

### Sources that are not committed

To take a Windows working copy to the Mac as it is, in Git Bash in the
repository's root (`third_party` is left out; `direct_deps.sh` fetches it):

```sh
git ls-files -co --exclude-standard -z | tar --null -T - -czf ../axrb-src.tar.gz
```

## First run

Each step needs the ones before it.

**1. The unit tests** (under a minute). They cover the platform layer (memory with
`MAP_JIT`, faults, threads, sockets, clocks), the canvas on CoreGraphics, arm64
test programs in the translator, and the bridge to RinCast.

```sh
ctest --test-dir build/macos --output-on-failure
```

**2. Test apps**, without a window: Java views, native code, Vulkan, OpenGL ES,
SQLite, networking. Screenshots and logs are in `build/macos/ct/runs`.

```sh
python3 direct/tests/container/test_container.py --build build/macos --work build/macos/ct
python3 direct/tests/container/test_container.py --build build/macos --work build/macos/ct --display window -k native_vulkan
```

The media test is skipped (see "What is missing").

**3. XR against a stand-in for RinCast**: every kind of composition layer and an
OpenGL ES app, checked by their pixels.

```sh
python3 direct/tests/rincast/test_rincast_xr.py --build build/macos --work build/macos/rc
```

**4. An app in a window:**

```sh
build/macos/bin/axrb-container install some-app.apk
build/macos/bin/axrb-container run com.example.app
```

**5. A game in the headset.** RinCast's streamer runs on the same Mac, started
from Terminal, not over SSH (Mach ports need the login session). Its
`docs/macos-streamer.md` has its build and a test without a headset. Connect
the headset first: games ask for one when they start.

```sh
build/mac-arm64/rincast-streamer                          # in RinCast's repository
build/macos/bin/axrb-container install game.apk --obb path/to/obb-folder    # or --move-obb: no copy
build/macos/bin/axrb-container run com.example.game
```

The log should have `host Vulkan loader ready (…libMoltenVK.dylib…)`, for an
OpenGL ES game `ANGLE from …`, then `connected to RinCast:` with the headset, the size of
an eye, the refresh rate and `surfaces by app.rincast.axrb-bridge.<pid>`, and
`composing pictures of …`. With `--detach` it goes to `log.txt` in the container's
folder, `~/Library/Application Support/AXRB/containers/<name>`.

**6. The launcher.** On macOS the launcher installs and plays games with
`axrb-container` (`launcher/core/hle.mjs`), not with the ART-based direct mode
or an emulator. It needs Node.js 22 or later:

```sh
cd launcher
npm ci
npm start
```

Its setup screen lists what the runtime needs and where it found it: this
build's `build/macos/bin` (or `AXRB_HLE_BIN`), the framework and guest
libraries, a JDK 21, MoltenVK and, optionally, ANGLE and a running RinCast
streamer. A packaged DMG (`docs/macos_dmg.md`) bundles the runtime and
MoltenVK; first launch can install Temurin 21 and ANGLE without Homebrew. **Import APK** adds a game, **Install** puts it in a container (with
its expansion files) and **Play** starts it; a game whose APK changed is
installed again first. The store APK runs as it is: no ovrport patch is
needed. Containers already on the Mac appear in the library by themselves.
The Quest tab, the emulator, Quest Bridge and the performance scan are Windows
features and are not shown.

A window on the Mac shows the left eye meanwhile, cut to the window's shape. It
costs the headset nothing while it is hidden or minimized, and closing it ends
the game. `AXRB_XR_GAMEPLAY_WINDOW=0` (in the launcher: Settings, Gameplay
window) leaves it out.

## How the parts work

### OpenXR without a runtime: `direct/src/hle/xr/rincast`

On macOS AXRB is the OpenXR runtime itself. `rincast_axrb_bridge.h` is the
interface to RinCast: a self-contained C header, the same file in both projects.
A Unix socket carries length-prefixed messages (magic `RCAX`, version 1):

| Message | Direction | What |
|---|---|---|
| `HELLO`, `CONFIG` | both | versions, the app; eye resolution, refresh rate, fields of view, the headset |
| `SWAPCHAIN_REGISTER` | to RinCast | the eye images, `IOSurface`s: as Mach ports, or by id if there is no Mach service |
| `FRAME_SUBMIT`, `FRAME_RELEASE` | both | a picture with the pose it was drawn for; the image is free again |
| `TRACKING_STATE` | to AXRB | poses, buttons, hands. Normally read from shared memory, which costs no system call |
| `HAPTIC_EVENT` | to RinCast | vibration |

The game's layers (projection, quad, cylinder, equirect, cube) are composed on
MoltenVK into a ring of images backed by IOSurfaces. Nothing passes through the
CPU, and RinCast's Metal encoder reads those images directly.

Frames are paced to the headset's grid, which RinCast sends with the tracking.
RinCast's space is the user's room, with its middle where the headset's play
area has it. `STAGE` is that space. `LOCAL` and `LOCAL_FLOOR` start where the head
is when the headset is put on, and again when RinCast recentres, as on a Quest.
Games that allow a few metres around their start (North Star turns everything
beyond black) depend on it.

If RinCast goes away the game keeps running and is connected again when it comes
back.

| Variable | Meaning |
|---|---|
| `AXRB_XR_BACKEND` | `rincast` (default on macOS) or `system`: another OpenXR runtime, through a `libopenxr_loader.dylib` beside the program |
| `RINCAST_BRIDGE_SOCKET` | the socket, `/tmp/rincast-axrb-bridge.sock` by default. The same value for both programs |
| `AXRB_RINCAST_WAIT` | seconds a starting game waits for RinCast and a headset (10) |
| `AXRB_RINCAST_PROBE` | `x,y x,y …`: logs the composed picture's colours at these points. For tests |

### Vulkan: MoltenVK

The game's Vulkan calls go to MoltenVK. The first of these that exists is
loaded: `AXRB_VULKAN_LIBRARY`; `libMoltenVK.dylib` beside the program, in
`../Frameworks`, `$VULKAN_SDK/lib`, `/opt/homebrew/lib`, `/usr/local/lib` and
the Android SDK's `emulator/lib64/vulkan`; then `libvulkan.1.dylib` in the same
places. MoltenVK is preferred to the Vulkan loader because it needs no manifest.

- Windows are `CAMetalLayer`s (`VK_EXT_metal_surface`).
- The images RinCast gets are made from IOSurfaces
  (`VkImportMetalIOSurfaceInfoEXT`), so image and IOSurface are the same memory.
- Where a device has `VK_KHR_portability_subset` AXRB enables it; apps do not
  ask for it.
- Textures: Apple's GPUs read ASTC and ETC2 themselves. On Intel Macs AXRB
  transcodes them to BC, as on Windows. BC7 is encoded by a slower portable
  encoder there (`bc7_portable.cpp`).

### OpenGL ES: ANGLE on Metal

Looked for in `AXRB_ANGLE_DIR`, in `angle` beside the program, in the Android
SDK's `emulator/lib64/gles_angle`, and in an installed Chrome, Edge or Chromium.

An OpenGL ES game's eye images are made by MoltenVK as well and exported as
Metal textures (`VkExportMetalTextureInfoEXT`), which ANGLE draws to
(`EGL_ANGLE_metal_texture_client_buffer`). There is no copy between the two. `EGL_ANGLE_iosurface_client_buffer` would do the same without
Vulkan, but has neither sRGB formats nor mip levels, which games use.

The two draw on queues of their own. With `EGL_ANGLE_metal_shared_event_sync`
the GPU keeps them in order. The emulator's ANGLE (checked: build 17187113) does
not have that extension; AXRB then waits for the GPU with `glFinish` at the end
of each frame, which costs time. If an OpenGL ES game is slow, try a newer ANGLE:

```sh
export AXRB_ANGLE_DIR="/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/Versions/Current/Libraries"
```

### Translated code on Apple Silicon

The game's arm64 code is translated on Apple Silicon too. It expects 4 KiB
pages, Linux system calls and `TPIDR_EL0` for itself, which macOS does not give
to a process. Dynarmic's arm64 backend is AXRB's patch
`direct/patches/dynarmic-arm64-host.patch`.

- Translated code is in `MAP_JIT` memory. A thread switches it between writing
  and running with `pthread_jit_write_protect_np`, and clears the instruction
  cache with `sys_icache_invalidate`.
- The Mac's pages are 16 KiB. The rules that hide this from the game are in
  `src/platform/pages.h`.
- Faults are POSIX signals, not Mach exceptions, because HotSpot, Dynarmic and
  AXRB each take their own and pass on the rest.
- `AXRB_DIRECT_PAGE_GRANULE=16384` makes another system behave as with 16 KiB
  pages.

### Where it is in the sources

| | |
|---|---|
| `src/platform/` | what the runtime needs of an operating system. `os.h`, `pages.h`, `faults.h`, `sockets.h`, `atomics.h` are the interfaces; `*_posix.cpp`, `os_macos.cpp`, `os_linux.cpp` and `*_windows.cpp` the implementations |
| `src/hle/display_macos.mm`, `question_macos.mm` | windows, keyboard, mouse, dialogs |
| `src/audio_macos.cpp` | CoreAudio, AudioQueue for the microphone |
| `vm/framework-host/src/render_macos.mm` | `android.graphics.Canvas` on CoreGraphics and CoreText |
| `src/hle/xr/gles_share_metal.cpp` | the images ANGLE and MoltenVK share |
| `src/hle/xr/rincast/` | the OpenXR runtime for RinCast |
| `cmake/unix.cmake` | the build |

## What is missing

- **Media codecs.** `MediaPlayer`, `MediaCodec` and `MediaExtractor` refuse
  every file, as on a device without the codec. Games that start with a video
  skip it, or stop there. Uncompressed audio and everything a game mixes itself
  is not affected.
- Tools for Windows: the sampling profiler, Digitalis
  (`AXRB_DIRECT_TRANSLATOR`), the ART-based direct mode. The launcher runs
  (step 6), without its Windows features.
- **OpenGL ES multisampling.** The emulator's ANGLE on Metal (build
  `fbf66f49c7cc`) has no `GL_EXT_multisampled_render_to_texture`, which most
  Quest games that use OpenGL ES draw with, even though AXRB asks ANGLE for it.
- Extra projection layers with a pose of their own are corrected for rotation
  only, and hand joints have no velocities.
- **OpenGL ES in the headset.** ANGLE on Metal has no `GL_OVR_multiview2`,
  which games draw both eyes with. Vulkan games are not affected.
- Pictures in a `SurfaceTexture`: ANGLE on Metal has no external textures.
  Hardware buffers work, as copies.
- What MoltenVK lacks: geometry shaders, and tessellation in some forms.

## When something doesn't work

| What you see | What it means |
|---|---|
| `no Vulkan: install MoltenVK …` | None of the places above has it. `brew install molten-vk` |
| `OpenGL ES needs ANGLE …` | The same for ANGLE. Install the SDK's `emulator`, or set `AXRB_ANGLE_DIR` |
| `no JDK 21` | `brew install openjdk@21`, or name one with `--jdk` or `AXRB_JDK` |
| `RinCast is not there` | No streamer listens on the socket, or no headset connected within `AXRB_RINCAST_WAIT` seconds |
| `no Mach service …`, or `surfaces by id,` | One of the two programs was started over SSH or as another user |
| macOS says a library cannot be checked for malware | It was downloaded with a browser: `xattr -d com.apple.quarantine <file>` |

`AXRB_DIRECT_LOG` and the other variables of `hle_runtime.md` work as on
Windows. For a crash, send the runtime's log and the report macOS writes to
`~/Library/Logs/DiagnosticReports`.
