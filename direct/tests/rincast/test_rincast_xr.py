"""An app's frames on their way to RinCast: test apps of direct/tests/xr on the
HLE runtime with AXRB_XR_BACKEND=rincast, against the fake server.

usage: test_rincast_xr.py [--build DIR] [--work DIR] [--apps DIR] [-k NAME]...

Needs a built runtime and framework, with the tests (axrb-rincast-fake-server),
and an NDK or, with --apps, the APKs of a run elsewhere (its --work's apps).
What the server is given is read from AXRB_RINCAST_PROBE's lines.
"""

import argparse
import math
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE.parent / "xr"), str(HERE.parent / "container"), str(ROOT / "direct" / "framework")]
import build_apps  # noqa: E402
import test_container  # noqa: E402
import test_xr  # noqa: E402

OPTIONS = argparse.Namespace(build=ROOT / "build" / "direct", work=ROOT / "build" / "rincast-tests", apps=None)
# The geometry of test_xr.py: the fake server's still headset is nullxr's. Not
# the class itself, whose tests would run with these.
SEEN = argparse.Namespace(**{name: getattr(test_xr.MetaLibraries, name) for name in (
    "POINTS", "RED", "GREEN", "BLUE", "WHITE", "YELLOW", "video", "rays", "on_quad", "on_sphere", "on_cylinder")})
BLACK = (0, 0, 0)
RED, GREEN, BLUE, WHITE, YELLOW = (c[:3] for c in (SEEN.RED, SEEN.GREEN, SEEN.BLUE, SEEN.WHITE, SEEN.YELLOW))


def server_program():
    if not build_apps.WINDOWS:
        return OPTIONS.build / "bin" / "axrb-rincast-fake-server"
    return test_container.built(OPTIONS.build / "tests" / "rincast", "axrb-rincast-fake-server.exe")


def video(u, v):
    return SEEN.video(u, v)[:3]


def srgb(linear):
    return round(255 * (12.92 * linear if linear <= 0.0031308 else 1.055 * linear ** (1 / 2.4) - 0.055))


class RinCast(unittest.TestCase):
    def session(self, app, script, points, *server, limit=30, label=None, **env):
        """Runs an app; returns the run and what the server said."""
        test_container.OPTIONS.build, test_container.OPTIONS.work, test_container.OPTIONS.apps = OPTIONS.build, OPTIONS.work, OPTIONS.apps
        test_container.OPTIONS.display = "none"
        test_container.convert(app)  # not in the time the server waits
        with tempfile.TemporaryDirectory(prefix="axrb-rc-") as short:  # a socket's path has room for 100 characters
            path = pathlib.Path(short) / "s"
            fake = subprocess.Popen([str(server_program()), "--socket", str(path), "--shm", str(path) + ".shm", "--still", "--eye", "512x512",
                                     "--until-bye", "--seconds", str(limit + 40), *server], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            try:
                environment = {k: v for k, v in os.environ.items() if not k.startswith(("AXRB_", "XR_"))}
                environment.update({"AXRB_XR_BACKEND": "rincast", "AXRB_XR_GAMEPLAY_WINDOW": "0", "RINCAST_BRIDGE_SOCKET": str(path),
                                    "AXRB_RINCAST_PROBE": " ".join(f"{x},{y}" for x, y in points)}, **env)
                run = test_container.Run(app, script, label=label, env=environment, size=None, limit=limit)
                said = fake.communicate(timeout=20)[0].decode("utf-8", "replace")
            finally:
                if fake.poll() is None:
                    fake.kill()
                    said = fake.communicate()[0].decode("utf-8", "replace")
        self.assertNotIn("failed", run.results, (run.results.get("failed"), run.log[-3000:]))
        self.assertEqual((run.results.get("done"), run.code), (["true"], 0), run.log[-5000:])
        self.assertEqual(fake.returncode, 0, said[-3000:])  # no violation of the protocol
        self.assertRegex(said, r"done: 1 hellos, .* 1 byes, 0 lost, 0 errors, 0 problems")
        return run, said

    @staticmethod
    def probes(text):
        """The colours of both eyes, for each line of the probe."""
        return [[[tuple(bytes.fromhex(c)) for c in eye.split()] for eye in line.split(" right ")]
                for line in re.findall(r"probe \S+ format \d+: left ([0-9a-f ]+ right [0-9a-f ]+)", text)]

    def test_layers(self):
        flags = [f"-I{test_xr.HEADERS}", "-lvulkan", "-llog", "-ldl"]
        build_apps.APPS["layers"] = {"dir": "../xr/layers", "native": {"arm64-v8a": ["../xr/layers/native.cpp"]}, "lib": "layerstest", "flags": flags}
        run, _ = self.session("layers", "wait 25000", SEEN.POINTS)
        self.assertEqual(run.results.get("video"), ["played" if build_apps.WINDOWS else "drawn"])
        # The probe speaks when the colours change: those a case ends with.
        cases, now = {}, None
        for part in run.log.split("CASE ")[1:]:
            now = (self.probes(part) or [now])[-1]
            cases[re.match(r"\w+", part)[0]] = now

        def shown(uv, colour=video):
            if uv and min(abs(c - 0.5) for c in uv) < 0.01:
                return ...  # where two of the clip's colours meet
            return colour(*uv) if uv else None

        def box(o, d):  # turned to the right by 45 degrees
            c = math.sqrt(0.5)
            x, y, z = c * d[0] + c * d[2], d[1], -c * d[0] + c * d[2]
            m = max(abs(x), abs(y), abs(z))
            if m == abs(x):
                return RED if x > 0 else GREEN
            if m == abs(y):
                return BLUE if y > 0 else YELLOW
            return (255, 0, 255) if z > 0 else (0, 255, 255)

        def tinted(u, v):
            r, g, b = (c / 255 for c in video(u, v))
            return srgb(r / 4), srgb(g / 2), srgb(b / 2)

        def quad(o, d, colour=video):
            return shown(SEEN.on_quad(o, d, 2, 1.5), colour)
        expected = {
            "empty": lambda o, d: None,
            "video": quad,
            "canvas": lambda o, d: quad(o, d, lambda u, v: BLUE if u >= 0.5 else BLACK),
            "part": lambda o, d: shown(SEEN.on_quad(o, d, 2, 1.5), lambda u, v: video(0.5 + u / 2, v)),
            "sphere": lambda o, d: shown(SEEN.on_sphere(o, d)),
            "turned": lambda o, d: shown(SEEN.on_sphere(o, d, yaw=180)),
            "half": lambda o, d: shown(SEEN.on_sphere(o, d, yaw=90, horizontal=math.pi)),
            "dome": lambda o, d: shown(SEEN.on_sphere(o, d, radius=2, centre=1)),
            "old": lambda o, d: shown(SEEN.on_sphere(o, d, horizontal=math.pi)),
            "cube": box,
            "cylinder": lambda o, d: shown(SEEN.on_cylinder(o, d)),
            "flipped": lambda o, d: shown(SEEN.on_cylinder(o, d), lambda u, v: video(u, 1 - v)),
            "tinted": lambda o, d: quad(o, d, tinted),
            "added": lambda o, d: quad(o, d, lambda u, v: (255, *video(u, v)[1:])),
            "order": lambda o, d: shown(SEEN.on_quad(o, d, 0.5, 0.5), lambda u, v: video(u, 1 - v)) or quad(o, d) or shown(SEEN.on_sphere(o, d)),
            "eyes": lambda o, d: shown(SEEN.on_sphere(o, d)) if o[0] < 0 else None,
        }
        self.assertEqual(set(cases), set(expected))
        for name, colour in expected.items():
            for eye in range(2):
                want = [colour(o, d) or BLACK for o, d in SEEN.rays(eye)]
                for point, g, w in zip(SEEN.POINTS, cases[name][eye], want, strict=True):
                    if w is not ...:
                        self.assertLess(max(abs(a - b) for a, b in zip(g, w)), 10, f"{name}: eye {eye} at {point}: {g}, expected {w}")

    @unittest.skipIf(sys.platform.startswith("linux"), "ANGLE's images are shared with Direct3D or Metal only")
    def test_opengl_es(self):
        build_apps.APPS["glesxr"] = {"dir": "../xr/gles", "native": {"arm64-v8a": ["../xr/gles/main.cpp"]}, "define": "GLESXR",
                                     "flags": [f"-I{test_xr.HEADERS}", "-lEGL", "-lGLESv3"]}
        # A cube, over it both eyes' pictures, and in the middle of those a quad and a panel.
        run, _ = self.session("glesxr", "wait 15000", [(0.35, 0.2), (0.9, 0.8), (0.5, 0.45)], limit=20)
        self.assertEqual(run.results.get("requirements"), ["3.0"], run.log[-5000:])
        left, right = self.probes(run.log)[-1]
        self.assertEqual((left, right), ([GREEN, RED, (255, 128, 0)], [BLUE, WHITE, (255, 128, 0)]))

    def test_without_a_server(self):
        """A game is told after a moment that there is no headset, and goes on."""
        build_apps.APPS["layers"] = {"dir": "../xr/layers", "native": {"arm64-v8a": ["../xr/layers/native.cpp"]}, "lib": "layerstest",
                                     "flags": [f"-I{test_xr.HEADERS}", "-lvulkan", "-llog", "-ldl"]}
        test_container.OPTIONS.build, test_container.OPTIONS.work, test_container.OPTIONS.apps = OPTIONS.build, OPTIONS.work, OPTIONS.apps
        test_container.OPTIONS.display = "none"
        env = {k: v for k, v in os.environ.items() if not k.startswith(("AXRB_", "XR_"))}
        env.update({"AXRB_XR_BACKEND": "rincast", "AXRB_XR_GAMEPLAY_WINDOW": "0", "RINCAST_BRIDGE_SOCKET": str(OPTIONS.work / "nobody"), "AXRB_RINCAST_WAIT": "1"})
        run = test_container.Run("layers", "wait 3000", label="layers-alone", env=env, size=None, limit=10)
        self.assertIn("RinCast is not there", run.log, run.log[-3000:])
        self.assertTrue(any("xrGetSystem" in f and "= -35 " in f for f in run.results.get("failed", [])), run.results)
        # It goes on without a system: every later call is refused, none of them
        # crashes the runtime (xrCreateVulkanDeviceKHR with no physical device did).
        self.assertNotIn("E/crash", run.log, run.log[-3000:])
        self.assertEqual(run.code, 0, run.log[-3000:])


def main():
    parser = argparse.ArgumentParser(add_help=False)
    for name in ("build", "work", "apps"):
        parser.add_argument(f"--{name}", type=pathlib.Path)
    given, rest = parser.parse_known_args()
    for name, value in vars(given).items():
        if value is not None:
            setattr(OPTIONS, name, value.resolve())
    unittest.main(argv=[sys.argv[0], *rest])


if __name__ == "__main__":
    main()
