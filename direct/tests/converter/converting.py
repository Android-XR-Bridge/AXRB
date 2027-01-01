"""For the tests of direct/converter: builds Java sources with javac, turns them
into DEX code with D8 or R8 (release, full mode), converts that, and runs both on
a plain JVM with the options for app code (hle/jvm.cpp). They must print the same.

Needs the Android SDK, a JDK 21 and a built framework (--build, build/direct).
"""

import argparse
import os
import pathlib
import shutil
import subprocess
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(ROOT / "direct" / "tests" / "container"), str(ROOT / "direct" / "framework")]
import build_apps  # noqa: E402

OPTIONS = argparse.Namespace(build=ROOT / "build" / "direct", work=ROOT / "build" / "converter-tests", jdk=None)
APP_CODE = ("-XX:+UnlockDiagnosticVMOptions", "-XX:-BytecodeVerificationRemote")
COMPILE = ("-Xcomp", "-Xbatch", "-XX:+PrintCompilation")
MODES = {"interpreter": ("-Xint",), "C1": (*COMPILE, "-XX:TieredStopAtLevel=1"), "C2": (*COMPILE, "-XX:-TieredCompilation")}


class ConverterTest(unittest.TestCase):
    maxDiff = None

    def tool(self, program, *arguments):
        """The standard output and error of a program of the JDK."""
        jdk = build_apps.find_jdk(OPTIONS.jdk)
        done = subprocess.run([str(a) for a in (jdk / "bin" / f"{program}{build_apps.EXE}", *arguments)], stdin=subprocess.DEVNULL,
                              capture_output=True, encoding="utf-8", errors="replace")
        self.assertEqual(done.returncode, 0, done.stdout[-3000:] + done.stderr[-3000:])
        return done.stdout, done.stderr

    def folder(self, name):
        work = OPTIONS.work / name
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        return work

    def javac(self, work, sources, *options):
        """A jar of the sources: work/javac.jar."""
        self.tool("javac", "--release", "17", "-nowarn", "-encoding", "UTF-8", *options, "-d", work / "classes", *sources)
        self.tool("jar", "cf", work / "javac.jar", "-C", work / "classes", ".")
        return work / "javac.jar"

    def dex(self, work, jar, compiler, rules=()):
        """The jar as DEX code: work/classes.dex."""
        sdk = build_apps.sdk_home()
        (work / "rules").write_text("\n".join(rules), encoding="utf-8")
        self.tool("java", "-cp", build_apps.newest(sdk / "build-tools", "3*") / "lib" / "d8.jar", f"com.android.tools.r8.{compiler.upper()}",
                  "--release", "--min-api", "29", "--lib", build_apps.newest(sdk / "platforms", "android-3*") / "android.jar",
                  *(["--pg-conf", work / "rules"] if compiler == "r8" else []), "--output", work, jar)
        return work / "classes.dex"

    def converted(self, work, code, *more):
        """The DEX code as a jar again, and what the converter complained about."""
        framework = OPTIONS.build / "framework"
        jar = work / "converted.jar"
        return jar, self.tool("java", "-cp", f"{framework / 'axrb-converter.jar'}{os.pathsep}{framework / 'lib' / '*'}", "com.axrb.converter.Main",
                              code, jar, *more)[1]

    def lines(self, jar, *options, arguments=()):
        """What Main prints, without the lines of HotSpot."""
        out = self.tool("java", *options, "-cp", jar, "Main", *arguments)[0].splitlines()
        return [line[2:] for line in out if line.startswith("= ")]

    def same(self, javac, converted):
        """The converted code prints what javac's does, interpreted and compiled. Returns the lines."""
        expected = self.lines(javac)
        self.assertTrue(expected)
        for mode, options in MODES.items():
            with self.subTest(mode=mode):
                self.assertEqual(expected, self.lines(converted, *APP_CODE, *options))
        return expected


def main():
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--build", type=pathlib.Path)
    parser.add_argument("--work", type=pathlib.Path)
    parser.add_argument("--jdk")
    given, rest = parser.parse_known_args()
    for name, value in vars(given).items():
        if value is not None:
            setattr(OPTIONS, name, value.resolve() if isinstance(value, pathlib.Path) else value)
    unittest.main(module="__main__", argv=[sys.argv[0], *rest])
