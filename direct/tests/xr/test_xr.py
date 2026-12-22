"""Tests that apps can use Meta's and Khronos' libraries unpatched: guest code
on the HLE runtime's XR module and the headless OpenXR runtime.

usage: test_xr.py [--build DIR] [--nullxr JSON] [--work DIR] [-k NAME]...

Needs a built runtime and framework (build/direct), tools/nullxr (build/nullxr),
an NDK and, for the app with a loader of its own, the Khronos loader for
Android (org.khronos.openxr:openxr_loader_for_android, Apache-2.0): from the
Gradle cache or AXRB_OPENXR_LOADER_AAR. That test is skipped without it.
"""

import argparse
import math
import os
import pathlib
import re
import subprocess
import sys
import unittest
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE.parent / "container"), str(ROOT / "direct" / "framework")]
import build_apps  # noqa: E402
import test_container  # noqa: E402

HEADERS = ROOT / "third_party" / "openxr-headers" / "include"
OPTIONS = argparse.Namespace(build=ROOT / "build" / "direct", work=ROOT / "build" / "xr-tests",
                             nullxr=ROOT / "build" / "nullxr" / "Release" / "axrb_nullxr.json")
# What SteamVR and other PC runtimes may lack.
LACKING = "XR_FB_color_space,XR_FB_display_refresh_rate,XR_EXT_performance_settings"


def environment(**extra):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("AXRB_", "XR_"))}
    env.update({"XR_RUNTIME_JSON": str(OPTIONS.nullxr), "AXRB_NULLXR_LOG": "1"}, **extra)
    return env


def loader_aar():
    given = os.environ.get("AXRB_OPENXR_LOADER_AAR")
    if given:
        return pathlib.Path(given)
    cache = pathlib.Path(os.environ.get("GRADLE_USER_HOME") or pathlib.Path.home() / ".gradle") / "caches" / "modules-2" / "files-2.1"
    found = sorted((cache / "org.khronos.openxr" / "openxr_loader_for_android").glob("*/*/*.aar"))
    return found[-1] if found else None


class MetaLibraries(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        OPTIONS.work.mkdir(parents=True, exist_ok=True)
        sdk = pathlib.Path(os.environ.get("ANDROID_HOME") or pathlib.Path(os.environ["LOCALAPPDATA"]) / "Android" / "Sdk")
        ndk = pathlib.Path(os.environ.get("ANDROID_NDK_HOME") or build_apps.newest(sdk / "ndk", "*"))
        cls.library = OPTIONS.work / "libmeta_test.so"
        build_apps.run([ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe", "--target=aarch64-linux-android29", "-std=c++17", "-O2",
                        "-Wall", "-Werror", "-fPIC", "-shared", "-static-libstdc++", f"-Wl,-soname,{cls.library.name}", f"-I{HEADERS}",
                        HERE / "guest.cpp", "-ldl", "-o", cls.library])

    def guest(self, case, **env):
        test_container.OPTIONS.build = OPTIONS.build
        done = subprocess.run([str(c) for c in [
            test_container.program("axrb-direct"), "--data", OPTIONS.work / f"data-{case}", "--module", "xr", "--audio", "none",
            "--hle-companion", OPTIONS.build / "guest" / "lib64" / "libaxrb_libc.so", "--hle", self.library,
            "--hle-entry", "axrb_meta_libraries_test", "--env", f"AXRB_XR_CASE={case}"]],
            env=environment(AXRB_NULLXR_HIDE=LACKING, **env), stdin=subprocess.DEVNULL, capture_output=True, timeout=90)
        log = (done.stdout + done.stderr).decode("utf-8", "replace")
        self.assertIn("meta libraries test: 0 failure(s)", log, log[-4000:])
        self.assertEqual(done.returncode, 0, log[-2000:])
        return log

    def test_runtime_without_hands(self):
        log = self.guest("bare")
        # The envelope and the waveform as vibrations of one strength, in this order.
        strengths = [s for s in re.findall(r"haptic ([\d.]+|stop)", log)]
        self.assertEqual((strengths[0], strengths[-1]), ("1.00", "stop"), strengths)
        self.assertLess(strengths.index("0.25"), strengths.index("0.50"), strengths)

    def test_runtime_with_hands(self):
        self.guest("hands", AXRB_NULLXR_HANDS="1")

    def test_app_with_its_own_loader(self):
        aar = loader_aar()
        if not aar:
            self.skipTest("no openxr_loader_for_android AAR (AXRB_OPENXR_LOADER_AAR)")
        loader = OPTIONS.work / "libown_loader.so"
        with zipfile.ZipFile(aar) as z:
            entry = next(n for n in z.namelist() if n.endswith("arm64-v8a/libopenxr_loader.so"))
            data = z.read(entry)
        if not loader.exists() or loader.read_bytes() != data:
            loader.write_bytes(data)
        build_apps.APPS["ownloader"] = {"dir": "../xr/app", "native": {"arm64-v8a": ["../xr/app/main.cpp"]}, "define": "OWNLOADER",
                                        "flags": [f"-I{HEADERS}"], "prebuilt": {loader.name: loader}}
        test_container.OPTIONS.build, test_container.OPTIONS.work = OPTIONS.build, OPTIONS.work
        test_container.OPTIONS.display = "none"
        run = test_container.Run("ownloader", "wait 15000", env=environment(), size=None)
        results = run.results
        self.assertEqual(results.get("create"), ["0"], run.log[-5000:])
        self.assertIn("modules: xr", run.log)
        self.assertIn("an OpenXR loader of the app's own uses this runtime", run.log)
        self.assertEqual((results["init"], results["enumerate"], results["destroy"]), (["0"], ["0"], ["0"]))
        self.assertGreater(int(results["extensions"][0]), 10)
        self.assertEqual((results["runtime"], results["pcm"]), (["Oculus"], ["yes"]))
        self.assertNotIn("missing", results)

    # --- composition layers ---------------------------------------------------------

    # Where nullxr looks at every image, as parts of its width and height.
    POINTS = [(x, y) for y in (0.2, 0.38, 0.8) for x in (0.1, 0.35, 0.65, 0.9)]
    RED, GREEN, BLUE, WHITE, YELLOW = (255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255), (255, 255, 255, 255), (255, 255, 0, 255)
    NOTHING = (0, 0, 0, 0)

    @classmethod
    def video(cls, u, v):
        """The clip after its first second."""
        return (cls.YELLOW if u < 0.5 else cls.GREEN) if v < 0.5 else (cls.BLUE if u < 0.5 else cls.WHITE)

    @classmethod
    def rays(cls, eye):
        """nullxr's eyes: where they are and where they look at the points."""
        outer, inner, up, down = (math.tan(a) for a in (0.94, 0.75, 0.84, 0.94))
        left, right = (-inner, outer) if eye else (-outer, inner)
        for x, y in cls.POINTS:
            yield (0.032 if eye else -0.032, 0, 0), (left + (right - left) * x, up - (up + down) * y, -1)

    @staticmethod
    def on_quad(o, d, width, height):
        x, y = o[0] + 2 * d[0], o[1] + 2 * d[1]  # two metres ahead
        u, v = x / width + 0.5, 0.5 - y / height
        return (u, v) if 0 <= u < 1 and 0 <= v < 1 else None

    @staticmethod
    def on_sphere(o, d, yaw=0, radius=None, centre=0, horizontal=2 * math.pi):
        """An equirect layer turned to the left by `yaw` degrees."""
        if radius:
            o = (o[0] - centre, o[1], o[2])
            a, b = sum(c * c for c in d), sum(p * q for p, q in zip(o, d))
            t = (-b + math.sqrt(b * b - a * (sum(c * c for c in o) - radius * radius))) / a
            d = tuple(p + t * q for p, q in zip(o, d))
        around = (math.atan2(d[0], -d[2]) + math.radians(yaw) + math.pi) % (2 * math.pi) - math.pi
        u = around / horizontal + 0.5
        return (u, 0.5 - math.atan2(d[1], math.hypot(d[0], d[2])) / math.pi) if 0 <= u < 1 else None

    @staticmethod
    def on_cylinder(o, d, radius=2, angle=math.pi / 2, aspect=1.5):
        a, b = d[0] ** 2 + d[2] ** 2, o[0] * d[0] + o[2] * d[2]
        t = (-b + math.sqrt(b * b - a * (o[0] ** 2 + o[2] ** 2 - radius * radius))) / a
        x, y, z = (p + t * q for p, q in zip(o, d))
        u, v = math.atan2(x, -z) / angle + 0.5, 0.5 - y / (radius * angle / aspect)
        return (u, v) if 0 <= u < 1 and 0 <= v < 1 else None

    def drawn(self, layer, colour):
        """A projection layer drawn by the runtime: colour(origin, direction) at every point of both eyes."""
        self.assertTrue(layer.startswith("projection flags 2 "), layer)
        for eye, text in enumerate(layer.split(" | ")):
            got = self.colours(text)
            want = [colour(o, d) or self.NOTHING for o, d in self.rays(eye)]
            for point, g, w in zip(self.POINTS, got, want, strict=True):
                if w is ...:
                    continue
                self.assertLess(max(abs(a - b) for a, b in zip(g, w)), 10, f"eye {eye} at {point}: {g}, expected {w}\n{layer}")

    @staticmethod
    def colours(text):
        return [tuple(bytes.fromhex(c)) for c in re.findall(r"\b[0-9a-f]{8}\b", text)]

    def flat(self, layer, start, colour):
        """A layer the PC's runtime shows: colour(u, v) at the points of its image."""
        self.assertTrue(layer.startswith(start), layer)
        for point, g in zip(self.POINTS, self.colours(layer), strict=True):
            self.assertLess(max(abs(a - b) for a, b in zip(g, colour(*point))), 10, f"at {point}: {g}\n{layer}")

    def layers(self, label, hide, **env):
        flags = [f"-I{HEADERS}", "-lvulkan", "-llog", "-ldl"]
        build_apps.APPS["layers"] = {"dir": "../xr/layers", "native": {"arm64-v8a": ["../xr/layers/native.cpp"]}, "lib": "layerstest", "flags": flags}
        test_container.OPTIONS.build, test_container.OPTIONS.work = OPTIONS.build, OPTIONS.work
        test_container.OPTIONS.display = "none"
        points = " ".join(f"{x},{y}" for x, y in self.POINTS)
        run = test_container.Run("layers", "wait 25000", label=label, env=environment(AXRB_NULLXR_HIDE=hide, AXRB_NULLXR_PROBE=points, **env), size=None, limit=30)
        self.assertNotIn("failed", run.results, run.results.get("failed"))
        self.assertEqual(run.results.get("video"), ["played" if build_apps.WINDOWS else "drawn"], run.log[-3000:])
        self.assertEqual((run.results.get("start"), run.results.get("surfaces"), run.results.get("done")), (["true"], ["true/true"], ["true"]), run.log[-5000:])
        self.assertEqual(run.code, 0, run.log[-3000:])
        # The last frame of each case; the frames of nullxr's log follow the case's name.
        cases = {}
        for part in run.log.split("CASE ")[1:]:
            name, rest = re.match(r"(\w+)(.*)", part, re.S).groups()
            for frame in re.findall(r"nullxr: frame: \d+ layers((?:\r?\nnullxr:   [^\r\n]*)*)", rest):
                cases.setdefault(name, []).append([line.strip()[len("nullxr:"):].strip() for line in frame.split("\n")[1:]])
        return cases

    def test_layers_of_a_plain_runtime(self):
        cases = self.layers("layers", "XR_KHR_composition_layer_equirect2,XR_KHR_composition_layer_cube")
        self.assertEqual(cases["empty"], [[]])  # no picture yet: no layer
        played = [frame[0] for frame in cases["video"] if frame]
        self.flat(played[0], "quad flags 0 0,0 320x240", lambda u, v: self.RED if u < 0.5 and v < 0.5 else self.video(u, v))
        self.flat(played[-1], "quad flags 0 0,0 320x240", self.video)
        last = {name: frames[-1] for name, frames in cases.items()}
        # Straight alpha as flags; the Canvas draws the right half only.
        self.flat(last["canvas"][0], "quad flags 6 0,0 64x32", lambda u, v: self.BLUE if u >= 0.5 else self.NOTHING)
        self.flat(last["part"][0], "quad flags 0 160,0 160x240", lambda u, v: self.video(0.5 + u / 2, v))
        self.flat(last["cylinder"][0], "cylinder flags 0 0,0 320x240", self.video)

        def shown(uv, colour=self.video):
            if uv and min(abs(c - 0.5) for c in uv) < 0.01:
                return ...  # where two of the clip's colours meet
            return colour(*uv) if uv else None
        self.drawn(last["sphere"][0], lambda o, d: shown(self.on_sphere(o, d)))
        self.drawn(last["turned"][0], lambda o, d: shown(self.on_sphere(o, d, yaw=180)))
        self.drawn(last["half"][0], lambda o, d: shown(self.on_sphere(o, d, yaw=90, horizontal=math.pi)))
        self.drawn(last["dome"][0], lambda o, d: shown(self.on_sphere(o, d, radius=2, centre=1)))
        self.drawn(last["old"][0], lambda o, d: shown(self.on_sphere(o, d, horizontal=math.pi)))
        self.drawn(last["flipped"][0], lambda o, d: shown(self.on_cylinder(o, d), lambda u, v: self.video(u, 1 - v)))

        def box(o, d):  # turned to the right by 45 degrees
            c = math.sqrt(0.5)
            x, y, z = c * d[0] + c * d[2], d[1], -c * d[0] + c * d[2]
            m = max(abs(x), abs(y), abs(z))
            if m == abs(x):
                return self.RED if x > 0 else self.GREEN
            if m == abs(y):
                return self.BLUE if y > 0 else self.YELLOW
            return (255, 0, 255, 255) if z > 0 else (0, 255, 255, 255)
        self.drawn(last["cube"][0], box)

        def srgb(linear):
            return round(255 * (12.92 * linear if linear <= 0.0031308 else 1.055 * linear ** (1 / 2.4) - 0.055))

        def tinted(u, v):  # scaled by .5, 1, 1, .5: straight colours, premultiplied in the drawing
            r, g, b, _ = self.video(u, v)
            return srgb(r / 255 * 0.25), srgb(g / 255 * 0.5), srgb(b / 255 * 0.5), 128
        self.drawn(last["tinted"][0], lambda o, d: shown(self.on_quad(o, d, 2, 1.5), tinted))
        self.flat(last["added"][0], "quad flags 0", self.video)
        self.drawn(last["added"][1], lambda o, d: shown(self.on_quad(o, d, 2, 1.5), lambda u, v: (255, 0, 0, 0)))
        order = last["order"]
        self.assertEqual([layer.split()[0] for layer in order], ["projection", "quad", "projection"])
        self.drawn(order[2], lambda o, d: shown(self.on_quad(o, d, 0.5, 0.5), lambda u, v: self.video(u, 1 - v)))
        left, right = last["eyes"][0].split(" | ")
        self.assertEqual(self.colours(left), self.colours(last["sphere"][0].split(" | ")[0]))
        self.assertEqual(set(self.colours(right)), {self.NOTHING})

    def test_opengl_es(self):
        build_apps.APPS["glesxr"] = {"dir": "../xr/gles", "native": {"arm64-v8a": ["../xr/gles/main.cpp"]}, "define": "GLESXR",
                                     "flags": [f"-I{HEADERS}", "-lEGL", "-lGLESv3"]}
        test_container.OPTIONS.build, test_container.OPTIONS.work = OPTIONS.build, OPTIONS.work
        test_container.OPTIONS.display = "none"
        points = " ".join(f"{x},{y}" for x, y in self.POINTS)
        run = test_container.Run("glesxr", "wait 15000", env=environment(AXRB_NULLXR_HIDE="XR_KHR_composition_layer_cube", AXRB_NULLXR_PROBE=points), size=None, limit=20)
        self.assertNotIn("failed", run.results, run.results.get("failed"))
        self.assertEqual((run.results.get("requirements"), run.results.get("formats"), run.results.get("done")), (["3.0"], ["11"], ["true"]), run.log[-5000:])
        self.assertEqual(run.code, 0, run.log[-3000:])
        frames = [f for f in re.findall(r"nullxr: frame: 4 layers((?:\r?\nnullxr:   [^\r\n]*)*)", run.log)]
        sky, scene, quad, panel = [line.strip()[len("nullxr:"):].strip() for line in frames[-1].split("\n")[1:]]

        def box(o, d):  # face n has the bits of n + 1 as its colours
            m = max(abs(c) for c in d)
            face = (0 if d[0] > 0 else 1) if m == abs(d[0]) else (2 if d[1] > 0 else 3) if m == abs(d[1]) else (4 if d[2] > 0 else 5)
            return tuple(255 * (face + 1 >> bit & 1) for bit in range(3)) + (255,)
        self.drawn(sky, box)
        left, right = scene.split(" | ")
        self.flat(left, "projection flags 0  0,0 128x128", lambda u, v: self.GREEN if v < 0.5 else self.RED)
        self.flat(right, " 0,0 128x128", lambda u, v: self.BLUE if v < 0.5 else self.WHITE)
        self.flat(quad, "quad flags 0 0,0 64x32", lambda u, v: self.BLUE if u < 0.5 else self.YELLOW)
        self.flat(panel, "quad flags 0 0,0 32x32", lambda u, v: (255, 128, 0, 255))

    # --- VrApi -----------------------------------------------------------------------

    def vrapi(self, name, *flags):
        # The app declares VrApi's functions itself; the library to link is a stub without code.
        stub = OPTIONS.work / name / "libvrapi.so"
        stub.parent.mkdir(parents=True, exist_ok=True)
        source = (HERE / "vrapi" / "main.cpp").read_text(encoding="utf-8")
        names = sorted(set(re.findall(r"\b(vrapi_\w+)\(", source)))
        (stub.parent / "stub.c").write_text("".join(f"void {n}(void) {{}}\n" for n in names), encoding="utf-8")
        sdk = pathlib.Path(os.environ.get("ANDROID_HOME") or pathlib.Path(os.environ["LOCALAPPDATA"]) / "Android" / "Sdk")
        ndk = pathlib.Path(os.environ.get("ANDROID_NDK_HOME") or build_apps.newest(sdk / "ndk", "*"))
        build_apps.run([ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe", "--target=aarch64-linux-android29", "-shared", "-fPIC",
                        "-Wl,-soname,libvrapi.so", stub.parent / "stub.c", "-o", stub])
        types = (ROOT / "direct" / "src" / "hle" / "xr").as_posix()
        build_apps.APPS[name] = {"dir": "../xr/vrapi", "native": {"arm64-v8a": ["../xr/vrapi/main.cpp"]}, "define": name.upper(),
                                 "flags": [f"-I{types}", stub, *flags]}
        test_container.OPTIONS.build, test_container.OPTIONS.work = OPTIONS.build, OPTIONS.work
        test_container.OPTIONS.display = "none"
        points = " ".join(f"{x},{y}" for x, y in self.POINTS)
        env = environment(AXRB_NULLXR_HIDE="XR_KHR_composition_layer_cube,XR_KHR_composition_layer_equirect2", AXRB_NULLXR_PROBE=points, AXRB_NULLXR_HANDS="1")
        run = test_container.Run(name, "wait 20000", env=env, size=None, limit=30)
        self.assertNotIn("failed", run.results, (run.results.get("failed"), run.log[-3000:]))
        self.assertEqual((run.results.get("device"), run.results.get("devices"), run.results.get("done")), (["259"], ["2/0 1"], ["true"]), run.log[-5000:])
        self.assertEqual(run.code, 0, run.log[-3000:])
        last = {}
        for part in run.log.split("CASE ")[1:]:
            case, rest = re.match(r"(\w+)(.*)", part, re.S).groups()
            for frame in re.findall(r"nullxr: frame: \d+ layers((?:\r?\nnullxr:   [^\r\n]*)*)", rest):
                if frame:  # leaving ends a frame with nothing
                    last[case] = [line.strip()[len("nullxr:"):].strip() for line in frame.split("\n")[1:]]

        def rows(u, v):  # the image with its first row up
            return (self.RED if u < 0.5 else self.GREEN) if v < 0.5 else (self.BLUE if u < 0.5 else self.YELLOW)

        def shown(uv):
            if uv and min(abs(c - 0.5) for c in uv) < 0.01:
                return ...
            return rows(*uv) if uv else None
        for case in ("eyes", "again"):
            self.assertEqual(len(last[case]), 1, last)
            left, right = last[case][0].split(" | ")
            self.flat(left, "projection flags 0  0,0 64x64", lambda u, v: rows(u, 1 - v))
            self.flat(right, " 0,0 64x64", lambda u, v: rows(1 - u, v))
        scene, *panels = last["old"]
        self.flat(scene.split(" | ")[0], "projection flags 0", lambda u, v: rows(u, 1 - v))
        self.assertEqual(len(panels), 2, last["old"])
        for panel in panels:
            self.flat(panel, "quad flags 6 0,0 64x64", rows)
        self.assertEqual(len(last["cylinder"]), 1, last["cylinder"])
        self.flat(last["cylinder"][0], "cylinder flags 0 0,0 64x64", rows)
        self.drawn(last["sphere"][0], lambda o, d: shown(self.on_sphere(o, d)))
        self.drawn(last["video"][0], lambda o, d: shown(self.on_sphere(o, d)))
        self.assertEqual(len(last["loading"]), 1, last["loading"])
        self.assertTrue(last["loading"][0].startswith("quad flags 6 0,0 256x256"), last["loading"])
        self.assertEqual(len(last["screen"]), 2, last["screen"])
        for screen in last["screen"]:
            self.flat(screen, "quad flags 0 0,0 64x64", rows)
        return last

    def test_vrapi_with_opengl_es(self):
        last = self.vrapi("vrapigl", "-lEGL", "-lGLESv3")

        def box(o, d):  # face n has the bits of n + 1 as its colours
            m = max(abs(c) for c in d)
            face = (0 if d[0] > 0 else 1) if m == abs(d[0]) else (2 if d[1] > 0 else 3) if m == abs(d[1]) else (4 if d[2] > 0 else 5)
            return tuple(255 * (face + 1 >> bit & 1) for bit in range(3)) + (255,)
        self.drawn(last["cube"][0], box)

    def test_vrapi_with_vulkan(self):
        self.vrapi("vrapivk", "-lvulkan")

    def test_typing(self):
        build_apps.APPS["typing"] = {"dir": "../xr/typing", "native": {}, "flags": []}
        test_container.OPTIONS.build, test_container.OPTIONS.work = OPTIONS.build, OPTIONS.work
        test_container.OPTIONS.display = "none"
        script = "wait 500\ntype Hallo Weltx\nkey DEL\nkey ENTER\nwait 300\ntype a42\nkey ENTER\nwait 300\nanswer Allow\nwait 300\n"
        script += "answer ☑ a\nwait 300\nanswer ☐ c\nwait 300\nanswer OK\nwait 5000"
        run = test_container.Run("typing", script, env=environment(), size=None)
        self.assertEqual({name: values[0] for name, values in run.results.items()},
                         {"permission": "true", "text_shown": "true", "text": "6 1Hallo Welt", "text_hidden": "true",
                          "number_shown": "true", "number": "6 142", "number_hidden": "true",
                          "allowed": "-1 true", "ticked": "[false, false, true]", "dismissed": "true"}, run.log[-4000:])
        self.assertEqual(run.code, 0, run.log[-3000:])

    # --- mixed reality ------------------------------------------------------------------

    def mixed(self, fresh, **env):
        build_apps.APPS["mixed"] = {"dir": "../xr/mixed", "native": {"arm64-v8a": ["../xr/mixed/main.cpp"]}, "define": "MIXED",
                                    "flags": [f"-I{HEADERS}", "-lEGL", "-lGLESv3"]}
        test_container.OPTIONS.build, test_container.OPTIONS.work = OPTIONS.build, OPTIONS.work
        test_container.OPTIONS.display = "none"
        run = test_container.Run("mixed", "wait 15000", env=environment(AXRB_NULLXR_PROBE="0.5,0.5", **env), size=None, limit=20, fresh=fresh)
        self.assertNotIn("failed", run.results, (run.results.get("failed"), run.log[-3000:]))
        self.assertEqual((run.results.get("supported"), run.results.get("done")), (["3 1"], ["true"]), run.log[-5000:])
        self.assertEqual(run.code, 0, run.log[-3000:])
        frames = {}
        for part in run.log.split("RESULT case=")[1:]:
            name, rest = re.match(r"(\w+)(.*)", part, re.S).groups()
            for frame in re.findall(r"nullxr: frame: \d+ layers((?:\r?\nnullxr:   [^\r\n]*)*)", rest):
                frames[name] = [line.strip()[len("nullxr:"):].strip() for line in frame.split("\n")[1:]]
        return run.results, frames

    def test_mixed_reality(self):
        quad = "quad flags 2 0,0 64x64 00ff00ff"
        first, frames = self.mixed(True, AXRB_XR_PASSTHROUGH_COLOR="ff00ff")
        self.assertEqual(frames["paused"], [quad])
        behind = " 0,0 16x16 ff00ffff"
        self.assertEqual(frames["running"], [f"projection flags 2  {behind[1:]} | {behind}", quad])
        self.assertEqual(frames["layer_paused"], [quad])
        self.assertNotIn("known", first)
        head, made = [float(v) for v in first["head"][0].split()], first["made"][0].split()
        self.assertEqual([float(v) for v in made[1:]], [head[0], head[1], round(head[2] - 1, 2)])
        # nullxr's play area is 3 x 3 m.
        self.assertEqual(first["part"], ["FLOOR 3.0x3.0 at 0.0 0.0 0.0", "CEILING 3.0x3.0 at 0.0 2.6 0.0", "WALL_FACE 3.0x2.6 at 0.0 1.3 -1.5",
                                         "WALL_FACE 3.0x2.6 at 1.5 1.3 0.0", "WALL_FACE 3.0x2.6 at 0.0 1.3 1.5", "WALL_FACE 3.0x2.6 at -1.5 1.3 0.0",
                                         "GLOBAL_MESH 24 36"])
        # Another run, on a runtime that shows the surroundings itself.
        second, frames = self.mixed(False, AXRB_NULLXR_SEE_THROUGH="1", AXRB_XR_ROOM="4x5x3")
        self.assertEqual((frames["paused"], frames["running"], frames["layer_paused"]), ([quad], [quad, "blend mode 3"], [quad]))
        self.assertEqual(second["known"], first["made"])
        self.assertEqual(second["part"][0], "FLOOR 4.0x5.0 at 0.0 0.0 0.0")

    def test_layers_of_a_capable_runtime(self):
        cases = self.layers("layers-capable", "")
        self.flat(cases["sphere"][-1][0], "equirect2 flags 0 0,0 320x240", self.video)
        self.assertEqual(cases["cube"][-1][0].split()[0], "type")


def main():
    parser = argparse.ArgumentParser(add_help=False)
    for name in ("build", "nullxr", "work"):
        parser.add_argument(f"--{name}", type=pathlib.Path)
    given, rest = parser.parse_known_args()
    for name, value in vars(given).items():
        if value is not None:
            setattr(OPTIONS, name, value.resolve())
    unittest.main(argv=[sys.argv[0], *rest])


if __name__ == "__main__":
    main()
