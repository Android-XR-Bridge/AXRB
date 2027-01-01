"""Collects what the license of OpenJDK asks for beside java-base-patch.jar.

The jar replaces classes of java.base with changed ones (direct/framework/build.py).
OUT gets the unchanged source of every class the JDK has too, the JDK's license
texts and a README that names the classes and the JDK. The classes are read from
the jar, so the list is right whatever is replaced. A class whose source is not in
the JDK ends the build.

usage: openjdk_sources.py JAR JDK OUT
"""

import pathlib
import re
import sys
import zipfile


def replaced_classes(jar, jdk):
    """The outermost classes in `jar` that change a class of the JDK's java.base."""
    with zipfile.ZipFile(jar) as patch, zipfile.ZipFile(jdk / "jmods" / "java.base.jmod") as module:
        own = {name.removeprefix("classes/") for name in module.namelist()}
        return sorted({re.sub(r"(\$[^/]*)?\.class$", "", name) for name in patch.namelist() if name.endswith(".class") and name in own})


def main(jar, jdk, out):
    jdk, out = pathlib.Path(jdk), pathlib.Path(out)
    release = dict(re.findall(r'^(\w+)="(.*)"$', (jdk / "release").read_text(encoding="utf-8"), re.MULTILINE))
    classes = replaced_classes(jar, jdk)
    with zipfile.ZipFile(jdk / "lib" / "src.zip") as sources:
        for name in classes:
            target = out / "java.base" / f"{name}.java"
            target.parent.mkdir(parents=True, exist_ok=True)
            try:
                target.write_bytes(sources.read(f"java.base/{name}.java"))
            except KeyError:
                sys.exit(f"{jar} replaces {name}, but {jdk / 'lib' / 'src.zip'} has no source of it")
    for name in ("LICENSE", "ASSEMBLY_EXCEPTION", "ADDITIONAL_LICENSE_INFO"):
        text = jdk / "legal" / "java.base" / name
        if text.is_file():
            (out / name).write_bytes(text.read_bytes())
    lines = [
        f"framework/java-base-patch.jar replaces these classes of OpenJDK {release.get('JAVA_RUNTIME_VERSION')}",
        f"({release.get('IMPLEMENTOR')}) or classes inside them:", "",
        *(f"  {name.replace('/', '.')}" for name in classes), "",
        "AXRB changed them when it was built, so that they behave as on Android",
        "(direct/framework/javabase*, direct/converter). The unchanged source of each is in",
        "the folder java.base. They are under the GNU General Public License version 2 with",
        f"the Classpath Exception (LICENSE). Complete sources: {release.get('SOURCE_REPO', 'https://github.com/openjdk/jdk21u')}",
    ]
    (out / "README.txt").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(classes)} classes of OpenJDK in {pathlib.Path(jar).name}: {', '.join(name.rpartition('/')[2] for name in classes)}")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
