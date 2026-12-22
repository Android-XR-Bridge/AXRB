#!/usr/bin/env bash
# Builds the Linux launcher (AppImage and deb, x64) into out/releases/linux.
#
# From Windows, in WSL (Ubuntu with node >= 20, npm, fakeroot, dpkg-dev):
#   wsl -d Ubuntu -- bash /mnt/c/<path to repo>/scripts/build/build_linux_launcher.sh
# On a Linux machine:
#   bash scripts/build/build_linux_launcher.sh
#
# The launcher's node_modules may hold Windows-native binaries (Electron,
# rolldown), so the launcher is copied to a Linux-side directory
# (AXRB_LINUX_BUILD_DIR, default ~/axrb-launcher-build) and installed there
# with npm ci. Artifacts are copied back to <repo>/out/releases/linux.
#
# The Linux runtime files (docs/linux_waydroid.md, "Launcher") are taken from
# the repository, or from AXRB_WAYDROID_CLI, AXRB_LINUX_HOST,
# AXRB_DIGITALIS_BRIDGE and AXRB_LINUX_RUNTIME_APK. Missing ones become
# placeholders, reported below; AXRB_REQUIRE_LINUX_ARTIFACTS=1 fails instead.
# AXRB_SKIP_LAUNCHER_TESTS=1 skips the Waydroid backend tests.
set -euo pipefail

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
source_root=$(cd "$script_dir/../.." && pwd)
build_root=${AXRB_LINUX_BUILD_DIR:-$HOME/axrb-launcher-build}
artifacts="$source_root/out/releases/linux"

fail() { echo "build_linux_launcher: $*" >&2; exit 1; }
for tool in node npm rsync; do command -v "$tool" >/dev/null || fail "$tool is required"; done
node_major=$(node -p 'process.versions.node.split(".")[0]')
[ "$node_major" -ge 20 ] || fail "node 20 or later is required (found $(node --version))"
command -v fakeroot >/dev/null || echo "build_linux_launcher: fakeroot not found; electron-builder's deb step may fail." >&2
case "$build_root" in /mnt/*) echo "build_linux_launcher: $build_root is on a Windows drive; npm ci there is slow and may fail." >&2 ;; esac

echo "== Copying the launcher to $build_root"
mkdir -p "$build_root/launcher"
rsync -a --delete --exclude node_modules --exclude dist --exclude __pycache__ "$source_root/launcher/" "$build_root/launcher/"
cd "$build_root/launcher"

# npm ci only when the lock file changed since the last build in this copy.
if [ ! -f node_modules/.axrb-package-lock.json ] || ! cmp -s package-lock.json node_modules/.axrb-package-lock.json; then
  echo "== Installing Linux dependencies (npm ci)"
  npm ci --no-audit --no-fund
  cp package-lock.json node_modules/.axrb-package-lock.json
fi

if [ "${AXRB_SKIP_LAUNCHER_TESTS:-}" != "1" ]; then
  echo "== Testing the Waydroid backend"
  node --test tests/waydroid.test.mjs
fi

echo "== Building the renderer"
node node_modules/vite/bin/vite.js build

echo "== Staging Linux resources"
AXRB_SOURCE_ROOT="$source_root" node prepare-linux-release.mjs

echo "== Packaging AppImage and deb"
rm -rf "$build_root/out/releases/linux"
node node_modules/electron-builder/cli.js --linux AppImage deb --x64 --config electron-builder.linux.cjs --publish never

mkdir -p "$artifacts"
version=$(node -p 'require("./package.json").version')
copied=()
for file in "$build_root/out/releases/linux"/*.AppImage "$build_root/out/releases/linux"/*.deb; do
  [ -f "$file" ] || continue
  cp -f "$file" "$artifacts/"
  copied+=("$artifacts/$(basename "$file")")
done
[ ${#copied[@]} -gt 0 ] || fail "electron-builder produced no AppImage or deb"
cp -f "$build_root/out/distribution/linux/linux-artifacts.json" "$artifacts/AXRB-Emulatorless-$version-linux-artifacts.json"

echo
echo "== Linux launcher $version"
for file in "${copied[@]}"; do
  printf '  %s  %s  sha256:%s\n' "$(du -h "$file" | cut -f1)" "$file" "$(sha256sum "$file" | cut -d' ' -f1)"
done
placeholders=$(node -e 'const r=require(process.argv[1]);console.log(r.filter(i=>i.placeholder).map(i=>i.name).join(" "))' "$build_root/out/distribution/linux/linux-artifacts.json")
if [ -n "$placeholders" ]; then
  bar=$(printf '!%.0s' $(seq 1 78))
  echo
  echo "$bar"
  echo "!! WARNING: these packages contain PLACEHOLDERS instead of:"
  for name in $placeholders; do echo "!!   resources/linux/$name"; done
  echo "!! They install and start; the launcher reports these files as missing where needed."
  echo "!! Build the missing artifacts (docs/linux_waydroid.md) and run this again."
  echo "$bar"
fi
