# Android apps on Windows: the container

The HLE runtime (`hle_runtime.md`) runs ordinary Android apps as well as
headset games. Its core knows one kind of device, a Windows PC with a window,
a mouse, a keyboard and speakers. Everything that belongs to Quest, OpenXR and
Meta's SDKs is a module, chosen per app and removable from the build.

The same core runs on macOS, with Cocoa windows, CoreAudio and MoltenVK
(`macos_build.md`).

This page is about that core: how to use it, how it is divided, what was tied
to XR before, and what it cannot do yet.

## Using it

`axrb-container.exe` (built beside `axrb-direct.exe`) installs and runs apps:

```
axrb-container info app.apk                what it is, whether it can run, which device it would get
axrb-container install app.apk [--obb DIR] installs or updates it; saved data stays
axrb-container list [--json]
axrb-container run com.example.app         in a window; the exit code is the app's
axrb-container run com.example.app --detach
axrb-container stop com.example.app
axrb-container clear com.example.app       deletes what the app saved
axrb-container uninstall com.example.app
```

`install`, `set` and `run` take settings; `run`'s hold for one session:

| Option | Values | Without it |
|---|---|---|
| `--profile` | `desktop`, `phone`, or a module's (`quest3`) | the module's; `phone` for an app whose first activity is portrait; else `desktop` |
| `--module` | `none`, or names (`xr`) | by what the APK contains |
| `--display` | `window`, `headless`, `none` | the module's; else `window` |
| `--size`, `--density` | `1280x800`, `160` | the profile's, adapted to the monitor's scale |
| `--audio` | `device`, `none` | `device`: WASAPI, or CoreAudio on macOS |
| `--launch` | an activity's class | the launcher activity |

What follows `--` goes to `axrb-direct` unchanged (`--input-script`, `--env`,
`--prop`, `--time-limit`).

It needs a JDK 21 (`--jdk`, `AXRB_JDK`, `JAVA_HOME` or an installed one).
Containers are in `%LOCALAPPDATA%\AXRB\containers`, or `--root` or
`AXRB_CONTAINERS`:

```
<root>\<name>\container.txt   what is installed, and its settings
              app\            base.apk, app.jar (its converted code), obb\
              data\           what the app wrote
              log.txt         the last session run with --detach
```

An update is put together beside the installed version and takes its place in
one step. A container runs once at a time. After an update of the runtime the
app's code is converted again at the next start. `list --json` and
`info --json` are for programs.

**A container is not a sandbox.** It keeps apps' files and settings apart. An
app's code runs in a normal process with the rights of the user who started
it; the translator does not confine it. Run only apps you trust.

### The launcher

`launcher/` plays games through `axrb-container`, unless a flag of
`launcher/core/build-profile.mjs` (`emulatorEnabled`, `artDirectEnabled`) brings
back an older way. The code is the macOS launcher's (`launcher/core/hle.mjs`,
`hle-deps.mjs`); what differs on Windows:

- First-run setup asks for the runtime data folder and the downloads folder. It
  downloads Eclipse Temurin 21 (205 MB) if that Java is not there, and, if
  the user wants OpenGL ES and accepts Google's license, the Android Emulator
  package (420 MB), of which it keeps ANGLE. Both are pinned by SHA-256 and go
  to `hle-deps` in the runtime data folder.
- Containers are in `containers` in that folder, not in this tool's default
  place, so that games and saves are on the drive the user chose and a portable
  launcher keeps them in its folder. `AXRB_CONTAINERS` names another place.
- It looks for a JDK in `AXRB_JDK`, `JAVA_HOME`, its own folder and Program
  Files, takes only a 64-bit 21, and hands it to `axrb-container` as `AXRB_JDK`;
  the same for ANGLE and `AXRB_ANGLE_DIR`. A packaged launcher takes only the
  Java its runtime was built with (`java` in `resources\hle\distribution.json`:
  version and vendor), or what a developer names with `AXRB_JDK`: the classes in
  `java-base-patch.jar` replace that Java's own and may not fit another update.
- ANGLE needs `vulkan-1.dll` of the emulator package beside its two libraries,
  because it looks for a Vulkan loader only there. Without it the runtime takes
  ANGLE's Direct3D 11 backend, which has OpenGL ES 3.0 only and left the test apps
  `gles` and `glview` black. The log says which one is used (`EGL 1.5 on Vulkan`).
- A game with the `xr` module needs an active OpenXR runtime
  (`XR_RUNTIME_JSON`, or `ActiveRuntime` in the registry). Without one Play says
  so and does not start the game.
- The store APK is installed as it is. Of a game that was patched with OVRPort
  for the older ways, the original is installed if it is still there.

A packaged launcher carries the runtime in `resources\hle`:

```
bin\           axrb-container.exe, axrb-direct.exe, openxr_loader.dll
framework\     framework.jar, framework-res.apk, java-base-patch.jar,
               axrb-converter.jar and its libraries in lib\
guest\lib64\   libaxrb_libc.so, libaxrb_extra.so, libaxrb_nativeactivity.so,
               libaaudio.so, libOpenSLES.so
```

`scripts/build/build_hle.ps1` builds and stages it in `out\hle`, and
`scripts/build/build-launcher.ps1 -Setup` makes the installer.

`npm start` in `launcher/` uses `build/direct/Release`; `AXRB_HLE_BIN` names
another build. `AXRB_HLE_ISOLATE_DEPS=1` ignores what is installed on the PC, to
test the first-run setup.

### OpenGL ES

Windows has no OpenGL ES. The runtime uses ANGLE's `libEGL.dll` and
`libGLESv2.dll`, which it looks for in `AXRB_ANGLE_DIR`, in `angle` beside the
program, and in the Android SDK's emulator (`emulator\lib64\gles_angle`). It
does not ship them. Without them apps get no EGL display; Vulkan and Android's
own drawing work.

## How it is divided

```
axrb-container.exe   container_tool.cpp        install, run, stop
        |
axrb-container-core  (static library: no guest, no JVM)
   app_traits        what an APK says about itself
   device_profile    the device an app sees
   module            the optional parts in this build
   container_plan    app + request -> device, modules, display, audio
   container_store   the installed apps
        |
axrb-direct.exe      runtime.cpp starts the app by the plan
   core              loader, libc/libm/libz, libandroid, libvulkan, libgles,
                     JVM and framework, display, input, audio, network, files
   xr/ (module)      libopenxr_loader, libaxrb_openxr_runtime,
                     libovrplatformloader, the Quest 3 profile,
                     com.axrb.xr (Java)
```

All in `direct/src/hle`.

**The plan** (`container_plan.h`) is the only place that decides. It is a pure
function of what the APK contains and what was asked for, so the tool, the
runtime and the tests agree. The runtime logs it at the start:

```
com.example.app: desktop device, modules: none (no module needed)
com.meta.samples.NorthStar: quest3 device, modules: xr (xr: activity category com.oculus.intent.category.VR)
```

**A device profile** (`device_profile.h`) is data: identity, screen, memory,
features and properties. Build fields, system properties, `PackageManager`
features and `AConfiguration` all come from it.

**A module** (`module.h`) adds what one family of apps needs: how to recognise
them, their device and display, libraries that replace the APK's, and Java
providers. To add one, describe it in a file of its own, list it in
`modules()` and register its libraries in `module_libraries.cpp`. The core
does not change.

**`AXRB_HLE_XR=OFF`** (CMake) builds the runtime without the XR module, the
OpenXR headers and `openxr_loader.dll`.

### Display, input and audio

`display.h` has three kinds, all with the same views, layout and input path:

- `window`: a desktop window. The mouse is a finger (left button), the wheel
  scrolls, the keyboard sends key events and text, Escape or the
  mouse's back button is BACK, and the window can be resized.
- `headless`: the same picture in memory, for tests and servers.
- `none`: views are laid out but not drawn, for apps that show themselves
  elsewhere. The XR module uses it.

A picture has layers: the views of all windows, and the surfaces beneath them
(`SurfaceView`, `NativeActivity`) that software, Vulkan or OpenGL ES fill.
Every producer of frames is held to the display's refresh rate with two frames
ahead (`display_frame_turn`), as Android's queue of buffers does.

Java's message loop also serves the descriptors native code gives its thread's
`ALooper`, and `AChoreographer` (`looper_watch`).

Input goes from the display's thread through a queue to the app's main thread,
then to the views (`ViewRootImpl`) or to native code (`AInputQueue`). Keys
native code leaves unhandled go back to the views.

Audio is WASAPI, or silent with the same timing.

### Scripts

`--input-script FILE` drives an app without a person, in any display kind
(`input_script.h`):

```
wait 500
tap 100 246
type Hello
key ENTER
screenshot typed.png
close
```

`answer Allow` presses that button of a dialog in an app without a display.
A command that cannot be carried out makes the run exit with 9; an app that
ends by an uncaught exception, with 10.

## What was tied to XR

The audit before the change, and what became of each point:

| Part | Before | Now |
|---|---|---|
| App start (`runtime.cpp`) | package, activity and label from the command line; every app started as a Quest game | read from the APK (`app_traits`); wrong ABI and missing launcher activity are reported before anything runs |
| Host libraries (`hle.cpp`) | OpenXR and Meta's Platform SDK registered for every app and in front of the APK's copies | only with the XR module |
| Device identity (`props`, `Build`) | Quest 3 written in several places | one profile; the core's own is "AXRB Container" |
| System features | a fixed list with VR head tracking and `oculus.*` | the profile's |
| Memory | 8 GiB reported to every app | the PC's; the cap is the Quest profile's |
| Display metrics, `AConfiguration` | the Quest's panel | the display's, following resizes |
| Windows and views | laid out, never drawn; dialogs were logic only | drawn (Direct2D) into a window or memory, with themes, dialogs and toasts |
| Surfaces | one mirror window for Vulkan | layers for software, Vulkan and OpenGL ES |
| Input | none; games read controllers through OpenXR | pointer, wheel, keyboard and text for views and native code |
| OpenGL ES | stubs that said there is no display | ANGLE, for native code and Java (`EGL14`, `GLES20`-`GLES32`, `GLSurfaceView`); still none for headset apps |
| `AChoreographer` | null | frame callbacks at the display's rate |
| Content providers | the OpenXR runtime broker built into `ContentResolver` | announced by the module |
| Audio | WASAPI | WASAPI or silent |
| APK/DEX conversion, ELF loading, translation, libc, files, network | not tied to XR | unchanged |
| Life cycle | the caller put the command line together | `axrb-container` |

The translator, the loader and libc are the same code for both kinds of apps.

## Tests

```
ctest --test-dir build/direct -C Release            container-core and the runtime's own tests
python direct/tests/container/test_container.py     apps, headless
python direct/tests/container/test_container.py --display window
```

`test_container.py` builds small apps (`build_apps.py`; it needs the Android
SDK, an NDK and a JDK), runs them with scripts and checks what they report and
the pixels of their screenshots: views, dialogs and a second activity; a
`SurfaceView`; native code with files, sockets and threads; `NativeActivity`
with software, Vulkan and OpenGL ES; Java-only OpenGL ES; video and audio;
hardware buffers; databases, services, broadcasts, system calls and DEX loaded
at run time; both profiles; saved data; an app for another processor; and `axrb-container` from install to
uninstall. The tests of Vulkan and OpenGL ES measure frame rates and fail while
the monitor sleeps: Windows then composes about 4 frames a second.

The XR side is checked with `direct/tests/xr/test_xr.py` and, for whole games,
`direct/tools/hle/run_game.py` (`hle_runtime.md`).

## Limits

- The framework is AXRB's own and implements part of Android 12L. Apps on
  AppCompat, Material or Compose, which use much more of it, mostly need
  classes or resources that are missing. The log names them.
- One APK per app: no split APKs. arm64-v8a or Java only.
- `WebView` shows no pages, and `TextureView` and
  `ListView` show nothing, and there is no camera.
- What of Android's public API is not implemented does nothing and is logged once
  (`hle_runtime.md`, "Java").
- No Google Play services.
- One pointer: no multitouch. No gamepads outside OpenXR.
- Minimising the window does not pause the activity.
- ASTC textures work with Vulkan (transcoded), not with OpenGL ES.
