"""Runs the translator's differential test: the same random programs on the
pinned upstream Dynarmic (build/jitfuzz-orig) and on AXRB's tree
(build/jitfuzz-new), and reports every program whose final state differs.

usage: run.py [--seeds 1,2,3] [--count 3000] [--env K=V]... [--show N] [--decode]
              [--new-build build/jitfuzz-sites] [--orig-build build/jitfuzz-orig]

--env applies to both sides (FUZZ_ONLY=fp,simd  FUZZ_LENGTH=60  FUZZ_FASTFP=1).
--new-env applies to AXRB's side only. Exit code 1 when anything differs.

The class flags (only when named: FUZZ_ONLY=flags) sets, reads and overwrites
the condition flags in the ways compilers do; run it with --new-env FUZZ_FLAGS=1.
The class lanes (also only when named) is scalar and vector code on a few
registers: copies, lanes, loads and stores of S, D and Q registers.
The class forms (also only when named) is rounding, conversions, estimates,
saturating narrowing and minima across vectors, of numbers that are special to
them, in every mode of FPCR, and compares FPSR as well; run it with
--new-env FUZZ_FORMS=1.
The class structures (also only when named) is LD1 to LD4 and ST1 to ST4 of
multiple structures at any address, some of which fault; run it with
--new-env FUZZ_STRUCTURES=1.
The class lse (LSE atomics, RCPC accesses, counter reads) compares AXRB's
translation with the model in jitfuzz.cpp, which runs them on the upstream side.
A side that exits with 4 ran a program it could not interrupt (upstream never
tests for a halt at returns and indirect branches); the seed counts as failed.
Atomicity under contention is a separate test:
    build/jitfuzz-new/Release/jitfuzz.exe lse-stress [THREADS] [ITERATIONS]
So are the exclusive accesses between guest threads (see jitfuzz.cpp); the
first must pass in the mode AXRB Direct runs in (strict), and fails in unsafe:
    build/jitfuzz-new/Release/jitfuzz.exe exclusive [strict|strict-callbacks|unsafe]
    build/jitfuzz-new/Release/jitfuzz.exe exclusive-stress [MODE] [THREADS] [ITERATIONS]
    build/jitfuzz-new/Release/jitfuzz.exe exclusive-bench [MODE] [THREADS] [ITERATIONS]
FUZZ_EXCLUSIVE=<mode> selects the mode for the random programs and lse-stress
(default strict; their results do not depend on it).
Indirect branches that remember their target (--new-env FUZZ_SITES=1, with or
without --new-env FUZZ_CALLS=1) have a test and a benchmark of their own too:
    build/jitfuzz-new/Release/jitfuzz.exe indirect
    build/jitfuzz-new/Release/jitfuzz.exe indirect-bench [ITERATIONS]

--store tests UserConfig::block_store instead, AXRB's side against itself: the
programs as translated, then stored in a file, then taken from the file by
another process, then taken and compared with a fresh translation, then with one
bit changed, which has to be found, and at last on a processor without AVX, which
must not take any. Those that take blocks run a copy of the program: Windows puts
it at another address, as it does with every program after a restart of the PC.
FUZZ_FEATURES=<mask> runs all of it as on an older processor.
--taken-env K=V applies only where blocks are taken: the options that a stored
block does not depend on (FUZZ_TABLES, FUZZ_FALLBACKS) may differ there.
The special tests above run with blocks from a file too (FUZZ_STORE, see jitfuzz.cpp), and
    FUZZ_STORE=<file> build/jitfuzz-new/Release/jitfuzz.exe stored-damage [SEED] [TIMES]
reads damaged copies of a file's blocks.
"""

import argparse
import concurrent.futures
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]
ORIG = ROOT / "build" / "jitfuzz-orig" / "Release" / "jitfuzz.exe"
NEW = ROOT / "build" / "jitfuzz-new" / "Release" / "jitfuzz.exe"
AVX = 1 << 3  # HostFeature::AVX


def run(exe, seed, count, env, index=None):
    command = [str(exe), str(seed), str(count)] + ([str(index)] if index is not None else [])
    result = subprocess.run(command, capture_output=True, text=True, env=env)
    return result.returncode, result.stdout, result.stderr


def store_test(seed, count, env, taken_env, copy):
    """What is wrong with one seed, or None, and the blocks taken from the file."""
    with tempfile.TemporaryDirectory() as folder:
        store = {**env, "FUZZ_STORE": str(pathlib.Path(folder) / "blocks")}
        code, expected, errors = run(NEW, seed, count, env)
        if code or len(expected.splitlines()) != count:
            return f"translated: exit {code} {errors[-300:]}", 0
        taken, places = 0, set()
        features = int(env.get("FUZZ_FEATURES", "ffffffffffffffff"), 16)
        for name, extra in (("stored", {"FUZZ_STORE_WRITE": "1"}), ("taken", {}), ("checked", {"FUZZ_STORE_CHECK": "1"}),
                            ("sampled", {"FUZZ_STORE_SAMPLE": "1"}), ("another processor", {"FUZZ_FEATURES": f"{features ^ AVX:x}"})):
            if name == "another processor":  # the unsafe optimizations of FUZZ_FASTFP are not as exact on each
                _, expected, _ = run(NEW, seed, count, {**env, **extra})
            code, out, errors = run(NEW if name == "stored" else copy, seed, count, {**store, **({} if name == "stored" else taken_env), **extra})
            if code:
                return f"{name}: exit {code} {out[-300:] if code == 5 else ''} {errors[-300:]}", taken
            different = [i for i, (x, y) in enumerate(zip(expected.splitlines(), out.splitlines())) if x != y]
            if different or len(out) != len(expected):
                return f"{name}: {len(different)} programs differ (first: {different[:8]})", taken
            found = re.search(r"store: (\d+) blocks taken", errors)
            if name == "another processor":
                if int(found[1]):
                    return f"{name}: {found[1]} blocks were taken", taken
                break
            taken = int(found[1]) if found else 0
            places.add(re.search(r"program at (\w+)", errors)[1])
            if name != "stored" and len(places) < 2:
                return f"{name}: the program lay at the same address", taken
            if name == "sampled" and "translated again" not in errors:
                return f"{name}: no block was translated again", taken
            if name != "stored" and not taken:
                return f"{name}: no block was taken from the file", 0
        return None, taken


def disassemble(words):
    try:
        import capstone
    except ImportError:
        return [f"{w:08x}" for w in words]
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    out = []
    for i, w in enumerate(words):
        text = None
        for insn in md.disasm(w.to_bytes(4, "little"), 0x300000000 + i * 4):
            text = f"{insn.mnemonic} {insn.op_str}"
        out.append(f"{i:3d} {i * 4:4x}: {w:08x}  {text or '(undecodable)'}")
    return out


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seeds", default="1,2,3,4")
    parser.add_argument("--count", type=int, default=3000)
    parser.add_argument("--env", action="append", default=[])
    parser.add_argument("--new-env", action="append", default=[])
    parser.add_argument("--taken-env", action="append", default=[])
    parser.add_argument("--show", type=int, default=1, help="differing programs shown in full")
    parser.add_argument("--store", action="store_true", help="blocks taken from a file against translated ones, AXRB's side only")
    parser.add_argument("--decode", action="store_true", help="only report how many generated words a disassembler rejects")
    parser.add_argument("--new-build", help="AXRB's side from this build directory instead of build/jitfuzz-new")
    parser.add_argument("--orig-build", help="the reference from this build directory instead of build/jitfuzz-orig")
    args = parser.parse_args()
    global NEW, ORIG
    if args.orig_build:
        ORIG = pathlib.Path(args.orig_build).resolve() / "Release" / "jitfuzz.exe"
    if args.new_build:
        NEW = pathlib.Path(args.new_build).resolve() / "Release" / "jitfuzz.exe"

    env = dict(os.environ)
    for item in args.env:
        key, _, value = item.partition("=")
        env[key] = value
    new_env = dict(env)
    for item in args.new_env:
        key, _, value = item.partition("=")
        new_env[key] = value
    seeds = [int(s, 0) for s in args.seeds.split(",")]

    if args.decode:
        import collections
        bad = total = 0
        names = collections.Counter()
        for index in range(min(args.count, 300)):
            _, out, _ = run(NEW, seeds[0], index + 1, new_env, index)
            words = [int(w, 16) for w in out.splitlines()[0].split()[1:]]
            for line in disassemble(words):
                total += 1
                if "(undecodable)" in line:
                    bad += 1
                    print(line)
                else:
                    names[line.split()[3]] += 1
        print(f"{bad} of {total} words undecodable; {len(names)} distinct mnemonics")
        print(" ".join(f"{n}:{c}" for n, c in names.most_common()))
        return 0

    if args.store:
        failures = 0
        taken_env = dict(item.split("=", 1) for item in args.taken_env)
        with tempfile.TemporaryDirectory() as folder, concurrent.futures.ThreadPoolExecutor(max(1, min(len(seeds), (os.cpu_count() or 4) // 2))) as pool:
            copy = shutil.copy(NEW, folder)
            for seed, (wrong, taken) in zip(seeds, pool.map(lambda s: store_test(s, args.count, new_env, taken_env, copy), seeds)):
                print(f"seed {seed}: " + (wrong or f"the same, {taken} blocks taken from the file"))
                failures += wrong is not None
        return 1 if failures else 0

    def one(seed):
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            a = pool.submit(run, ORIG, seed, args.count, env)
            b = pool.submit(run, NEW, seed, args.count, new_env)
            return seed, a.result(), b.result()

    failures = 0
    shown = 0
    with concurrent.futures.ThreadPoolExecutor(max(1, min(len(seeds), (os.cpu_count() or 4) // 2))) as pool:
        for seed, (code_a, out_a, err_a), (code_b, out_b, err_b) in pool.map(one, seeds):
            lines_a, lines_b = out_a.splitlines(), out_b.splitlines()
            if code_a or code_b or len(lines_a) != args.count or len(lines_b) != args.count:
                print(f"seed {seed}: orig exit {code_a} ({len(lines_a)} programs), new exit {code_b} ({len(lines_b)} programs)")
                print((err_a or "")[-400:], (err_b or "")[-400:])
                failures += 1
            different = [i for i, (x, y) in enumerate(zip(lines_a, lines_b)) if x != y]
            print(f"seed {seed}: {len(different)} of {min(len(lines_a), len(lines_b))} programs differ" +
                  (f" (first: {different[:8]})" if different else ""))
            failures += len(different)
            for index in different:
                if shown >= args.show:
                    break
                shown += 1
                _, dump_a, _ = run(ORIG, seed, index + 1, env, index)
                _, dump_b, _ = run(NEW, seed, index + 1, new_env, index)
                words = [int(w, 16) for w in dump_a.splitlines()[0].split()[1:]]
                print(f"--- seed {seed} program {index}")
                print("\n".join(disassemble(words)))
                for x, y in zip(dump_a.splitlines()[1:], dump_b.splitlines()[1:]):
                    if x != y:
                        print(f"  orig {x}\n  new  {y}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
