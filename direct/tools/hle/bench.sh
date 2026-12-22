#!/bin/bash
# usage: bench.sh LABEL [extra run_game.py options]: the three test games, uncapped; one summary line each.
#        bench.sh --check: only report whether the games' files and the runtime are present.
# Exits 1 if any game failed (crashed, hung or gave too few measurement windows); its line starts with FAILED.
# PY selects the Python to use; BENCH_GAMES the games and seconds ("northstar:80 manta:110 pinball:130").
HERE=$(cd "$(dirname "$0")" && pwd)

# Sets PYTHON to the first candidate that really runs: the Microsoft Store
# placeholder is named python.exe too, but cannot run anything.
PYTHON=()
try_python() {
  [ -n "$1" ] || return 1
  "$@" -c "import sys; sys.exit(sys.version_info < (3, 9))" >/dev/null 2>&1 || return 1
  PYTHON=("$@")
}
if [ -n "$PY" ]; then
  try_python "$PY" || { echo "bench.sh: PY=$PY is not a working Python 3.9+" >&2; exit 2; }
else
  try_python python3 || try_python python || try_python "${LOCALAPPDATA//\\//}/Python/bin/python.exe" || try_python py -3 ||
    { echo "bench.sh: no working Python 3.9+ found (set PY)" >&2; exit 2; }
fi
GAMES=${BENCH_GAMES:-northstar:80 manta:110 pinball:130}

if [ "$1" = "--check" ]; then
  status=0
  for game in $GAMES; do
    "${PYTHON[@]}" "$HERE/run_game.py" "${game%%:*}" --check || status=1
  done
  exit $status
fi

label=$1
case "$label" in
  ""|-*) echo "usage: bench.sh LABEL [extra run_game.py options]" >&2; exit 2;;
esac
shift

failed=""
for game in $GAMES; do
  name=${game%%:*}
  # stdout ends in the summary line; messages on stderr go to the terminal as they come.
  output=$("${PYTHON[@]}" "$HERE/run_game.py" "$name" --label "$label" --seconds "${game##*:}" --hz 20000 "$@")
  status=$?
  line=$(printf '%s\n' "$output" | tail -n 1 | cut -c1-330)
  if [ $status -ne 0 ]; then
    failed="$failed $name"
    line="FAILED($status) ${line:-$name: no summary}"
  fi
  printf '%s\n' "$line"
done
if [ -n "$failed" ]; then
  echo "bench.sh: failed:$failed" >&2
  exit 1
fi
