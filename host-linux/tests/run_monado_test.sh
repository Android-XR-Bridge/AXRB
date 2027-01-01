#!/usr/bin/env bash
# End-to-end test of axrb-host against Monado's simulated HMD and null
# compositor (headless; works in WSL with lavapipe), plus the --no-xr mode.
#
# Usage: host-linux/tests/run_monado_test.sh [path/to/axrb-host]
# Environment: AXRB_TEST_LOG_DIR (default /tmp/axrb-host-test),
#              AXRB_TEST_FRAMES (projection frames, default 360),
#              AXRB_TEST_EXTRA_HOST_ENV (e.g. "AXRB_DISABLE_COLOR_BIAS_EXTENSION=1").
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
host_bin="${1:-$root/out/linux/host/axrb-host}"
logs="${AXRB_TEST_LOG_DIR:-/tmp/axrb-host-test}"
frames="${AXRB_TEST_FRAMES:-360}"
mkdir -p "$logs"
status=0
monado_pid=""
host_pid=""

cleanup() {
  [[ -n "$host_pid" ]] && kill -TERM "$host_pid" 2>/dev/null
  [[ -n "$monado_pid" ]] && kill -TERM "$monado_pid" 2>/dev/null
  wait 2>/dev/null
}
trap cleanup EXIT

wait_for_line() { # file pattern seconds
  local deadline=$((SECONDS + $3))
  while (( SECONDS < deadline )); do
    grep -q "$2" "$1" 2>/dev/null && return 0
    sleep 0.2
  done
  return 1
}

stop_host() { # name
  kill -TERM "$host_pid"
  local deadline=$((SECONDS + 10))
  while kill -0 "$host_pid" 2>/dev/null && (( SECONDS < deadline )); do sleep 0.2; done
  if kill -0 "$host_pid" 2>/dev/null; then
    echo "FAIL: $1: axrb-host did not exit within 10 s of SIGTERM"
    kill -KILL "$host_pid"; status=1
  fi
  wait "$host_pid"; local code=$?
  host_pid=""
  if [[ $code -ne 0 ]]; then echo "FAIL: $1: axrb-host exit status $code"; status=1
  else echo "ok: $1: axrb-host exited cleanly after SIGTERM"; fi
}

echo "=== 1. --no-xr protocol test ==="
"$host_bin" --serve-openxr 38490 0 "Fake Game" --no-xr >"$logs/noxr.out" 2>"$logs/noxr.err" &
host_pid=$!
if ! wait_for_line "$logs/noxr.out" "AXRB TCP: listening on 0.0.0.0:38490" 10; then
  echo "FAIL: no listening line"; cat "$logs/noxr.err"; exit 1
fi
python3 "$here/fake_runtime.py" --no-xr --width 640 --height 480 --frames 120 --host-log "$logs/noxr.err" || status=1
stop_host "no-xr"

echo "=== 2. Monado (simulated HMD, null compositor) ==="
export XDG_RUNTIME_DIR="$logs/xdg"
rm -rf "$XDG_RUNTIME_DIR"; mkdir -p "$XDG_RUNTIME_DIR"; chmod 700 "$XDG_RUNTIME_DIR"
export XRT_COMPOSITOR_NULL=1 XRT_NO_STDIN=1 SIMULATED_ENABLE=1 SIMULATED_LEFT="${SIMULATED_LEFT:-simple}" SIMULATED_RIGHT="${SIMULATED_RIGHT:-simple}"
export XR_RUNTIME_JSON="${XR_RUNTIME_JSON:-/usr/share/openxr/1/openxr_monado.json}"
monado-service >"$logs/monado.log" 2>&1 &
monado_pid=$!
if ! wait_for_line "$logs/monado.log" "The Monado service has started" 20; then
  echo "FAIL: Monado did not start"; tail -30 "$logs/monado.log"; exit 1
fi
echo "ok: Monado started ($(grep -m1 -o "Monado(XRT)[^']*'[^']*'" "$logs/monado.log"))"

env ${AXRB_TEST_EXTRA_HOST_ENV:-} AXRB_DEBUG_VERIFY_UPLOAD=all \
  "$host_bin" --serve-openxr 38490 0 "Fake Game" >"$logs/host.out" 2>"$logs/host.err" &
host_pid=$!
if ! wait_for_line "$logs/host.out" "AXRB TCP: listening on 0.0.0.0:38490" 30; then
  echo "FAIL: axrb-host did not start"; cat "$logs/host.err"; exit 1
fi
wait_for_line "$logs/host.err" "host session running" 10 && echo "ok: OpenXR session running" || { echo "FAIL: session not running"; status=1; }
# Monado's null compositor paces xrWaitFrame at a fixed 20 Hz.
python3 "$here/fake_runtime.py" --frames "$frames" --min-pose-rate 15 --host-log "$logs/host.err" || status=1
kill -0 "$host_pid" 2>/dev/null && echo "ok: axrb-host still running after the scenarios" || { echo "FAIL: axrb-host died"; status=1; }
stop_host "monado"
grep -E "frame loop ended|AXRB host: stopped|session state=|xrRequestExitSession" "$logs/host.err" | tail -8

echo "Logs: $logs"
[[ $status -eq 0 ]] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $status
