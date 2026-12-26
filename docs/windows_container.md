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
axrb-container install app.apk             installs or updates it; saved data stays
    --obb DIR                              with a copy of the expansion files in DIR
    --move-obb DIR                         with DIR itself: no copy, but DIR is gone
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
| `--textures` | `exact`, `small`, `off` | `exact`: ETC2 textures of OpenGL ES lose nothing. `small` needs less graphics memory (`hle_runtime.md`, "OpenGL ES") |
| `--size`, `--density` | `1280x800`, `160` | the profile's, adapted to the monitor's scale |
| `--audio` | `device`, `none` | `device`: WASAPI, or CoreAudio on macOS |
| `--code-cache` | `on`, `off` | `off`. Experimental, x64 Windows only: keeps an app's translated code, for shorter starts from the second one on (`hle_runtime.md`). Up to 512 MiB per app; `set` with `off` or `""` deletes it |
| `--launch` | an activity's class | the launcher activity |

What follows `--` goes to `axrb-direct` unchanged (`--input-script`, `--env`,
`--prop`, `--time-limit`).

It needs a JDK 21 (`--jdk`, `AXRB_JDK`, `JAVA_HOME` or an installed one).
Containers are in `%LOCALAPPDATA%\AXRB\containers`, or `--root` or
`AXRB_CONTAINERS`:

```
<root>\<name>\container.txt   what is installed, and its settings
              app\            base.apk, app.jar (its converted code), obb\
              data\           what the app wrote; with --code-cache on also
                              data\code-cache, its translated code, which the
                              app itself cannot reach
              log.txt         the last session run with --detach
```

An update is put together beside the installed version and takes its place in
one step. Without `--obb` or `--move-obb` it keeps the expansion files.

A headset game's expansion files are often 5 to 19 GB. `--obb` copies them: the
app may write to its files and yours never change, but the installation takes
as long as the copy does and they are on the disk twice. `--move-obb` renames
the folder into the container, which takes no time and no space; `uninstall`
then deletes it with the app. The folder has to be on the containers' volume and
hold no links. If the installation fails or is interrupted, it stays where it
was.

The tool makes no hard links to the files in `DIR`. A link is the file itself, so
an app's writes (system calls, `java.io`, `java.nio`, SQLite) would change yours,
and replacing yours would change the installed app.

A container runs once at a time. After an update of the runtime the
app's code is converted and translated again at the next start. `list --json` and
`info --json` are for programs.

**A container is not a sandbox.** It keeps apps' files and settings apart. An
app's code runs in a normal process with the rights of the user who started
it; the translator does not confine it. Run only apps you trust.

### The launcher

`launcher/` plays games through `axrb-container`, unless a flag of
`launcher/core/build-profile.mjs` (`emulatorEnabled`, `artDirectEnabled`) brings
back an older way. The code is the macOS launcher's (`launcher/core/hle.mjs`,
`hle-deps.mjs`); what differs on Windows:

- First-run setup asks for the runtime data folder and the downloads folder. If
  the user wants OpenGL ES and accepts Google's license, it downloads the Android
  Emulator package (420 MB, pinned by SHA-256) and keeps its ANGLE in `hle-deps`
  in the runtime data folder.
- Containers are in `containers` in that folder, not in this tool's default
  place, so that games and saves are on the drive the user chose and a portable
  launcher keeps them in its folder. `AXRB_CONTAINERS` names another place.
- A packaged launcher brings its Java along, the one its runtime was built with:
  the classes in `java-base-patch.jar` replace that Java's own, and beside the
  others of another update of Java 21 it may not even start. Only `AXRB_JDK` goes
  before it. In a source checkout the launcher looks in `AXRB_JDK`, `JAVA_HOME`
  and Program Files and takes only a 64-bit 21. It hands `axrb-container` what it
  found as `AXRB_JDK`; the same for ANGLE and `AXRB_ANGLE_DIR`.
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
jdk\           Java 21 without the JDK's tools (jlink)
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

ANGLE keeps a program's compiled pipelines in its binary (`glGetProgramBinary`).
NVIDIA's driver adds 2 MB of its own to them once its shader cache on disk has
grown, which made the first draw with every program 65 ms longer. Binaries leave
data of more than 1 MB out (`hle/angle_vulkan.cpp`): the driver finds the
pipelines in its cache. `AXRB_DIRECT_GLES_TRIM_BINARIES=0` puts it back.

ANGLE keeps `GL_STATIC_DRAW` buffers where the processor cannot write, so an app
that maps one for every batch it draws (cocos2d-x 3.11 to 3.17 does) would wait
for the graphics card each time. The runtime notices such buffers and gives ANGLE
`GL_DYNAMIC_DRAW` for them (`hle/gles_streams.h`); the app still reads back its
own hint. `AXRB_DIRECT_GLES_STREAMS=0` turns this off. Integrated GPUs do not
need it.

ANGLE before 2.1.25992 does not survive textures on two threads whose contexts
share nothing, such as two `GLSurfaceView`s. The SDK's emulator still has such a
version. With it, the runtime lets all contexts of an app take turns, as those
that share objects do anyway. `AXRB_DIRECT_GLES_TAKE_TURNS=0` turns this off.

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

**A setting** of a container (`container_store.h`) is a text in
`LaunchSettings` and its line in the table in `container_store.cpp`. The
record, the options of `install`, `set` and `run`, the help and the command
line for `axrb-direct` follow from the table. `info` shows what the plan made
of the settings.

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

Direct2D draws into a bitmap in place only if its width and height are even.
All others it copies out and back for every frame. So the bitmap of the views,
and that of a `SurfaceView`'s canvas, get an unused column or row if theirs are
odd (`Graphics::KeepEven`). `AXRB_DIRECT_EVEN_CANVAS=0` turns this off.

A picture has layers: the views of all windows, and the surfaces beneath them
(`SurfaceView`, `NativeActivity`) that software, Vulkan or OpenGL ES fill.
The framework draws all views again for every frame, but on Windows only the part
that differs is really drawn, copied and shown: the calls of the canvas are kept
until the frame is complete and compared with those of the frame before
(`ui_frame.h`). `AXRB_DIRECT_REDRAW=0` turns this off, and `check` also draws every
frame as a whole and logs pixels that differ.

Every producer of frames is held to the display's refresh rate with two frames
ahead (`display_frame_turn`), as Android's queue of buffers does.

Bitmaps are kept as Direct2D has them, with blue first. For OpenGL ES textures
(`GLUtils`), `copyPixelsToBuffer`, `copyPixelsFromBuffer` and
`AndroidBitmap_lockPixels` they are converted in one pass
(`hle/bitmap_pixels.h`). `AXRB_DIRECT_QUICK_PIXELS=0` converts them step by
step, as before; the bytes are the same.

The host has 32 bits per pixel whatever the `Bitmap.Config`. Apps get the sizes
and bytes of Android: one byte for `ALPHA_8`, two for `RGB_565`, eight for
`RGBA_F16`. `RGBA_1010102` has Android's layout too, but only the host's eight
bits of each colour. An `ALPHA_8` bitmap is drawn in the colour of the paint.
`Bitmap.reconfigure` and `BitmapFactory.Options.inBitmap` keep the `Bitmap`
and the size of its allocation; the host gets new pixels if width or height
change.

A colour filter or tint draws a filtered copy of the bitmap
(`hle/color_filter.h`), kept until the bitmap, the part of it or the filter
is another. `BitmapShader` is a bitmap brush of Direct2D; the renderers of macOS
and Linux paint the plain colour instead. For a `ComposeShader` the canvas draws
its two shaders into a bitmap as large as the shape, and paints with that. The
same goes for a `SweepGradient` (`hle/sweep_gradient.h`), whose bitmap is kept
when the same place is painted a second time in a row.

The host's canvas only knows `SRC_OVER`. With another `Xfermode` or `BlendMode` a call
draws into a bitmap of its own, which `graphics_natives.cpp` blends with what is
there. `Canvas.saveLayer` draws into a bitmap until `restore`. A view with a layer
type, and a window over another, get such a layer only if they have a layer paint
or use a mode themselves (`View.draw`): every frame draws all views again, so
other layers would only cost time. `AXRB_DIRECT_BLEND=0` turns all of this off:
modes, `ComposeShader` and `SweepGradient` are ignored, and a layer only gives its
alpha to what is drawn in it.

`Canvas.clipPath` and a view's `setClipToOutline` clip to the shape itself, with
smooth edges. `Canvas.java` keeps the paths of the clip and hands them on with
each call (`DrawState::paths`). On Windows `render.cc` makes one Direct2D layer
for each path, which stays for as long as the calls have that path. The renderer
for macOS leaves the paths out, so there `graphics_natives.cpp` puts back what lies
outside after each call. The one for Linux draws no paths and clips to their
bounds. As on Android only outlines that are rectangles or have one corner radius
clip a view. A window clips to its background if the theme sets
`windowClipToOutline`, as `Theme.Material` does. `clipRect` in a turned or skewed
space, such as that of a view with a rotation, clips to such a path too, without
smooth edges. A call that draws within the rectangle goes without the path: that
saves the layer, and the edges of a turned view stay smooth.
`AXRB_DIRECT_CLIP_PATHS=0` clips to the bounds everywhere and leaves outlines
alone; `pixels` makes Windows do as macOS does, for tests.

The alpha of a view belongs to all of it: what lies below in the view does not
show through what lies above. As on Android that goes for views whose
`hasOverlappingRendering` says so; the others put the alpha into each call. On
Windows a layer of Direct2D mixes such a group (`kClipGroup` in `render.h`),
elsewhere a bitmap. `AXRB_DIRECT_BLEND=0` turns this off too.

Java's message loop also serves the descriptors native code gives its thread's
`ALooper`, those of `MessageQueue.addOnFileDescriptorEventListener`, and
`AChoreographer` (`looper_watch`).

While the window is minimised, views, canvases, OpenGL ES and Vulkan come round
ten times a second instead (`display_draws_slowly`), so an app nobody sees costs
about a sixth. The activity is not paused: timers, sound, network and videos on a
`SurfaceView` go on as ever, and an animation ends at most a tenth of a second
late. Not slowed down are apps with a module (headset apps), a thread that writes
to an `AudioTrack`, everything while pictures go through a `SurfaceTexture`, an
`ImageReader` or an encoder's surface, and OpenGL ES with a swap interval of 0. A
native app that mixes its sound in its drawing loop would leave gaps in it.
`AXRB_DIRECT_SLOW_WHEN_MINIMIZED=0` turns this off. Windows only.

Input goes from the display's thread through a queue to the app's main thread,
then to the views (`ViewRootImpl`) or to native code (`AInputQueue`). Keys
native code leaves unhandled go back to the views.

On Windows, pictures are decoded, encoded and copied beside the drawing
(`Graphics::parallel_images`). Large ones wait for their turn, so that together
they need little memory (`image_turns.h`). `AXRB_DIRECT_PARALLEL_IMAGES=0` does
all of it under the one lock of the drawing, as before.

Activities lie on top of each other as on Android. What is below one that covers
the display (its theme is neither translucent nor a dialog's) is stopped once
the display shows the one above, and its windows are hidden until it comes back:
they are not laid out or drawn, ask for no frames, take no input, and their views
hear `onWindowVisibilityChanged(GONE)`. Below a translucent activity or a dialog
it is only paused, and goes on showing. Unlike on Android, a stopped activity
keeps the surfaces of its `SurfaceView`s and of a `NativeActivity`, out of sight:
a game that comes back need not set up its graphics again.
`AXRB_DIRECT_STOPPED_WINDOWS=0` brings the old way back, which stopped the
activity below at once in every case and went on drawing all windows.

Audio is WASAPI, or silent with the same timing.

On Windows, a layer whose video the GPU decoded has a window of its own, as a
swapchain's has, and the pixels stay on the GPU (`video_layer_windows.h`). The
CPU gets them for screenshots and `ImageReader`, where a
drawn surface covers a part of the video, and always when the GPU cannot do
it: without a decoder for the format, on a monitor another GPU has, or after an
error, which the log names ("video goes through the CPU").
`AXRB_DIRECT_VIDEO_WINDOW=0` turns this off: each picture is then converted by
the CPU at once. With `fail:N`, `fail:N+` or `fail:N*` the N-th call of Direct3D
fails, all from there on or every N-th, which the tests use.

A `SurfaceTexture` gets such a picture without the CPU as well
(`video_texture.h`): Direct3D converts it into memory that it shares with
ANGLE's Vulkan device, and OpenGL ES copies it into the texture the CPU's pixels
would go to. The first picture and the fourth are compared with the CPU's. If
they differ, on any error, for OpenGL ES 1, and when ANGLE does not draw on the
GPU that decodes, the CPU does it for the rest of the session, which the log names
("SurfaceTexture: video goes through the CPU").
`AXRB_DIRECT_VIDEO_TEXTURE=0` turns this off.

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
python direct/tests/converter/test_NAME.py          code from D8 and R8, converted, against javac's
```

`test_container.py` builds small apps (`build_apps.py`, one with R8; it needs the Android
SDK, an NDK and a JDK), runs them with scripts and checks what they report and
the pixels of their screenshots: views, dialogs and a second activity;
activities on top of each other; a `SurfaceView`; native code with files, sockets and threads; `NativeActivity`
with software, Vulkan and OpenGL ES; Java-only OpenGL ES; binaries of OpenGL ES
programs; video and audio;
hardware buffers; bitmaps in buffers, native code and textures; databases,
services, broadcasts, system calls and DEX loaded at run time; hundreds of Java
threads that call native code and end; both profiles; saved data, also when an
app ends right after changing it; expansion files; an app for another processor;
the conversion of code in several DEX files (whole, broken, compared with
dex2jar's own, failing and interrupted); and `axrb-container` from install to
uninstall. The tests of Vulkan and OpenGL ES measure frame rates and fail while
the monitor sleeps: Windows then composes about 4 frames a second.

The XR side is checked with `direct/tests/xr/test_xr.py` and, for whole games,
`direct/tools/hle/run_game.py` (`hle_runtime.md`).

`direct/tests/container/test_arrays.py` converts random Java methods that make and
use arrays and boxed numbers, and compares what they do with javac's classes.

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
