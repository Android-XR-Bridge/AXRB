"""Comparisons with a constant 0 on their left side, which dex2jar turned round
(direct/converter's Comparisons.java).

usage: test_comparisons.py [--build DIR] [--work DIR] [--jdk DIR]
"""

import re
import subprocess

import converting
from converting import build_apps

SOURCES = converting.HERE / "comparisons"
RULES = ("-dontobfuscate", "-keep class Main { *; }")
# dexdump: a register gets a 0 and is then the left side of a comparison.
ZERO_FIRST = re.compile(r": const/4 (v\d+), #int 0 .*\n.*: if-(lt|le|gt|ge) \1, ")


class ComparisonsTest(converting.ConverterTest):
    def test_d8_debug(self):
        work = self.check("d8-debug", self.debug_dex)
        # Otherwise the test tests nothing.
        code = subprocess.run([build_apps.newest(build_apps.sdk_home() / "build-tools", "3*") / f"dexdump{build_apps.EXE}", "-d", work / "classes.dex"],
                              capture_output=True, check=True, encoding="utf-8", errors="replace").stdout
        self.assertEqual({kind for _, kind in ZERO_FIRST.findall(code)}, {"lt", "le", "gt", "ge"})

    def test_d8(self):
        self.check("d8", lambda work, jar: self.dex(work, jar, "d8"))

    def test_r8(self):
        self.check("r8", lambda work, jar: self.dex(work, jar, "r8", RULES))

    def check(self, name, dex):
        work = self.folder(f"comparisons-{name}")
        javac = self.javac(work, sorted(SOURCES.glob("*.java")), "-g")
        converted, _ = self.converted(work, dex(work, javac))
        self.assertGreater(len(self.same(javac, converted)), 80)
        return work

    def debug_dex(self, work, jar):
        """Like dex(), for a debug build: D8 then does not swap the sides of a comparison."""
        sdk = build_apps.sdk_home()
        self.tool("java", "-cp", build_apps.newest(sdk / "build-tools", "3*") / "lib" / "d8.jar", "com.android.tools.r8.D8", "--debug", "--min-api", "29",
                  "--lib", build_apps.newest(sdk / "platforms", "android-3*") / "android.jar", "--output", work, jar)
        return work / "classes.dex"


if __name__ == "__main__":
    converting.main()
