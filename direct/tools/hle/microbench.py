"""Microbenchmarks of one HLE runtime, or of two side by side.

usage: microbench.py RUNTIME [OTHER] [--companion SO] [--other-companion SO]
                     [--rounds 3] [--threshold 0] [--ndk DIR]

RUNTIME and OTHER are folders with an axrb-direct.exe (build/direct/Release, or
a copy kept in out/hle/exe). direct/tests/hle/hle_bench.cpp is compiled with
the NDK into out/hle/microbench and run on each in turn, so that whatever else
the computer does hits both. The table has the best of all rounds, in
nanoseconds per operation, and leaves out lines that differ by less than
--threshold percent. The companion is guest/lib64/libaxrb_libc.so beside the
runtime's build folder, or build/direct's.

These are the costs of single operations. What they mean for a game is measured
with compare.py.
"""

import argparse
import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
SOURCE = ROOT / "direct" / "tests" / "hle" / "hle_bench.cpp"
WORK = ROOT / "out" / "hle" / "microbench"
COMPANION = pathlib.Path("guest/lib64/libaxrb_libc.so")


def newest_ndk():
    sdk = os.environ.get("ANDROID_HOME") or os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk")
    found = [p for p in pathlib.Path(sdk, "ndk").glob("*") if p.is_dir()]
    return max(found, key=lambda p: [int(n) for n in re.findall(r"\d+", p.name)], default=None)


def build(ndk):
    library = WORK / "libaxrb_hle_bench.so"
    if library.is_file() and library.stat().st_mtime >= SOURCE.stat().st_mtime:
        return library
    if not ndk:
        sys.exit("no NDK found; name it with --ndk")
    WORK.mkdir(parents=True, exist_ok=True)
    compiler = pathlib.Path(ndk, "toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe")
    subprocess.run([str(compiler), "--target=aarch64-linux-android29", "-std=c++20", "-O2", "-fPIC", "-shared",
                    "-static-libstdc++", str(SOURCE), "-o", str(library), "-lm"], check=True)
    return library


def companion_of(runtime, named):
    choices = [pathlib.Path(named)] if named else [runtime / COMPANION, runtime.parent / COMPANION, ROOT / "build/direct" / COMPANION]
    for path in choices:
        if path.is_file():
            return path.resolve()
    sys.exit(f"no libc companion for {runtime}")


def parse(text):
    """{name: nanoseconds} of the benchmark's lines "bench NAME   NUMBER"."""
    return {m[1]: float(m[2]) for m in re.finditer(r"^bench (.+?)\s+([\d.]+)\s*$", text, re.M)}


def measure(runtime, companion, library):
    command = [str(runtime / "axrb-direct.exe"), "--data", str(WORK / "data"), "--hle-companion", str(companion),
               "--hle", str(library), "--hle-entry", "axrb_hle_bench"]
    done = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=300)
    if done.returncode or "hle bench: done" not in done.stdout:
        sys.exit(f"{runtime}: the benchmark did not finish (exit {done.returncode})\n{done.stdout[-600:]}{done.stderr[-600:]}")
    return parse(done.stdout)


def best(rounds):
    return {name: min(r[name] for r in rounds if name in r) for name in rounds[0]}


def table(a, b=None, threshold=0.0):
    lines = []
    for name, value in a.items():
        if b is None:
            lines.append(f"{name:28s} {value:9.2f}")
        elif name in b and value and abs(b[name] / value - 1) * 100 >= threshold:
            lines.append(f"{name:28s} {value:9.2f} {b[name]:9.2f}  {100 * (b[name] / value - 1):+6.1f}%")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("runtime", type=pathlib.Path)
    parser.add_argument("other", type=pathlib.Path, nargs="?")
    parser.add_argument("--companion")
    parser.add_argument("--other-companion")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--threshold", type=float, default=0.0)
    parser.add_argument("--ndk", default=None)
    args = parser.parse_args()
    library = build(args.ndk or newest_ndk())
    (WORK / "data").mkdir(parents=True, exist_ok=True)
    sides = [(args.runtime.resolve(), companion_of(args.runtime.resolve(), args.companion))]
    if args.other:
        sides.append((args.other.resolve(), companion_of(args.other.resolve(), args.other_companion)))
    results = [[] for _ in sides]
    for _ in range(args.rounds):
        for (runtime, companion), rounds in zip(sides, results):
            rounds.append(measure(runtime, companion, library))
    print(table(*[best(r) for r in results], threshold=args.threshold) if args.other else table(best(results[0])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
