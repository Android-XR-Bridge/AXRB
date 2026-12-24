# AXRB macOS app and DMG

The macOS launcher ships as `AXRB-Emulatorless.app` inside a drag-and-drop
DMG. The same window size and icon positions are used for the RinCast macOS
DMG so the two installers look like a pair: 660×400, app at (180, 190),
Applications at (480, 190), 128-pixel icons.

## What the app contains

| Bundled | Why |
|---|---|
| Electron launcher | the library, import and Play UI |
| `axrb-hle`, `axrb-container` | the HLE runtime |
| `framework/` and `guest/` | AXRB's Android framework and guest libraries |
| `libMoltenVK.dylib` | Vulkan on Metal (Apache 2.0) |

| Installed on first launch | Why it is not in the DMG |
|---|---|
| Eclipse Temurin JDK 21 | large; GPLv2 with Classpath Exception; downloaded from Adoptium into `~/Library/Application Support/AXRB-Emulatorless Runtime/hle-deps` |
| ANGLE (`libEGL.dylib`, `libGLESv2.dylib`) | taken from Google's Android Emulator package after the Android SDK license is accepted; only those two libraries are kept |

Homebrew is not required on the Mac that runs the app. If a JDK 21 or ANGLE
is already installed, setup uses it.

RinCast's streamer is optional and is not installed by AXRB. Start
`rincast-streamer` from Terminal before playing a VR game in a headset.

## Build

See `docs/macos_build.md` for the runtime prerequisites, then:

```sh
./scripts/package/macos_dmg.sh
```

The DMG is `out/releases/macos/AXRB-Emulatorless-<version>-mac-<arch>.dmg`.
The script ad-hoc signs the app (`codesign -s -`). There is no Developer ID
and the DMG is not notarised.

GitHub Actions builds the same DMG on `macos-26` (`.github/workflows/macos-dmg.yml`).

## First open (Gatekeeper)

The app is ad-hoc signed, so macOS quarantines a DMG downloaded with a
browser.

1. Open the DMG and drag **AXRB-Emulatorless** onto **Applications**.
2. Right-click the app and choose **Open**, then **Open** again.
3. If macOS still refuses: `xattr -dr com.apple.quarantine /Applications/AXRB-Emulatorless.app`

On first launch the setup screen installs Temurin 21 if no JDK 21 is found.
OpenGL ES games also need ANGLE; Vulkan games do not.

## Shared DMG layout

| | |
|---|---|
| Window | 660 × 400 |
| Background | dark `#141414`, 8 px brand bar at the top |
| App icon | (180, 190) |
| Applications | (480, 190) |
| AXRB colours | Android green `#3DDC84`, bridge red `#E53935` |
