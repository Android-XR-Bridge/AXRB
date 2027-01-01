"""Builds AXRB's Android framework for the HLE runtime, on Windows, macOS or Linux.

Output (in --out):
  framework.jar        android.* and com.axrb.runtime classes, for the desktop JVM
  framework-res.apk    the framework resource package (@android:... resources)
  java-base-patch.jar  java.io with Android path semantics, and public members of classes
                       that are not public open to reflection (--patch-module java.base)
  axrb-converter.jar   the DEX-to-JVM converter (direct/converter) and its libraries in lib/
                       (two of dex2jar's are changed, see Main.patchDex2jar)

java-base-patch.jar is made for one system (Windows, or macOS and Linux) and from
classes of one JDK: the JDK of the build, or the one named by
--target-jdk, which may be another system's. The other files are the same
everywhere.

usage: build.py --out DIR [--jdk DIR] [--sdk DIR] [--target-jdk DIR]
"""

import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import urllib.request
import zipfile

import framework_res

HERE = pathlib.Path(__file__).resolve().parent
TOOLCHAIN = json.loads((HERE / "toolchain.json").read_text(encoding="utf-8"))
# DexConverter.java repeats what Dex2jar and ExDex2Asm do with a class, so another version must not come in unnoticed.
DEX_CONVERTER_IS_FOR = {
    "dex-ir": "ecac2eb44ad9393ac579d5d4e48520b485e90ab6536becdb061466fef92d9bb8",
    "dex-reader": "177a7ddc7a9b7cc1e9a86603f93599461bc64ed8d5574b80f42391390ea9ec7d",
    "dex-reader-api": "490cac37ca090db759295eae2c279536bca7c77e8cfa3be4372210a6a4ca9d2a",
    "dex-translator": "9bb5a7852cfc9698d130cc780513bb202a8b0c59bf8dd43c3f25cf32c587741d",
}
WINDOWS, MACOS = os.name == "nt", sys.platform == "darwin"
EXE = ".exe" if WINDOWS else ""


def jdk_home(directory):
    """The directory with bin/ and lib/: on macOS a JDK is a bundle around it."""
    bundled = pathlib.Path(directory) / "Contents" / "Home"
    return bundled if bundled.is_dir() else pathlib.Path(directory)


def jdk_release(home):
    """The JDK's `release` file ({} if there is none)."""
    file = home / "release"
    return dict(re.findall(r'^(\w+)="(.*)"$', file.read_text(encoding="utf-8"), re.MULTILINE)) if file.is_file() else {}


def is_jdk_21(home):
    return (home / "bin" / ("javac" + EXE)).is_file() and jdk_release(home).get("JAVA_VERSION", "").split(".")[0] == "21"


def installed_jdks():
    """The JDKs where the system keeps them, and a description of the places."""
    if WINDOWS:
        return sorted(pathlib.Path("C:/Program Files/Java").glob("jdk-21*"), reverse=True), "C:/Program Files/Java/jdk-21*"
    if MACOS:
        found = subprocess.run(["/usr/libexec/java_home", "-v", "21"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout.split("\n")
        brewed = [f"{prefix}/opt/openjdk@21/libexec/openjdk.jdk" for prefix in ("/opt/homebrew", "/usr/local")]
        return [f for f in found if f] + brewed, "/usr/libexec/java_home -v 21, " + ", ".join(brewed)
    return sorted(pathlib.Path("/usr/lib/jvm").glob("*"), reverse=True), "/usr/lib/jvm/*"


def find_jdk(explicit):
    for name, value in (("--jdk", explicit), ("AXRB_JDK", os.environ.get("AXRB_JDK"))):
        if value:
            if is_jdk_21(jdk_home(value)):
                return jdk_home(value)
            sys.exit(f"{name}: {value} is not a JDK 21")
    java_home = os.environ.get("JAVA_HOME")
    installed, places = installed_jdks()
    for candidate in ([java_home] if java_home else []) + installed:
        if is_jdk_21(jdk_home(candidate)):
            return jdk_home(candidate)
    sys.exit(f"no JDK 21 found. Looked at --jdk, AXRB_JDK, JAVA_HOME ({java_home or 'not set'}) and {places}.\n"
             "Install one (https://adoptium.net/temurin/releases/?version=21) or name it with --jdk or AXRB_JDK.")


def find_in_sdk(explicit, wanted):
    """The files of the Android SDK named by `wanted` (package -> path below the SDK), each from the first SDK that has it."""
    if explicit:
        sdks = [explicit]
    else:
        sdks = [os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT")]
        if WINDOWS:
            sdks.append(pathlib.Path(os.environ["LOCALAPPDATA"]) / "Android" / "Sdk")
        elif MACOS:
            sdks.append(pathlib.Path.home() / "Library/Android/sdk")
            sdks += [f"{p}/share/android-commandlinetools" for p in ("/opt/homebrew", "/usr/local")]
        else:
            sdks.append(pathlib.Path.home() / "Android/Sdk")
    sdks = list(dict.fromkeys(pathlib.Path(s) for s in sdks if s))
    found = {package: next((s / path for s in sdks if (s / path).is_file()), None) for package, path in wanted.items()}
    missing = [package for package, file in found.items() if not file]
    if missing:
        sys.exit("the framework's resources need the Android SDK, of which this is missing:\n"
                 + "".join(f"  {wanted[package]}\n" for package in missing)
                 + "Looked in " + ", ".join(f"{s}{'' if s.is_dir() else ' (does not exist)'}" for s in sdks) + ".\n"
                 + "Install it with Android Studio or the command-line tools (https://developer.android.com/studio#command-line-tools-only):\n"
                 + "  sdkmanager " + " ".join(f'"{package}"' for package in missing) + "\n"
                 + "or name the SDK with --sdk or ANDROID_HOME.")
    return list(found.values())


def dex2jar_libraries():
    """The pinned dex2jar release's jars, downloaded into third_party/dex2jar if they are not there."""
    pin = TOOLCHAIN["dex2jar"]
    root = HERE.parent.parent / "third_party" / "dex2jar"
    libs = root / f"dex-tools-{pin['version']}" / "lib"
    if not libs.is_dir():
        print("downloading", pin["url"], flush=True)
        root.mkdir(parents=True, exist_ok=True)
        archive = root / pathlib.PurePosixPath(pin["url"]).name
        if shutil.which("curl"):  # Python of python.org has no certificates on macOS
            subprocess.run(["curl", "-fsSL", "-o", str(archive), pin["url"]], check=True)
        else:
            urllib.request.urlretrieve(pin["url"], archive)
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        if digest != pin["sha256"]:
            archive.unlink()
            sys.exit(f"{pin['url']}: SHA-256 {digest}, expected {pin['sha256']}")
        with zipfile.ZipFile(archive) as z:
            z.extractall(root)
        archive.unlink()
    jars = sorted(libs.glob("*.jar"))
    if not jars:
        sys.exit(f"dex2jar libraries missing in {libs}")
    for name, expected in DEX_CONVERTER_IS_FOR.items():
        jar = libs / f"{name}-{pin['version']}.jar"
        digest = hashlib.sha256(jar.read_bytes()).hexdigest() if jar.is_file() else "missing"
        if digest != expected:
            sys.exit(f"{jar}: SHA-256 {digest}, expected {expected}\nBring DexConverter.java in line with this version's Dex2jar and ExDex2Asm, "
                     "compare both ways with the converter's --check over some apps, then change DEX_CONVERTER_IS_FOR.")
    return jars


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--jdk", help="the JDK 21 to build with")
    parser.add_argument("--sdk", help="the Android SDK")
    parser.add_argument("--target-jdk", help="the JDK 21 the runtime will use, if it is not the one to build with (any system's)")
    args = parser.parse_args()
    out = pathlib.Path(args.out).resolve()
    jdk = find_jdk(args.jdk)
    platform, build_tools = (TOOLCHAIN["fixture_toolchain"][k] for k in ("public_ids_platform", "build_tools"))
    api, aapt2 = find_in_sdk(args.sdk, {f"platforms;{platform}": f"platforms/{platform}/android.jar",
                                        f"build-tools;{build_tools}": f"build-tools/{build_tools}/aapt2{EXE}"})
    libs = dex2jar_libraries()
    work = out / "framework-work"
    gen = work / "gen"
    classes = work / "classes"
    if classes.exists():
        shutil.rmtree(classes)
    classes.mkdir(parents=True)

    def tool(name, *arguments):
        options = ["-J-Duser.language=en", "-nowarn"] if name == "javac" else []
        subprocess.run([str(jdk / "bin" / (name + EXE)), *options, *(str(a) for a in arguments)], check=True)

    resources = framework_res.build(aapt2, api, work, gen)
    sources = [str(p) for p in (HERE / "java").rglob("*.java")] + [str(gen / "android" / "R.java")]
    listing = work / "sources.txt"
    listing.write_text("\n".join('"' + s.replace("\\", "/") + '"' for s in sources), encoding="utf-8")
    tool("javac", "--release", "21", "-encoding", "UTF-8", "-Xmaxerrs", "500", "-d", classes, f"@{listing}")
    # The rest of Android's public API, as members that do nothing (tools/ApiStubs.java).
    tool("java", "-cp", libs[0].parent / "*", HERE / "tools" / "ApiStubs.java", api, classes)
    jar = out / "framework.jar"
    tool("jar", "cf", jar, "-C", classes, ".")
    shutil.copyfile(resources, out / "framework-res.apk")

    # The converter (also patches classes of the JDK).
    conv_classes = work / "converter-classes"
    if conv_classes.exists():
        shutil.rmtree(conv_classes)
    classpath = os.pathsep.join(str(l) for l in libs)
    tool("javac", "--release", "21", "-cp", classpath, "-d", conv_classes, *(HERE.parent / "converter" / "src").rglob("*.java"))
    converter = out / "axrb-converter.jar"
    tool("jar", "cf", converter, "-C", conv_classes, ".")
    lib_out = out / "lib"
    lib_out.mkdir(exist_ok=True)
    for lib in libs:
        if lib.name.startswith(("dex-ir-", "dex-translator-")):  # so that the same code is always converted to the same classes
            tool("java", "-cp", f"{converter}{os.pathsep}{classpath}", "com.axrb.converter.Main", "--patch-dex2jar", lib, lib_out / lib.name)
        else:
            shutil.copyfile(lib, lib_out / lib.name)

    # dex2jar with its comparisons corrected (Comparisons.java).
    translator = next(lib.name for lib in libs if lib.name.startswith("dex-translator-"))
    tool("java", "-cp", f"{converter}{os.pathsep}{classpath}", "com.axrb.converter.Comparisons", lib_out / translator)

    # java.base patch: our java.io file system and the rewritten classes.
    target = jdk_home(args.target_jdk).resolve() if args.target_jdk else jdk
    system = jdk_release(target).get("OS_NAME")
    if not system:
        sys.exit(f"--target-jdk: {target} is not a JDK (it has no file named release)")
    base_classes = work / "javabase-classes"
    if base_classes.exists():
        shutil.rmtree(base_classes)
    base_src = [HERE / "javabase", HERE / ("javabase-windows" if system == "Windows" else "javabase-unix")]
    tool("javac", *(["--system", target] if args.target_jdk else []), "--patch-module", "java.base=" + os.pathsep.join(str(d) for d in base_src),
         "-d", base_classes, *(p for d in base_src for p in d.rglob("*.java")))
    tool("java", "-cp", f"{converter}{os.pathsep}{classpath}", "com.axrb.converter.Main", "--patch-jdk", base_classes,
         *([target] if args.target_jdk else []))
    patch = out / "java-base-patch.jar"
    tool("jar", "cf", patch, "-C", base_classes, ".")

    # The converter's dex2jar uses ConstantArrays.java and BoxedNumbers.java, which correct classes of its own.
    for lib in libs:
        if lib.name.startswith("dex-translator-"):
            tool("java", "-cp", f"{converter}{os.pathsep}{classpath}", "com.axrb.converter.ConstantArrays", lib_out / lib.name)
    print(f"{jar} ({jar.stat().st_size} bytes), {out / 'framework-res.apk'}, {patch} ({system}), {converter}")


if __name__ == "__main__":
    main()
