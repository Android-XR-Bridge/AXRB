"""Methods that hold a lock, and handlers around single instructions
(direct/converter's LockedMethods.java).

usage: test_locks.py [--seeds N] [--build DIR] [--work DIR] [--jdk DIR]

--seeds: how many sets of random programs (locks/programs.py) are converted (1).
"""

import argparse
import re
import sys

import converting
from locks import programs

RULES = ("-dontobfuscate", "-keep class Main { public static void main(java.lang.String[]); }")
# HotSpot says which methods it does not compile.
COMPILE = ("-XX:CompileOnly=P*::*",)
seeds = 1


class LocksTest(converting.ConverterTest):
    """The converted code must do what javac's does and have the exception handlers of the DEX file, and HotSpot must compile it."""

    def test_programs_with_d8(self):
        self.programs("d8")

    def test_programs_with_r8(self):
        self.programs("r8")

    def test_exceptions_with_d8(self):
        self.exceptions("d8")

    def test_exceptions_with_r8(self):
        self.exceptions("r8")

    def exceptions(self, compiler):
        work = self.folder(f"exceptions-{compiler}")
        javac = self.javac(work, [converting.HERE / "exceptions" / "Main.java"])
        expected = self.same(javac, self.converted(work, self.dex(work, javac, compiler, RULES))[0])
        self.assertNotIn("not caught", "\n".join(expected))

    def programs(self, compiler, count=40):
        for seed in range(1, seeds + 1):
            with self.subTest(seed=seed):
                work = self.folder(f"locks-{compiler}-{seed}")
                (work / "src").mkdir()
                for name, text in programs.sources(seed, count).items():
                    (work / "src" / name).write_text(text, encoding="utf-8")
                javac = self.javac(work, sorted((work / "src").iterdir()))
                code = self.dex(work, javac, compiler, (*RULES, "-keep class P* { <init>(); int run(int); int step*(int); }"))
                converted, errors = self.converted(work, code)
                # dex2jar cannot convert every method.
                without = sorted(set(re.findall(r"code for L(P\d+);", errors)))
                self.assertLess(len(without), count // 8, errors[-3000:])

                expected = self.lines(javac, arguments=without)
                self.assertEqual(len(expected), count - len(without))
                self.assertNotIn("LOCKED", "".join(expected))
                for mode, options in converting.MODES.items():
                    with self.subTest(mode=mode):
                        out = self.tool("java", *converting.APP_CODE, *options, *(() if mode == "interpreter" else COMPILE), "-cp", converted, "Main", *without)[0]
                        self.assertEqual(expected, [line[2:] for line in out.splitlines() if line.startswith("= ")])
                        self.assertNotIn("COMPILE SKIPPED", out)

                handlers = self.tool("java", "-cp", converting.OPTIONS.build / "framework" / "lib" / "*", converting.HERE / "locks" / "Handlers.java", code, converted)[0]
                different = [line for line in handlers.splitlines() if line.startswith(("LOST", "EXTRA")) and re.search(r" (P\d+)\.", line)[1] not in without]
                self.assertFalse(different, "\n".join(sorted(different)[:20]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--seeds", type=int, default=seeds)
    given, sys.argv[1:] = parser.parse_known_args()
    seeds = given.seeds
    converting.main()
