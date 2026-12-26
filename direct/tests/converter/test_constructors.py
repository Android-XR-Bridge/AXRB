"""Objects that R8 creates with a constructor of a superclass (direct/converter's
Constructors.java).

usage: test_constructors.py [--build DIR] [--work DIR] [--jdk DIR]
"""

import re

import converting

SOURCES = converting.HERE / "constructors"
# R8 may do everything but give the classes other names and merge them.
RULES = ("-dontobfuscate", "-keep class Main { public static void main(java.lang.String[]); }", "-keep,allowshrinking class Shapes$* {}",
         "-keepclassmembers class * implements java.io.Serializable { private static final long serialVersionUID; }")


class ConstructorsTest(converting.ConverterTest):
    def test_r8(self):
        self.check("r8", 5)

    def test_d8(self):
        self.check("d8", 0)

    def check(self, compiler, removed):
        work = self.folder(f"constructors-{compiler}")
        javac = self.javac(work, sorted(SOURCES.glob("*.java")))
        converted, _ = self.converted(work, self.dex(work, javac, compiler, RULES))
        # Otherwise the test tests nothing: the classes whose constructor R8 removed, though objects are made of them.
        without = {line for line in self.tool("java", *converting.APP_CODE, "-cp", converted, "Main", "constructors")[0].splitlines() if line.startswith("without ")}
        self.assertGreaterEqual(len(without), removed, without)
        self.assertGreater(len(self.same(javac, converted)), 20)


if __name__ == "__main__":
    converting.main()
