#!/usr/bin/env bash
# Build the Linux host bridge (host-linux/) into out/linux/host/axrb-host.
#
# Requirements: cmake (3.20+), a C++20 compiler, the Vulkan development files
# (libvulkan-dev) and the OpenXR headers (libopenxr-dev; otherwise CMake
# fetches the pinned Khronos headers). The OpenXR loader is loaded at run time.
#
# Usage: scripts/build/build_host_linux.sh [Release|Debug|RelWithDebInfo]
# Environment: AXRB_BUILD_DIR overrides the build tree (default out/linux/build-host).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
config="${1:-Release}"
build_dir="${AXRB_BUILD_DIR:-$root/out/linux/build-host}"
output_dir="$root/out/linux/host"

generator=()
if command -v ninja >/dev/null 2>&1; then
  generator=(-G Ninja)
fi

# A tree configured with another generator cannot be reused.
if [[ -f "$build_dir/CMakeCache.txt" ]] && ! grep -q "CMAKE_HOME_DIRECTORY:INTERNAL=$root/host-linux" "$build_dir/CMakeCache.txt"; then
  rm -rf "$build_dir"
fi

cmake -S "$root/host-linux" -B "$build_dir" "${generator[@]}" -DCMAKE_BUILD_TYPE="$config"
cmake --build "$build_dir" --parallel

mkdir -p "$output_dir"
install -m 0755 "$build_dir/axrb-host" "$output_dir/axrb-host"
echo "AXRB host bridge: $output_dir/axrb-host"
