"""Builds the container's test apps: small Android apps without any XR.

  views    Java views, resources, a dialog, a SurfaceView drawn with lockCanvas,
           a second activity and a JNI library (bitmaps, sockets, files, threads)
  assets   AssetManager.open and AAsset: stored, compressed and damaged assets
  software NativeActivity (native_app_glue) drawing with ANativeWindow_lock
  looper   Java only: descriptors that a MessageQueue watches
  gles     the same drawing with EGL and OpenGL ES 3
  descriptors  Java only: how it gets file descriptors and lets go of them
  glprograms  native only: OpenGL ES programs whose binaries it keeps for its next start
  minimized  views, canvases, sound and OpenGL ES that never rest, and count
  vulkan   the same drawing with a Vulkan swapchain
  libraries  native libraries that cannot be loaded
  glview   Java only: GLSurfaceView with OpenGL ES 2 and 1, EGL14 offscreen
  keepalive  Java only: HttpURLConnection's idle connections, with servers of its own
  watch    Java only: android.os.FileObserver
  activities  activities on top of each other
  media    android.media and the NDK's media library on a small clip
  video    a video beneath views, which moves, hides and is covered by others
  platform  the Java API beside windows and media: databases, JSON, system calls,
           services, broadcasts
  prefs    preferences that apply() leaves to be written later, and ways to end before that
  threads  Java threads that call native code, hundreds of them, and end
  tempfiles  Java only: /proc and /sys, and what is left in the host's temporary directory
  shrunk   the same after R8, which removes and merges code
  buffers  native only: AHardwareBuffers, of video as well, in Vulkan
  glbuffers  native only: AHardwareBuffers and an ImageReader with OpenGL ES
  httpbody  Java only: the bodies HttpURLConnection gives, with servers of its own
  gletc2   native only: ETC2 and EAC textures with OpenGL ES
  glstreams  native only: OpenGL ES buffer objects, filled, mapped and drawn at random
  glthreads  native only: OpenGL ES on four threads whose contexts share nothing
  x86      a copy of views with x86_64 code only, which must be refused
  onload   libraries whose JNI_OnLoad fails
  results  activities that wait for results, are made again and end meanwhile

usage: build_apps.py --out DIR [--only NAME]...
Needs the Android SDK (platform, build-tools), an NDK and a JDK, as the
framework build does. Unsigned APKs: the container does not check signatures.
"""

import argparse
import hashlib
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "framework"))
from build import EXE, MACOS, WINDOWS, find_jdk  # noqa: E402

NDK_HOST = "windows-x86_64" if WINDOWS else "darwin-x86_64" if MACOS else "linux-x86_64"

APPS = {
    "views": {"dir": "views", "native": {"arm64-v8a": ["views/native.cpp"]}, "lib": "viewstest", "flags": ["-ljnigraphics", "-landroid", "-llog"]},
    "assets": {"dir": "assets", "native": {"arm64-v8a": ["assets/native.cpp"]}, "lib": "assetstest", "flags": ["-landroid"], "numbers": True},
    "software": {"dir": "native", "define": "SOFTWARE", "flags": []},
    "looper": {"dir": "looper", "native": {}, "flags": []},
    "onload": {"dir": "onload", "native": {"arm64-v8a": ["onload/native.cpp"]}, "lib": "onloadtest0", "flags": []},
    "gles": {"dir": "native", "define": "GLES", "flags": ["-lEGL", "-lGLESv3"]},
    "descriptors": {"dir": "descriptors", "native": {}, "flags": []},
    "glprograms": {"dir": "glprograms", "native": {"arm64-v8a": ["glprograms/main.cpp"]}, "define": "GLPROGRAMS", "flags": ["-lEGL", "-lGLESv3"]},
    "minimized": {"dir": "minimized", "native": {}, "flags": []},
    "vulkan": {"dir": "native", "define": "VULKAN", "flags": ["-lvulkan"]},
    "video": {"dir": "video", "native": {}, "assets": "media/assets", "flags": []},
    "glview": {"dir": "glview", "native": {}, "flags": []},
    "keepalive": {"dir": "keepalive", "native": {}, "flags": []},
    "watch": {"dir": "watch", "native": {}, "flags": []},
    "libraries": {"dir": "libraries", "native": {"arm64-v8a": ["libraries/native.cpp"]}, "lib": "librariestest", "flags": ["-Wl,--no-as-needed", "-landroid"]},
    "activities": {"dir": "activities", "native": {}, "flags": []},
    "media": {"dir": "media", "native": {"arm64-v8a": ["media/native.cpp", "media/microphone.cpp"]}, "lib": "mediatest", "flags": ["-lmediandk", "-landroid", "-llog", "-laaudio", "-lOpenSLES"]},
    "platform": {"dir": "platform", "native": {"arm64-v8a": ["platform/configuration.cpp", "platform/native.cpp"]}, "lib": "platformtest", "flags": ["-landroid"], "plugin": "platform/plugin", "signed": True, "large_method": "axrb.test.platform.Large"},
    "prefs": {"dir": "prefs", "native": {"arm64-v8a": ["prefs/native.cpp"]}, "lib": "prefstest", "flags": []},
    "threads": {"dir": "threads", "native": {"arm64-v8a": ["threads/native.cpp"]}, "lib": "threadstest", "flags": ["-landroid", "-llog"]},
    "tempfiles": {"dir": "tempfiles", "native": {}, "flags": []},
    "buffers": {"dir": "buffers", "native": {"arm64-v8a": ["buffers/main.cpp"]}, "define": "BUFFERS", "assets": "media/assets",
                "shaders": ["buffers/sample.comp"], "flags": ["-lvulkan", "-lmediandk", "-lnativewindow"]},
    "results": {"dir": "results", "native": {}, "flags": []},
    "glbuffers": {"dir": "buffers", "native": {"arm64-v8a": ["buffers/gles.cpp"]}, "define": "GLBUFFERS",
                  "flags": ["-lEGL", "-lGLESv3", "-lmediandk", "-lnativewindow"]},
    "httpbody": {"dir": "httpbody", "native": {}, "flags": []},
    "gletc2": {"dir": "buffers", "native": {"arm64-v8a": ["buffers/etc2.cpp"]}, "define": "GLETC2", "flags": ["-lEGL", "-lGLESv3"]},
    "glstreams": {"dir": "buffers", "native": {"arm64-v8a": ["buffers/streams.cpp"]}, "define": "GLSTREAMS", "flags": ["-lEGL", "-lGLESv3"]},
    "glthreads": {"dir": "buffers", "native": {"arm64-v8a": ["buffers/threads.cpp"]}, "define": "GLTHREADS", "flags": ["-lEGL", "-lGLESv3"]},
    "x86": {"dir": "views", "native": {"x86_64": ["views/native.cpp"]}, "lib": "viewstest", "flags": ["-ljnigraphics", "-landroid", "-llog"]},
}
# What the plugin may use; what Android's own build keeps in every app; what the tests look up by name.
APPS["shrunk"] = {**APPS["platform"], "r8": """
-keep interface axrb.test.** { *; }
-keepclasseswithmembernames,includedescriptorclasses class * { native <methods>; }
-keepclassmembers class * implements android.os.Parcelable { public static final ** CREATOR; }
-keepclassmembers public class * extends android.view.View { void set*(***); *** get*(); }
-keepclassmembers class axrb.test.** { *** set*(***); *** get*(); }
-keepnames class axrb.test.platform.FileWays
"""}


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


def write_numbers(apk):
    """The assets app's: 0, 1, 2... as 32-bit integers."""
    large, small = (struct.pack(f"<{size // 4 + 1}I", *range(size // 4 + 1))[:size] for size in (1200002, 5001))
    with zipfile.ZipFile(apk, "a", zipfile.ZIP_DEFLATED) as z:
        for name, data, method in (("stored", large, zipfile.ZIP_STORED), ("packed", large, None), ("small_stored", small, zipfile.ZIP_STORED),
                                   ("small_packed", small, None), ("crc_stored", large, zipfile.ZIP_STORED), ("crc_packed", large, None),
                                   ("cut", large, None), ("small_crc", small, None), ("empty", b"", None), ("folder/file", small, None)):
            z.writestr(f"assets/{name}.bin", data, method)
        cut = z.getinfo("assets/cut.bin").compress_size // 2
    # Damage: a wrong CRC-32, and compressed data that ends early.
    data = bytearray(apk.read_bytes())
    for name, field, value in (("crc_stored", 16, 1), ("crc_packed", 16, 1), ("small_crc", 16, 1), ("cut", 20, cut)):
        entry = data.rindex(f"assets/{name}.bin".encode()) - 46  # in the directory at the end
        data[entry + field:entry + field + 4] = struct.pack("<I", value)
    apk.write_bytes(data)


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
            "--target-sdk-version", "32", "--java", work / "gen", "--proguard", work / "rules"]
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
    if java:
        java += sorted((work / "gen").rglob("*.java"))
        (work / "classes").mkdir()
        run([jdk / "bin" / f"javac{EXE}", "-nowarn", "-Xlint:-options", "-source", "11", "-target", "11", "-encoding", "UTF-8", "-cp", platform,
             "-d", work / "classes", *java])
        compiler = ["com.android.tools.r8.D8"]
        if "r8" in app:
            (work / "more-rules").write_text(app["r8"])
            compiler = ["com.android.tools.r8.R8", "--pg-conf", work / "rules", "--pg-conf", work / "more-rules"]
        run([jdk / "bin" / f"java{EXE}", "-cp", tools / "lib" / "d8.jar", *compiler, "--release", "--min-api", "29", "--lib", platform,
             "--output", work, *sorted((work / "classes").rglob("*.class"))])
    if "plugin" in app:  # code of its own, loaded at run time: assets/plugin.dex
        (work / "plugin").mkdir()
        run([jdk / "bin" / f"javac{EXE}", "-nowarn", "-Xlint:-options", "-source", "11", "-target", "11", "-cp", f"{platform}{os.pathsep}{work / 'classes'}",
             "-d", work / "plugin", *sorted((HERE / app["plugin"]).rglob("*.java"))])
        run([jdk / "bin" / f"java{EXE}", "-cp", tools / "lib" / "d8.jar", "com.android.tools.r8.D8", "--release", "--min-api", "29", "--lib", platform,
             "--classpath", work / "classes", "--output", work / "plugin", *sorted((work / "plugin").rglob("*.class"))])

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
    if app.get("numbers"):
        write_numbers(work / "base.apk")
    if app.get("signed"):  # with a key of its own, made now
        key_store = work / "test.keystore"
        run([jdk / "bin" / f"keytool{EXE}", "-genkeypair", "-keystore", key_store, "-storepass", "android", "-alias", "test", "-keyalg", "EC",
             "-validity", "10000", "-dname", "CN=AXRB container tests"])
        run([jdk / "bin" / f"java{EXE}", "-jar", tools / "lib" / "apksigner.jar", "sign", "--ks", key_store, "--ks-pass", "pass:android", work / "base.apk"])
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
