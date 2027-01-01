"""Runs the framework's Java side on macOS or Linux without the runtime: a JVM
started as direct/src/hle/jvm.cpp does it, with natives that stand in for the
guest file system (jvm_host.c).

usage: run_test.py --framework DIR [--jdk DIR]
DIR is the output directory of direct/framework/build.py. Needs a C compiler (cc).
"""

import argparse
import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "framework"))
from build import find_jdk  # noqa: E402


def main():
    if os.name == "nt":
        sys.exit("this test is for macOS and Linux")
    parser = argparse.ArgumentParser()
    parser.add_argument("--framework", required=True, type=pathlib.Path)
    parser.add_argument("--jdk")
    args = parser.parse_args()
    jdk, framework = find_jdk(args.jdk).resolve(), args.framework.resolve()
    with tempfile.TemporaryDirectory(prefix="axrb-framework-") as work:
        work = pathlib.Path(work)
        classes, host = work / "classes", work / "jvm_host"
        for directory in ("data/data", "sdcard", "hle-root"):
            (work / "guest" / directory).mkdir(parents=True)
        subprocess.run([str(jdk / "bin" / "javac"), "-nowarn", "-encoding", "UTF-8", "-cp", str(framework / "framework.jar"), "-d", str(classes),
                        str(HERE / "FrameworkUnixTest.java")], check=True)
        system = "darwin" if sys.platform == "darwin" else "linux"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", f"-I{jdk / 'include'}", f"-I{jdk / 'include' / system}", str(HERE / "jvm_host.c"),
                        "-o", str(host), *([] if system == "darwin" else ["-ldl"])], check=True)
        return subprocess.run([str(host), str(jdk), str(framework), str(classes), str(work)]).returncode


if __name__ == "__main__":
    sys.exit(main())
