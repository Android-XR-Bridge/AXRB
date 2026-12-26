"""Numbers in code, fields, arrays and annotations, among them -0.0 (direct/converter's
LdcOptimizeAdapter.java).

usage: test_constants.py [--build DIR] [--work DIR] [--jdk DIR]
"""

import converting

RULES = ("-keep class Main { *; }", "-keep class Main$Values { *; }", "-keepattributes *Annotation*")


class ConstantsTest(converting.ConverterTest):
    def test_constants(self):
        for compiler in ("d8", "r8"):
            with self.subTest(compiler=compiler):
                work = self.folder(f"constants-{compiler}")
                javac = self.javac(work, [converting.HERE / "constants" / "Main.java"])
                expected = self.same(javac, self.converted(work, self.dex(work, javac, compiler, RULES))[0])
                self.assertTrue(expected[0].startswith("float: 80000000 0 3f800000 "), expected[0])


if __name__ == "__main__":
    converting.main()
