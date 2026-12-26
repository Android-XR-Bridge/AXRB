"""Static, private and super calls of interface methods (direct/converter's
Interfaces.java).

usage: test_interfaces.py [--build DIR] [--work DIR] [--jdk DIR]
"""

import shutil
import zipfile

import converting

SOURCES = converting.HERE / "interfaces"
# R8 may do everything but give the types other names, merge them and remove constructors, which is a matter of its own.
RULES = ("-dontobfuscate", "-keep class Main { public static void main(java.lang.String[]); }", "-keep,allowshrinking class * {}",
         "-keepclassmembers class * { <init>(...); }")


class InterfacesTest(converting.ConverterTest):
    def test_r8(self):
        work = self.folder("interfaces-r8")
        javac = self.javac(work, sorted(SOURCES.glob("*.java")))
        self.assertGreater(len(self.same(javac, self.converted(work, self.dex(work, javac, "r8", RULES))[0])), 10)

    def test_d8(self):
        """Two DEX files, one with the interfaces, and another one that the app loads later."""
        work = self.folder("interfaces-d8")
        everything = self.javac(work, sorted(SOURCES.glob("*.java")))
        parts = {}
        for name, sources in {"other": ["Greeter", "Loud", "Polite"], "main": ["Main", "People"], "plugin": ["plugin/Plugin"]}.items():
            parts[name] = self.folder(f"interfaces-d8/{name}")
            self.javac(parts[name], [SOURCES / f"{s}.java" for s in sources], "-cp", work / "classes", "-implicit:none")
            self.dex(parts[name], parts[name] / "javac.jar", "d8")
        with zipfile.ZipFile(work / "app.apk", "w") as apk:
            apk.write(parts["main"] / "classes.dex", "classes.dex")
            apk.write(parts["other"] / "classes.dex", "classes2.dex")
        converted, _ = self.converted(work, work / "app.apk")
        plugin, _ = self.converted(parts["plugin"], parts["plugin"] / "classes.dex", converted)
        # Beside javac's classes and the converted ones, under the same name.
        for jar, folder in ((parts["plugin"] / "javac.jar", "plugin-javac"), (plugin, "plugin-converted")):
            shutil.copyfile(jar, work / f"{folder}.jar")
        expected = self.lines(everything, arguments=[work / "plugin-javac.jar"])
        self.assertIn("loaded later: <Hello plugin>7<HELLO PLUGIN>7!", expected)
        for mode, options in converting.MODES.items():
            with self.subTest(mode=mode):
                self.assertEqual(expected, self.lines(converted, *converting.APP_CODE, *options, arguments=[work / "plugin-converted.jar"]))


if __name__ == "__main__":
    converting.main()
