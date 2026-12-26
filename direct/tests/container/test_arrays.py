"""Java methods that make and use arrays and boxed numbers, converted from DEX: they must do what javac's classes do.

The methods are those of arrays/Cases.java and random ones (arrays/programs.py), as D8
(debug and release) and R8 compile them.

usage: test_arrays.py --build build/direct [--work DIR] [--jdk JDK] [--seeds N] [--first SEED]
Needs the Android SDK as build_apps.py does. A seed takes about ten seconds.
"""

import argparse
import concurrent.futures
import os
import pathlib
import shutil
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE / "arrays")]
import build_apps  # noqa: E402
import programs  # noqa: E402

KEEP = "-keep class axrb.test.arrays.Run { public static void main(java.lang.String[]); }\n-dontobfuscate\n-dontwarn **\n"
# Not for Android 5: the D8 of build-tools 37 itself then moves an array into a loop.
MODES = {"debug": ("D8", "--debug", "--min-api", "29"), "release": ("D8", "--release", "--min-api", "29"),
         "r8": ("R8", "--release", "--min-api", "29", "--pg-conf")}


def run(*command):
    done = subprocess.run([str(part) for part in command], stdin=subprocess.DEVNULL, capture_output=True, encoding="utf-8", errors="replace")
    if done.returncode:
        raise SystemExit(f"{' '.join(map(str, command))} failed:\n{(done.stdout + done.stderr)[-3000:]}")
    return done.stdout


def test(seed, work, build, jdk):
    """How many lines the converted programs print otherwise than javac's."""
    java, sdk = jdk / "bin" / f"java{build_apps.EXE}", build_apps.sdk_home()
    d8, platform = build_apps.newest(sdk / "build-tools", "3*") / "lib" / "d8.jar", build_apps.newest(sdk / "platforms", "android-3*") / "android.jar"
    shutil.rmtree(work, ignore_errors=True)
    source = work / "source"
    shutil.copytree(HERE / "arrays", source, ignore=shutil.ignore_patterns("*.py", "__pycache__"))
    for name, text in programs.programs(seed, 4, 40).items():
        (source / name).write_text(text, encoding="utf-8")
    (work / "keep.pro").write_text(KEEP)
    run(jdk / "bin" / f"javac{build_apps.EXE}", "-nowarn", "-Xlint:none", "--release", "17", "-encoding", "UTF-8", "-d", work / "classes", *source.glob("*.java"))
    run(jdk / "bin" / f"jar{build_apps.EXE}", "cf", work / "javac.jar", "-C", work / "classes", ".")

    def lines(jar):  # without the verifier, as the runtime runs an app
        return run(java, "-XX:+UnlockDiagnosticVMOptions", "-XX:-BytecodeVerificationRemote", "-XX:TieredStopAtLevel=1", "-cp", jar,
                   "axrb.test.arrays.Run").splitlines()

    def converted(mode):
        tool, *options = MODES[mode]
        run(java, "-cp", d8, f"com.android.tools.r8.{tool}", *options, *([work / "keep.pro"] if tool == "R8" else []), "--lib", platform,
            "--output", work / f"{mode}.zip", work / "javac.jar")
        framework = build / "framework"
        run(java, "-cp", os.pathsep.join((str(framework / "axrb-converter.jar"), str(framework / "lib" / "*"))), "com.axrb.converter.Main",
            work / f"{mode}.zip", work / f"{mode}.jar")
        return lines(work / f"{mode}.jar")

    expected, wrong = lines(work / "javac.jar"), 0
    with concurrent.futures.ThreadPoolExecutor() as pool:
        for mode, got in zip(MODES, pool.map(converted, MODES)):
            differ = [(a, b) for a, b in zip(expected, got, strict=True) if a != b]
            wrong += len(differ)
            print(f"seed {seed}, {mode}: {len(expected)} results, {len(differ)} wrong")
            for a, b in differ[:5]:
                print(f"  javac:     {a[:300]}\n  converted: {b[:300]}")
    return wrong


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=pathlib.Path, required=True)
    parser.add_argument("--work", type=pathlib.Path, help="default: container-arrays in the build folder")
    parser.add_argument("--jdk")
    parser.add_argument("--seeds", type=int, default=2)
    parser.add_argument("--first", type=int, default=1)
    options = parser.parse_args()
    work, jdk = options.work or options.build / "container-arrays", build_apps.find_jdk(options.jdk)
    wrong = sum(test(seed, work / str(seed), options.build, jdk) for seed in range(options.first, options.first + options.seeds))
    print("FAILED" if wrong else "OK")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
