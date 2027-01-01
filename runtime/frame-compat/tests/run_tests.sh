#!/usr/bin/env bash
# Builds the host (x86_64 Linux) variant of XR_APILAYER_AXRB_frame_compat and
# tests it against Monado (simulated HMD, null compositor, headless session).
#
# Scenarios:
#   baseline   no layers: what Monado itself returns (report only)
#   passthru   implicit layer, Monado accepts 1.1: nothing lowered, all calls succeed
#   disabled   implicit layer disabled via its disable_environment
#   frame      layer + XR_APILAYER_AXRB_test_frame_sim (SteamVR-on-Frame behaviour):
#              1.1 refused -> lowered, xrLocateSpaces emulated, profiles/rates accepted
#   palm       as frame, but the runtime advertises XR_EXT_palm_pose and then refuses
#              it at instance creation -> retry without the extra extensions
#   plus       as frame, but the runtime offers XR_META_touch_controller_plus and
#              XR_FB_touch_controller_pro and accepts their profiles -> the layer
#              enables them on the 1.0 instance and maps the 1.1 profile paths
#   palmok     as frame, with XR_EXT_palm_pose offered and accepted (but not forwarded
#              to Monado, which lacks it) -> grip_surface bindings become palm_ext
#
# Usage: runtime/frame-compat/tests/run_tests.sh
# Environment: FRAME_COMPAT_BUILD_DIR (default /tmp/axrb-frame-compat-host),
#              FRAME_COMPAT_LOG_DIR (default /tmp/axrb-frame-compat-test)
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
src="$(cd "$here/.." && pwd)"
build="${FRAME_COMPAT_BUILD_DIR:-/tmp/axrb-frame-compat-host}"
logs="${FRAME_COMPAT_LOG_DIR:-/tmp/axrb-frame-compat-test}"
status=0
monado_pid=""

cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null || exit 1
cmake --build "$build" || exit 1
layer_so="$build/libaxrb_frame_compat.so"
sim_so="$build/libaxrb_test_frame_sim.so"
test_bin="$build/frame_compat_test"

rm -rf "$logs"; mkdir -p "$logs"
cleanup() { [[ -n "$monado_pid" ]] && kill -TERM "$monado_pid" 2>/dev/null; wait 2>/dev/null; }
trap cleanup EXIT

# Manifests. The implicit one mirrors the Android manifest except for the
# library path (absolute here; a bare file name on Android).
implicit_dir="$logs/config/openxr/1/api_layers/implicit.d"
explicit_dir="$logs/explicit.d"
mkdir -p "$implicit_dir" "$explicit_dir"
sed "s#\"libaxrb_frame_compat.so\"#\"$layer_so\"#" "$src/manifest/android/axrb_frame_compat.json" \
  >"$implicit_dir/axrb_frame_compat.json"
cat >"$explicit_dir/axrb_test_frame_sim.json" <<EOF
{
    "file_format_version": "1.0.0",
    "api_layer": {
        "name": "XR_APILAYER_AXRB_test_frame_sim",
        "library_path": "$sim_so",
        "api_version": "1.0",
        "implementation_version": "1",
        "description": "Test only: makes Monado refuse what SteamVR on the Steam Frame refuses"
    }
}
EOF

echo "=== Monado (simulated HMD, null compositor) ==="
export XDG_RUNTIME_DIR="$logs/xdg"
mkdir -p "$XDG_RUNTIME_DIR"; chmod 700 "$XDG_RUNTIME_DIR"
export XRT_COMPOSITOR_NULL=1 XRT_NO_STDIN=1 SIMULATED_ENABLE=1 SIMULATED_LEFT=simple SIMULATED_RIGHT=simple
export XR_RUNTIME_JSON="${XR_RUNTIME_JSON:-/usr/share/openxr/1/openxr_monado.json}"
monado-service >"$logs/monado.log" 2>&1 &
monado_pid=$!
for _ in $(seq 100); do grep -q "The Monado service has started" "$logs/monado.log" 2>/dev/null && break; sleep 0.2; done
grep -q "The Monado service has started" "$logs/monado.log" || { echo "FAIL: Monado did not start"; tail -20 "$logs/monado.log"; exit 1; }
echo "ok: Monado started"
# Keep the system's layer folders out of the test.
export XDG_CONFIG_DIRS="$logs/none" XDG_DATA_DIRS="$logs/none" XDG_DATA_HOME="$logs/none"

frame_exts="XR_MND_headless,XR_FB_display_refresh_rate,XR_KHR_convert_timespec_time"

run() { # name, env..., -- , args...
  local name="$1"; shift
  local envs=()
  while [[ "$1" != "--" ]]; do envs+=("$1"); shift; done
  shift
  echo "=== $name ==="
  env "${envs[@]}" "$test_bin" "$@" >"$logs/$name.out" 2>"$logs/$name.err"
  local code=$?
  cat "$logs/$name.out"
  grep -E "AXRB.FrameCompat|frame-sim" "$logs/$name.err" | sed 's/^/  log: /'
  if [[ $code -ne 0 ]]; then echo "FAIL: $name exited with $code"; status=1; fi
}
log_has() { # name pattern description
  if grep -q -- "$2" "$logs/$1.err"; then echo "ok:   [$1] $3"; else echo "FAIL: [$1] $3 (no '$2' in log)"; status=1; fi
}
log_lacks() {
  if grep -q -- "$2" "$logs/$1.err"; then echo "FAIL: [$1] $3 ('$2' in log)"; status=1; else echo "ok:   [$1] $3"; fi
}

run baseline XDG_DATA_HOME="$logs/none" -- --report-only --expect-no-layer

run passthru XDG_DATA_HOME="$logs/config" AXRB_FRAME_COMPAT=verbose -- --expect-layer
log_has passthru "XR_APILAYER_AXRB_frame_compat 1.0.0 loaded" "layer loaded as implicit layer"
log_lacks passthru "instance created as OpenXR 1.0" "1.1 instance not lowered"
log_lacks passthru "xrLocateSpaces emulated" "xrLocateSpaces is the runtime's"

run disabled XDG_DATA_HOME="$logs/config" DISABLE_XR_APILAYER_AXRB_FRAME_COMPAT=1 -- --report-only --expect-no-layer
log_lacks disabled "AXRB.FrameCompat" "layer not loaded when disabled"

sim_env=(XDG_DATA_HOME="$logs/config" XR_API_LAYER_PATH="$explicit_dir"
         XR_ENABLE_API_LAYERS=XR_APILAYER_AXRB_test_frame_sim AXRB_FRAME_COMPAT=verbose)

run frame "${sim_env[@]}" FRAME_SIM_EXTENSIONS="$frame_exts" -- --expect-layer --strict-locate
log_has frame "refusing apiVersion >= 1.1" "simulated runtime refused 1.1"
log_has frame "instance created as OpenXR 1.0" "instance lowered to 1.0"
log_has frame "xrLocateSpaces emulated with xrLocateSpace (3 spaces, with velocities)" "xrLocateSpaces emulated"
log_has frame "touch_plus_controller refused by the runtime" "touch_plus suggestion accepted (ignored)"
log_has frame "touch_pro_controller refused by the runtime" "touch_pro suggestion accepted (ignored)"
log_has frame "dropped 1.1 grip_surface binding /user/hand/left/input/grip_surface/pose" "grip_surface dropped without palm_pose"
log_has frame "simple_controller: dropped 1 binding" "bogus component dropped, rest kept"
log_has frame "refresh rate 120.00 Hz refused" "refused refresh rate accepted"

run palm "${sim_env[@]}" FRAME_SIM_EXTENSIONS="$frame_exts,XR_EXT_palm_pose" FRAME_SIM_REFUSE_EXTENSIONS=XR_EXT_palm_pose -- --expect-layer --strict-locate
log_has palm "refusing extension XR_EXT_palm_pose" "runtime refused the added extension"
log_has palm "retrying without" "retried without extra extensions"
log_has palm "instance created as OpenXR 1.0" "instance lowered to 1.0"
log_has palm "dropped 1.1 grip_surface binding" "grip_surface dropped (palm_pose not enabled)"

run plus "${sim_env[@]}" FRAME_SIM_EXTENSIONS="$frame_exts,XR_META_touch_controller_plus,XR_FB_touch_controller_pro" FRAME_SIM_ALLOW_PROFILES=1 -- --expect-layer --strict-locate
log_has plus "enabled 1.1-promoted extensions on the 1.0 instance: XR_META_touch_controller_plus, XR_FB_touch_controller_pro" "touch_plus and touch_pro extensions enabled"
log_has plus "mapped 1.1 profile /interaction_profiles/meta/touch_plus_controller to /interaction_profiles/meta/touch_controller_plus" "touch_plus profile mapped"
log_has plus "mapped 1.1 profile /interaction_profiles/meta/touch_pro_controller to /interaction_profiles/facebook/touch_controller_pro" "touch_pro profile mapped"
log_has plus "instance extension: XR_META_touch_controller_plus" "runtime saw the extension"
log_lacks plus "touch_controller_plus refused by the runtime" "touch_plus profile accepted by the runtime"
log_lacks plus "touch_controller_pro refused by the runtime" "touch_pro profile accepted by the runtime"

run palmok "${sim_env[@]}" FRAME_SIM_EXTENSIONS="$frame_exts,XR_EXT_palm_pose" FRAME_SIM_FAKE_EXTENSIONS=XR_EXT_palm_pose -- --expect-layer --strict-locate
log_has palmok "enabled 1.1-promoted extensions on the 1.0 instance: XR_EXT_palm_pose" "XR_EXT_palm_pose enabled"
log_has palmok "mapped 1.1 grip_surface binding to /user/hand/left/input/palm_ext/pose" "grip_surface mapped to palm_ext"
log_has palmok "got binding /user/hand/right/input/palm_ext/pose" "runtime received the palm_ext binding"

echo "Logs: $logs"
[[ $status -eq 0 ]] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $status
