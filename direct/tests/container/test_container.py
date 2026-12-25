"""Runs the container's test apps (build_apps.py) without a window and checks
what they report and show.

usage: test_container.py [--build DIR] [--work DIR] [-k NAME]... [--display window] [--apps DIR]

Each test starts the runtime (axrb-direct.exe, or axrb-hle on macOS and Linux)
with an input script (hle/input_script.h), reads the app's "RESULT name=value"
lines from the log and compares pixels of the script's screenshots. Needs a
built runtime and framework in --build. --apps: the APKs of a build elsewhere
(build_apps.py --out), which are the same on every system, instead of building
them with the Android SDK and NDK.
"""

import argparse
import json
import os
import pathlib
import random
import re
import shutil
import struct
import subprocess
import sys
import time
import unittest
import zipfile
import zlib

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(ROOT / "direct" / "framework")]
import build_apps  # noqa: E402

OPTIONS = argparse.Namespace(build=ROOT / "build" / "direct", work=ROOT / "build" / "container", display="headless", jdk=None, apps=None)


def read_png(path):
    """(width, height, pixel(x, y) -> (r, g, b)) of an 8-bit RGB(A) PNG."""
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    at, packed, header = 8, b"", None
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            packed += body
        at += 12 + length
    width, height, depth, colour, _, _, interlace = header
    assert depth == 8 and colour in (2, 6) and not interlace, header
    size = 4 if colour == 6 else 3
    raw, stride = zlib.decompress(packed), width * size
    rows, previous = [], bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        method, row = raw[start], bytearray(raw[start + 1:start + 1 + stride])
        for i in range(stride if method else 0):
            left = row[i - size] if i >= size else 0
            up, corner = previous[i], previous[i - size] if i >= size else 0
            if method == 1:
                add = left
            elif method == 2:
                add = up
            elif method == 3:
                add = (left + up) // 2
            else:
                p = left + up - corner
                add = min((left, up, corner), key=lambda c: abs(p - c))
            row[i] = (row[i] + add) & 255
        rows.append(row)
        previous = row
    return width, height, lambda x, y: tuple(rows[y][x * size:x * size + 3])


def program(name):
    """The runtime ("axrb-direct") or the container tool of the build."""
    if not build_apps.WINDOWS:
        return OPTIONS.build / "bin" / name.replace("axrb-direct", "axrb-hle")
    return built(OPTIONS.build, f"{name}.exe")


def built(directory, name):
    """A program of a Windows build, of the configuration built last."""
    found = [directory / config / name for config in ("Release", "RelWithDebInfo")]
    return max(found, key=lambda path: path.stat().st_mtime if path.exists() else 0)


def build_app(name, jdk):
    if OPTIONS.apps is None:
        return build_apps.build(name, OPTIONS.work / "apps", jdk)
    apps = OPTIONS.work / "apps"
    apps.mkdir(parents=True, exist_ok=True)
    for file in (f"{name}.apk", f"{name}.stamp"):
        shutil.copyfile(OPTIONS.apps / file, apps / file)
    return apps / f"{name}.apk"


def convert(name):
    """The app's converted code, made once per APK."""
    jdk = build_apps.find_jdk(OPTIONS.jdk)
    apk = build_app(name, jdk)
    jar, stamp = apk.with_suffix(".jar"), apk.with_suffix(".jar.stamp")
    key = f"{apk.with_suffix('.stamp').read_text()} {(OPTIONS.build / 'framework' / 'axrb-converter.jar').stat().st_mtime_ns}"
    if not jar.exists() or not stamp.exists() or stamp.read_text() != key:
        run_converter(jdk, apk, jar).check_returncode()
        stamp.write_text(key)
    return apk, jar, jdk


def converter(jdk, *arguments, options=(), first=()):
    """The command that runs the converter; `first` is for classes before its own."""
    framework = OPTIONS.build / "framework"
    classpath = os.pathsep.join(map(str, [*first, framework / "axrb-converter.jar", framework / "lib" / "*"]))
    return [str(jdk / "bin" / f"java{build_apps.EXE}"), *options, "-cp", classpath, "com.axrb.converter.Main", *map(str, arguments)]


def run_converter(jdk, *arguments, options=(), first=(), parallel=True):
    env = {**os.environ, "AXRB_DIRECT_PARALLEL_DEX": "1" if parallel else "0"}
    return subprocess.run(converter(jdk, *arguments, options=options, first=first), stdin=subprocess.DEVNULL, capture_output=True,
                          encoding="utf-8", errors="replace", env=env)


class Run:
    """One session of an app."""

    def __init__(self, app, script, label=None, options=(), env=None, fresh=True, limit=20, size="800x600"):
        apk, jar, jdk = convert(app)
        self.dir = OPTIONS.work / "runs" / (label or app)
        self.dir.mkdir(parents=True, exist_ok=True)
        for old in self.dir.glob("*.png"):
            old.unlink()
        data = self.dir / "data"
        if fresh and data.exists():
            shutil.rmtree(data)
        (self.dir / "script.txt").write_text(script, encoding="utf-8")
        command = [program("axrb-direct"), "--data", data, "--hle-apk", apk, "--app-jar", jar, "--jdk", jdk,
                   "--framework", OPTIONS.build / "framework", "--hle-companion", OPTIONS.build / "guest" / "lib64" / "libaxrb_libc.so",
                   "--display", OPTIONS.display, "--audio", "none", "--input-script", self.dir / "script.txt", "--time-limit", limit]
        if size:
            command += ["--size", size]
        command += options
        environment = {k: v for k, v in os.environ.items() if not k.startswith("AXRB_") or k == "AXRB_DIRECT_PAGE_GRANULE"}
        environment.update(env or {})
        with open(self.dir / "log.txt", "wb") as log:
            process = subprocess.Popen([str(c) for c in command], stdin=subprocess.DEVNULL, stdout=log, stderr=log, env=environment)
            try:
                self.code = process.wait(limit + 40)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                self.code = "timeout"
        self.log = (self.dir / "log.txt").read_text(encoding="utf-8", errors="replace")
        self.results = {}
        for name, value in re.findall(r"RESULT ([^=\s]+)=([^\r\n]*)", self.log):
            self.results.setdefault(name, []).append(value)

    def image(self, name):
        return read_png(self.dir / name)


# What only some hosts have (docs/hle_runtime.md).
needs_codecs = unittest.skipUnless(os.name == "nt", "the runtime's media codecs are Windows' Media Foundation")
needs_surfaces = unittest.skipIf(sys.platform.startswith("linux"), "the Linux build has no windows, so nothing shows native surfaces")


class ContainerTest(unittest.TestCase):
    def finished(self, run):
        self.assertEqual(run.code, 0, f"exit code, see {run.dir / 'log.txt'}\n{run.log[-3000:]}")
        self.assertNotIn("FATAL EXCEPTION", run.log)
        self.assertNotRegex(run.log, "NoSuch(Method|Field)Error")
        self.assertNotIn("time limit", run.log)

    def near(self, image, x, y, colour, what):
        got = image[2](x, y)
        self.assertTrue(all(abs(a - b) <= 6 for a, b in zip(got, colour)), f"{what}: {got} at {x},{y}, expected {colour}")

    def test_views(self):
        run = Run("views", "\n".join([
            "screenshot first.png",
            "tap 100 246", "tap 100 246",         # Count
            "longpress 100 246",
            "tap 100 306", "type Hello 1", "key ENTER",
            "tap 20 356",                         # the check box
            "swipe 100 520 100 460",              # the scroll view
            "scroll 100 480 -3",
            "screenshot typed.png",
            "tap 100 406",                        # Next
            "wait 400",
            "screenshot surface.png",
            "tap 100 150",                        # the view above the surface
            "wait 200",
            "screenshot dialog.png",
            "back",                               # closes the dialog only
            "wait 200",
            "back",                               # leaves the second activity
            "wait 200",
            "resize 640 480",
            "wait 200",
            "screenshot small.png",
            "close",
        ]))
        self.finished(run)
        r = run.results
        self.assertEqual(r["application"], ["true"])
        self.assertEqual(r["title"], ["Container test"])
        self.assertEqual(r["model"], ["AXRB/AXRB Container"])
        self.assertEqual(r["xr_feature"], ["false"])
        self.assertEqual(r["touch_feature"], ["true"])
        self.assertEqual(r["display"], ["800x600@160"])
        self.assertEqual(r["orientation"], ["2"])
        self.assertEqual(r["sdk"], ["32/32"])
        self.assertGreater(int(r["memory"][0]), 1 << 30)
        self.assertEqual(r["count"], ["1", "2"])
        self.assertEqual(r["long_click"], ["true"])
        self.assertEqual(r["typed"], ["Hello 1"])
        self.assertEqual(r["checked"], ["true"])
        self.assertIn("true", r["scrolled"])
        self.assertEqual(r["jnigraphics"], ["4:ff112233"])
        self.assertEqual(r["native"], ["ok"])
        self.assertEqual((r["looper"], r["frames"]), (["ping"], ["ok"]))
        self.assertEqual((r["runs"], r["external"], r["asset"]), (["1"], ["1"], ["asset text"]))
        self.assertEqual(r["network"], ["ping"])
        self.assertEqual(r["surface"], ["400x300"])
        self.assertTrue(20 <= int(r["surface_fps"][0]) <= 70, r["surface_fps"])
        self.assertEqual(r["surface_destroyed"], ["true"])
        self.assertEqual(r["activity_result"], ["5/0"])
        self.assertEqual(r["destroyed"], ["true"])
        first = run.image("first.png")
        self.assertEqual(first[:2], (800, 600))
        self.near(first, 50, 166, (0x20, 0x60, 0xA0), "the panel")
        self.near(first, 700, 166, (255, 255, 255), "the background")
        self.assertTrue(any(first[2](x, y) == (0, 0, 0) for x in range(0, 300) for y in range(56, 116)), "no text in the greeting")
        surface = run.image("surface.png")
        self.near(surface, 20, 80, (255, 255, 255), "beside the surface")
        self.near(surface, 200, 300, (0, 0xC0, 0), "the surface's background")
        self.near(surface, 400, 350, (255, 0, 0), "the surface's rectangle")
        self.near(surface, 100, 150, (0, 0, 255), "the view above the surface")
        self.assertNotEqual(run.image("dialog.png")[2](20, 80), (255, 255, 255), "a dialog dims what is behind it")
        self.assertEqual(run.image("small.png")[:2], (640, 480))

    def test_second_run_keeps_data(self):
        Run("views", "close", label="views-twice")
        run = Run("views", "wait 100\nclose", label="views-twice", fresh=False)
        self.finished(run)
        self.assertEqual(run.results["runs"], ["2"])

    def test_phone_profile(self):
        run = Run("views", "screenshot phone.png\nclose", label="views-phone", options=["--profile", "phone"], size=None)
        self.finished(run)
        self.assertEqual(run.results["display"], ["450x900@180"])
        self.assertEqual(run.results["orientation"], ["1"])

    def drawing(self, app, env=None):
        run = Run(app, "\n".join(["wait 1000", "screenshot 0.png", "tap 600 100", "wait 200", "screenshot 1.png", "key A",
                                  "resize 640 400", "wait 400", "screenshot 2.png", "back"]), env=env)
        self.finished(run)
        r = run.results
        self.assertEqual(r["window"], ["800x600", "640x400"])  # one window, resized
        self.assertEqual(r["renderer"], ["ok", "ok"])
        self.assertEqual(r["touch"], ["600,100"])
        self.assertEqual(r["key"][:2], ["29/0", "29/1"])
        self.assertEqual(r["key"][2:], ["4/0", "4/1"])  # BACK, unhandled: the activity ends
        self.assertEqual(r["destroy"], ["1"])
        self.assertNotIn("draw", r)
        self.assertTrue(20 <= int(r["fps"][0]) <= 90, r["fps"])
        for name, left, right in [("0.png", (255, 0, 0), (0, 255, 0)), ("1.png", (0, 0, 255), (255, 0, 255)), ("2.png", (0, 0, 255), (255, 0, 255))]:
            image = run.image(name)
            self.assertEqual(image[:2], (640, 400) if name == "2.png" else (800, 600))
            for y in (20, image[1] - 20):
                self.near(image, 20, y, left, f"{name}, left half")
                self.near(image, image[0] - 20, y, right, f"{name}, right half")
        return run

    def test_native_software(self):
        self.drawing("software")

    def test_native_code_finishes_the_activity(self):
        run = Run("software", "wait 300\nkey F", label="software-finish")
        self.finished(run)
        self.assertEqual(run.results["destroy"], ["1"])

    @needs_surfaces
    def test_native_vulkan(self):
        run = self.drawing("vulkan")
        self.assertEqual(run.results["swapchain"][-1], "640x400")

    @needs_surfaces
    def test_native_gles(self):
        run = self.drawing("gles")
        self.assertIn("OpenGL ES 3", run.results["gl_version"][0])

    @needs_surfaces
    def test_java_gles(self):
        run = Run("glview", "\n".join(["wait 1500", "screenshot 0.png", "tap 100 100", "wait 200", "screenshot 1.png", "resize 640 400",
                                       "wait 400", "screenshot 2.png", "back"]))
        self.finished(run)
        r = run.results
        self.assertNotIn("shader", r)
        self.assertIn("OpenGL ES", r["version"][0])
        self.assertEqual((r["log"], r["linked"], r["attribute"]), (["true"], ["1"], ["1 corner true"]))
        self.assertEqual((r["left"], r["right"]), (["400x600", "320x400"], ["400x600", "320x400"]))
        self.assertEqual(r["turn_thread"], ["true"])
        self.assertLess(len(r["left_frame"]), 12)  # on demand
        self.assertTrue(all(frame.endswith("/0") for frame in r["left_frame"]), r["left_frame"])
        fps, error = r["right_fps"][0].split("/")
        self.assertTrue(20 <= int(fps) <= 90 and error == "0", r["right_fps"])
        self.assertEqual((r["current"], r["egl"], r["paused"]), (["true"], ["1/true"], ["true"]))
        self.assertIn(r["offscreen"], (["255,127,0,255"], ["255,128,0,255"]))
        red, green, yellow, blue = (255, 0, 0), (0, 128, 0), (255, 255, 0), (0, 0, 255)
        for name, left, right in [("0.png", red, green), ("1.png", green, red), ("2.png", green, red)]:
            image = run.image(name)
            width, height = image[:2]
            self.assertEqual((width, height), (640, 400) if name == "2.png" else (800, 600))
            self.near(image, width // 8, height // 2, left, f"{name}, ES 2, left")
            self.near(image, width * 3 // 8, height // 2, right, f"{name}, ES 2, right")
            self.near(image, width * 5 // 8, height // 4, yellow, f"{name}, ES 1, the rectangle")
            self.near(image, width * 7 // 8, height * 3 // 4, blue, f"{name}, ES 1, the background")

    @needs_codecs
    def test_media(self):
        run = Run("media", "\n".join(f"wait 600\nscreenshot {i:02}.png" for i in range(80)), limit=40, env={"AXRB_MICROPHONE": "tone"})
        self.finished(run)
        r = run.results
        self.assertEqual((r["tracks"], r["format"], r["samples"], r["decoder"]), (["2"], ["video/avc 320x240 3000"], ["90"], ["true"]))
        # Key frames are a second apart, and an edit list makes the first one's time 0.
        self.assertEqual(r["seek"], ["1000s 2000s 2000s"])
        self.assertEqual((r["video_frames"], r["audio_format"]), (["90/true"], ["48000/1"]))
        self.assertTrue(2950 <= int(r["audio_ms"][0]) <= 3080, r["audio_ms"])
        yellow, red, others = (210, 16, 146), (81, 90, 240), [(145, 54, 34), (41, 240, 110), (235, 128, 128)]
        rgb = [(255, 0, 0), (255, 255, 0), [(0, 255, 0), (0, 0, 255), (255, 255, 255)]]

        def colours(text, first, rest):
            found = [tuple(int(v) for v in c.split(",")) for c in text.split()]
            for got, want in zip(found, [first, *rest], strict=True):
                self.assertLess(max(abs(a - b) for a, b in zip(got, want, strict=True)), 6, text)

        colours(r["image"][0], red, others)
        for name in ("reader_35", "reader_1", "ndk", "texture"):
            parts = r[name][0].split("/")
            yuv = name in ("reader_35", "ndk")
            if name == "texture":
                last = parts[1]
                self.assertEqual(parts[2], "2966")
            elif name == "ndk":
                self.assertEqual(parts[:2], ["320x240 3000 90", "90"])
                last = parts[3]
            else:
                self.assertEqual(parts[0], "90")
                time, last = parts[2].split(" ", 1)
                self.assertEqual(time, "2966")
            first = parts[2] if name == "ndk" else parts[0] if name == "texture" else parts[1]
            colours(first, *((red, others) if yuv else (rgb[0], rgb[2])))
            colours(last, *((yellow, others) if yuv else (rgb[1], rgb[2])))
        self.assertEqual((r["hardware_buffer_35"], r["hardware_buffer_1"], r["ndk_buffer"]), (["320x240"],) * 3)
        self.assertEqual(r["texture_updates"], ["true/true/0"])
        self.assertEqual(r["ndk_async"], ["90/1/0"])
        self.assertEqual(r["metadata"], ["320 3000 yes"])
        before, after, size = r["frames"][0].split()
        colours(before, rgb[0], [])
        colours(after, rgb[1], [])
        self.assertEqual(size, "160x120")
        self.assertEqual((r["track"], r["track_released"], r["track_static"]), (["88200/true/true/true"], ["0"], ["2/1/true"]))
        # Half a second of the microphone's 440 Hz.
        got, waves, more, state, released, periods = r["record"][0].split()
        self.assertEqual((got, more, state, released, periods), ("24000", "960", "3", "0", "true"))
        got, native, read = r["microphone_aaudio"][0].split()
        self.assertEqual((got, read), ("24000", "24000"))
        for n in (waves, native, r["microphone_callback"][0], r["microphone_opensles"][0]):
            self.assertAlmostEqual(int(n), 220, delta=2)
        self.assertEqual(r["player_prepared"], ["true/3000/2"])
        self.assertEqual([r[f"player_{n}"] for n in ("early", "later", "took")], [["ok"]] * 3)
        self.assertEqual((r["player_completed"], r["player_seek"], r["player_paused"]), (["true/false"], ["true/500"], ["500"]))
        self.assertEqual((r["player_events"], r["player_loops"]), (["size 320x240 rendering"], ["true/true"]))
        # The player's last picture, on the display: the clip at 0.5 s.
        image = run.image(max(p.name for p in run.dir.glob("*.png")))
        width, height = image[:2]
        for x, y, colour in ((1, 1, rgb[0]), (3, 1, rgb[2][0]), (1, 3, rgb[2][1]), (3, 3, rgb[2][2])):
            self.near(image, width * x // 4, height * y // 4, colour, f"the player's picture, {x}/{y}")

    def test_platform(self):
        run = Run("platform", "wait 20000", limit=40)
        self.finished(run)
        areas = ("json sqlite sqlite_helper sqlite_threads sqlite_errors os_files os_sockets text services broadcasts managers package web plugin").split()
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})
        self.assertEqual((run.results["recreated"], run.results["retained"]), (["yes"], ["object"]))

    def test_hardware_buffers_in_vulkan(self):
        run = Run("buffers", "wait 15000", limit=20)
        r = run.results
        red, green, blue, yellow = "255,0,0", "0,255,0", "0,0,255", "255,255,0"
        self.assertEqual(r["written"], [" ".join((red, green, blue, yellow))])
        self.assertEqual((r["again"], r["external"]), ([" ".join((green, blue, yellow, red))],) * 2)
        if os.name != "nt":  # the rest shows a decoded clip (needs_codecs)
            self.assertIn("AMediaExtractor", r["failed"][0])
            return
        self.finished(run)
        self.assertNotIn("failed", r, r.get("failed"))
        for name in ("private", "yuv"):  # the clip's end
            for got, want in zip(r[name][0].split(), (yellow, green, blue, "255,255,255"), strict=True):
                self.assertLess(max(abs(int(a) - int(b)) for a, b in zip(got.split(","), want.split(","))), 6, r[name])
            images, pictures = r[f"{name}_images"][0].split(" of ")
            self.assertEqual(pictures, "60")
            self.assertLessEqual(int(images), 6, "the buffers come back")

    def test_buffers_in_opengl_es(self):
        run = Run("glbuffers", "wait 15000", limit=20)
        self.finished(run)
        r = run.results
        self.assertNotIn("failed", r, r.get("failed"))
        red, green, blue, yellow = "255,0,0", "0,255,0", "0,0,255", "255,255,0"
        self.assertEqual(r["written"], [" ".join((red, green, blue, yellow))])
        self.assertEqual(r["again"], [" ".join((green, blue, yellow, red))])
        self.assertEqual(r["reader"], [" ".join((red, green, blue, yellow)) + " 1234000"])
        self.assertGreater(int(r["edge"][0]), 20, "multisampled edges have colours between the two sides'")

    def test_wrong_abi_is_refused(self):
        run = Run("x86", "close")
        self.assertEqual(run.code, 8)
        self.assertIn("x86_64", run.log)

    def converter_work(self, name):
        work = OPTIONS.work / name
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        return build_apps.find_jdk(OPTIONS.jdk), work

    def apk(self, path, *dexes):
        with zipfile.ZipFile(path, "w") as out:
            for i, dex in reversed(list(enumerate(dexes, 1))):
                out.writestr(f"classes{i if i > 1 else ''}.dex", dex)
            for file in ("res/raw/text", "META-INF/MANIFEST.MF", "META-INF/services/a.Service", "a/b.properties"):
                out.writestr(file, file)
        return path

    def dex(self, name, jdk):
        with zipfile.ZipFile(build_app(name, jdk)) as apk:
            return apk.read("classes.dex")

    def test_converter(self):
        jdk, work = self.converter_work("converter")
        dexes = [self.dex(app, jdk) for app in ("views", "platform", "media", "glview", "x86")]  # x86 has the classes of views
        jar, again = work / "app.jar", work / "again.jar"
        app = self.apk(work / "app.apk", *dexes)
        run_converter(jdk, app, jar, options=["-XX:ActiveProcessorCount=8"]).check_returncode()
        run_converter(jdk, app, again, options=["-XX:ActiveProcessorCount=1"]).check_returncode()
        good = jar.read_bytes()
        self.assertEqual(good, again.read_bytes(), "the jar does not depend on the number of threads")
        with zipfile.ZipFile(jar) as done:
            names = done.namelist()
            self.assertEqual(done.read("a/b.properties"), b"a/b.properties")
        self.assertEqual(len(names), len(set(names)))
        self.assertEqual([n for n in names if not n.endswith(".class")], ["META-INF/services/a.Service", "a/b.properties"])
        for expected in ("axrb/test/views/MainActivity.class", "axrb/test/platform/MainActivity.class"):
            self.assertIn(expected, names)

        # The jar that is there stays if the new one cannot be made.
        for name, broken in (("cut.apk", dexes[1][:len(dexes[1]) // 2]), ("empty.apk", b""), ("noise.apk", b"dex\n035\0" + b"\xff" * 4096)):
            self.assertNotEqual(run_converter(jdk, self.apk(work / name, dexes[0], broken), jar).returncode, 0, name)
            self.assertEqual(jar.read_bytes(), good, name)
        self.assertEqual(sorted(p.name for p in work.iterdir()), ["again.jar", "app.apk", "app.jar", "cut.apk", "empty.apk", "noise.apk"])

    def test_converter_does_what_dex2jar_does(self):
        """Every class of a lot of code, as several threads and as dex2jar itself convert it."""
        jdk, work = self.converter_work("converter-check")
        platform = self.dex("platform", jdk)
        whole = [self.apk(work / f"{app}.apk", self.dex(app, jdk)) for app in ("views", "platform", "media", "glview")]
        if OPTIONS.apps is None:  # There is an SDK: the framework and the converter's own libraries as an app's code.
            framework = OPTIONS.build / "framework"
            code = {"framework": [framework / "framework.jar"], "libraries": sorted((framework / "lib").glob("d*.jar"))}
            tools = build_apps.newest(build_apps.sdk_home() / "build-tools", "*") / "lib" / "d8.jar"
            made = [(work / f"{name}-{mode}.zip", mode, jars) for name, jars in code.items() for mode in ("release", "debug")]
            running = [subprocess.Popen([str(jdk / "bin" / f"java{build_apps.EXE}"), "-cp", str(tools), "com.android.tools.r8.D8", f"--{mode}",
                                         "--min-api", "29", "--output", str(out), *map(str, jars)], stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                       for out, mode, jars in made]
            self.assertEqual([process.wait() for process in running], [0] * len(running))
            whole += [out for out, _, _ in made]
            # Classes that two DEX files have, with other code in the second.
            with zipfile.ZipFile(made[2][0]) as release, zipfile.ZipFile(made[3][0]) as debug:
                first, second = release.read("classes.dex"), debug.read("classes.dex")
            twice = self.apk(work / "twice.apk", first, second)
            whole.append(twice)
            once, both = work / "once.jar", work / "both.jar"
            run_converter(jdk, self.apk(work / "once.apk", first), once).check_returncode()
            run_converter(jdk, twice, both).check_returncode()
            with zipfile.ZipFile(once) as a, zipfile.ZipFile(both) as b:
                self.assertEqual([n for n in a.namelist() if a.read(n) != b.read(n)], [], "the class of the first DEX file counts")
        done = run_converter(jdk, "--check", *whole)
        self.assertEqual(done.returncode, 0, done.stdout[-3000:])
        self.assertRegex(done.stdout, rf"[1-9]\d* files the same, 0 different; of {len(whole)} inputs 0 work in neither way, 0 only in parallel, "
                                      "0 only in dex2jar's own")

        # Damaged code: what dex2jar can convert must come out the same, and what it cannot must fail.
        chance, damaged, later = random.Random(1), [], []
        for i in range(60):
            dex = bytearray(platform)
            for _ in range(chance.choice((1, 4, 30))):
                dex[chance.randrange(0x70, len(dex))] = chance.randrange(256)
            damaged.append(self.apk(work / f"damaged{i}.apk", dex))
            later.append(self.apk(work / f"later{i}.apk", platform, dex))
        alone, after = run_converter(jdk, "--check", *damaged), run_converter(jdk, "--check", *later)
        self.assertEqual(alone.returncode, 0, alone.stdout[-3000:])
        self.assertRegex(alone.stdout, r", 0 different; of 60 inputs [1-9]\d* work in neither way, 0 only in parallel, 0 only in dex2jar's own")
        # A broken class that an earlier DEX file has as well does no harm any more.
        self.assertEqual(after.returncode, 0, after.stdout[-3000:])
        self.assertRegex(after.stdout, r", 0 different; of 60 inputs \d+ work in neither way, [1-9]\d* only in parallel, 0 only in dex2jar's own")

    def test_converter_falls_back(self):
        """When the threads fail in the middle, dex2jar's own way makes the jar; and it alone when that is asked for."""
        jdk, work = self.converter_work("converter-fallback")
        (work / "DexConverter.java").write_text("""package com.axrb.converter;
            final class DexConverter {
                DexConverter(byte[] dex) {}
                java.util.List<String> names() {
                    return java.util.stream.IntStream.range(0, 2000).mapToObj(i -> "axrb/test/views/Wrong" + i + ".class").toList();
                }
                byte[] convert(int index) throws java.io.IOException {
                    if (index == 1500) throw new OutOfMemoryError("as the test wants");
                    return Object.class.getResourceAsStream("Object.class").readAllBytes();
                }
            }""")
        subprocess.run([str(jdk / "bin" / f"javac{build_apps.EXE}"), "-d", str(work / "failing"), str(work / "DexConverter.java")], check=True)
        app, line = self.apk(work / "app.apk", self.dex("views", jdk), self.dex("platform", jdk)), "Several threads could not convert this"
        jars = {}
        for name, options in (("threads", {}), ("dex2jar", {"parallel": False}), ("fallback", {"first": [work / "failing"]}),
                              ("off", {"first": [work / "failing"], "parallel": False})):
            done = run_converter(jdk, app, work / "app.jar", **options)
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertEqual(done.stderr.count(line), 1 if name == "fallback" else 0, f"{name}: {done.stderr}")
            with zipfile.ZipFile(work / "app.jar") as jar:
                jars[name] = {entry: jar.read(entry) for entry in jar.namelist()}
        self.assertIn("axrb/test/views/MainActivity.class", jars["threads"])
        for name in ("dex2jar", "fallback", "off"):
            self.assertEqual(jars[name], jars["threads"], name)

    def test_converter_is_interrupted(self):
        """After a kill, and with two at the same time, there is a whole jar or the one from before."""
        jdk, work = self.converter_work("converter-interrupted")
        dexes = [self.dex(app, jdk) for app in ("views", "platform", "media", "glview")]
        apps = [self.apk(work / "a.apk", *dexes), self.apk(work / "b.apk", *dexes[1:])]
        jar, whole = work / "app.jar", []
        for app in apps:
            start = time.monotonic()
            run_converter(jdk, app, jar).check_returncode()
            takes = time.monotonic() - start
            whole.append(jar.read_bytes())
        killed = 0
        for i in range(16):
            process = subprocess.Popen(converter(jdk, apps[i % 2], jar), stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            time.sleep(takes * (0.2 + 0.05 * i))
            process.kill()
            killed += process.wait() != 0
            self.assertIn(jar.read_bytes(), whole)
        self.assertGreater(killed, 0)
        for _ in range(4):
            both = [subprocess.Popen(converter(jdk, app, jar), stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) for app in apps]
            self.assertIn(0, [process.wait() for process in both])
            self.assertIn(jar.read_bytes(), whole)
        run_converter(jdk, apps[0], jar).check_returncode()
        self.assertEqual(jar.read_bytes(), whole[0])
        self.assertEqual(sorted(p.name for p in work.iterdir()), ["a.apk", "app.jar", "b.apk"], "nothing is left of those that were killed")

    def tool(self, *arguments, code=0):
        """axrb-container with a store of its own."""
        done = subprocess.run([str(program("axrb-container")), "--root", str(OPTIONS.work / "store"), *map(str, arguments)],
                              stdin=subprocess.DEVNULL, capture_output=True, timeout=90, encoding="utf-8")
        self.assertEqual(done.returncode, code, done.stdout[-1500:] + done.stderr[-1500:])
        return done.stdout + done.stderr

    def test_container_tool(self):
        jdk = build_apps.find_jdk(OPTIONS.jdk)
        views, x86 = (build_app(name, jdk) for name in ("views", "x86"))
        shutil.rmtree(OPTIONS.work / "store", ignore_errors=True)
        name = "axrb.test.views"
        self.assertEqual(json.loads(self.tool("list", "--json")), [])
        about = json.loads(self.tool("info", views, "--json"))
        self.assertEqual((about["package"], about["profile"], about["modules"], about["display"], about["supported"]),
                         (name, "desktop", [], "window", True))
        self.assertFalse(json.loads(self.tool("info", x86, "--json"))["supported"])
        self.assertIn("x86_64", self.tool("install", x86, code=1))
        self.assertIn("profile", self.tool("install", views, "--profile", "toaster", code=1))
        self.tool("run", name, code=1)
        self.tool("install", views, "--name", "../out", code=1)

        self.tool("install", views, "--display", OPTIONS.display, "--audio", "none", "--size", "640x480", "--jdk", jdk)
        self.assertEqual([c["name"] for c in json.loads(self.tool("list", "--json"))], [name])
        script = OPTIONS.work / "store" / "script.txt"
        script.write_text("wait 100\nclose", encoding="utf-8")
        for runs in ("1", "2"):  # in the foreground; what it saved is there again
            out = self.tool("run", name, "--jdk", jdk, "--", "--input-script", script, "--time-limit", 20)
            self.assertIn(f"RESULT runs={runs}", out)
            self.assertIn("RESULT display=640x480@160", out)

        self.tool("set", name, "--profile", "phone", "--size", "")
        self.assertEqual(json.loads(self.tool("info", name, "--json"))["size"], "450x900")
        self.tool("run", name, "--detach", "--jdk", jdk, "--", "--time-limit", 60)
        log = OPTIONS.work / "store" / name / "log.txt"
        for _ in range(100):
            if "RESULT runs=3" in log.read_text(encoding="utf-8", errors="replace"):
                break
            time.sleep(0.1)
        self.assertTrue(json.loads(self.tool("list", "--json"))[0]["running"])
        for command in ("run", "clear", "uninstall"):
            self.assertIn("stop it first", self.tool(command, name, code=1))
        self.tool("install", views, code=1)
        self.tool("stop", name)
        self.tool("stop", name, code=1)
        text = log.read_text(encoding="utf-8", errors="replace")
        self.assertIn("RESULT display=450x900@180", text)
        self.assertIn("RESULT destroyed=true", text)  # it ended in order

        self.tool("install", views, "--jdk", jdk)  # an update keeps data and settings
        self.assertEqual(json.loads(self.tool("info", name, "--json"))["profile"], "phone")
        self.assertTrue((OPTIONS.work / "store" / name / "data").is_dir())
        self.tool("clear", name)
        self.assertFalse((OPTIONS.work / "store" / name / "data").exists())
        self.tool("uninstall", name)
        self.assertFalse((OPTIONS.work / "store" / name).exists())

    def test_script_error_fails_the_run(self):
        run = Run("software", "tpa 1 2\nclose", label="bad-script")
        self.assertEqual(run.code, 9, run.log[-2000:])


def main():
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--build", type=pathlib.Path)
    parser.add_argument("--work", type=pathlib.Path)
    parser.add_argument("--apps", type=pathlib.Path)
    parser.add_argument("--jdk")
    parser.add_argument("--display", choices=["headless", "window"])
    given, rest = parser.parse_known_args()
    for name, value in vars(given).items():
        if value is not None:
            setattr(OPTIONS, name, value.resolve() if isinstance(value, pathlib.Path) else value)
    unittest.main(argv=[sys.argv[0], *rest])


if __name__ == "__main__":
    main()
