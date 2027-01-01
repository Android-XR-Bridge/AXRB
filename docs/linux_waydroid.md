# Linux build (Waydroid)

On Linux, games run in [Waydroid](https://waydro.id): Android in a container on
the host kernel, rendering with the host's Mesa drivers. AXRB adds four parts:

1. **Digitalis as Waydroid's native bridge.** Waydroid images are x86_64; Quest
   games are ARM64. The Digitalis bridge (AOSP Berberis with an ARM64 guest,
   built in the AOSP 16 QPR2 tree as `libberberis_arm64.so`, its proxy
   libraries and the ARM64 guest system libraries) is installed into
   Waydroid's system overlay, with the native bridge properties.
2. **The AXRB OpenXR runtime** (`com.axrb.openxrruntime`, ARM64 build) inside
   Waydroid. It finds the host bridge at `debug.axrb.bridge_host` (the
   container's gateway, normally `192.168.240.1`) and sends poses requests on
   TCP 38490 and frames on TCP 38491, as it does to the Windows host from the
   Android emulator. Frames are RGBA pixels (protocol `ImageFrameHeader`
   versions 2, 4 and 10, ordered layer parts); the Windows GPU-sharing frame
   types are not used on Linux.
3. **The Linux host bridge** (`host-linux/`, `axrb-host`): an OpenXR
   application on Vulkan (any Linux OpenXR runtime: SteamVR, Monado, WiVRn,
   ALVR) that serves poses and controller input and presents the received
   frames.
4. **`axrb-waydroid`** (`scripts/linux/axrb-waydroid`): sets Waydroid up,
   installs and removes games, and runs a game with the host bridge. The
   launcher's Linux build calls it.

## Requirements

- Waydroid 1.6.3 or later, a Wayland session, and the WayDroid-ATV LineageOS
  23.2 (Android 16 QPR2) x86_64 image, the Android version the bridge is
  built for. `axrb-waydroid setup` initializes it from the a16-qpr2 OTA
  channel (this replaces an existing Waydroid image and its data).
- A GPU with Mesa drivers (AMD, Intel; NVIDIA only with nouveau, Pascal or
  newer). The proprietary NVIDIA driver is not supported by Waydroid.
- An OpenXR runtime with a headset, and the OpenXR loader (`libopenxr_loader.so.1`;
  the .deb depends on `libopenxr-loader1`).
- glibc 2.38 or later for `axrb-host` (Ubuntu 24.04, Fedora 39, current Arch;
  not Debian 12), as built on Ubuntu 26.04.

## axrb-waydroid

Python 3 (standard library only). Root operations use `pkexec` (or run as
root). Every command prints one JSON object on its last stdout line with
`"ok": true|false` and, on failure, `"error"`.

| Command | Effect |
|---|---|
| `status` | Waydroid version, whether it is initialized, image version, session state, bridge/runtime installed, container IP and gateway |
| `setup --bridge FILE --runtime-apk FILE [--image a16\|keep]` | (root) initialize the image if asked, install the bridge into `/var/lib/waydroid/overlay`, set properties in `waydroid.cfg`, apply them (`waydroid upgrade --offline`), then (user session) install the runtime APK |
| `install --package PKG --apk FILE [--split FILE]... [--obb-dir DIR]` | install a game and copy its OBB files to shared storage |
| `uninstall --package PKG` | remove a game |
| `run --package PKG --activity ACT --host FILE --title NAME [--log-dir DIR]` | start the session if needed, start the host bridge, launch the game, return when the game or the host ends; stops the other |
| `stop --package PKG` | stop a running game |
| `remove` | (root) remove the bridge files and properties again |

`--adb FILE` selects adb (default: from `PATH`); the user commands reach
Android over Waydroid's network adb at the container address, port 5555.
`setup` stops the session first when it replaces the image. The bridge's
files are recorded in `/var/lib/waydroid/axrb-bridge.json`, so a later setup
replaces exactly them. Its `system/lib64/arm64` and `system/bin/arm64`
overlay directories are opaque, hiding another translator's guest libraries
in the image. `binfmt_misc` registration (Berberis' `berberis.rc`) is not
installed: the container shares the host kernel, and registering ARM64
executables there would affect the whole Linux system.

`run` checks that Android can open TCP 38490 on the gateway before starting
the game; a firewall on the `waydroid0` interface must allow TCP 38490 and
38491 from the container (as Waydroid already needs DNS and DHCP allowed
there). Logs: `host.log` (host bridge) and `android.log` (logcat) in
`--log-dir`.

Tests (Linux, fake waydroid/adb): `python3 -m unittest discover -s scripts/linux/tests`.
`scripts/linux/package_bridge.sh` builds `out/linux/digitalis-bridge.tar.gz`
from the AOSP build; `scripts/linux/check_bridge_image.py` (root) checks it
against a Waydroid system image.

## Host bridge

`axrb-host --serve-openxr 38490 0 TITLE [--bind ADDRESS]`, as on Windows. It
prints `AXRB TCP: listening on <address>:38490` once the pose server is up
(on stdout and stderr; by then the frame port 38491 is listening too).
`--bind` applies to both ports (default `0.0.0.0`). Diagnostics go to
stderr with the Windows host's prefixes (`AXRB OpenXR:`, `AXRB Image TCP:`,
`AXRB Submitted:`, `AXRB.Perf`).

Build: `scripts/build/build_host_linux.sh` (CMake, C++20; needs the Vulkan
and OpenXR development headers) writes `out/linux/host/axrb-host`. The
OpenXR loader (`libopenxr_loader.so.1`, or `AXRB_OPENXR_LOADER`) is opened at
run time.

- **Graphics.** Vulkan through `XR_KHR_vulkan_enable2`, else
  `XR_KHR_vulkan_enable`. Swapchains are 8-bit sRGB RGBA (BGRA if that is
  all the runtime offers), two array slices per layer.
- **Poses (TCP 38490).** Every connected client receives `PoseFrame` v7
  records sampled after each `xrWaitFrame` and predicted for its display
  time: head, grip and aim poses with velocities, controller buttons and axes
  (Touch, Index, Vive and simple-controller bindings), hand joints with
  `XR_EXT_hand_tracking`, optical FOVs, the recommended render extent, display
  period and lead, and the LOCAL origin in the STAGE tracking world. A
  100 ms heartbeat repeats the last record while the session is not running.
- **Frames (TCP 38491).** Pixel frames: projection v2, quads v4 (one or two
  packed quads), equirect v10, legacy v1, empty v12 (acknowledged with its
  sequence) and ordered layer parts (`reserved = count << 16 | index`,
  consecutive sequences; the stack is shown once complete). The Windows
  GPU-sharing versions (3, 5–9, 11) are read and refused with an
  acknowledgment of `UINT64_MAX`; the guest then switches to pixel transfer.
  The newest frame connection replaces an older one.
- **Presentation.** The newest complete frame wins. Rows arrive bottom-up
  and are flipped while copying into a staging buffer, then copied to the
  swapchain with `vkCmdCopyBufferToImage`. Layers keep the game's order and
  become native layers: projections with the game's render poses and FOVs
  (in the tracking space, or VIEW when tagged), quads and, with
  `XR_KHR_composition_layer_equirect2`, equirect spheres (otherwise skipped).
  Layer color scale/bias uses `XR_KHR_composition_layer_color_scale_bias`
  when the runtime has it, else the CPU, as on Windows. Unchanged layers
  resubmit the last uploaded image. Before uploading, the host may wait a
  bounded time for a frame that is about to arrive (`AXRB_FRESH_FRAME_WAIT_US`
  fixes the budget).
- **Lifecycle.** The host exits when the runtime ends the session (EXITING,
  LOSS_PENDING, instance loss). SIGINT/SIGTERM/SIGHUP request a session exit
  from the runtime and end within 3 s; `--exit-on-stdin-eof` also stops on a
  closed standard input. Exit status 0 after a normal end, 1 if OpenXR or the
  ports cannot be set up.
- **Not on Linux.** The desktop mirror window, FPS HUD, splash quad,
  Windows GPU texture sharing, GPU precomposition of layers beyond the
  runtime's layer limit (the topmost are dropped) and the UDP video receiver.

Testing without a headset: `host-linux/tests/run_monado_test.sh` runs the
host against Monado's simulated HMD and null compositor
(`XRT_COMPOSITOR_NULL=1`, paced at 20 Hz) with `host-linux/tests/fake_runtime.py`
as the guest, and in `--no-xr` mode (synthetic poses; frames are only
received). `AXRB_DEBUG_VERIFY_UPLOAD=all` logs the top and bottom texel of
every uploaded slice.

## Launcher

The Linux build of the launcher (`launcher/`, same app id
`org.axrb.emulatorless` and product name AXRB-Emulatorless) runs games in
Waydroid instead of direct mode. `launcher/core/waydroid.mjs` runs
`python3 axrb-waydroid ...` and reads the last-line JSON; a result with
`"ok": false` becomes the error shown to the player. On Windows nothing
changes.

**Bundled files.** A packaged build carries, in `resources/linux/`:

| File | Passed as | Source in the repository |
|---|---|---|
| `axrb-waydroid` | the helper itself | `scripts/linux/axrb-waydroid` |
| `axrb-host` | `run --host` | `out/linux/axrb-host` (or `out/host-linux/axrb-host`) |
| `digitalis-bridge.tar.gz` | `setup --bridge` | `out/linux/digitalis-bridge.tar.gz` |
| `axrb-openxr-runtime.apk` | `setup --runtime-apk` | `out/linux/axrb-openxr-runtime.apk` |

`AXRB_WAYDROID_CLI`, `AXRB_LINUX_HOST`, `AXRB_DIGITALIS_BRIDGE` and
`AXRB_LINUX_RUNTIME_APK` override each path, both when building and when the
launcher runs (a source checkout without them uses the repository paths
above). Setup copies the bridge archive and runtime APK into the runtime data
folder before calling `setup`, because the root half of setup cannot read an
AppImage's FUSE mount. `resources/runtime/` holds the APK reader (the Linux
`aapt2` from the same Maven release as on Windows, `inspect_apk.py`). Python
is the system `python3`; adb, Java (for an ovrport JAR) and Waydroid are
system packages too.

**First run.** Setup checks that `waydroid` (1.6.3 or later) and `adb` are
installed, and otherwise lists the install commands for Ubuntu/Debian,
Fedora, Arch and openSUSE. It then shows `axrb-waydroid status` and offers
`setup --image a16` (replacing an initialized image requires an explicit
confirmation that its Android data is erased) or, when an image is
initialized, `--image keep`. Setup runs in the background with its output
shown; pkexec asks for the password. Nothing is downloaded from Google. The
launcher reads these status fields: `waydroid`, `initialized`, `android16`,
`system_ota`, `bridge` and `bridge_properties` (`null`/`false` means the
bridge is missing), `session`, `ip`, `gateway`, `warning`. Settings shows the
same status, and "Reinstall bridge and runtime" runs `setup --image keep`.

**Games.** Install runs `install --package PKG --apk APK [--split ...]
--assets LIST`, where LIST has one `<Android/obb|data/...>\t<host file>` line
per content file the library holds. The library records which APK it
installed; Play installs first when the game is not installed or its APK
changed (a new patch or download), then runs `run --package PKG --activity
PKG/CLASS --host axrb-host --title NAME --log-dir <data>/logs/game` and waits
for it. `run`'s result ends the session: `reason: "host bridge exited"` with
a nonzero `host_exit`, or `"ok": false`, is reported as a failed launch.
Stop runs `stop --package PKG` and ends `run` if it has not returned within
15 seconds. Patching with ovrport works as on Windows (a JAR needs Java).

Not on Linux: direct mode and its options (translator, OpenGL ES, texture
conversion, projection-layer precomposition, FPS HUD), the performance scan,
Quest Bridge, importing from a Quest headset, Android permissions and
debloat.

**Building.** `scripts/build/build_linux_launcher.sh` (on Linux, or from
Windows: `wsl -d Ubuntu -- bash /mnt/c/<repo>/scripts/build/build_linux_launcher.sh`)
copies `launcher/` to `~/axrb-launcher-build` (`AXRB_LINUX_BUILD_DIR`),
runs `npm ci`, the Waydroid backend tests, the renderer build,
`prepare-linux-release.mjs` and electron-builder with
`electron-builder.linux.cjs`, and copies
`AXRB-Emulatorless-<version>-x86_64.AppImage` and
`AXRB-Emulatorless-<version>-amd64.deb` to `out/releases/linux/`. A missing
Linux file is replaced by a placeholder that the launcher reports as missing
(the build prints a warning; `AXRB_REQUIRE_LINUX_ARTIFACTS=1` fails instead).
Tests: `node --test tests/waydroid.test.mjs` in `launcher/` (a fake helper,
no Waydroid needed).
