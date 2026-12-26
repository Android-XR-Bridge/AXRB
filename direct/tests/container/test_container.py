"""Runs the container's test apps (build_apps.py) without a window and checks
what they report and show.

usage: test_container.py [--build DIR] [--work DIR] [-k NAME]... [--display window] [--apps DIR]
                         [--seeds FIRST-END]

Each test starts the runtime (axrb-direct.exe, or axrb-hle on macOS and Linux)
with an input script (hle/input_script.h), reads the app's "RESULT name=value"
lines from the log and compares pixels of the script's screenshots. Needs a
built runtime and framework in --build. --apps: the APKs of a build elsewhere
(build_apps.py --out), which are the same on every system, instead of building
them with the Android SDK and NDK. --seeds: more random edits for
test_preferences_written_like_before.
"""

import argparse
import functools
import ctypes
import json
import os
import pathlib
import random
import re
import shutil
import sqlite3
import stat
import struct
import subprocess
import sys
import threading
import time
import unittest
import xml.etree.ElementTree
import zipfile
import zlib
from concurrent.futures import ThreadPoolExecutor

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(ROOT / "direct" / "framework")]
import build_apps  # noqa: E402

OPTIONS = argparse.Namespace(build=ROOT / "build" / "direct", work=ROOT / "build" / "container", display="headless", jdk=None, apps=None, seeds=range(1, 4))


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


@functools.cache  # A copy made again would take the APK from under a running session.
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
    """One session of an app. `watch` is called with the process and its log's path while it runs."""

    def __init__(self, app, script, label=None, options=(), env=None, fresh=True, limit=20, size="800x600", display=None, watch=None, kill_after=None):
        apk, jar, jdk = convert(app)
        self.dir = OPTIONS.work / "runs" / (label or app)
        self.dir.mkdir(parents=True, exist_ok=True)
        for old in self.dir.glob("*.png"):
            old.unlink()
        data = self.dir / "data"
        if fresh and data.exists():
            shutil.rmtree(data)
        (self.dir / "script.txt").write_text(script, encoding="utf-8")
        # The same languages on every PC. The platform app has texts for the second, no app has any for the first.
        languages = "ro.axrb.host_locales=ca-ES,de-DE,en-US"
        command = [program("axrb-direct"), "--prop", languages, "--data", data, "--hle-apk", apk, "--app-jar", jar, "--jdk", jdk,
                   "--framework", OPTIONS.build / "framework", "--hle-companion", OPTIONS.build / "guest" / "lib64" / "libaxrb_libc.so",
                   "--display", display or OPTIONS.display, "--audio", "none", "--input-script", self.dir / "script.txt", "--time-limit", limit]
        if size:
            command += ["--size", size]
        command += options
        environment = {k: v for k, v in os.environ.items() if not k.startswith("AXRB_") or k == "AXRB_DIRECT_PAGE_GRANULE"}
        environment["AXRB_DIRECT_REDRAW"] = "check"  # every frame is also drawn as a whole, and compared
        environment.update(env or {})
        for variable, value in (env or {}).items():  # for the app as well, which has the device's environment
            command += ["--env", f"{variable}={value}"]
        with open(self.dir / "log.txt", "wb") as log:
            process = subprocess.Popen([str(c) for c in command], stdin=subprocess.DEVNULL, stdout=log, stderr=log, env=environment)
            try:
                if watch:
                    watch(process, self.dir / "log.txt")
                deadline = time.monotonic() + limit
                while kill_after and process.poll() is None and time.monotonic() < deadline:  # as the Task Manager does
                    if f"RESULT {kill_after}=" in (self.dir / "log.txt").read_text(encoding="utf-8", errors="replace"):
                        process.kill()
                    time.sleep(0.05)
                self.code = process.wait(limit + 40)
            except subprocess.TimeoutExpired:
                self.code = "timeout"
            finally:
                process.kill()
                process.wait()
        self.log = (self.dir / "log.txt").read_text(encoding="utf-8", errors="replace")
        self.results = {}
        for name, value in re.findall(r"RESULT ([^=\s]+)=([^\r\n]*)", self.log):
            self.results.setdefault(name, []).append(value)

    def image(self, name):
        return read_png(self.dir / name)


class Desktop:
    """What a person does to an app's window. Leaves the focus where it is."""

    MINIMIZE, RESTORE = 7, 4  # SW_SHOWMINNOACTIVE, SW_SHOWNOACTIVATE

    def __init__(self, process):
        self.user32, self.gdi32, self.window = ctypes.WinDLL("user32"), ctypes.WinDLL("gdi32"), None
        self.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))  # pixels are pixels
        self.user32.FindWindowExW.restype = self.user32.GetDC.restype = ctypes.c_void_p
        owner = ctypes.c_ulong()
        while process.poll() is None:
            self.window = ctypes.c_void_p(self.user32.FindWindowExW(None, self.window, "AXRBContainerWindow", None))
            self.user32.GetWindowThreadProcessId(self.window, ctypes.byref(owner))
            if self.window and owner.value == process.pid and self.user32.IsWindowVisible(self.window):
                return
            if not self.window:
                time.sleep(0.01)

    def show(self, how):
        self.user32.ShowWindow(self.window, how)

    def key(self, letter):
        for message, how in ((0x100, 1), (0x101, 0xC0000001)):  # WM_KEYDOWN, WM_KEYUP
            self.user32.PostMessageW(self.window, message, ord(letter), ctypes.c_ssize_t(how))

    def close(self):
        self.user32.PostMessageW(self.window, 0x10, 0, 0)  # WM_CLOSE

    def colour(self, x, y):
        """Of what the app's views and canvases show there."""
        dc = ctypes.c_void_p(self.user32.GetDC(self.window))
        pixel = self.gdi32.GetPixel(dc, x, y) & 0xFFFFFF
        self.user32.ReleaseDC(self.window, dc)
        return pixel & 255, pixel >> 8 & 255, pixel >> 16


# What only some hosts have (docs/hle_runtime.md).
needs_codecs = unittest.skipUnless(os.name == "nt", "the runtime's media codecs are Windows' Media Foundation")
needs_window = unittest.skipUnless(os.name == "nt", "only Windows' window tells that it is minimised")
# The canvas of Linux draws no paths and decodes no JPEG, so these sections of the test apps cannot pass there.
LINUX = sys.platform.startswith("linux")
NEEDS_PATHS = {"path_trim", "moving_vectors", "edge_effect", "progress_bars"} if LINUX else set()
needs_code_cache = unittest.skipUnless(os.name == "nt", "translated code is only kept on x64 Windows")
needs_surfaces = unittest.skipIf(sys.platform.startswith("linux"), "the Linux build has no windows, so nothing shows native surfaces")


class ContainerTest(unittest.TestCase):
    def finished(self, run):
        self.assertEqual(run.code, 0, f"exit code, see {run.dir / 'log.txt'}\n{run.log[-3000:]}")
        self.assertNotIn("FATAL EXCEPTION", run.log)
        self.assertNotRegex(run.log, "NoSuch(Method|Field)Error")
        self.assertNotIn("time limit", run.log)
        self.assertNotIn("wrong pixels", run.log)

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
        if os.name == "nt":
            self.assertRegex(run.log, r"frames checked, [1-9]\d* drawn in part, 0 wrong")
        self.assertEqual(r["application"], ["true"])
        self.assertEqual(r["title"], ["Container test"])
        self.assertEqual(r["clipped_children"], ["ok"])
        self.assertEqual(r["model"], ["AXRB/AXRB Container"])
        self.assertEqual(r["xr_feature"], ["false"])
        self.assertEqual(r["touch_feature"], ["true"])
        self.assertEqual(r["display"], ["800x600@160"])
        self.assertEqual(r["orientation"], ["2"])
        self.assertEqual(r["sdk"], ["32/32"])
        self.assertGreater(int(r["memory"][0]), 1 << 30)
        self.assertEqual(r["heap"], ["1024 of 512/1024"])  # android:largeHeap
        self.assertTrue(16 < int(r["memory_own"][0]) < 2048, r["memory_own"])  # megabytes
        self.assertEqual(r["count"], ["1", "2"])
        self.assertEqual(r["long_click"], ["true"])
        self.assertEqual(r["typed"], ["Hello 1"])
        self.assertEqual(r["checked"], ["true"])
        self.assertIn("true", r["scrolled"])
        self.assertEqual((r["text_lines"], r["text_typing"], r["text_strips"]), (["ok"], ["ok"], ["ok"]))
        self.assertEqual(r["moves"], ["18 true true"])  # the swipe's 18 steps, in fewer events
        self.assertEqual(r["jnigraphics"], ["4:ff112233"])
        self.assertEqual([r[name] for name in ("bitmap_configs", "bitmap_parcels", "color_filters")], [["ok"]] * 3)
        if not LINUX:
            self.assertEqual(r["bitmap_reuse"], ["ok"])
        if os.name == "nt":  # the other renderers paint a plain colour, and that of Linux leaves out some shapes
            self.assertEqual([r[name] for name in ("bitmap_shaders", "mixed_shaders", "sweep_gradients", "xfermodes", "clip_paths", "view_alphas")], [["ok"]] * 6)
        self.assertEqual(r["native_names"], ["1 2 3 missing"])
        self.assertEqual(r["native"], ["ok"])
        self.assertEqual((r["looper"], r["frames"]), (["ping"], ["ok"]))
        self.assertEqual((r["runs"], r["external"], r["asset"]), (["1"], ["1"], ["asset text"]))
        self.assertEqual(r["network"], ["ping"])
        self.assertEqual(r["surface"], ["400x300"])
        self.assertTrue(20 <= int(r["surface_fps"][0]) <= 70, r["surface_fps"])
        self.assertEqual(r["surface_destroyed"], ["true"])
        self.assertEqual(r["activity_result"], ["5/0"])
        self.assertEqual(r["destroyed"], ["true"])
        self.assertEqual(r["configuration"], ["640x480/640"])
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
        self.near(surface, 610, 210, (255, 0, 0), "a small window")
        self.near(surface, 640, 240, (255, 255, 255), "what a hole in that window shows")
        if os.name == "nt": self.near(surface, 602, 202, (255, 255, 255), "outside of its round corners")
        self.assertNotEqual(run.image("dialog.png")[2](20, 80), (255, 255, 255), "a dialog dims what is behind it")
        self.assertEqual(run.image("small.png")[:2], (640, 480))

    @unittest.skipUnless(os.name == "nt", "only the canvas of Windows is checked this closely")
    def test_drawing_without_modes(self):
        run = Run("views", "wait 300\ntap 100 406\nwait 400\nscreenshot surface.png\nclose", label="views-no-modes", env={"AXRB_DIRECT_BLEND": "0"})
        self.finished(run)
        self.assertEqual([run.results[name] for name in ("xfermodes", "view_alphas", "mixed_shaders", "sweep_gradients")], [["ok"]] * 4)
        self.near(run.image("surface.png"), 400, 350, (255, 0, 0), "the surface through its hole")

    @unittest.skipUnless(os.name == "nt", "the other systems draw all of the views")
    def test_redraw_with_modes(self):
        """Transfer modes, layers and bitmaps that change: frames drawn in part are those drawn as a whole."""
        script = "wait 4500\nscreenshot last.png\nclose"
        checked, whole = (Run("views", script, label=f"views-redraw-{setting}", env={"AXRB_TEST_REDRAW": "1", "AXRB_DIRECT_REDRAW": setting}) for setting in ("check", "0"))
        for run in (checked, whole):
            self.finished(run)
            self.assertEqual(run.results["redrawn"], ["120"])
        self.assertRegex(checked.log, r"\b32 frames checked, [1-9]\d* drawn in part, 0 wrong")
        self.assertNotIn("as a whole from now on", checked.log)
        first, second = checked.image("last.png"), whole.image("last.png")
        self.assertTrue(all(first[2](x, y) == second[2](x, y) for y in range(first[1]) for x in range(first[0])), "the last frames differ")

    @unittest.skipUnless(os.name == "nt", "only the canvas of Windows is checked this closely")
    def test_clip_paths(self):
        """Without them, and in the way of the systems whose canvas leaves them out."""
        for setting in ("0", "pixels"):
            run = Run("views", "wait 300\nclose", label=f"views-clip-{setting}", env={"AXRB_DIRECT_CLIP_PATHS": setting})
            self.finished(run)
            self.assertEqual((run.results["clip_paths"], run.results["xfermodes"], run.results["view_alphas"]), (["ok"],) * 3)

    def test_pixels_in_one_pass(self):
        """Bitmaps copied the quick way and the old one: the same bytes in buffers, in native code and in textures."""
        def both(app, names):
            old, quick = (Run(app, "wait 4000\nclose", label=f"{app}-pixels-{setting}", env={"AXRB_DIRECT_QUICK_PIXELS": setting}) for setting in "01")
            for run in (old, quick):
                self.finished(run)
                self.assertNotIn("in one pass", run.log)
            for name in names:
                self.assertEqual(old.results[name], quick.results[name], name)
            return quick.results

        self.assertEqual(both("views", ["pixel_buffers", "pixel_locks"])["pixel_threads"], ["0"])
        if not sys.platform.startswith("linux"):
            self.assertRegex(both("glview", ["bitmap_textures"])["bitmap_textures"][0], "^[0-9a-f]+/0/0/0$")

    def test_second_run_keeps_data(self):
        Run("views", "close", label="views-twice")
        run = Run("views", "wait 100\nclose", label="views-twice", fresh=False)
        self.finished(run)
        self.assertEqual(run.results["runs"], ["2"])
        self.assertEqual(run.results["languages"], ["fr fr"])

    def test_assets(self):
        run = Run("assets", "wait 20000", limit=40)
        self.finished(run)
        areas = "content positions closed missing damaged descriptors threads abandoned native".split()
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})

    def test_activities_below_others(self):
        run = Run("activities", "\n".join([
            "key W",                                   # page A scrolls
            "key O", "key S", "key M", "key S",        # B covers A, which moves for a while
            "key H", "screenshot covered.png",         # a dialog of A
            "key X", "screenshot dialog.png", "back", "key S", "screenshot back.png",
            "key O", "key U", "screenshot made.png", "key X",  # A made again below C
            "key T", "key S", "key M", "key S", "screenshot clear.png",  # A shows through D
            "key O", "resize 640 480", "key X", "screenshot both.png", "key X",  # E covers D and A
            "key D", "key X",                          # F has a dialog's theme
            "key B", "screenshot end.png",             # G ends before it was seen
            "key X",
        ]))
        self.finished(run)
        counts = [{p[0]: {"drawn": int(p[1]), "ticks": int(p[2]), "posted": int(p[3]), "scroll": int(p[4]), "focus": p[5]} for p in
                   re.findall(r"(\w) measured \d+ drawn (\d+) ticks (\d+) posted (\d+) scroll (\d+) focus (\w+)", line)} for line in run.results["counts"]]
        covered = counts[1]
        self.assertEqual((covered["A"]["drawn"], covered["B"]["drawn"]), (0, 0), "drawn although nothing that shows has changed")
        self.assertGreater(covered["A"]["ticks"], counts[0]["A"]["ticks"])    # animations go on
        self.assertGreater(covered["A"]["posted"], counts[0]["A"]["posted"])  # the surface is still the app's
        self.assertEqual((covered["A"]["focus"], covered["B"]["focus"]), ("truefalse", "truetrue"))
        self.assertGreater(counts[2]["A"]["drawn"], 0)
        self.assertEqual((counts[2]["A"]["scroll"], counts[2]["A"]["focus"]), (200, "truetrue"))
        self.assertGreater(counts[4]["A"]["drawn"], 5, "seen through D, but it does not move")

        calls = " ".join(call.replace("window ", "") for call in run.results["calls"])
        for expected in [
                "A.onPause B.onCreate B.onStart B.onResume B.visible A.gone A.onStop "
                "B.onPause A.onRestart A.onStart A.onActivityResult A.onResume B.gone B.onStop B.onDestroy A.visible A.onPause",
                "C.visible A.gone A.onStop A.surfaceDestroyed A.onDestroy A.onCreate A.onStart A.onStop C.onPause A.onRestart A.onStart",
                "A.onPause D.onCreate D.onStart D.onResume D.visible D.onPause E.onCreate E.onStart E.onResume E.visible D.gone D.onStop A.gone A.onStop",
                "E.onPause D.onRestart D.onStart D.onActivityResult D.onResume E.gone E.onStop E.onDestroy "
                "A.onRestart A.onStart A.onResume A.onPause A.visible D.visible D.onPause A.onActivityResult A.onResume D.gone D.onStop D.onDestroy A.onPause",
                "F.onResume F.visible F.onPause A.onActivityResult A.onResume F.gone F.onStop F.onDestroy A.onPause",
                "G.onResume G.onPause A.onActivityResult A.onResume G.onStop G.onDestroy A.onPause"]:
            self.assertIn(expected, calls)
        red, green, blue, surface = (192, 32, 32), (32, 160, 32), (32, 64, 192), (255, 128, 0)
        self.near(run.image("covered.png"), 780, 60, green, "B, not dimmed by the dialog below")
        self.assertLess(run.image("dialog.png")[2](780, 60)[0], 100, "the dialog of A dims it")
        self.near(run.image("made.png"), 780, 60, blue, "C, with A made again")
        for name, width, height in [("back.png", 800, 600), ("clear.png", 800, 600), ("both.png", 640, 480), ("end.png", 640, 480)]:
            image = run.image(name)
            self.assertEqual(image[:2], (width, height))
            self.near(image, width - 20, 60, red, f"{name}, page A")
            self.near(image, width - 100, height - 75, surface, f"{name}, its surface")

    def test_activities_below_others_as_before(self):
        run = Run("activities", "\n".join(["key O", "key O", "key S", "key M", "key S", "close"]),
                  label="activities-before", env={"AXRB_DIRECT_STOPPED_WINDOWS": "0"})
        self.finished(run)
        drawn = [int(n) for n in re.findall(r"drawn (\d+)", run.results["counts"][1])]
        self.assertTrue(len(drawn) == 3 and min(drawn) > 5, drawn)

    def test_phone_profile(self):
        run = Run("views", "screenshot phone.png\nclose", label="views-phone", options=["--profile", "phone"], size=None)
        self.finished(run)
        self.assertEqual(run.results["display"], ["450x900@180"])
        self.assertEqual(run.results["orientation"], ["1"])

    def test_headset_memory(self):
        run = Run("views", "close", label="views-headset", options=["--profile", "quest3"], size=None)
        self.finished(run)
        self.assertLessEqual(int(run.results["memory"][0]), 8 << 30)
        self.assertEqual(run.results["memory_low"], ["false"])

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

    def test_http_keep_alive(self):
        run = Run("keepalive", "wait 80000", limit=100)
        self.finished(run)
        areas = "http https disconnect disconnect_https limits strangers named_time named_time_over post_after_pause closed_put closed_put_https closed_post".split()
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})
        # Without the connections that only Android keeps.
        run = Run("keepalive", "wait 80000", label="keepalive-off", limit=100, env={"AXRB_DIRECT_HTTP_KEEP_ALIVE": "0"})
        self.finished(run)
        for name in areas:
            self.assertRegex(run.results[name][0], "got <" if name in areas[:6] else "^ok$", name)

    def test_http_keep_alive_fuzz(self):
        """Made-up conversations (KeepAliveFuzz.java): what an app gets is the same with and without extra idle
        connections, and only GET and HEAD, which can be repeated, arrive more often."""
        jdk, here, work = build_apps.find_jdk(OPTIONS.jdk), HERE / "keepalive", OPTIONS.work / "keepalive-fuzz"
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        subprocess.run([str(jdk / "bin" / f"javac{build_apps.EXE}"), "-nowarn", "-XDsuppressNotes", "-d", str(work), str(here / "host" / "KeepAliveFuzz.java")], check=True)

        def talk(seed, count):
            command = [jdk / "bin" / f"java{build_apps.EXE}", "-XX:TieredStopAtLevel=1", "--patch-module", f"java.base={OPTIONS.build / 'framework' / 'java-base-patch.jar'}"]
            for package in ("http", "protocol.http", "protocol.https"):
                command += ["--add-opens", f"java.base/sun.net.www.{package}=ALL-UNNAMED"]
            command = [str(c) for c in (*command, "-cp", work, "KeepAliveFuzz", here / "assets" / "server.p12", seed, count)]
            sides = [subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                                      env={**os.environ, "AXRB_DIRECT_HTTP_KEEP_ALIVE": side}) for side in "10"]
            found = []
            for side in sides:
                lines = [line.split(";") for line in side.communicate(timeout=300)[0].splitlines()]
                found.append(({f[0]: f for f in lines if len(f) == 13}, [";".join(f) for f in lines if len(f) != 13]))
            return found

        def different(new, old):
            """Requests with another result, that arrived more often on an extra connection, or that went over one of somebody else's."""
            return [(f, old[n][9:]) for n, f in new.items()
                    if f[9] != old[n][9] or f[12] or int(f[10]) > int(old[n][10]) and f[11] and f[2] not in ("GET", "HEAD")]

        count = 150
        (new, new_rest), (old, old_rest) = talk(1, count)
        self.assertEqual((len(new), len(old)), (count * 9, count * 9), (new_rest, old_rest))
        for rest in new_rest, old_rest:
            self.assertRegex(" ".join(rest), r"^connections=\d+ hurried=\d+$")
        used, before = (int(re.search(r"\d+", rest[0])[0]) for rest in (new_rest, old_rest))
        self.assertLess(used, before - 100, "extra connections are used")
        # A busy computer can make a pause so long that a connection is gone on one side: then the conversation is repeated.
        for request, _ in different(new, old):
            (new, _), (old, _) = talk(int(request[0].split(".")[0]), 1)
            self.assertEqual(different(new, old), [])

    def test_native_software(self):
        self.drawing("software")

    def test_descriptors(self):
        run = Run("descriptors", "wait 40000", limit=60)
        self.finished(run)
        areas = ("system copies parcels detached parcel_streams streams assets asset_part asset_twice asset_channel asset_pipe asset_output "
                 "second_streams positions any_positions rewritten append append_switched append_any append_at_once pipe pipe_not_waiting "
                 "pipe_through wake_channels wake_streams wake_not wake_any_moment devices closed shared counted provider media two_close forgotten").split()
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})

    def test_failed_jni_onload(self):
        run = Run("onload", "wait 10000")
        self.finished(run)
        r = run.results
        self.assertNotIn("failed", r, r.get("failed"))
        # The texts are ART's (LoadNativeLibrary in java_vm_ext.cc).
        error = 'UnsatisfiedLinkError: JNI_ERR returned from JNI_OnLoad in "PATH"'
        bad = 'UnsatisfiedLinkError: Bad JNI version returned from JNI_OnLoad in "PATH": '
        again = ' | UnsatisfiedLinkError: JNI_OnLoad failed on a previous attempt to load "PATH"'
        good = "loaded | loaded"
        # ART throws library 5's exception the first time (docs/hle_runtime.md).
        expected = {"library1": error + again, "library2": bad + "0" + again, "library3": bad + "65544" + again, "library4": error + again,
                    "library5": good, "failing": error + again, "working": good, "inside": good, "library6": good, "library7": good}
        self.assertEqual({name: r.get(name) for name in expected}, {name: [text] for name, text in expected.items()})
        self.assertEqual(r["calls"], [str([1] * 10)])
        lenient = Run("onload", "wait 10000", label="onload-lenient", env={"AXRB_DIRECT_ONLOAD_CHECK": "0"}).results
        self.assertEqual(lenient["library1"], [error + " | loaded"])
        self.assertEqual(lenient["library2"], [good])

    def test_native_code_finishes_the_activity(self):
        run = Run("software", "wait 300\nkey F", label="software-finish")
        self.finished(run)
        self.assertEqual(run.results["destroy"], ["1"])

    def test_failed_libraries(self):
        run = Run("libraries", "wait 10000")
        self.finished(run)
        r = run.results
        self.assertNotIn("failed", r, r.get("failed"))
        for name, why in [("nowhere", 'library "libnowhere.so" not found'), ("needy", 'library "libmissing.so" not found'),
                          ("part", 'libpart.so": load segment past end of file')]:
            first, second = r[name][0].split(" | ")
            self.assertIn(why, first)
            self.assertEqual(second, first)
        self.assertEqual(r["number"], ["42"])

    WAYS = "views frames canvas sound gl timer".split()

    def minimized(self, keys="", setting=None, module="none"):
        """How often a second the app got round to each of WAYS: shown, minimised and shown again."""
        phases, colours = [], []

        def watch(process, log):
            def results(name):
                return re.findall(rf"RESULT {name}=(.*)", log.read_text(encoding="utf-8", errors="replace"))

            def measure(settle):
                """The mean of three lines, half a second each, after `settle` others: the first three during which the
                computer has time for the app's timer, or the last ones."""
                first, end = len(results("rates")) + settle, time.monotonic() + 15
                while True:
                    rates = [[int(n) for n in line.split()] for line in results("rates")[first:]]
                    calm = [three for three in zip(rates, rates[1:], rates[2:]) if min(line[-1] for line in three) > 14]
                    if calm or process.poll() is not None or time.monotonic() > end:
                        break
                    time.sleep(0.02)
                three = calm[0] if calm else rates[-3:] or [[0] * len(self.WAYS)]
                phases.append({way: sum(line[i] for line in three) / len(three) for i, way in enumerate(self.WAYS)})

            measure(0)  # the app is there and has warmed up
            phases.clear()
            desktop = Desktop(process)
            for letter in keys:
                desktop.key(letter)
            measure(2)
            desktop.show(desktop.MINIMIZE)
            measure(2)
            desktop.key("A")
            desktop.key("C")
            end = time.monotonic() + 5
            while not results("animated") and time.monotonic() < end:
                time.sleep(0.02)
            desktop.show(desktop.RESTORE)
            measure(2)
            colours.extend(desktop.colour(x, 300) for x in (40, 300, 500))
            desktop.close()

        run = Run("minimized", "wait 90000", label=f"minimized-{keys}-{setting}-{module}", limit=90, display="window", watch=watch,
                  options=["--module", module], env={"AXRB_DIRECT_SLOW_WHEN_MINIMIZED": setting} if setting else {})
        self.finished(run)
        if "G" not in keys:  # views above OpenGL ES are in a window of their own
            self.assertEqual(set(colours), {(0, 0, 255)}, "changed while the window was minimised")
        self.assertLess(int(run.results["animated"][0]), 1500, "the end of an animation of 0.3 seconds")
        shown, small, again = phases
        self.assertGreater(small["sound"], 25, phases)
        self.assertGreater(small["timer"], 13, phases)
        for way in ("views", "frames", "canvas") + ("gl",) * ("G" in keys):
            self.assertGreater(min(shown[way], again[way]), 20, (way, phases))
        return small

    @needs_window
    def test_minimized_window(self):
        """Nobody sees a minimised window, so the app draws ten times a second; what keeps time with sound or video does as before."""
        small = self.minimized()
        self.assertTrue(all(5 <= small[way] <= 12 for way in ("views", "frames", "canvas")), small)

    @needs_window
    def test_minimized_window_that_keeps_its_pace(self):
        """While pictures go through a queue, when it is turned off, and for headset apps."""
        for case in (("Q",), ("", "0"), ("", None, "xr")):
            with self.subTest(case=case):
                small = self.minimized(*case)
                self.assertGreater(min(small[way] for way in ("views", "frames", "canvas")), 25, small)

    @needs_window
    def test_minimized_window_with_opengl_es(self):
        self.assertTrue(5 <= self.minimized("G")["gl"] <= 12)

    @needs_surfaces
    def test_message_queue(self):
        run = Run("looper", "wait 40000", limit=60)
        self.finished(run)
        areas = "input output error other_events added_again from_inside closed number_in_use_again many_threads arguments".split()
        names = [f"{looper}_{area}" for looper in ("main", "thread") for area in areas] + ["thrown", "ended"]
        self.assertEqual({name: run.results.get(name) for name in names}, {name: ["ok"] for name in names})

    def test_native_vulkan(self):
        run = self.drawing("vulkan")
        self.assertEqual(run.results["swapchain"][-1], "640x400")

    def test_jni_fatal_error(self):
        """JNI's FatalError ends the app with a report, after the app's own handler for SIGABRT if there is one."""
        for key, aborts, after in (("G", None, None), ("E", ["1/1", "2/1"], ["1"])):
            with self.subTest(key=key):
                run = Run("software", f"wait 300\nkey {key}", label=f"software-fatal-{key}")
                self.assertEqual(run.code, 134, run.log[-2000:])
                self.assertEqual((run.results.get("abort"), run.results.get("after_error")), (aborts, after))
                self.assertIn("JNI FatalError called: message", run.log)
                self.assertIn("): JNI FatalError", run.log)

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
        # Internal format, type and two pixels (0x80ff0000 and white) of a bitmap in each Bitmap.Config.
        self.assertEqual(r["config_textures"][0].split(" ", 2)[:2], ["ALPHA_8:1906,1401,80,ff", "RGB_565:1907,8363,840000ff,ffffffff"])
        self.assertEqual(r["config_textures"][0].split(" ", 2)[2], "ARGB_4444:1908,1401,80000080,ffffffff ARGB_8888:1908,1401,80000080,"
                         "ffffffff,invalid Bitmap format RGBA_F16:881a,140b,80000080,ffffffff,invalid Bitmap format 0")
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

    @unittest.skipUnless(os.name == "nt", "only Windows tells of the changes of others so far")
    def test_file_observer(self):
        log, data = OPTIONS.work / "runs" / "watch" / "log.txt", OPTIONS.work / "runs" / "watch" / "data"
        log.unlink(missing_ok=True)

        def outside():
            # What another process does in a directory that the app watches.
            place = None
            while threading.main_thread().is_alive() and not place:
                time.sleep(0.05)
                place = log.exists() and re.search(r"RESULT outside_directory=/data/(\S+)", log.read_text(encoding="utf-8", errors="replace"))
            directory = data / "data" / place[1]
            time.sleep(0.3)
            with open(directory / "file", "wb", buffering=0) as file:
                file.write(b"one")
                time.sleep(0.5)
                file.write(b"two")
            (directory / "file").rename(directory / "done")
            time.sleep(0.3)
            # Nothing is held: the directories above can be renamed, and these go as a whole.
            # (Once a virus scanner has closed the new files, that is.)
            for left in range(100, -1, -1):
                try:
                    directory.parent.rename(directory.parent.with_name("gone"))
                    break
                except PermissionError:
                    if not left:
                        raise
                    time.sleep(0.1)
            shutil.rmtree(directory.parent.with_name("gone"))
            done.append(True)

        done = []
        other = threading.Thread(target=outside, daemon=True)
        other.start()
        run = Run("watch", "wait 40000", limit=60)
        other.join(10)
        self.finished(run)
        areas = "java_files moves directories system_calls database many_at_once outside".split()
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})
        self.assertEqual(done, [True])

    def test_program_binaries_of_opengl_es(self):
        """Programs draw the same whether or not their binaries hold the driver's pipeline data (hle/angle_vulkan.cpp),
        and binaries of either kind load with either setting: an update of AXRB meets those an app has kept."""
        def start(kept_by, setting, fresh):
            run = Run("glprograms", "wait 15000", label=f"glprograms-{kept_by}", env={"AXRB_DIRECT_GLES_TRIM_BINARIES": setting}, fresh=fresh)
            self.finished(run)
            self.assertNotIn("failed", run.results, run.results.get("failed"))
            if fresh and os.name == "nt" and " on Vulkan: " in run.log:  # ANGLE asks when it has compiled a program
                self.assertEqual("program binaries without the driver's" in run.log, setting == "all")
            return run.results

        whole, trimmed = start("whole", "0", True), start("trimmed", "all", True)
        self.assertEqual((whole["loaded"], trimmed["loaded"]), (["0/0"], ["0/0"]))
        tiles = whole["tiles"][0].split()
        self.assertEqual((len(tiles), len(set(tiles))), (16, 16))
        self.assertEqual(trimmed["tiles"], whole["tiles"])
        self.assertLessEqual(int(trimmed["binaries"][0]), int(whole["binaries"][0]))
        for kept_by in ("whole", "trimmed"):
            for setting in ("0", "all"):
                again = start(kept_by, setting, False)
                self.assertEqual((again["loaded"], again["tiles"]), (["16/16"], whole["tiles"]), f"{kept_by} binaries, {setting}")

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
        self.assertEqual((r["ndk_async"], r["ndk_threads_ended"]), (["90/1/0"], ["2"]))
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

    def video(self, script, setting, watch, limit=30):
        """A run of the video app in a window, whatever --display says."""
        run = Run("video", script, label=f"video-{setting or 'on'}".translate({58: "-", 42: "x"}), limit=limit, size="400x300", display="window",
                  env={"AXRB_DIRECT_VIDEO_WINDOW": setting} if setting else {}, watch=watch)
        self.finished(run)
        if setting == "0":
            self.assertNotIn("window for its video", run.log)
        elif not re.search("window for its video|through the CPU:", run.log):
            self.skipTest("no GPU that decodes, or the monitor belongs to another one")
        return run

    @needs_codecs
    def test_video_window(self):
        """The window equals the screenshot, whose video the CPU draws, after all that can happen to a video."""
        import window_pictures

        for setting in (None, "fail:13*", "0"):
            for seed in range(1 if setting else 2):
                with self.subTest(setting=setting, seed=seed):
                    choose = random.Random(f"{setting} {seed}")
                    changes = [f"key {k}" for k in "CSMMVGTDNLLL"] + [f"resize {choose.randrange(200, 640)} {choose.randrange(200, 480)}" for _ in range(2)]
                    script, pictures = ["wait 1000"], {}
                    for step in range(0, 16, 2):  # P: pause and play
                        for name, then in ((f"{step:02}", ["wait 100"]), (f"{step + 1:02}", ["key P", "wait 150"])):
                            script += [choose.choice(changes), "wait 250"] + ["key P", "wait 250"] * (step == int(name))
                            script += [f"screenshot {name}.png", "wait 250", f"screenshot {name}-end.png"] + then

                    def watch(process, log):
                        """Keeps the window's last picture between a step's two screenshots."""
                        while process.poll() is None:
                            begun = re.findall(r"screenshot \S*?(\d\d)\.png\r?\n", log.read_text(encoding="utf-8", errors="replace"))
                            picture = window_pictures.picture_of(window_pictures.window_of(process.pid)) if begun else None
                            if picture and f"{begun[-1]}-end.png" not in log.read_text(encoding="utf-8", errors="replace"):
                                pictures[begun[-1]] = picture
                            time.sleep(0.02)

                    run = self.video("\n".join(script + ["close"]), setting, watch, limit=60)
                    self.assertGreater(len(pictures), 8, "of 16 pictures of the window; is the computer that busy?")
                    for name, picture in pictures.items():
                        count, first = window_pictures.pixels_that_differ(picture, run.image(f"{name}.png"))
                        self.assertLess(count, 10, f"{setting} {seed}, {name}: {first}, see {run.dir}")
                    if setting == "fail:13*":
                        self.assertIn("video goes through the CPU", run.log)

    @needs_codecs
    def test_video_goes_on_after_failures(self):
        """While calls of Direct3D fail, the video never leaves a hole (black, which nothing of the app is)."""
        import window_pictures

        for setting in ("fail:9", "fail:60+", "fail:37*"):
            with self.subTest(setting=setting):
                seen = []

                def watch(process, log):
                    while process.poll() is None:
                        window = window_pictures.window_of(process.pid)
                        width, height, rows = window_pictures.picture_of(window) if window else (0, 0, [])
                        # The clip's lower right quarter is white from the first picture to the last.
                        if rows and (seen or rows[height * 3 // 4][width * 3 // 4 * 4:][:3] == b"\xff\xff\xff"):
                            seen.append(sum(row[x:x + 3] == bytes(3) for row in rows[::8] for x in range(0, width * 4, 32)))
                        time.sleep(0.005)

                run = self.video("wait 3500\nclose", setting, watch)
                holes = [i for i, count in enumerate(seen[:-20]) if count]
                self.assertGreater(len(seen), 50)
                self.assertFalse(holes, f"{setting}: of {len(seen)} pictures, see {run.dir}")
                self.assertEqual(run.log.count("video goes through the CPU") > 1, setting == "fail:37*")

    @needs_codecs
    def test_video_textures(self):
        """Each picture of a SurfaceTexture has the pixels the CPU makes of it, and the context is left as it was."""
        for key in "12":
            wanted = None
            for name, value in (("TEXTURE", "0"), ("TEXTURE", "1"), ("WINDOW", "fail:5"), ("WINDOW", "fail:18"), ("WINDOW", "fail:301"), ("WINDOW", "fail:40+")):
                with self.subTest(key=key, name=name, value=value):
                    run = Run("video", f"wait 300\nkey {key}\nwait 60000", label=f"texture{key}-{name}-{value}".translate({58: "-", 43: "x"}), limit=60,
                              env={f"AXRB_DIRECT_VIDEO_{name}": value})
                    self.finished(run)
                    self.assertNotIn("texture_state", run.results)
                    pictures = run.results["texture"]
                    self.assertEqual(len(pictures), 200)
                    wanted = wanted or pictures
                    wrong = [(a, b) for a, b in zip(pictures, wanted) if a != b]
                    # With the GPU go the pictures it still had: the decoder is up to 12 ahead (kVideoOutputs), and
                    # each texture has its last ones. Those before them stay.
                    self.assertLessEqual(len(wrong), 16 if value.endswith("+") else 0, f"of 200 pictures: {wrong[:3]}, see {run.dir}")
                    self.assertGreater(len({p.split()[2] for p in pictures}), 30)
                    if value == "0":
                        self.assertNotIn("video stays on the GPU", run.log)
                    elif not re.search("video stays on the GPU|through the CPU:", run.log):
                        self.skipTest("no GPU that decodes")
                    elif value == "1":
                        self.assertNotIn("SurfaceTexture: video goes through the CPU: the pixels", run.log)

    def test_platform(self):
        # HotSpot waits for the compilers of this method, and writes a line when it starts one of them.
        large = "axrb.test.platform.Large::run"
        options = f"-XX:CompileCommand=PrintCompilation,{large} -XX:CompileCommand=BackgroundCompilation,{large},false"
        run = Run("platform", "wait 80000", limit=90, env={"AXRB_DIRECT_THREAD_LIMIT": "60", "JAVA_TOOL_OPTIONS": options})
        self.finished(run)
        compiled = re.findall(re.escape(large) + r" .*?\((\d+) bytes\)", run.log)
        self.assertTrue(compiled, "HotSpot never compiled a method of over 8,000 bytes")
        self.assertGreater(int(compiled[0]), 8000)
        areas = ("json sqlite sqlite_helper sqlite_threads sqlite_errors sqlite_wal sqlite_wal_own "
                 "sqlite_wal_one_connection sqlite_wal_statistics sqlite_wal_schema sqlite_wal_cancel sqlite_wal_modes "
                 "sqlite_wal_stress sqlite_wal_log sqlite_wal_failures os_files java_files expansion os_sockets text "
                 "services broadcasts managers memory package web plugin many_threads public_members large_method").split()
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})
        self.assertEqual({name: got for name, got in run.results.items() if got != ["ok"] and name not in {"recreated", "retained"} | NEEDS_PATHS}, {})
        self.assertEqual((run.results["recreated"], run.results["retained"]), (["yes"], ["object"]))
        self.assertEqual(run.results["sqlite_large"], ["ok"])
        # Once for each database that has to do with one connection.
        self.assertEqual(sorted(re.findall(r"One connection for all threads that use \S*/databases/(\S+):", run.log)),
                         ["empty.db", "empty.db/none"] + [f"one{i}.db" for i in range(8)])

    def test_preferences(self):
        run = Run("prefs", "wait 30000", label="prefs-rules", options=["--env", "PREFS_TEST=rules"], limit=40)
        self.finished(run)
        self.assertNotIn("queued write failed", run.log)
        areas = "thread commit threads listeners deleted sets errors".split()
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})

    def applied(self, data, name="end"):
        """The last of 300 apply() calls is in the file, and the file is whole."""
        file = data / "data" / "data" / "axrb.test.prefs" / "shared_prefs" / f"{name}.xml"
        entries = {e.get("name"): e.get("value") for e in xml.etree.ElementTree.parse(file).getroot()}
        self.assertEqual((entries.get("counter"), len(entries)), ("299", 20001))
        self.assertFalse(file.with_name(file.name + ".bak").exists())

    def test_preferences_written_like_before(self):
        """Random edits leave the same in the files as when apply() writes them itself."""
        def session(seed, on):
            run = Run("prefs", "wait 60000", label=f"prefs-random-{seed}-{on}", limit=60, env={"AXRB_DIRECT_ASYNC_PREFERENCES": on},
                      options=["--env", "PREFS_TEST=random", "--env", f"PREFS_SEED={seed}"])
            folder = run.dir / "data" / "data" / "data" / "axrb.test.prefs" / "shared_prefs"
            return run, {file.name: sorted((e.tag, e.get("name"), e.get("value"), e.text, sorted(s.text for s in e))
                                           for e in xml.etree.ElementTree.parse(file).getroot()) for file in folder.iterdir()}
        convert("prefs")  # not in each thread
        seeds = OPTIONS.seeds
        with ThreadPoolExecutor(4) as pool:
            later, before = (list(pool.map(session, seeds, [on] * len(seeds))) for on in "10")
        for seed, (run, files), (reference, wanted) in zip(seeds, later, before, strict=True):
            with self.subTest(seed=seed):
                for each in (run, reference):
                    self.assertEqual((each.code, each.results.get("random")), (5 if seed % 3 == 2 else 0, ["ok"]), each.log[-3000:])
                self.assertEqual(run.results["heard"], reference.results["heard"])
                self.assertTrue(any(wanted.values()))
                self.assertEqual(files, wanted)

    def test_preferences_switched_off(self):
        run = Run("prefs", "wait 20000", label="prefs-off", options=["--env", "PREFS_TEST=off"], env={"AXRB_DIRECT_ASYNC_PREFERENCES": "0"})
        self.finished(run)
        self.assertEqual(run.results.get("off"), ["ok"])

    def test_preferences_outlive_the_app(self):
        """However it ends, right after apply()."""
        ends = {"finish": 0, "steps": 0, "service": 0, "exit": 3, "exit_hook": 3, "exit_first": 3, "kill": 9, "crash": 1, "crash_thread": 10,
                "end": 0, "limit": 0, "native_exit": 5, "native__exit": 5, "native_quick_exit": 5, "native_exit_group": 5, "native_thread": 5,
                "native_abort": 134, "native_fault": 139, "native_kill": 137}
        scripts = {"steps": "wait 100\nclose", "end": "wait 100\nclose"}  # as closing the window
        convert("prefs")  # not in each thread

        def session(end):
            return Run("prefs", scripts.get(end, "wait 20000"), label=f"prefs-{end}", limit=3 if end == "limit" else 20,
                       options=["--env", f"PREFS_TEST={'end' if end == 'limit' else end}"])
        with ThreadPoolExecutor(4) as pool:
            runs = dict(zip(ends, pool.map(session, ends), strict=True))
        for end, run in runs.items():
            with self.subTest(end):
                self.assertEqual(run.code, ends[end], run.log[-3000:])
                self.assertNotIn("preference files are not written", run.log)  # after waiting in vain
                if end != "limit":
                    self.assertNotIn("time limit", run.log)
                for name in {"steps": ("paused", "stopped"), "service": ("started", "stopped")}.get(end, ("end",)):
                    self.applied(run.dir / "data", name)
        self.assertEqual([runs["steps"].results.get(name) for name in ("pause", "stop")], [["ok"]] * 2)
        self.assertEqual([runs["service"].results.get(name) for name in ("service_start", "service_stop")], [["ok"]] * 2)

    def test_preferences_survive_a_kill(self):
        """The last changes may be lost then, but not the file."""
        for count in range(4):
            run = Run("prefs", "wait 20000", label="prefs-torn", options=["--env", "PREFS_TEST=torn"], fresh=count == 0)
            self.assertEqual(run.code, 4, run.log[-3000:])
            self.assertEqual(run.results.get("loaded"), ["ok"] if count else None)

    def test_preferences_and_container_stop(self):
        jdk = build_apps.find_jdk(OPTIONS.jdk)
        root, name = OPTIONS.work / "store-prefs", "axrb.test.prefs"
        shutil.rmtree(root, ignore_errors=True)
        self.tool("install", build_app("prefs", jdk), "--display", OPTIONS.display, "--audio", "none", "--jdk", jdk, root=root)
        self.tool("run", name, "--detach", "--jdk", jdk, "--", "--time-limit", 60, "--env", "PREFS_TEST=end", root=root)
        log = root / name / "log.txt"
        for _ in range(100):
            if "RESULT ready=yes" in log.read_text(encoding="utf-8", errors="replace"):
                break
            time.sleep(0.1)
        self.tool("stop", name, root=root)
        self.applied(root / name / "data")

    def test_java_threads_that_end(self):
        run = Run("threads", "wait 50000", limit=60)
        self.finished(run)
        r = run.results
        self.assertNotIn("error", r)
        self.assertEqual(r["one_by_one"], ["600 keys, 600 locals, 0 wrong, 0 more threads"])
        self.assertEqual(r["locked"], ["joined, 1 keys, 1 locals, 0 wrong, 0 more threads"])
        self.assertEqual(r["exception"], ["20 keys, 20 locals, 0 wrong, 0 more threads, 20 caught"])
        self.assertEqual(r["attached"], ["1 keys, 1 locals, 0 wrong, 0 more threads, 20 calls"])
        self.assertEqual(r["join"], ["EINVAL"])
        self.assertEqual(r["looper"], ["10 pipes, 0 more threads"])
        self.assertEqual(r["pool"], ["ok, signalled, stopped"])
        self.assertEqual(r["done"], ["0 wrong"])
        # A thread that ends the app has not ended itself.
        run = Run("threads", "wait 15000", label="threads-exit", options=("--env", "EXIT=1"))
        self.assertEqual(run.code, 5, run.log[-3000:])

    def test_database_programs(self):
        """Random programs of several threads, and the same with one connection. AXRB_TEST_PROGRAMS=from:to runs others."""
        programs = {"AXRB_TEST_PROGRAMS": os.environ.get("AXRB_TEST_PROGRAMS", "0:300")}
        digests = []
        for label, env in (("programs", {}), ("programs-one", {"AXRB_DIRECT_SQLITE_READERS": "0"})):
            run = Run("platform", "wait 600000", label=label, env={**programs, **env}, limit=600)
            self.finished(run)
            self.assertEqual(run.results.get("programs"), ["ok"])
            self.assertEqual("One connection" in run.log, not env)
            digests.append(run.results["digest"])
        self.assertEqual(digests[0], digests[1])

    def temporary_files(self, label, end, temp, **options):
        """A run of the app that reads /proc and /sys, with a temporary directory of the host for itself."""
        run = Run("tempfiles", "wait 20000", label=f"tempfiles-{label}", options=["--env", f"END={end}"], env=dict.fromkeys(("TEMP", "TMP", "TMPDIR"), str(temp)), **options)
        self.assertEqual(run.results.get("files"), ["ok"], run.log[-3000:])
        kept = [p.name for p in (run.dir / "data").rglob("kept*")]
        self.assertEqual(len(kept), 2, "the app's own temporary files are in its cache")
        return run

    def temporary_directory(self, name):
        temp = (OPTIONS.work / "temp" / name).resolve()
        shutil.rmtree(temp, ignore_errors=True)
        temp.mkdir(parents=True)
        return temp

    @unittest.skipUnless(os.name == "nt", "elsewhere the next session removes them")
    def test_no_temporary_files_are_left(self):
        for end, code in (("finish", 0), ("exit", 3), ("crash", None), ("kill", None), ("wait", None)):
            with self.subTest(end=end):
                temp = self.temporary_directory(end)
                run = self.temporary_files(end, end, temp, kill_after="waiting" if end == "wait" else None)
                if code is None:
                    self.assertNotEqual(run.code, 0)
                else:
                    self.assertEqual(run.code, code, run.log[-3000:])
                self.assertEqual(sorted(p.name for p in temp.iterdir()), [])

    def test_temporary_files_of_other_sessions(self):
        temp = self.temporary_directory("shared")
        ended = subprocess.Popen([sys.executable, "-c", ""], stdin=subprocess.DEVNULL)
        ended.wait()
        old = [f"axrb-{ended.pid}_proc_cpuinfo", f"axrb-{ended.pid}_proc_{ended.pid}_status", f"axrb-{ended.pid}_sys_devices_system_cpu_possible"]
        others = [f"axrb-{os.getpid()}_proc_cpuinfo", f"axrb-{ended.pid}", f"axrb-{ended.pid}_process", "axrb-x_proc_stat", f"axrb-{ended.pid}x_proc_stat",
                  f"my axrb-{ended.pid}_proc_stat", f"axrb-{ended.pid}_proc_stat.txt"]
        for name in old + others:
            (temp / name).write_text("x")
        (temp / f"axrb-{ended.pid}_proc_folder").mkdir()
        # Two apps: one that reads all the time, and one that starts and ends meanwhile.
        runs = {}
        first = threading.Thread(target=lambda: runs.update(first=self.temporary_files("first", "loop", temp, limit=40)))
        first.start()
        self.temporary_files("second", "finish", temp)
        self.temporary_files("third", "wait", temp, kill_after="waiting")
        first.join()
        self.assertEqual(runs["first"].code, 0, runs["first"].log[-3000:])
        left = {p.name for p in temp.iterdir()}
        others.append(f"axrb-{ended.pid}_proc_folder")
        self.assertEqual((left & set(old), set(others) - left), (set(), set()))
        if os.name == "nt":
            self.assertEqual(left, set(others))

    def test_app_shrunk_with_r8(self):
        run = Run("shrunk", "wait 80000", limit=90, env={"AXRB_DIRECT_THREAD_LIMIT": "60"})
        self.finished(run)
        # R8 makes methods public that were not, so public_members has nothing to be refused.
        self.assertEqual({name: result for name, result in run.results.items() if result != ["ok"] and name not in {"public_members"} | NEEDS_PATHS},
                         {"recreated": ["yes"], "retained": ["object"]})
        self.assertIn("objects", run.results)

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

    def test_results_between_activities(self):
        run = Run("results", "wait 15000")
        self.finished(run)
        opened, again = "{1}.onCreate for .MainActivity{0} {1}.onResume", "{0}.onDestroy {0}.onCreate{1} {0}.onRestoreInstanceState"
        ab, bc, ac = opened.format("", "B"), opened.format("$Second", "C"), opened.format("", "C")
        a, b = again.format("A", ""), again.format("B", " for .MainActivity")
        from_b, from_c = "A.onActivityResult 1/11", "A.onActivityResult 2/12"
        to_a, to_b = f"{from_b} A.onResume B.onDestroy", "B.onActivityResult 2/12 B.onResume C.onDestroy"
        for name, calls in {
                "below": (ab, a, to_a),
                "middle": (ab, bc, b, to_b, to_a),
                "both": (ab, bc, a, b, to_b, to_a),
                "both_twice": (ab, bc, b, a, b, a, to_b, to_a),
                "front": (ab, b, "B.onResume", to_a),
                "before_it_starts": (a, "A.onResume", ab, to_a),
                "while_it_starts": (ab, a, to_a),
                "while_it_ends": (ab, bc, b, to_b, to_a),
                "after_it_ends": (ab, bc, to_b, b, "B.onResume", to_a),
                "goes_on": (ab, "C.onCreate C.onResume B.onDestroy", from_b, "A.onResume C.onDestroy"),
                "ends_later": (ab, "C.onCreate C.onResume B.onDestroy", from_b, "A.onResume C.onDestroy"),
                "made_again_meanwhile": (ab, "C.onCreate C.onResume B.onDestroy", a, from_b, "A.onResume C.onDestroy"),
                "two": (ab, ac, "B.onDestroy", from_b, from_c, "A.onResume C.onDestroy"),
                "two_from_the_top": (ab, ac, "B.onResume C.onDestroy", from_c, from_b, "A.onResume B.onDestroy"),
                "asker_ends": (ab, bc, "B.onDestroy", from_b, "A.onResume C.onDestroy"),
                "forwards": (ab, ac, "B.onDestroy A.onActivityResult 1/12 A.onResume C.onDestroy"),
                "forwards_and_stays": (ab, ac, "B.onResume C.onDestroy A.onActivityResult 1/12 A.onResume B.onDestroy"),
                "ends_and_forwards": (ab, to_a, "C.onCreate C.onResume A.onResume C.onDestroy"),
                "forwards_and_asks": (ab, "B.refused", to_a)}.items():
            with self.subTest(name):
                # What shows below a closing one may be resumed and paused before its result comes.
                got = [re.sub(r"(\w)\.onResume (?=\1\.onActivityResult)", "", line) for line in run.results[name]]
                self.assertEqual(got, [" ".join(calls)])
        self.assertNotIn("B.onActivityResult", run.results["asker_ends_at_once"][0])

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

    def hosts(self):
        """A file with another name of this computer for the JDK: servers here are not asked for gzip by its own."""
        file = OPTIONS.work / "hosts"
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text("127.0.0.1 server.test localhost\n", encoding="ascii")
        return file

    def test_http_bodies(self):
        # With a path in the app: on Linux and macOS java.io takes the PC's own path of the file for one of the app's.
        java, mount = {"JAVA_TOOL_OPTIONS": "-Djdk.net.hosts.file=/data/local/tmp/hosts"}, ["--mount-ro", f"/data/local/tmp/hosts={self.hosts()}"]
        run = Run("httpbody", "wait 40000", options=mount, limit=60, env=java)
        self.finished(run)
        areas = "unseen app_asks no_body errors redirects ways_to_read ways_to_ask broken cut_short local reuse disconnect slow".split()
        areas += [name + "_https" for name in areas] + ["https"]
        self.assertEqual({name: run.results.get(name) for name in areas}, {name: ["ok"] for name in areas})
        run = Run("httpbody", "wait 40000", label="httpbody-off", options=mount, limit=60, env={**java, "AXRB_DIRECT_HTTP_GZIP": "0"})
        self.finished(run)
        self.assertRegex(run.results["unseen"][0], "got <1000")  # the length of the plain text
        self.assertEqual([run.results[name] for name in ("errors", "cut_short", "cut_short_https")], [["ok"]] * 3)

    def test_http_bodies_fuzz(self):
        """Made-up requests and answers (HttpBodyFuzz.java): the app gets the same with gzip and without, and an error if something is missing."""
        jdk, here, work = build_apps.find_jdk(OPTIONS.jdk), HERE / "httpbody", OPTIONS.work / "httpbody-fuzz"
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        subprocess.run([str(jdk / "bin" / f"javac{build_apps.EXE}"), "-nowarn", "-XDsuppressNotes", "-d", str(work), str(here / "host" / "HttpBodyFuzz.java")], check=True)
        count = 2500
        command = [jdk / "bin" / f"java{build_apps.EXE}", "-XX:TieredStopAtLevel=1", f"-Djdk.net.hosts.file={self.hosts()}", "--patch-module", f"java.base={OPTIONS.build / 'framework' / 'java-base-patch.jar'}",
                   "-cp", work, "HttpBodyFuzz", here / "assets" / "server.p12", 60500, count]
        sides = [subprocess.Popen([str(c) for c in command], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                                  env={**os.environ, "AXRB_DIRECT_HTTP_GZIP": side}) for side in "10"]
        found = []
        for side in sides:
            lines = [line.split(";") for line in side.communicate(timeout=300)[0].splitlines()]
            found.append({f[0]: dict(zip("number how answer whole hidden read plain code fails got last headers wrong".split(), f)) for f in lines if len(f) == 13})
            self.assertEqual(len(found[-1]), count + count // 10, [f for f in lines if len(f) != 13])

        def shown(answer, hidden):
            """The headers. Two are missing if the app is not to know that the answer came packed."""
            return re.sub(r"(Content-Encoding|Content-Length)=\[[^]]*\](, )?", "", answer["headers"]).replace(", }", "}") if hidden else answer["headers"]

        def different(new, old):
            hidden = new["hidden"]
            if new["wrong"] or old["wrong"] or new["code"] != old["code"] or new["headers"] != shown(old, hidden):
                return True
            if new["whole"] != "whole":
                # Packed and plain break at different places. But the app must not take a part for the whole if it did not before.
                return hidden and new["last"] == "end" and new["got"] != new["plain"] and old["last"] != "end"
            if hidden and new["got"] == "0:1" and old["last"] == "no stream":
                return False  # getErrorStream(): the JDK has none for a length of 0, Android has
            return new["fails"] != old["fails"] or new["last"] != old["last"] or new["got"] != (new["plain"] if hidden and new["got"] else old["got"])

        new, old = found
        self.assertEqual([(f, old[n]) for n, f in new.items() if different(f, old[n])][:5], [])
        self.assertGreater(sum(f["hidden"] != "" for f in new.values()), count // 3)
        for how in ("broken", "early"):
            self.assertGreater(sum(f["whole"] == how for f in new.values()), count // 20)

    def etc2_textures(self, label, wait, env=None):
        run = Run("gletc2", f"wait {wait}\nclose", label=label, env=env, limit=30)
        self.finished(run)
        r = run.results
        self.assertNotIn("failed", r, r.get("failed"))
        self.assertEqual(r["done"], ["true"])
        rgba = ((255, 0, 0, 255), (0, 255, 0, 200), (0, 0, 255, 100), (255, 255, 0, 0))
        rgb = [(*c[:3], 255) for c in rgba]
        a1 = [(*c[:3], 255) if c[3] >= 128 else (0, 0, 0, 0) for c in rgba]
        red, both = [(c[0], 0, 0, 255) for c in rgba], [(*c[:2], 0, 255) for c in rgba]
        want = {f"{name}_{level}": (colours, level) for level in range(3) for name, colours in (
            ("rgb", rgb), ("srgb", rgb), ("rgba", rgba), ("srgba", rgba), ("a1", a1), ("sa1", a1),
            ("r11", red), ("signed_r11", red), ("rg11", both), ("signed_rg11", both))}
        want |= {"image": (rgba, 0), "image_again": (rgba, 1), "copied": (rgba, 1), "whole": (rgb, 0), "layer_2": (rgba, 2), "face_3": (rgb, 3),
                 "buffer": (rgba, 0), "buffer_rewritten": (rgba, 1), "buffer_computed": (rgba, 1), "buffer_unreadable": (rgba, 1),
                 "last_of_many": (rgba, 299), "other_thread_0": (rgb, 0), "other_thread_77": (rgb, 77), "other_thread_199": (rgb, 199),
                 "part": ([rgb[0], rgb[1], rgb[2], rgb[0]], 0)}
        for name, (colours, turn) in want.items():
            got = [tuple(map(int, c.split(","))) for c in r[name][0].split()]
            for i in range(4):
                expected = colours[(i + turn) % 4]
                self.assertLess(max(abs(a - b) for a, b in zip(got[i], expected, strict=True)), 6, f"{name}: {got}, quarter {i} should be {expected}")
        self.assertEqual(r["buffer_errors"], ["502 501 bound 0"])
        return run

    @needs_surfaces
    def test_etc2_in_opengl_es(self):
        off = self.etc2_textures("gletc2-off", 3000, {"AXRB_DIRECT_GLES_ETC2": "0"})
        self.assertNotIn("ETC2 and EAC textures", off.log)
        for setting, done in (("small", "textures are stored as BC"), ("exact", "textures are decoded by the GPU")):
            with self.subTest(setting):
                run = self.etc2_textures(f"gletc2-{setting}", 3000, {"AXRB_DIRECT_GLES_ETC2": setting})
                if "ETC2 and EAC textures" not in run.log:
                    return  # a GPU that reads them, or another backend of ANGLE than Vulkan
                # The driver may not have the shader yet: a start that lasts builds it for the next. (NVIDIA's keeps a
                # cache for each of several programs that run at once, so the next may be without it.)
                for turn in range(3):
                    if done in run.log:
                        break
                    run = self.etc2_textures(f"gletc2-{setting}-{turn}", 9000, {"AXRB_DIRECT_GLES_ETC2": setting})
                self.assertIn(done, run.log, "the shader for ETC2 textures never arrives")
                # As with the textures ANGLE decodes.
                self.assertEqual(off.results["copy_of_integers"], ["502 502 bound"])
                self.assertEqual(run.results["copy_of_integers"], ["502 502 bound"])
                for name in ("rgb", "srgb", "rgba", "srgba", "a1", "sa1") if setting == "exact" else ():
                    self.assertEqual(run.results[f"random_{name}"], off.results[f"random_{name}"], name)

    @needs_surfaces
    def test_buffer_objects_in_opengl_es(self):
        """The same whether static buffers that are mapped for every batch stay static for ANGLE or not."""
        sums = []
        for setting in ("0", "1"):
            run = Run("glstreams", "wait 100000", label=f"glstreams-{setting}", env={"AXRB_DIRECT_GLES_STREAMS": setting}, limit=120)
            self.finished(run)
            r = run.results
            self.assertNotIn("failed", r, r.get("failed"))
            self.assertEqual((r["done"], len(r["sum"])), (["true"], 3))
            sums.append(r["sum"])
            if setting == "0":
                self.assertNotIn("static buffers that are mapped", run.log)
            elif "NVIDIA" in r["renderer"][0]:  # not on GPUs whose memory the processor reaches anyway
                self.assertIn("static buffers that are mapped", run.log)
        self.assertEqual(*sums)

    @needs_surfaces
    def test_threads_in_opengl_es(self):
        """Four threads whose contexts share nothing, which older versions of ANGLE do not survive by themselves."""
        run = Run("glthreads", "wait 40000", limit=60)
        self.finished(run)
        r = run.results
        self.assertEqual((r["wrong"], r["shared"], r["nonsense"]), (["0"], ["1 3000"], ["0 3004"]))

    @needs_surfaces
    def test_etc2_setting_of_a_container(self):
        jdk = build_apps.find_jdk(OPTIONS.jdk)
        apk, name = build_app("gletc2", jdk), "axrb.test.gletc2"
        self.tool("install", apk, "--display", OPTIONS.display, "--audio", "none", "--size", "800x600", "--jdk", jdk)
        record = OPTIONS.work / "store" / name / "container.txt"
        script = OPTIONS.work / "store" / "etc2.txt"
        self.assertNotIn("textures=", record.read_text(encoding="utf-8"))  # as in a record from before there was the setting
        before = {key: os.environ.pop(key, None) for key in ("AXRB_DIRECT_GLES_ETC2", "AXRB_DIRECT_GPU_ETC2")}
        self.addCleanup(lambda: [os.environ.pop(key, None) if value is None else os.environ.update({key: value}) for key, value in before.items()])

        def run(*settings, wait=3000, variable=""):
            script.write_text(f"wait {wait}\nclose", encoding="utf-8")
            os.environ["AXRB_DIRECT_GLES_ETC2"] = variable
            out = self.tool("run", name, *settings, "--jdk", jdk, "--", "--input-script", script, "--time-limit", 30)
            how = [kind for kind, words in (("small", "textures are stored as BC"), ("exact", "textures are decoded by the GPU"),
                                            ("later", "textures are decoded by ANGLE in this run")) if words in out]
            pixels = re.findall(r"RESULT random_(s?rgba?|s?a1)=([^\r\n]*)", out)
            self.assertEqual(len(pixels), 6, out[-2000:])
            return how, pixels

        def shown():
            return json.loads(self.tool("info", name, "--json"))["textures"]

        how, _ = run()
        if not how:
            self.skipTest("a GPU that reads these textures, or another backend of ANGLE than Vulkan")
        pixels = {}
        # The stored setting, one after the other; "" is the default again.
        for stored, kind in ((None, "exact"), ("small", "small"), ("off", "off"), ("exact", "exact"), ("small", "small"), ("", "exact")):
            with self.subTest(stored):
                if stored is not None:
                    self.tool("set", name, "--textures", stored)
                self.assertEqual(shown(), kind)
                for turn in range(4):  # until the driver has the shader, see test_etc2_in_opengl_es
                    how, got = run(wait=9000 if turn else 3000)
                    if how != ["later"]:
                        break
                self.assertEqual(how, [] if kind == "off" else [kind])
                self.assertEqual(pixels.setdefault(kind, got), got)
        self.assertNotIn("textures=", record.read_text(encoding="utf-8"))
        self.assertEqual(pixels["exact"], pixels["off"])   # what ANGLE makes of them
        self.assertNotEqual(pixels["small"], pixels["off"])  # with a loss, so these were kept as BC

        # For one run only, and the variable for tests before all of it.
        self.assertEqual(run("--textures", "small")[0], ["small"])
        self.assertEqual(shown(), "exact")
        self.assertEqual(run("--textures", "small", variable="exact")[0], ["exact"])
        for off in ("off", "0"):
            self.assertEqual(run(variable=off)[0], [])
        for command in ("set", "run"):
            self.assertIn('unknown textures "tiny" (exact, small, off)', self.tool(command, name, "--textures", "tiny", code=1))
        self.assertEqual(shown(), "exact")
        self.tool("uninstall", name)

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
        source = (ROOT / "direct/converter/src/com/axrb/converter/DexConverter.java").read_text(encoding="utf-8")
        start = "byte[] convert(int index) throws IOException {"
        self.assertEqual(source.count(start), 1)
        (work / "DexConverter.java").write_text(source.replace(start, start + ' if (index == 50) throw new OutOfMemoryError("as the test wants");'), encoding="utf-8")
        framework = OPTIONS.build / "framework"
        subprocess.run([str(jdk / "bin" / f"javac{build_apps.EXE}"), "-nowarn", "-encoding", "UTF-8", "-cp", os.pathsep.join([str(framework / "axrb-converter.jar"), str(framework / "lib" / "*")]),
                        "-d", str(work / "failing"), str(work / "DexConverter.java")], check=True)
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

    def tool(self, *arguments, code=0, root=None, env=None):
        """axrb-container with a store of its own."""
        done = subprocess.run([str(program("axrb-container")), "--root", str(root or OPTIONS.work / "store"), *map(str, arguments)],
                              stdin=subprocess.DEVNULL, capture_output=True, timeout=90, encoding="utf-8", errors="replace",
                              env={**os.environ, **(env or {})})
        self.assertEqual(done.returncode, code, done.stdout[-1500:] + done.stderr[-1500:])
        return done.stdout + done.stderr

    def test_container_tool(self):
        jdk = build_apps.find_jdk(OPTIONS.jdk)
        views, x86 = (build_app(name, jdk) for name in ("views", "x86"))
        shutil.rmtree(OPTIONS.work / "store", ignore_errors=True)
        name = "axrb.test.views"
        self.assertEqual(json.loads(self.tool("list", "--json")), [])
        about = json.loads(self.tool("info", views, "--json"))
        self.assertEqual((about["package"], about["profile"], about["modules"], about["display"], about["textures"], about["supported"]),
                         (name, "desktop", [], "window", "exact", True))
        self.assertFalse(json.loads(self.tool("info", x86, "--json"))["supported"])
        self.assertIn("x86_64", self.tool("install", x86, code=1))
        self.assertIn("profile", self.tool("install", views, "--profile", "toaster", code=1))
        self.tool("run", name, code=1)
        self.tool("install", views, "--name", "../out", code=1)

        self.tool("install", views, "--display", OPTIONS.display, "--audio", "none", "--size", "640x480", "--jdk", jdk)
        self.assertEqual([c["name"] for c in json.loads(self.tool("list", "--json"))], [name])
        record = OPTIONS.work / "store" / name / "container.txt"
        stored = lambda: record.read_text(encoding="utf-8").split("converter=")[1].splitlines()[1:]
        self.assertEqual(stored(), [f"display={OPTIONS.display}", "size=640x480", "audio=none"])
        script = OPTIONS.work / "store" / "script.txt"
        script.write_text("wait 100\nclose", encoding="utf-8")
        for runs in ("1", "2"):  # in the foreground; what it saved is there again
            out = self.tool("run", name, "--jdk", jdk, "--", "--input-script", script, "--time-limit", 20)
            self.assertIn(f"RESULT runs={runs}", out)
            self.assertIn("RESULT display=640x480@160", out)
        # Code from another converter, here a jar without any, is converted again. So is what the app loaded later.
        app, record = (OPTIONS.work / "store" / name / n for n in ("app", "container.txt"))
        (app / "app.jar").write_bytes(b"")
        (app / "app.jar.loaded").mkdir()
        record.write_text(re.sub(r"(?m)^converter=.*", "converter=another", record.read_text(encoding="utf-8")), encoding="utf-8")
        self.assertIn("RESULT runs=3", self.tool("run", name, "--jdk", jdk, "--", "--input-script", script, "--time-limit", 20))
        self.assertFalse((app / "app.jar.loaded").exists())

        self.tool("set", name, "--profile", "phone", "--size", "")
        self.assertEqual(json.loads(self.tool("info", name, "--json"))["size"], "450x900")
        self.assertEqual(stored(), ["profile=phone", f"display={OPTIONS.display}", "audio=none"])
        self.tool("run", name, "--detach", "--jdk", jdk, "--", "--time-limit", 60)
        log = OPTIONS.work / "store" / name / "log.txt"
        for _ in range(100):
            if "RESULT runs=4" in log.read_text(encoding="utf-8", errors="replace"):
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

    # What the platform app does to its expansion files, one file for each.
    WRITES = "open truncate append map descriptor nio database time readonly rename delete".split()

    def expansion_folder(self, name):
        folder = OPTIONS.work / name
        if folder.exists():
            for file in folder.rglob("*"):
                file.chmod(stat.S_IREAD | stat.S_IWRITE | stat.S_IEXEC)
            shutil.rmtree(folder)
        folder.mkdir(parents=True)
        for write in self.WRITES:
            if write == "database":
                db = sqlite3.connect(folder / write)
                db.execute("CREATE TABLE t(x)")
                db.commit()
                db.close()
            else:
                (folder / write).write_bytes(write.encode() * 2000)
        return folder

    @staticmethod
    def contents(folder):
        files = sorted(p for p in folder.rglob("*") if p.is_file())
        return {str(p.relative_to(folder)): (p.read_bytes(), p.stat().st_mtime_ns, p.stat().st_mode) for p in files}

    def run_platform(self, jdk):
        out = self.tool("run", "axrb.test.platform", "--jdk", jdk, "--", "--input-script", OPTIONS.work / "wait.txt", "--time-limit", 60)
        self.assertIn("RESULT expansion=ok", out)

    def test_expansion_files(self):
        jdk = build_apps.find_jdk(OPTIONS.jdk)
        app, name = build_app("platform", jdk), "axrb.test.platform"
        shutil.rmtree(OPTIONS.work / "store", ignore_errors=True)
        (OPTIONS.work / "wait.txt").write_text("wait 20000", encoding="utf-8")
        installed = OPTIONS.work / "store" / name / "app" / "obb"
        install = ("install", app, "--display", OPTIONS.display, "--audio", "none", "--jdk", jdk)

        # A copy is the app's own: whatever it does, the files it came from stay as they are.
        folder = self.expansion_folder("expansion")
        before = self.contents(folder)
        self.tool(*install, "--obb", folder)
        self.assertEqual({k: v[0] for k, v in self.contents(installed).items()}, {k: v[0] for k, v in before.items()})
        self.run_platform(jdk)
        self.assertEqual(self.contents(folder), before)
        written = self.contents(installed)
        for write in self.WRITES:
            if write in ("rename", "delete"):
                self.assertNotIn(write, written)
            else:
                self.assertNotEqual(written[write], before[write], write)
        self.tool(*install)  # an update keeps what the app made of them
        self.assertEqual(self.contents(installed), written)

        # Moving: refused with everything as it was, or the folder is the app's.
        self.assertIn("not both", self.tool(*install, "--obb", folder, "--move-obb", folder, code=1))
        self.assertIn("no folder", self.tool(*install, "--move-obb", OPTIONS.work / "missing", code=1))
        os.link(folder / "open", folder / "linked")
        self.assertIn("is a link", self.tool(*install, "--move-obb", folder, code=1))
        (folder / "linked").unlink()
        if os.name == "nt":  # a file somebody has open keeps the folder where it is
            with open(folder / "open", "rb"):
                self.assertIn(str(folder), self.tool(*install, "--move-obb", folder, code=1))
        self.assertEqual(self.contents(folder), before)
        self.assertEqual(self.contents(installed), written)
        self.tool(*install, "--move-obb", str(folder) + os.sep)
        self.assertFalse(folder.exists())
        self.assertEqual(self.contents(installed), before)
        self.tool("clear", name)
        self.run_platform(jdk)

        # On a first installation too; uninstalling deletes them.
        self.tool("uninstall", name)
        folder = self.expansion_folder("expansion")
        self.tool(*install, "--move-obb", folder)
        self.assertEqual(sorted(self.contents(installed)), sorted(self.WRITES))
        self.tool("uninstall", name)
        self.assertFalse(installed.parent.parent.exists() or folder.exists())

    @needs_code_cache
    def test_code_cache_setting(self):
        """`--code-cache on`, stored for an app, reaches the runtime; without it
        nothing is kept, and turning it off gives the space back."""
        jdk = build_apps.find_jdk(OPTIONS.jdk)
        app, name = build_app("software", jdk), "axrb.test.software"
        if (OPTIONS.work / "store" / name).exists():
            self.tool("uninstall", name)
        cache = OPTIONS.work / "store" / name / "data" / "code-cache"
        script = OPTIONS.work / "software-script.txt"
        script.write_text("wait 2500\nback", encoding="utf-8")

        def setting():
            return json.loads(self.tool("info", name, "--json"))["codeCache"]

        def run(*settings, env=None):  # what the runtime's log says of it
            out = self.tool("run", name, *settings, "--jdk", jdk, "--", "--input-script", script, "--time-limit", 20,
                            env={"AXRB_DIRECT_CODE_CACHE": "", **(env or {})})
            return [line.split("code cache: ", 1)[1] for line in out.splitlines() if "code cache: " in line]

        def kept():
            return sum(file.stat().st_size for file in cache.rglob("*.axrbcode"))

        self.assertIn("code cache", self.tool("install", app, "--code-cache", "maybe", code=1))
        self.tool("install", app, "--display", OPTIONS.display, "--audio", "none", "--jdk", jdk)
        self.assertEqual((setting(), run(), cache.exists()), ("off", [], False))  # as every app has it

        self.assertIn("code cache", self.tool("set", name, "--code-cache", "maybe", code=1))
        self.tool("set", name, "--code-cache", "on")
        self.assertEqual(setting(), "on")
        self.assertEqual(run(env={"AXRB_DIRECT_CODE_CACHE": "0"}), [])  # the variable wins
        self.assertEqual((run("--code-cache", "off"), cache.exists()), ([], False))  # and so does a session's own setting
        for _ in range(6):  # on a busy PC less is written in a run; one of 200 has no store
            said = run()
            self.assertTrue(said, "the setting did not reach the runtime")
            taken = re.match(r"(\d+) blocks taken", said[-1])
            if re.match(r"\d+ blocks, ", said[0]) and taken and int(taken[1]) > 200:  # a small app
                break
        else:
            self.fail(f"the second start took nothing from the file: {said}")
        self.tool("install", app, "--jdk", jdk)  # an update keeps the setting
        self.assertEqual(setting(), "on")
        self.assertGreater(kept(), 10_000)

        self.tool("set", name, "--code-cache", "off")
        self.assertEqual((setting(), cache.exists(), cache.parent.is_dir()), ("off", False, True))
        self.assertEqual((run(), cache.exists()), ([], False))
        self.assertTrue(run("--code-cache", "on"))  # for one session
        self.assertGreater(kept(), 0)
        self.assertEqual((setting(), run()), ("off", []))
        self.tool("set", name, "--code-cache", "")
        self.assertEqual((setting(), cache.exists()), ("off", False))
        self.tool("set", name, "--code-cache", "on")
        self.assertTrue(run())
        self.assertGreater(kept(), 0)
        self.tool("clear", name)
        self.assertEqual((setting(), cache.exists()), ("on", False))
        self.tool("uninstall", name)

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
    parser.add_argument("--seeds", type=lambda text: range(*map(int, text.split("-"))))
    given, rest = parser.parse_known_args()
    for name, value in vars(given).items():
        if value is not None:
            setattr(OPTIONS, name, value.resolve() if isinstance(value, pathlib.Path) else value)
    unittest.main(argv=[sys.argv[0], *rest])


if __name__ == "__main__":
    main()
