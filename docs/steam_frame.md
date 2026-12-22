# Steam Frame build

The Steam Frame (Snapdragon 8 Gen 3, ARM64, SteamOS) runs Android games in
**Lepton**, Valve's Android container (a Waydroid fork, one Podman container
per game), and gives them **SteamVR's Android OpenXR runtime**, which renders
on the headset's GPU. Quest games are ARM64, so nothing is translated: AXRB's
Digitalis bridge, OpenXR runtime and host bridge are not used here.

The Frame build is the AXRB-Emulatorless launcher as an **ARM64 Linux
AppImage** for the Frame's desktop mode, with a **bundled Java runtime**
(Eclipse Temurin, linux/aarch64) for the OVRPort CLI. It downloads or imports
Quest games, patches them with OVRPort, adds AXRB's OpenXR compatibility layer,
installs them for Lepton and adds them to the Steam library.

## Device facts this build relies on

Gathered from Valve's Steamworks documentation and community findings
(FramePort, Frame Control: their code is GPL-3.0-only and is not copied
here). Unverified on a device by us.

- **Lepton** is a Steam app (appmanifest name `Lepton`, app id 3029110 as a
  fallback) whose install folder contains the `lepton` executable. A game is a
  folder `lepton-app/` with exactly one `*.apk` (`game.apk`) and an `obb/`
  folder; Lepton installs that APK into a container named
  `lepton-steamlaunch-<SteamAppId>`.
- A launch runs `lepton start` with:
  `SteamAppId=<shortcut app id>`, `STEAM_COMPAT_INSTALL_PATH=<game>/lepton-app`,
  `STEAM_COMPAT_DATA_PATH=<game>/lepton-data` (container data and saves),
  `STEAM_COMPAT_SHADER_PATH=<game>/lepton-shaders`,
  `STEAM_COMPAT_LIBRARY_PATHS=<game>`, `XDG_RUNTIME_DIR=/run/user/<uid>`,
  `DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus`. Lepton pastes these
  paths unquoted into shell commands: they must not contain spaces. Stopping a
  game: `podman kill lepton-steamlaunch-<appid>`.
- Lepton only launches an activity with `MAIN` + `LAUNCHER`; Quest apps use
  `com.oculus.intent.category.VR`. OVRPort's `patch_launcher_entry` adds the
  launcher entry.
- SteamVR's Android runtime supports OpenXR 1.0 only (1.1 instances fail with
  `XR_ERROR_API_VERSION_UNSUPPORTED`), offers only the current refresh rate
  (fixed-rate requests fail with `XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB`
  and Quest games abort), and does not know Meta's Touch Plus/Pro profiles.
  OpenXR API layers in an APK's `assets/openxr/1/api_layers/implicit.d/` are
  loaded by the app's loader (shown working on the Frame).
- Steam shortcuts: `~/.local/share/Steam/userdata/<account>/config/shortcuts.vdf`
  (binary KeyValues), app id `crc32(exe + appname) | 0x80000000`, run with
  `steam steam://rungameid/<(appid << 32) | 0x02000000>`. A running Steam
  client keeps its own copy and writes it back on exit, so changes are made
  while Steam is not running, or Steam is restarted afterwards. Accounts:
  `config/loginusers.vdf` (the `MostRecent` one first).
- adb into Lepton (developer mode): TCP 5555 of the running container. Not
  needed by this build; Lepton installs the APK itself.

## Install layout

```
~/Applications/axrb-frame/<package>/
    launch.sh          the Steam shortcut's target
    lepton-app/game.apk, lepton-app/obb/<files>
    lepton-data/       container data and saves (kept on reinstall)
    lepton-shaders/
    artwork/           library images for the shortcut
```

## OpenXR compatibility layer (`runtime/frame-compat/`)

An implicit OpenXR API layer (`XR_APILAYER_AXRB_frame_compat`, ARM64 Android
`.so` plus manifest) added to every patched APK before OVRPort runs (OVRPort
then re-aligns and re-signs). It lowers OpenXR 1.1 instance requests to 1.0
when the runtime refuses 1.1, provides the 1.1 core functions the app may
look up (`xrLocateSpaces` from `xrLocateSpace`), accepts refused refresh-rate
requests (keeping the current rate), and drops interaction-profile bindings
the runtime does not know instead of failing the whole suggestion.

### What the layer does

Everything not listed is passed through: the layer only wraps the functions
below, and only `xrLocateSpaces` (lowered instances) runs per frame. Lookups
are lock-free; the only allocations happen in instance creation and in
binding suggestions that need rewriting.

- **xrCreateInstance**: if the runtime answers an apiVersion >= 1.1 with
  `XR_ERROR_API_VERSION_UNSUPPORTED`, the layer retries as 1.0.34 and marks
  the instance *lowered*. For lowered instances it also enables the
  extensions 1.1 promoted to core if the runtime offers them
  (`XR_EXT_palm_pose`, `XR_META_touch_controller_plus`,
  `XR_FB_touch_controller_pro`); if the runtime then refuses the instance, it
  retries once without them. Any other result passes through unchanged.
- **xrLocateSpaces** (lowered instances): one `xrLocateSpace` per space, with
  `XrSpaceVelocities` in `XrSpaceLocations::next` filled via
  `XrSpaceVelocity`; count mismatches give `XR_ERROR_VALIDATION_FAILURE`.
  Other names, including unknown ones, return whatever the runtime returns.
- **xrSuggestInteractionProfileBindings**: on lowered instances
  `/interaction_profiles/meta/touch_plus_controller` and `.../touch_pro_controller`
  become `/interaction_profiles/meta/touch_controller_plus` and
  `/interaction_profiles/facebook/touch_controller_pro` when their extension
  is enabled (`xrGetCurrentInteractionProfile` maps them back), and
  `.../input/grip_surface` becomes `.../input/palm_ext` with
  `XR_EXT_palm_pose`, else the binding is dropped. If the runtime answers
  `XR_ERROR_PATH_UNSUPPORTED` or `XR_ERROR_PATH_INVALID` (before action sets
  are attached), the layer tries each binding alone, re-suggests the accepted
  ones and returns `XR_SUCCESS`, also when none is accepted (the profile is
  then ignored; games also suggest `oculus/touch_controller`).
- **xrRequestDisplayRefreshRateFB**: `XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB`
  becomes `XR_SUCCESS`; the current rate stays.

Each kind of intervention is logged once with tag `AXRB.FrameCompat` (logcat;
stderr on Linux). The Android loader does not read environment variables (so
`disable_environment` only works through loader init properties); the
layer reads the property `debug.axrb.frame_compat` (`0`: pure pass-through,
`verbose`: log every intervention); on Linux the variable `AXRB_FRAME_COMPAT`
does the same and `DISABLE_XR_APILAYER_AXRB_FRAME_COMPAT` disables loading.

### Build and packaging

`scripts/build/build_frame_compat.ps1` (Windows, Android NDK; `-Ndk` to pick
one, default NDK 29) builds plain C11 with no C++ runtime and writes
`out/frame/frame-compat/libaxrb_frame_compat.so` (arm64-v8a, 16 KB pages,
NEEDED only `libc`, `libdl`, `liblog`, exporting only
`xrNegotiateLoaderApiLayerInterface`) and `axrb_frame_compat.json`. In the
APK they go to `lib/arm64-v8a/libaxrb_frame_compat.so` and
`assets/openxr/1/api_layers/implicit.d/axrb_frame_compat.json`. The Khronos
loader reads that folder from the APK's assets (needs `xrInitializeLoaderKHR`,
which Android apps call anyway) and, because `library_path` is a bare file
name, `dlopen`s the library by name from the app's native library directory.

### Tests

`runtime/frame-compat/tests/run_tests.sh` (Linux/WSL: cmake, ninja,
libopenxr-dev, monado-service; `-HostTests` on the build script runs it via
WSL) builds the host variant and runs a test app (OpenXR 1.1 instance,
headless Monado session) in these setups: no layer, the layer as implicit
layer over Monado (pass-through), the layer disabled, and the layer above a
test-only layer (`tests/frame_sim_layer.c`) that makes Monado refuse what the
Frame refuses: 1.1 instances, `xrLocateSpaces` lookups, Touch Plus/Pro
profiles, `grip_surface` paths and refresh-rate changes. None of this ran on
a Steam Frame; the SteamVR runtime may differ from the simulation, e.g. in
the order of its error checks.

## Launcher

The Frame is detected as Linux on ARM64 whose `/etc/os-release` has
`ID=steamos`; `AXRB_PLATFORM=frame` selects the Frame backend anywhere (for
testing), `AXRB_PLATFORM=linux` forces Waydroid. The code is
`launcher/core/frame.mjs` (Steam, Lepton, install layout, `launch.sh`,
`FrameRuntime`, `FrameSetup`), `core/steam-vdf.mjs` (text VDF reader, binary
`shortcuts.vdf` reader/writer), `core/apk-reader.mjs` (package, version,
label, launch activity and icon from the binary manifest and
`resources.arsc`, replacing the x86_64 aapt2) and `core/apk-inject.mjs` (adds
the compatibility layer to an APK copy without recompressing it).

- **Setup** shows Steam, Lepton (with **Install Lepton**, which opens
  `steam://install/3029110`), the Steam accounts, free space, the bundled
  Java version and whether the compatibility layer is in the build, and asks
  for the data and download folders and the account that gets the shortcuts.
- **Patch** (and Install, when the APK is not patched for the Frame yet)
  injects the layer into a copy of the original APK, then runs OVRPort with
  the bundled Java; `patch_launcher_entry` is always applied (OVRPort's
  recommended set includes it; an explicit `--patches` list gets it added).
- **Install** refuses split APKs (Lepton runs one APK; Meta store downloads
  are single APKs, ZIP and Quest imports may be split) and APKs whose native
  code has no `arm64-v8a`. It writes the install layout above (APK and OBBs
  hard-linked when possible; `Android/data` files are skipped), `launch.sh`,
  `axrb-frame.json` (app id, account, time), the shortcut tagged `AXRB`
  (Exe `"<…>/launch.sh"`, StartDir the game folder, icon the APK icon) and
  grid art (`<appid>.png` and `<appid>_hero.png` from the library cover,
  `<appid>_icon.png`). `shortcuts.vdf` is backed up to
  `shortcuts.vdf.axrb-backup` and replaced atomically; entries and fields it
  does not manage are written back unchanged, unknown value types are
  refused. If Steam is running, AXRB offers to restart it (`steam -shutdown`,
  wait, start Steam); at its next start while Steam is closed, AXRB restores
  any of its shortcuts Steam dropped.
- **Play** uses `steam://rungameid/<gameid>` when the running Steam started
  after the install (it has loaded the shortcut), else runs `launch.sh`; the
  session is followed through `podman ps` for `lepton-steamlaunch-<appid>`,
  and Stop runs `podman kill`.
- **Uninstall** removes the shortcut, grid art, the container
  (`podman rm -f`) and the files, keeping `lepton-data/` (saves) if asked.

Bundled in the AppImage: `resources/frame/java/` (Eclipse Temurin JRE
21.0.13+9, linux/aarch64, pinned SHA-256; its `LICENSE`, `NOTICE` and
`legal/` are in `resources/licenses/temurin/`) and
`resources/frame/frame-compat/` (from `out/frame/frame-compat`, or a
placeholder that makes patching refuse). `AXRB_FRAME_JAVA` and
`AXRB_FRAME_COMPAT` override them.

Build (x86_64 WSL or Linux): `scripts/build/build_frame_launcher.sh` →
`out/releases/frame/AXRB-Emulatorless-<version>-SteamFrame-arm64.AppImage`;
`verify-frame-release.cjs` fails the build if any ELF file in the package is
not ARM64. Tests: `node --test tests/frame.test.mjs` in `launcher/`.
