#!/usr/bin/env bash
# Builds AXRB-Emulatorless.app and a drag-and-drop DMG for macOS.
# Used locally and by .github/workflows/macos-dmg.yml.
#
#   scripts/package/macos_dmg.sh
#   AXRB_SKIP_NATIVE=1 scripts/package/macos_dmg.sh   # reuse build/macos
#
# Needs: Xcode CLT, cmake, ninja, a JDK 21, Android SDK (platform 36,
# build-tools 35, NDK 29), Node 22+, python3. Does not need Homebrew on the
# machine that later runs the DMG.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$root"

fail() { echo "macos_dmg.sh: $*" >&2; exit 1; }
[ "$(uname -s)" = Darwin ] || fail "this script builds a macOS DMG"

arch="$(uname -m)"
[ "$arch" = arm64 ] || [ "$arch" = x86_64 ] || fail "unsupported architecture $arch"
builder_arch=arm64
[ "$arch" = x86_64 ] && builder_arch=x64

jobs="${AXRB_BUILD_JOBS:-3}"
out="$root/out/releases/macos"
stage="$root/out/distribution/macos"
app_name="AXRB-Emulatorless.app"
version="$(node -p 'require("./launcher/package.json").version')"
dmg_name="AXRB-Emulatorless-${version}-mac-${builder_arch}.dmg"

export ANDROID_HOME="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
export ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-$ANDROID_HOME}"
# The runtime needs NDK 29; ANDROID_NDK_HOME may name an older one, as on
# GitHub's runners.
ndk="$ANDROID_HOME/ndk/29.0.14206865"
if [ -d "$ndk" ]; then export ANDROID_NDK_HOME="$ndk"; fi
if [ -z "${JAVA_HOME:-}" ]; then
  if [ -x /usr/libexec/java_home ]; then
    JAVA_HOME="$(/usr/libexec/java_home -v 21 2>/dev/null || true)"
  fi
  if [ -z "${JAVA_HOME:-}" ] && [ -x /opt/homebrew/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home/bin/java ]; then
    JAVA_HOME="/opt/homebrew/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home"
  fi
fi
[ -n "${JAVA_HOME:-}" ] && [ -x "$JAVA_HOME/bin/java" ] || fail "JDK 21 is required to build (JAVA_HOME)"
export JAVA_HOME
export PATH="$JAVA_HOME/bin:/opt/homebrew/bin:/usr/local/bin:$PATH"

echo "== AXRB macOS DMG $version ($builder_arch)"
df -h /System/Volumes/Data 2>/dev/null || df -h /

if [ "${AXRB_SKIP_NATIVE:-}" != 1 ]; then
  echo "== Third-party sources"
  "$root/scripts/build/direct_deps.sh"
  echo "== HLE runtime"
  # The presets are those of direct/; the repository root has others.
  (cd "$root/direct" && cmake --preset macos && cmake --build --preset macos -j"$jobs")
  echo "== Framework"
  python3 "$root/direct/framework/build.py" --out "$root/build/macos/framework" --jdk "$JAVA_HOME"
fi

[ -x "$root/build/macos/bin/axrb-hle" ] || fail "build/macos/bin/axrb-hle is missing"
[ -x "$root/build/macos/bin/axrb-container" ] || fail "build/macos/bin/axrb-container is missing"
[ -f "$root/build/macos/framework/framework.jar" ] || fail "build/macos/framework is missing"
[ -f "$root/build/macos/guest/lib64/libaxrb_libc.so" ] || fail "build/macos/guest is missing"

echo "== MoltenVK"
molten_dir="$root/out/deps/moltenvk"
molten_dylib=""
for candidate in \
  "$molten_dir/MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib" \
  "$root/out/deps/moltenvk/libMoltenVK.dylib" \
  /opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib \
  /usr/local/opt/molten-vk/lib/libMoltenVK.dylib
do
  [ -f "$candidate" ] && molten_dylib="$candidate" && break
done
if [ -z "$molten_dylib" ]; then
  mkdir -p "$root/out/deps"
  archive="$root/out/deps/MoltenVK-macos.tar"
  if [ ! -f "$archive" ]; then
    curl -fL --retry 4 -o "$archive" "https://github.com/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-macos.tar"
  fi
  # It goes into the app: only the release this script was made for.
  echo "f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e  $archive" | shasum -a 256 -c - \
    || { rm -f "$archive"; fail "MoltenVK-macos.tar has another SHA-256"; }
  rm -rf "$molten_dir"
  mkdir -p "$molten_dir"
  tar -xf "$archive" -C "$molten_dir"
  molten_dylib="$molten_dir/MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib"
fi
[ -f "$molten_dylib" ] || fail "libMoltenVK.dylib not found"
mkdir -p "$root/out/deps/moltenvk"
# On a second run it may be that copy already, which cp refuses.
[ "$molten_dylib" -ef "$root/out/deps/moltenvk/libMoltenVK.dylib" ] ||
  cp -f "$molten_dylib" "$root/out/deps/moltenvk/libMoltenVK.dylib"
install_name_tool -id "@rpath/libMoltenVK.dylib" "$root/out/deps/moltenvk/libMoltenVK.dylib" 2>/dev/null || true

echo "== Launcher"
cd "$root/launcher"
if [ ! -d node_modules/electron/dist/Electron.app ]; then
  npm ci --no-audit --no-fund
  node node_modules/electron/install.js
fi
if [ "${AXRB_SKIP_LAUNCHER_TESTS:-}" != 1 ]; then
  node --test tests/hle.test.mjs tests/waydroid.test.mjs
fi
node node_modules/vite/bin/vite.js build
node "$root/scripts/package/make_icns.mjs"

echo "== Staging app resources"
rm -rf "$stage"
mkdir -p "$stage/resources/hle/bin" "$stage/resources/licenses"
cp -f "$root/build/macos/bin/axrb-hle" "$root/build/macos/bin/axrb-container" "$stage/resources/hle/bin/"
cp -f "$root/out/deps/moltenvk/libMoltenVK.dylib" "$stage/resources/hle/bin/libMoltenVK.dylib"
chmod 755 "$stage/resources/hle/bin/"*
rsync -a --delete "$root/build/macos/framework/" "$stage/resources/hle/framework/"
rm -rf "$stage/resources/hle/framework/framework-work"
rsync -a --delete "$root/build/macos/guest/" "$stage/resources/hle/guest/"
if [ -f "$molten_dir/MoltenVK/LICENSE" ]; then
  cp -f "$molten_dir/MoltenVK/LICENSE" "$stage/resources/licenses/MoltenVK-Apache-2.0.txt"
elif [ -f /opt/homebrew/opt/molten-vk/LICENSE ]; then
  cp -f /opt/homebrew/opt/molten-vk/LICENSE "$stage/resources/licenses/MoltenVK-Apache-2.0.txt"
fi
cp -f "$root/LICENSE" "$stage/resources/licenses/AXRB-MIT.txt"
cp -f "$root/launcher/LICENSE" "$stage/resources/licenses/Launcher-GPL-3.0.txt"

echo "== Electron app"
rm -rf "$out"
mkdir -p "$out"
AXRB_MACOS_OUTPUT="$out" AXRB_MACOS_ARCH="$builder_arch" \
  node node_modules/electron-builder/cli.js --mac dir --"${builder_arch}" --config electron-builder.macos.cjs --publish never

app=""
for candidate in "$out"/mac*/"$app_name" "$out/$app_name"; do
  [ -d "$candidate" ] && app="$candidate" && break
done
[ -n "$app" ] || fail "electron-builder did not produce $app_name"
# electron-builder copies extraResources; keep a fallback if the layout differs.
if [ ! -x "$app/Contents/Resources/hle/bin/axrb-hle" ]; then
  mkdir -p "$app/Contents/Resources/hle"
  rsync -a "$stage/resources/hle/" "$app/Contents/Resources/hle/"
fi
cp -f "$root/launcher/assets/axrb.icns" "$app/Contents/Resources/axrb.icns"
/usr/libexec/PlistBuddy -c "Set :CFBundleIconFile axrb.icns" "$app/Contents/Info.plist" 2>/dev/null \
  || /usr/libexec/PlistBuddy -c "Add :CFBundleIconFile string axrb.icns" "$app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleDisplayName AXRB" "$app/Contents/Info.plist" 2>/dev/null || true
/usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion 13.3" "$app/Contents/Info.plist" 2>/dev/null \
  || /usr/libexec/PlistBuddy -c "Add :LSMinimumSystemVersion string 13.3" "$app/Contents/Info.plist"

echo "== Ad-hoc sign"
codesign --force --deep --sign - "$app/Contents/Resources/hle/bin/libMoltenVK.dylib"
codesign --force --sign - "$app/Contents/Resources/hle/bin/axrb-hle"
codesign --force --sign - "$app/Contents/Resources/hle/bin/axrb-container"
codesign --force --deep --sign - "$app"
codesign --verify --verbose=2 "$app" || true

echo "== DMG"
bg="$root/out/distribution/macos/dmg-background.png"
swift "$root/scripts/package/make_dmg_background.swift" "$bg" "AXRB" "Android XR Bridge  ·  drag onto Applications"
dmg_root="$root/out/distribution/macos/dmg"
rm -rf "$dmg_root"
mkdir -p "$dmg_root/.background"
cp -R "$app" "$dmg_root/$app_name"
ln -s /Applications "$dmg_root/Applications"
cp -f "$bg" "$dmg_root/.background/background.png"
# Hide the background folder from Finder's default view; the window still uses it.
SetFile -a V "$dmg_root/.background" 2>/dev/null || chflags hidden "$dmg_root/.background"

rw="$out/AXRB-rw.dmg"
rm -f "$rw" "$out/$dmg_name"
hdiutil create -volname "AXRB" -srcfolder "$dmg_root" -ov -fs HFS+ -format UDRW "$rw"
mount_point="/Volumes/AXRB"
if [ -d "$mount_point" ]; then hdiutil detach "$mount_point" -force || true; fi
hdiutil attach -readwrite -noverify -noautoopen "$rw"
sleep 1

layout_ok=0
if osascript >/dev/null 2>&1 <<'APPLESCRIPT'
tell application "Finder"
  tell disk "AXRB"
    open
    set current view of container window to icon view
    set toolbar visible of container window to false
    set statusbar visible of container window to false
    set the bounds of container window to {200, 120, 860, 520}
    set viewOptions to the icon view options of container window
    set arrangement of viewOptions to not arranged
    set icon size of viewOptions to 128
    set background picture of viewOptions to file ".background:background.png"
    set position of item "AXRB-Emulatorless.app" of container window to {180, 190}
    set position of item "Applications" of container window to {480, 190}
    update without registering applications
    delay 1
    close
  end tell
end tell
APPLESCRIPT
then
  layout_ok=1
  echo "Finder layout applied"
else
  echo "Finder AppleScript was not available; writing a basic .DS_Store is skipped, icon positions may be default."
fi

sync
hdiutil detach "$mount_point"
hdiutil convert "$rw" -format UDZO -imagekey zlib-level=9 -o "$out/$dmg_name"
rm -f "$rw"
codesign --force --sign - "$out/$dmg_name" 2>/dev/null || true

echo
echo "== $out/$dmg_name"
ls -lh "$out/$dmg_name"
shasum -a 256 "$out/$dmg_name"
echo "layout_ok=$layout_ok"
df -h /System/Volumes/Data 2>/dev/null || df -h /
