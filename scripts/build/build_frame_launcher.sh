#!/usr/bin/env bash
# Builds the Steam Frame launcher (ARM64 Linux AppImage) into out/releases/frame
# (docs/steam_frame.md).
#
# From Windows, in WSL (x86_64 Ubuntu with node >= 20, npm, tar):
#   wsl -d Ubuntu -- bash /mnt/c/<path to repo>/scripts/build/build_frame_launcher.sh
#
# electron-builder downloads the arm64 Electron and AppImage runtime itself, so
# an x86_64 machine builds it. The launcher is copied to a Linux-side directory
# (AXRB_FRAME_BUILD_DIR, default ~/axrb-frame-build) and installed there with
# npm ci, because the Windows node_modules hold Windows binaries.
#
# The OpenXR compatibility layer comes from out/frame/frame-compat (or
# AXRB_FRAME_COMPAT); if it is missing a placeholder is staged and reported
# below, unless AXRB_REQUIRE_FRAME_ARTIFACTS=1. AXRB_SKIP_LAUNCHER_TESTS=1
# skips the Frame backend tests.
set -euo pipefail

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
source_root=$(cd "$script_dir/../.." && pwd)
build_root=${AXRB_FRAME_BUILD_DIR:-$HOME/axrb-frame-build}
artifacts="$source_root/out/releases/frame"

fail() { echo "build_frame_launcher: $*" >&2; exit 1; }
for tool in node npm rsync tar; do command -v "$tool" >/dev/null || fail "$tool is required"; done
node_major=$(node -p 'process.versions.node.split(".")[0]')
[ "$node_major" -ge 20 ] || fail "node 20 or later is required (found $(node --version))"

echo "== Copying the launcher to $build_root"
mkdir -p "$build_root/launcher"
rsync -a --delete --exclude node_modules --exclude dist --exclude __pycache__ "$source_root/launcher/" "$build_root/launcher/"
cd "$build_root/launcher"

if [ ! -f node_modules/.axrb-package-lock.json ] || ! cmp -s package-lock.json node_modules/.axrb-package-lock.json; then
  echo "== Installing dependencies (npm ci)"
  npm ci --no-audit --no-fund
  cp package-lock.json node_modules/.axrb-package-lock.json
fi

if [ "${AXRB_SKIP_LAUNCHER_TESTS:-}" != "1" ]; then
  echo "== Testing the Steam Frame backend"
  node --test tests/frame.test.mjs
fi

echo "== Building the renderer"
node node_modules/vite/bin/vite.js build

echo "== Staging Steam Frame resources"
AXRB_SOURCE_ROOT="$source_root" node prepare-frame-release.mjs

echo "== Packaging the ARM64 AppImage"
rm -rf "$build_root/out/releases/frame"
node node_modules/electron-builder/cli.js --linux AppImage --arm64 --config electron-builder.frame.cjs --publish never

mkdir -p "$artifacts"
version=$(node -p 'require("./package.json").version')
copied=()
for file in "$build_root/out/releases/frame"/*.AppImage; do
  [ -f "$file" ] || continue
  cp -f "$file" "$artifacts/"
  copied+=("$artifacts/$(basename "$file")")
done
[ ${#copied[@]} -gt 0 ] || fail "electron-builder produced no AppImage"
cp -f "$build_root/out/distribution/frame/frame-artifacts.json" "$artifacts/AXRB-Emulatorless-$version-SteamFrame-artifacts.json"

echo
echo "== Steam Frame launcher $version"
for file in "${copied[@]}"; do
  printf '  %s  %s  sha256:%s\n' "$(du -h "$file" | cut -f1)" "$file" "$(sha256sum "$file" | cut -d' ' -f1)"
done
placeholders=$(node -e 'const r=require(process.argv[1]);console.log(r.compat.filter(i=>i.placeholder).map(i=>i.name).join(" "))' "$build_root/out/distribution/frame/frame-artifacts.json")
if [ -n "$placeholders" ]; then
  bar=$(printf '!%.0s' $(seq 1 78))
  echo
  echo "$bar"
  echo "!! WARNING: this AppImage contains PLACEHOLDERS instead of:"
  for name in $placeholders; do echo "!!   resources/frame/frame-compat/$name"; done
  echo "!! It runs, but refuses to patch games for the Frame until it has them."
  echo "!! Build runtime/frame-compat (out/frame/frame-compat) and run this again."
  echo "$bar"
fi
