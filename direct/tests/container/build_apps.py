"""Builds the container's test apps: small Android apps without any XR.

  views    Java views, resources, a dialog, a SurfaceView drawn with lockCanvas,
           a second activity and a JNI library (bitmaps, sockets, files, threads)
  software NativeActivity (native_app_glue) drawing with ANativeWindow_lock
  gles     the same drawing with EGL and OpenGL ES 3
  vulkan   the same drawing with a Vulkan swapchain
  glview   Java only: GLSurfaceView with OpenGL ES 2 and 1, EGL14 offscreen
  media    android.media and the NDK's media library on a small clip
  platform  the Java API beside windows and media: databases, JSON, system calls,
           services, broadcasts
  buffers  native only: AHardwareBuffers, of video as well, in Vulkan
  glbuffers  native only: AHardwareBuffers and an ImageReader with OpenGL ES
  x86      a copy of views with x86_64 code only, which must be refused

usage: build_apps.py --out DIR [--only NAME]...
Needs the Android SDK (platform, build-tools), an NDK and a JDK, as the
framework build does. Unsigned APKs: the container does not check signatures.
"""

import argparse
import hashlib
import os
import pathlib
import shutil
import subprocess
import sys
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "framework"))
from build import EXE, MACOS, WINDOWS, find_jdk  # noqa: E402

NDK_HOST = "windows-x86_64" if WINDOWS else "darwin-x86_64" if MACOS else "linux-x86_64"

APPS = {
    "views": {"dir": "views", "native": {"arm64-v8a": ["views/native.cpp"]}, "lib": "viewstest", "flags": ["-ljnigraphics", "-landroid", "-llog"]},
    "software": {"dir": "native", "define": "SOFTWARE", "flags": []},
    "gles": {"dir": "native", "define": "GLES", "flags": ["-lEGL", "-lGLESv3"]},
    "vulkan": {"dir": "native", "define": "VULKAN", "flags": ["-lvulkan"]},
    "glview": {"dir": "glview", "native": {}, "flags": []},
    "media": {"dir": "media", "native": {"arm64-v8a": ["media/native.cpp", "media/microphone.cpp"]}, "lib": "mediatest", "flags": ["-lmediandk", "-landroid", "-llog", "-laaudio", "-lOpenSLES"]},
    "platform": {"dir": "platform", "native": {}, "flags": [], "plugin": "platform/plugin", "large_method": "axrb.test.platform.Large"},
    "buffers": {"dir": "buffers", "native": {"arm64-v8a": ["buffers/main.cpp"]}, "define": "BUFFERS", "assets": "media/assets",
                "shaders": ["buffers/sample.comp"], "flags": ["-lvulkan", "-lmediandk", "-lnativewindow"]},
    "glbuffers": {"dir": "buffers", "native": {"arm64-v8a": ["buffers/gles.cpp"]}, "define": "GLBUFFERS",
                  "flags": ["-lEGL", "-lGLESv3", "-lmediandk", "-lnativewindow"]},
    "x86": {"dir": "views", "native": {"x86_64": ["views/native.cpp"]}, "lib": "viewstest", "flags": ["-ljnigraphics", "-landroid", "-llog"]},
}


def newest(root, pattern):
    def key(path):
        return [int(part) if part.isdigit() else -1 for part in path.name.replace("android-", "").replace("-", ".").split(".")]
    found = sorted((p for p in root.glob(pattern) if p.is_dir()), key=key)
    if not found:
        sys.exit(f"nothing matches {pattern} in {root}")
    return found[-1]


def sdk_home():
    if os.environ.get("ANDROID_HOME"):
        return pathlib.Path(os.environ["ANDROID_HOME"])
    if WINDOWS:
        return pathlib.Path(os.environ["LOCALAPPDATA"]) / "Android" / "Sdk"
    return pathlib.Path.home() / ("Library/Android/sdk" if MACOS else "Android/Sdk")


def run(command, **options):
    subprocess.run([str(part) for part in command], check=True, stdin=subprocess.DEVNULL, **options)


def large_method(name):
    """The source of a class whose run() has over 8,000 bytes of bytecode: a loop around a switch, as interpreters are written."""
    package, _, simple = name.rpartition(".")
    cases = "".join(f"            case {i}: a = b * {2 * i + 3} + c; b ^= m[a >>> 3 & 255]; m[b + {i} & 255] = a; break;\n" for i in range(300))
    return (f"package {package};\n\nfinal class {simple} {{\n    static int run(int rounds) {{\n        int a = 1, b = 2, c = 3;\n"
            "        final int[] m = new int[256];\n        for (int i = 0; i < rounds; ++i) {\n            switch ((a >>> 5 ^ i) % 300) {\n"
            f"{cases}            }}\n            c += a;\n        }}\n        return a + 31 * b + c;\n    }}\n}}\n")


def build(name, out, jdk):
    app = APPS[name]
    sdk = sdk_home()
    tools, platform = newest(sdk / "build-tools", "3*"), newest(sdk / "platforms", "android-3*") / "android.jar"
    ndk = pathlib.Path(os.environ.get("ANDROID_NDK_HOME") or newest(sdk / "ndk", "*"))
    source = HERE / app["dir"]
    work = out / "work" / name
    apk = out / f"{name}.apk"
    prebuilt = app.get("prebuilt", {})  # name in the APK -> an arm64 library's file
    inputs = sorted(p for p in source.rglob("*") if p.is_file()) + [pathlib.Path(__file__)] + sorted(prebuilt.values())
    assets = HERE / app["assets"] if "assets" in app else source / "assets"
    inputs += sorted(p for p in assets.rglob("*") if p.is_file() and p not in inputs)
    key = hashlib.sha256("".join(f"{p}:{hashlib.sha256(p.read_bytes()).hexdigest()}" for p in inputs).encode()).hexdigest()
    stamp = out / f"{name}.stamp"
    if apk.exists() and stamp.exists() and stamp.read_text() == key:
        return apk
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    manifest = source / "AndroidManifest.xml"
    if app.get("define"):
        text = manifest.read_text(encoding="utf-8").replace("@NAME@", app["define"].lower())
        manifest = work / "AndroidManifest.xml"
        manifest.write_text(text, encoding="utf-8")
    link = [tools / f"aapt2{EXE}", "link", "-o", work / "base.apk", "-I", platform, "--manifest", manifest, "--min-sdk-version", "29",
            "--target-sdk-version", "32", "--java", work / "gen"]
    if assets.is_dir():
        link += ["-A", assets]
    if (source / "res").is_dir():
        run([tools / f"aapt2{EXE}", "compile", "--dir", source / "res", "-o", work / "res.zip"])
        link.append(work / "res.zip")
    run(link)

    if "large_method" in app:
        file = work / "gen" / (app["large_method"].replace(".", "/") + ".java")
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(large_method(app["large_method"]), encoding="utf-8")
    java = sorted((source / "java").rglob("*.java")) if (source / "java").is_dir() else []
    if "plugin" in app:  # code of its own, loaded at run time: assets/plugin.dex
        (work / "plugin").mkdir()
        run([jdk / "bin" / f"javac{EXE}", "-nowarn", "-Xlint:-options", "-source", "11", "-target", "11", "-cp", platform, "-d", work / "plugin",
             *sorted((HERE / app["plugin"]).rglob("*.java"))])
        run([jdk / "bin" / f"java{EXE}", "-cp", tools / "lib" / "d8.jar", "com.android.tools.r8.D8", "--release", "--min-api", "29", "--lib", platform,
             "--output", work / "plugin", *sorted((work / "plugin").rglob("*.class"))])
    if java:
        java += sorted((work / "gen").rglob("*.java"))
        (work / "classes").mkdir()
        run([jdk / "bin" / f"javac{EXE}", "-nowarn", "-Xlint:-options", "-source", "11", "-target", "11", "-encoding", "UTF-8", "-cp", platform,
             "-d", work / "classes", *java])
        run([jdk / "bin" / f"java{EXE}", "-cp", tools / "lib" / "d8.jar", "com.android.tools.r8.D8", "--release", "--min-api", "29", "--lib", platform,
             "--output", work, *sorted((work / "classes").rglob("*.class"))])

    clang = ndk / "toolchains" / "llvm" / "prebuilt" / NDK_HOST / "bin" / f"clang++{EXE}"
    glue = ndk / "sources" / "android" / "native_app_glue"
    for shader in app.get("shaders", []):  # as C arrays: name.inc
        shader = HERE / shader
        run([newest(ndk / "shader-tools", NDK_HOST.split("-")[0] + "*") / f"glslc{EXE}", "-O", "-mfmt=c", shader, "-o", work / shader.with_suffix(".inc").name])
    libraries = []
    for abi, sources in app.get("native", {"arm64-v8a": ["native/main.cpp"]}).items():
        target = {"arm64-v8a": "aarch64-linux-android29", "x86_64": "x86_64-linux-android29"}[abi]
        library = work / abi / f"lib{app.get('lib', 'main')}.so"
        library.parent.mkdir()
        flags = ["-std=c++17", "-O2", "-Wall", "-Werror", "-fPIC", "-shared", "-static-libstdc++", f"-I{work}", f"-Wl,-soname,{library.name}"]
        files = [HERE / s for s in sources]
        if app.get("define"):
            flags += [f"-DAPP_{app['define']}", f"-I{glue}", "-u", "ANativeActivity_onCreate", "-llog", "-landroid"]
            run([clang.with_name(f"clang{EXE}"), f"--target={target}", "-O2", "-fPIC", "-c", glue / "android_native_app_glue.c", "-o", work / abi / "glue.o"])
            files.append(work / abi / "glue.o")
        run([clang, f"--target={target}", *files, *flags, *app["flags"], "-o", library])
        libraries.append((abi, library))

    with zipfile.ZipFile(work / "base.apk", "a", zipfile.ZIP_DEFLATED) as z:
        if java:
            z.write(work / "classes.dex", "classes.dex")
        if "plugin" in app:
            z.write(work / "plugin" / "classes.dex", "assets/plugin.dex")
        for abi, library in libraries:
            z.write(library, f"lib/{abi}/{library.name}", zipfile.ZIP_STORED)
        for file_name, library in prebuilt.items():
            z.write(library, f"lib/arm64-v8a/{file_name}", zipfile.ZIP_STORED)
    shutil.copyfile(work / "base.apk", apk)
    stamp.write_text(key)
    return apk


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--only", action="append", choices=sorted(APPS))
    parser.add_argument("--jdk")
    args = parser.parse_args()
    out = pathlib.Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    for name in args.only or APPS:
        print(build(name, out, find_jdk(args.jdk)))


if __name__ == "__main__":
    main()
