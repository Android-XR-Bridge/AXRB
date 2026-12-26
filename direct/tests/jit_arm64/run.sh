#!/usr/bin/env bash
# Builds and runs the tests of Dynarmic's arm64 host backend.
#
#   direct/tests/jit_arm64/run.sh [BUILD_DIRECTORY]     (default build/jit_arm64)
#
# On an arm64 Mac or arm64 Linux: the machine's own compiler and processor.
# On x64 Linux (WSL): built for arm64 with Zig (ZIG=<path>, default `zig`) and
# run with qemu-aarch64, once with everything the processor of qemu's "max" has
# and once as a Cortex-A53, without LSE; and built for x64, because the random
# programs and single instructions have to end in the same state on both.
#
# What those printed is kept in BUILD_DIRECTORY/results-<arm64|x64>. On a Mac,
# compare with the results of an x64 machine: REFERENCE=<its results-x64>.
# Exit code 0 only if every test passed and nothing differs.
#   JOBS=<n>          programs at a time (default: the processors, at most 10)
#   DYNARMIC=<tree>   other sources than third_party/dynarmic
#   BOOST=<folder>    the Boost headers (default third_party/boost_1_84_0)
# (On WSL, sources and build directory in the Linux file system build faster.)
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
build=${1:-$root/build/jit_arm64}
mkdir -p "$build"
build=$(cd "$build" && pwd)
processors=$(getconf _NPROCESSORS_ONLN)
JOBS=${JOBS:-$((processors < 10 ? processors : 10))}
export JOBS
failed=0
# A translator that goes wrong can take memory without end, all of WSL's too.
[ "$(uname -s)" = Linux ] && ulimit -v 12000000

# configure_and_build DIRECTORY [CMake arguments]
configure_and_build() {
    local directory=$1
    shift
    cmake -S "$here" -B "$directory" -DCMAKE_BUILD_TYPE=Release \
        -DDYNARMIC_SOURCE="${DYNARMIC:-$root/third_party/dynarmic}" \
        -DBoost_INCLUDE_DIR="${BOOST:-$root/third_party/boost_1_84_0}" "$@" > "$directory.configure.log" 2>&1 ||
        { tail -n 40 "$directory.configure.log"; exit 1; }
    cmake --build "$directory" -j "$JOBS" --target jitfuzz jit_block_jumps jit_fallbacks jit_dead_links jit_unused_loads jit_saturating jit_arm64 > "$directory.build.log" 2>&1 ||
        { grep -E "error|FAILED" "$directory.build.log" | head -n 40; exit 1; }
}

# The programs whose output is compared: name, environment, program, arguments.
comparisons() {
    local seed class
    for seed in 1 2 3 4; do echo "ops-$seed - jit_arm64 ops $seed 50"; done
    for seed in 1 2 3; do echo "mix-$seed - jitfuzz $seed 1000"; done
    for class in int mem branch fp simd atomic lse flags lanes; do echo "$class FUZZ_ONLY=$class jitfuzz 20 500"; done
    echo "loops FUZZ_LOOPS=1,FUZZ_ONLY=int+atomic+branch jitfuzz 21 500"
    echo "exits FUZZ_EXITS=4 jitfuzz 22 500"
    echo "calls FUZZ_CALLS=1,FUZZ_FLAGS=1 jitfuzz 23 500"
    echo "sites FUZZ_CALLS=1,FUZZ_SITES=1 jitfuzz 24 500"
    echo "callbacks FUZZ_EXCLUSIVE=strict-callbacks,FUZZ_ONLY=int+mem+atomic jitfuzz 25 500"
    echo "unsafe FUZZ_EXCLUSIVE=unsafe,FUZZ_ONLY=int+mem+atomic jitfuzz 26 500"
    echo "long FUZZ_LENGTH=200 jitfuzz 27 200"
}

# record DIRECTORY RESULTS [emulator...]: runs the comparisons, JOBS at a time.
record() {
    local directory=$1 results=$2
    shift 2
    mkdir -p "$results"
    comparisons | xargs -P "$JOBS" -L 1 bash -c '
        directory=$1 results=$2 emulator=$3 name=$4 settings=$5 program=$6
        shift 6
        [ "$settings" = - ] && settings=
        settings=${settings//,/ }
        status=0
        env ${settings//+/,} $emulator "$directory/$program" "$@" > "$results/$name.all" 2> "$results/$name.err" || status=$?
        # Without what only an arm64 machine prints: its comparison with the processor.
        grep -vE "^(DIFFERENT|FPSR|  )|undefined on this processor" "$results/$name.all" > "$results/$name.txt" || true
        [ $status = 0 ] || { echo "$name: exit code $status"; exit 1; }
    ' record "$directory" "$results" "$*"
}

# compare RESULTS REFERENCE
compare() {
    local file name bad=0
    for file in "$1"/*.txt; do
        name=$(basename "$file")
        if ! cmp -s "$file" "$2/$name"; then
            bad=1
            echo "$name differs from $2:"
            diff "$2/$name" "$file" | grep '^[<>]' | head -n 6 || true
        fi
    done
    [ $bad = 0 ] && echo "$(cat "$1"/*.txt | wc -l | tr -d ' ') results are the same as in $2"
    return $bad
}

case "$(uname -m)" in
arm64 | aarch64)
    configure_and_build "$build/arm64"
    ctest --test-dir "$build/arm64" -j "$JOBS" --output-on-failure || failed=1
    record "$build/arm64" "$build/results-arm64" || failed=1
    if [ -n "${REFERENCE:-}" ]; then compare "$build/results-arm64" "$REFERENCE" || failed=1; fi
    ;;
x86_64)
    tools=$build/zig
    mkdir -p "$tools"
    zig=$(command -v "${ZIG:-zig}") || { echo "Set ZIG to the path of the zig program" >&2; exit 1; }
    for tool in cc c++; do printf '#!/bin/sh\nexec "%s" %s -target aarch64-linux-musl "$@"\n' "$zig" $tool > "$tools/$tool"; done
    for tool in ar ranlib; do printf '#!/bin/sh\nexec "%s" %s "$@"\n' "$zig" $tool > "$tools/$tool"; done
    chmod +x "$tools"/*
    cat > "$tools/toolchain.cmake" << TOOLCHAIN
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER "$tools/cc")
set(CMAKE_ASM_COMPILER "$tools/cc")
set(CMAKE_CXX_COMPILER "$tools/c++")
set(CMAKE_AR "$tools/ar")
set(CMAKE_RANLIB "$tools/ranlib")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_CROSSCOMPILING_EMULATOR qemu-aarch64 -cpu max)
TOOLCHAIN
    configure_and_build "$build/arm64" -DCMAKE_TOOLCHAIN_FILE="$tools/toolchain.cmake"
    configure_and_build "$build/x64"
    ctest --test-dir "$build/x64" -j "$JOBS" --output-on-failure || failed=1
    ctest --test-dir "$build/arm64" -j "$JOBS" --output-on-failure || failed=1
    record "$build/x64" "$build/results-x64" || failed=1
    for cpu in max cortex-a53; do
        record "$build/arm64" "$build/results-$cpu" qemu-aarch64 -cpu $cpu || failed=1
        compare "$build/results-$cpu" "$build/results-x64" || failed=1
    done
    # The tests of atomics and code changes again without LSE.
    printf '%s\n' "jit_arm64 faults" "jit_arm64 invalidate" "jit_arm64 threads" "jitfuzz exclusive strict" \
        "jitfuzz exclusive-stress strict 4 20000" "jitfuzz lse-stress 4 20000" |
        xargs -P "$JOBS" -L 1 bash -c 'directory=$1; shift; out=$(qemu-aarch64 -cpu cortex-a53 "$directory/$@" 2>&1) && echo "cortex-a53: $* passed" || { echo "cortex-a53: $* FAILED"; echo "$out" | tail -n 20; exit 1; }' run "$build/arm64" || failed=1
    ;;
*)
    echo "for arm64 machines, and x64 Linux with qemu-aarch64" >&2
    exit 1
    ;;
esac

[ $failed = 0 ] && echo JIT_ARM64_ALL_PASS || echo "FAILED"
exit $failed
