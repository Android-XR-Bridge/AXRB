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
    framework = OPTIONS.build / "framework"
    converter = framework / "axrb-converter.jar"
    key = f"{apk.with_suffix('.stamp').read_text()} {converter.stat().st_mtime_ns}"
    if not jar.exists() or not stamp.exists() or stamp.read_text() != key:
        subprocess.run([str(jdk / "bin" / f"java{build_apps.EXE}"), "-cp", os.pathsep.join([str(converter), str(framework / "lib" / "*")]),
                        "com.axrb.converter.Main", str(apk), str(jar)], check=True, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        stamp.write_text(key)
    return apk, jar, jdk


class Run:
    """One session of an app. `watch` is called with the process and its log's path while it runs."""

    def __init__(self, app, script, label=None, options=(), env=None, fresh=True, limit=20, size="800x600", display=None, watch=None):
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
                   "--display", display or OPTIONS.display, "--audio", "none", "--input-script", self.dir / "script.txt", "--time-limit", limit]
        if size:
            command += ["--size", size]
        command += options
        environment = {k: v for k, v in os.environ.items() if not k.startswith("AXRB_") or k == "AXRB_DIRECT_PAGE_GRANULE"}
        environment["AXRB_DIRECT_REDRAW"] = "check"  # every frame is also drawn as a whole, and compared
        environment.update(env or {})
        with open(self.dir / "log.txt", "wb") as log:
            process = subprocess.Popen([str(c) for c in command], stdin=subprocess.DEVNULL, stdout=log, stderr=log, env=environment)
            try:
                if watch:
                    watch(process, self.dir / "log.txt")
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


# What only some hosts have (docs/hle_runtime.md).
needs_codecs = unittest.skipUnless(os.name == "nt", "the runtime's media codecs are Windows' Media Foundation")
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
        self.assertEqual([r[name] for name in ("bitmap_configs", "bitmap_reuse", "bitmap_parcels", "color_filters")], [["ok"]] * 4)
        if os.name == "nt":  # the other renderers paint a plain colour, and that of Linux leaves out some shapes
            self.assertEqual((r["bitmap_shaders"], r["mixed_shaders"], r["xfermodes"], r["clip_paths"], r["view_alphas"]), (["ok"],) * 5)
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
        self.near(surface, 610, 210, (255, 0, 0), "a small window")
        self.near(surface, 640, 240, (255, 255, 255), "what a hole in that window shows")
        if os.name == "nt": self.near(surface, 602, 202, (255, 255, 255), "outside of its round corners")
        self.assertNotEqual(run.image("dialog.png")[2](20, 80), (255, 255, 255), "a dialog dims what is behind it")
        self.assertEqual(run.image("small.png")[:2], (640, 480))

    @unittest.skipUnless(os.name == "nt", "only the canvas of Windows is checked this closely")
    def test_drawing_without_modes(self):
        run = Run("views", "wait 300\ntap 100 406\nwait 400\nscreenshot surface.png\nclose", label="views-no-modes", env={"AXRB_DIRECT_BLEND": "0"})
        self.finished(run)
        self.assertEqual((run.results["xfermodes"], run.results["view_alphas"], run.results["mixed_shaders"]), (["ok"],) * 3)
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
