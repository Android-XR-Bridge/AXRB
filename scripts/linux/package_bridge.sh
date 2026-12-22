#!/bin/bash
# Packs the Digitalis native bridge (ARM64 on x86_64 Android) from an AOSP 16
# QPR2 build for Waydroid: out/linux/digitalis-bridge.tar.gz holds the files
# under system/ for Waydroid's overlay and bridge.json, the properties to set.
#
#   scripts/linux/package_bridge.sh [AOSP_PRODUCT_OUT] [OUTPUT]
#
# AOSP_PRODUCT_OUT defaults to the sdk_phone64_x86_64_digitalis build
# (out/target/product/emu64xa). binfmt_misc registration (berberis.rc) is
# left out: Waydroid shares the host kernel, whose binfmt_misc table it would
# change for the whole system.
set -euo pipefail
product="${1:-/home/axrb/build/aosp/out/target/product/emu64xa}"
repo="$(cd "$(dirname "$0")/../.." && pwd)"
output="${2:-$repo/out/linux/digitalis-bridge.tar.gz}"
[ -f "$product/system/lib64/libberberis_arm64.so" ] || { echo "No Digitalis build in $product" >&2; exit 1; }

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/system/lib64" "$stage/system/bin" "$stage/system/etc"
cp -a "$product"/system/lib64/libberberis_*.so "$stage/system/lib64/"
cp -a "$product/system/lib64/arm64" "$stage/system/lib64/"
cp -a "$product/system/bin/arm64" "$stage/system/bin/"
cp -a "$product/system/bin/berberis_program_runner_arm64" "$stage/system/bin/"
cp -a "$product/system/etc/ld.config.arm64.txt" "$stage/system/etc/"

source_commit="$(git -c safe.directory='*' -C "$product/../../../../frameworks/libs/binary_translation" rev-parse --short HEAD 2>/dev/null || echo unknown)"
python3 - "$stage" "$source_commit" <<'PY'
import json, os, sys
stage, commit = sys.argv[1], sys.argv[2]
abis = 'x86_64,arm64-v8a'
props = {
    'ro.dalvik.vm.native.bridge': 'libberberis_arm64.so',
    'ro.dalvik.vm.isa.arm64': 'x86_64',
    'ro.berberis.flags': 'disable-ir-check',
}
for scope in ('', 'system.', 'vendor.', 'odm.', 'product.'):
    props[f'ro.{scope}product.cpu.abilist'] = abis
    props[f'ro.{scope}product.cpu.abilist64'] = abis
files = []
for root, _, names in os.walk(os.path.join(stage, 'system')):
    for name in names:
        files.append(os.path.relpath(os.path.join(root, name), stage).replace(os.sep, '/'))
manifest = {
    'name': 'Digitalis native bridge (ARM64 on x86_64)',
    'android': '16-qpr2',
    'source': 'frameworks/libs/binary_translation@' + commit,
    'properties': props,
    # Directories of the image hidden by the overlay (another translator's guest libraries).
    'opaque': ['system/lib64/arm64', 'system/bin/arm64'],
    'files': sorted(files),
}
json.dump(manifest, open(os.path.join(stage, 'bridge.json'), 'w'), indent=2)
print(f'{len(files)} files')
PY
mkdir -p "$(dirname "$output")"
tar -C "$stage" -czf "$output" bridge.json system
echo "$output: $(du -h "$output" | cut -f1)"
