"""Tests of run_game.py, compare.py and bench.sh; no game is run.

usage: python -m unittest discover -s direct/tools/hle/tests -v
"""
import contextlib
import io
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import compare  # noqa: E402
import run_game  # noqa: E402

LINE = ("  118.019 13452 I/xr: 140.3 fps (702 frames in 5.0 s); CPU ms/frame: process 17.74, guest threads 17.70; "
        "RenderThread 1 5.28 (9117 calls), main 5.12 (8303 calls), Foregro-rker #1 2.18 (286 calls), "
        "Foregro-rker #0 1.89 (289 calls), Backgro-rker #2 1.51 (279 calls)")


def windows(count, fps=200.0, main=3.5, main_calls=986.0, render_calls=970.0, seconds=5.0):
    return [{"at": None, "fps": fps + (i % 3) * 0.5, "frames": 1000, "seconds": seconds, "process": 10.0 * 200 / fps,
             "guest": 9.9 * 200 / fps, "main": main + (i % 3) * 0.01, "main_name": "UnityMain", "main_calls": main_calls,
             "render_calls": render_calls, "threads": {"UnityMain": main}, "calls": {"UnityMain": main_calls}}
            for i in range(count)]


NULLXR_LOG = ("nullxr: instance for Oculus VR Plugin (Unknown Engine)\n"
              "nullxr: unsupported command xrLocateSpaces\n"
              "nullxr: swapchain format 43 2064x2208 x3 samples 1 layers 2\n"
              "W/other: nullxr: swapchain format 1 1x1 x1 samples 1 layers 1\n"
              "nullxr: swapchain format 97 516x552 x3 samples 1 layers 2\r\n"
              "nullxr: swapchain format 129 516x552 x3 samples 1 layers 2\n"
              "nullxr: vkCreateImage(format 43, 9x9, usage 0) = -11\n"
              "nullxr: swapchain format 43 2064x2208 x3 samples 1 layers 2\n")
EYES = compare.parse_swapchains(NULLXR_LOG)


def chain(width=2064, height=2208, format=43, images=3, samples=1, layers=2):
    return {"format": format, "width": width, "height": height, "images": images, "samples": samples, "layers": layers}


def side(count=12, hz=20000.0, sha="a", swapchains=EYES, **kw):
    return {"summary": {"label": "x", "ok": True, "failures": [], "hz": hz, "seconds": 80, "env": {}, "inherited_env": {},
                        "exe": {"sha256": sha}}, "windows": windows(count, **kw), "skip": 2, "run": "x",
            **({} if swapchains is None else {"swapchains": swapchains})}


class Parse(unittest.TestCase):
    def test_pinball_main_thread_is_main(self):
        game = run_game.GAMES["pinball"]
        w = run_game.parse(LINE, game["main"], game["render"])[0]
        self.assertEqual((w["fps"], w["frames"], w["seconds"], w["process"], w["guest"], w["at"]), (140.3, 702, 5.0, 17.74, 17.70, 118.019))
        self.assertEqual((w["main_name"], w["main"], w["main_calls"], w["render_calls"]), ("main", 5.12, 8303.0, 9117.0))
        self.assertEqual(w["threads"]["Foregro-rker #1"], 2.18)
        self.assertEqual(len(w["threads"]), 5)

    def test_game_thread_preferred_and_old_string_argument(self):
        line = LINE.replace("Foregro-rker #1", "GameThread")
        self.assertEqual(run_game.parse(line, run_game.GAMES["pinball"]["main"])[0]["main"], 2.18)
        self.assertEqual(run_game.parse(LINE, "main")[0]["main"], 5.12)
        self.assertIsNone(run_game.parse(LINE, "UnityMain")[0]["main"])

    def test_duplicate_names_keep_every_thread_and_the_busiest_is_main(self):
        line = "I/xr: 100.0 fps (500 frames in 5.0 s); CPU ms/frame: process 9.00, guest threads 9.00; main 5.00 (80 calls), main 0.20 (3 calls), w 0.10 (0 calls)"
        w = run_game.parse(line, ("GameThread", "main"))[0]
        self.assertEqual(w["threads"], {"main": 5.0, "main#2": 0.2, "w": 0.1})
        self.assertEqual((w["main"], w["main_calls"]), (5.0, 80.0))

    def test_no_threads_and_other_lines(self):
        text = "junk\nI/xr: 90.0 fps (450 frames in 5.0 s); CPU ms/frame: process 1.00, guest threads 1.00; \nI/xr: session"
        w = run_game.parse(text, "UnityMain")
        self.assertEqual(len(w), 1)
        self.assertEqual(w[0]["threads"], {})

    def test_robust(self):
        r = run_game.robust([1, 2, 3, 4, 100, None])
        self.assertEqual((r["n"], r["median"], r["mad"], r["min"], r["max"]), (5, 3, 1, 1, 100))
        self.assertIsNone(run_game.robust([]))


class Measure(unittest.TestCase):
    def test_zero_measured_windows_is_a_failure(self):
        fields, failures, _ = run_game.measure(windows(2), 2, 3)
        self.assertEqual(fields["measured"], 0)
        self.assertTrue(failures)
        self.assertNotIn("fps", fields)
        self.assertTrue(run_game.measure(windows(4), 2, 3)[1])
        self.assertEqual(run_game.measure([], 2, 3)[1], ["no XR frames"])

    def test_valid(self):
        fields, failures, warnings = run_game.measure(windows(8), 2, 3, hz=20000)
        self.assertEqual((failures, warnings), ([], []))
        self.assertEqual((fields["windows"], fields["measured"], fields["main_thread"], fields["main_windows"]), (8, 6, "UnityMain", 6))
        self.assertEqual(fields["calls_per_frame"], {"main": 986.0, "render": 970.0})
        self.assertEqual(fields["stats"]["fps"]["n"], 6)

    def test_warnings(self):
        w = windows(8)
        w[5]["seconds"] = 21.0
        w[6]["main"] = None
        warnings = " ".join(run_game.measure(w, 2, 3, hz=200)[2])
        for text in ("stall", "5 of 6", "capped"):
            self.assertIn(text, warnings)


class Exceptions(unittest.TestCase):
    NULL = b"E/Unity(4243): NullReferenceException: Object reference not set to an instance of an object.\n"

    def feed(self, text):
        found = run_game.GuestExceptions()
        for line in text.splitlines(keepends=True):
            found.feed(line)
        return found.finish()

    def test_counted_by_type_and_first_frame(self):
        found = self.feed((self.NULL + b"  at A.Tick () [0x00000] in <00>:0 \n  at B.Run () [0x00000] in <00>:0 \n\n") * 3
                          + self.NULL + b"\n" + self.NULL  # no stack, then one cut off by the end of the log
                          + b"   12.500  4321 E/AndroidRuntime: java.lang.IllegalStateException: no\r\n\tat com.game.Main.run(Main.java:7)\r\n")
        self.assertEqual(found.total, 6)
        self.assertEqual(found.top(), [{"count": 3, "type": "NullReferenceException", "at": "A.Tick ()", "line": 1},
                                       {"count": 2, "type": "NullReferenceException", "at": "", "line": 13},
                                       {"count": 1, "type": "java.lang.IllegalStateException",
                                        "at": "com.game.Main.run(Main.java:7)", "line": 16}])
        self.assertIsNone(found.failure())
        self.assertIn("3 x NullReferenceException at A.Tick () (first at direct.log line 1)", found.failure(3))
        self.assertIsNone(self.feed(b"").summary())

    def test_other_lines_are_not_exceptions(self):
        found = self.feed(b"    0.148 19620 W/loader: libUnreal.so: 146 import(s) not provided: glGetError\n"
                          b"E/Unity(4243): [OculusAchievementProvider] Oculus.Platform.Models.Error\n"
                          b"E/Unity(4243): AfterOneFrame requester threw an exception: System.NullReferenceException: Object\n"
                          b"  at Manta.Conversation.ChoiceManager () [0x00000] in <00>:0 \n"
                          b"E/Unity(4243): Error: HapticClipPlayer could not load\n"
                          b"W/Unity(4243): NullReferenceException: only a warning\n"
                          b"    8.727 41352 I/jni: NullReferenceException: told, not thrown\n"
                          + LINE.encode() + b"\n")
        self.assertEqual(found.total, 0)

    def test_many_exceptions_from_many_places_are_not_a_loop(self):
        text = b"".join(self.NULL + b"  at Loader.Asset%d.Load () [0x00000] in <00>:0 \n\n" % (i % 700) for i in range(5000))
        found = self.feed(text)
        summary = found.summary()
        self.assertEqual((found.total, summary["sites"], summary["other"]), (5000, run_game.EXCEPTION_SITES, 1316))
        self.assertIsNone(found.failure())  # the places past the bound are not taken for one place
        loop = (self.NULL + b"  at A.Tick () [0x00000] in <00>:0 \n\n") * 1000
        self.assertIn("6000 exceptions logged, 1 places 1000 times or more: 1000 x", self.feed(loop + text).failure())

    def test_invalid_camera_with_frames(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = pathlib.Path(tmp) / "direct.log"
            follower = run_game.LogFollower(log)
            bad = b"E/Unity: Infinity or NaN in TrackedHeadset/Camera/MainAudioListener\n"
            log.write_bytes(bad.replace(b"TrackedHeadset", b"Other") * 120 + bad * 99 + bad[:8])
            follower.poll()
            self.assertIsNone(follower.camera_failure())
            with log.open("ab") as out:
                out.write(bad[8:] + LINE.encode() + b"\n")
            self.assertTrue(follower.poll())
            self.assertIn("100 times", follower.camera_failure())

    def test_follower_counts_across_reads(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = pathlib.Path(tmp) / "direct.log"
            follower = run_game.LogFollower(log)
            block = self.NULL + b"  at A.Tick () [0x00000] in <00>:0 \n\n"
            with open(log, "wb") as f:
                for part in (block * 2 + self.NULL[:20], self.NULL[20:], b"  at A.Tick () [0x0", b"0000] in <00>:0 \n" + LINE.encode() + b"\n"):
                    f.write(part)
                    f.flush()
                    follower.poll()
            self.assertEqual((follower.windows, follower.exceptions.total), (1, 3))
            self.assertEqual(run_game.scan_exceptions(log).top(), follower.exceptions.top())


class Paths(unittest.TestCase):
    def test_labels_cannot_leave_the_runs_directory(self):
        for label in ("../x", "..", "a/b", "a\\b", "C:\\Windows", "/tmp/x", "", ".hidden", "x.", "a b", "x" * 81, "..\\..\\data\\manta"):
            with self.assertRaises(run_game.Invalid, msg=label):
                run_game.run_directory("northstar", label)
            with self.assertRaises(run_game.Invalid, msg=label):
                compare.compare_directory("northstar", label)
        for label in ("run", "ab-opt3", "final1000", "st1", "a.b_c+d=e"):
            self.assertEqual(run_game.run_directory("manta", label), (run_game.WORK / "runs" / f"manta-{label}").resolve())

    def test_cleaning_removes_only_run_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = pathlib.Path(tmp) / "run"
            run.mkdir()
            for name in ("direct.log", "summary.json", "profile.txt", "profile.txt.jit", "notes.md", "keep.bin"):
                (run / name).write_text("x")
            (run / "sub").mkdir()
            run_game.clean_run_directory(run)
            self.assertEqual(sorted(p.name for p in run.iterdir()), ["keep.bin", "notes.md", "sub"])

    def test_relative_exe_becomes_absolute(self):
        with tempfile.TemporaryDirectory() as tmp:
            (pathlib.Path(tmp) / "sub").mkdir()
            (pathlib.Path(tmp) / "sub" / "a.exe").write_text("x")
            before = os.getcwd()
            os.chdir(tmp)
            try:
                exe = run_game.resolve_exe("sub/a.exe")
                self.assertTrue(exe.is_absolute())
                self.assertEqual(exe, (pathlib.Path(tmp) / "sub" / "a.exe").resolve())
                with self.assertRaises(run_game.Invalid):
                    run_game.resolve_exe("sub/missing.exe")
            finally:
                os.chdir(before)

    def test_fresh_copy_stays_inside(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            (tmp / "cmp").mkdir()
            (tmp / "victim").mkdir()
            (tmp / "victim" / "f").write_text("x")
            with self.assertRaises(run_game.Invalid):
                compare.fresh_copy(tmp / "none", tmp / "victim", tmp / "cmp")
            self.assertTrue((tmp / "victim" / "f").exists())
            (tmp / "src").mkdir()
            (tmp / "src" / "save").write_text("1")
            (tmp / "cmp" / "data").mkdir()
            (tmp / "cmp" / "data" / "stale").write_text("1")
            compare.fresh_copy(tmp / "src", tmp / "cmp" / "data", tmp / "cmp")
            self.assertEqual([p.name for p in (tmp / "cmp" / "data").iterdir()], ["save"])

    def test_clean_environment(self):
        env = run_game.clean_environment({"PATH": "p", "AXRB_JDK": "j", "AXRB_DIRECT_FAST_FP": "1", "XR_RUNTIME_JSON": "x", "axrb_xr_freerun": "9"})
        self.assertEqual(env, {"PATH": "p", "AXRB_JDK": "j"})


class Execute(unittest.TestCase):
    """run_game.execute with fake_game.py in place of the runtime."""

    def setUp(self):
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="axrb-hle-test-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        (self.tmp / "base.apk").write_text("apk")
        (self.tmp / "axrb-direct.exe").write_text("exe")
        (self.tmp / "nullxr.json").write_text("{}")
        games = {"northstar": dict(run_game.GAMES["northstar"], apk=self.tmp / "base.apk"),
                 "pinball": dict(run_game.GAMES["pinball"], apk=self.tmp / "base.apk", obb=self.tmp)}
        for patch in (mock.patch.object(run_game, "WORK", self.tmp / "hle"), mock.patch.object(run_game, "GAMES", games),
                      mock.patch.object(run_game, "NULLXR", self.tmp / "nullxr.json"),
                      mock.patch.object(run_game, "find_jdk", lambda: self.tmp / "jdk"),
                      mock.patch.object(run_game, "app_jar", lambda game, jdk: self.tmp / "app.jar")):
            patch.start()
            self.addCleanup(patch.stop)

    def run_fake(self, mode, *options, game="northstar", seconds=3, env=()):
        argv = [game, "--label", mode, "--seconds", str(seconds), "--skip", "1", "--stall-seconds", "1.5",
                "--exe", str(self.tmp / "axrb-direct.exe"), "--env", f"FAKE_MODE={mode}", *[f"--env={e}" for e in env], *options]
        return run_game.execute(run_game.build_parser().parse_args(argv), launch_prefix=[sys.executable, HERE / "fake_game.py"])

    def test_valid_run(self):
        summary = self.run_fake("ok", "--hz", "20000")
        self.assertTrue(summary["ok"], summary["failures"])
        self.assertIsNone(summary["exit"])
        self.assertGreaterEqual(summary["measured"], 5)
        self.assertEqual((summary["fps"], summary["main_ms"], summary["process_ms"], summary["guest_ms"]), (200.0, 3.5, 10.0, 9.9))
        self.assertEqual(summary["threads"]["UnityMain"], 3.5)
        self.assertEqual((summary["hz"], summary["seconds"], summary["env"]), (20000.0, 3, {"FAKE_MODE": "ok"}))
        self.assertEqual(len(summary["exe"]["sha256"]), 64)
        run = pathlib.Path(summary["run"])
        self.assertEqual(run, (self.tmp / "hle" / "runs" / "northstar-ok").resolve())
        self.assertEqual(json.loads((run / "summary.json").read_text()), json.loads(json.dumps(summary)))
        self.assertIn("--hle-apk", (run / "command.txt").read_text())
        for key in ("game", "label", "exit", "windows", "fps", "main_ms", "process_ms", "guest_ms", "threads"):  # as before
            self.assertIn(key, run_game.brief(summary))

    def test_exit_after_frames_is_a_failure(self):
        for mode, code in (("exit", 0), ("crash", 3)):
            summary = self.run_fake(mode, seconds=20)
            self.assertFalse(summary["ok"])
            self.assertEqual(summary["exit"], code)
            self.assertEqual(summary["windows"], 6)
            self.assertIn(f"exited with code {code}", summary["failures"][0])
            self.assertLess(summary["elapsed"], 10)

    def test_hang_after_frames_is_a_failure(self):
        summary = self.run_fake("hang", seconds=4)
        self.assertFalse(summary["ok"])
        self.assertEqual(summary["windows"], 6)
        self.assertTrue(any("hung" in f for f in summary["failures"]), summary["failures"])

    def test_no_frames_is_a_failure(self):
        summary = self.run_fake("none", seconds=2)
        self.assertEqual((summary["ok"], summary["windows"], summary["failures"]), (False, 0, ["no XR frames"]))

    def test_exception_loop_is_a_failure_although_frames_continue(self):
        summary = self.run_fake("throwing", "--hz", "20000")
        self.assertFalse(summary["ok"])
        self.assertIsNone(summary["exit"])
        self.assertGreaterEqual(summary["measured"], 5)
        self.assertEqual(len(summary["failures"]), 1, summary["failures"])
        failure = summary["failures"][0]
        self.assertIn("guest exception loop: 3600 exceptions logged, 2 places 1000 times or more", failure)
        self.assertIn("1800 x NullReferenceException at Game.Actors.UpdateTick () (first at direct.log line 3)", failure)
        self.assertLess(len(failure), 400)
        self.assertEqual(summary["guest_exceptions"]["total"], 3600)
        self.assertEqual(summary["guest_exceptions"]["top"][1],
                         {"count": 1800, "type": "NullReferenceException", "at": "Game.Fades.UpdateTick ()", "line": 6})
        self.assertIn("guest exception loop", run_game.brief(summary)["failures"][0])

    def test_isolated_exceptions_are_not_a_failure(self):
        summary = self.run_fake("noisy", "--hz", "20000")
        self.assertTrue(summary["ok"], summary["failures"])
        self.assertEqual(summary["guest_exceptions"],
                         {"total": 1, "sites": 1, "top": [{"count": 1, "type": "FormatException",
                                                           "at": "Game.Clip.Load (System.String json)", "line": 6}]})
        self.assertNotIn("guest_exceptions", self.run_fake("ok", "--hz", "20000"))

    def test_too_few_measured_windows(self):
        summary = self.run_fake("ok", "--min-windows", "500", seconds=2)
        self.assertFalse(summary["ok"])
        self.assertIn("need 500", summary["failures"][0])

    def test_pinball_main_and_obb(self):
        summary = self.run_fake("ok", game="pinball", env=["FAKE_MAIN=main"])
        self.assertTrue(summary["ok"], summary["failures"])
        self.assertEqual((summary["main_thread"], summary["main_ms"]), ("main", 3.5))
        self.assertIn("--hle-obb", (pathlib.Path(summary["run"]) / "command.txt").read_text())

    def test_relative_exe_runs_from_the_run_directory(self):
        before = os.getcwd()
        os.chdir(self.tmp)
        try:
            summary = self.run_fake("ok", "--exe", "axrb-direct.exe", seconds=2)
        finally:
            os.chdir(before)
        self.assertEqual(summary["exe"]["path"], str((self.tmp / "axrb-direct.exe").resolve()))
        self.assertTrue(summary["windows"])

    def test_rerun_cleans_and_missing_files_fail_before_cleaning(self):
        first = self.run_fake("ok", seconds=2)
        run = pathlib.Path(first["run"])
        (run / "notes.md").write_text("mine")
        with self.assertRaises(run_game.Invalid):
            self.run_fake("ok", "--exe", str(self.tmp / "missing.exe"))
        self.assertTrue((run / "summary.json").exists())
        second = self.run_fake("none", "--label", "ok", seconds=2)
        self.assertEqual(second["windows"], 0)  # not the first run's log
        self.assertTrue((run / "notes.md").exists())

    def test_bad_arguments(self):
        for options in (["--label", "../../escape"], ["--env", "NOVALUE"], ["--seconds", "0"], ["--hz", "0"], ["--skip", "-1"]):
            with self.assertRaises(run_game.Invalid, msg=options):
                self.run_fake("ok", *options)
        self.assertFalse((self.tmp / "escape").exists())

    def test_main_exit_codes_and_last_line(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            code = run_game.main(["northstar", "--label", "..\\x", "--seconds", "1"])
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(out.getvalue().splitlines()[-1])["ok"], False)

    def test_compare_runs_pairs_in_abba_order(self):
        (self.tmp / "hle" / "data" / "northstar").mkdir(parents=True)
        (self.tmp / "hle" / "data" / "northstar" / "save").write_text("1")
        order = []

        def execute(options):
            self.assertEqual(pathlib.Path(options.data, "save").read_text(), "1")
            pathlib.Path(options.data, "save").write_text("changed")
            order.append((options.label, options.env, options.hz, options.seconds, options.clean_env))
            summary = run_game.execute(options, launch_prefix=[sys.executable, HERE / "fake_game.py"])
            if notes.get(options.label):  # what the null OpenXR runtime would have written
                with open(pathlib.Path(summary["run"], "err.txt"), "a") as err:
                    err.write(notes[options.label])
            return summary

        notes = {label: NULLXR_LOG for label in ("t-r1a", "t-r1b", "t-r2a", "t-r2b")}

        args = compare.build_parser().parse_args(["northstar", "--label", "t", "--rounds", "2", "--seconds", "2", "--b-env", "X=1",
                                                  "--a-exe", str(self.tmp / "axrb-direct.exe")])
        args.b_exe, args.skip = args.a_exe, 1
        directory = compare.compare_directory("northstar", "t")
        directory.mkdir(parents=True)
        sides = compare.run_pairs(args, directory, execute)
        self.assertEqual([o[0] for o in order], ["t-r1a", "t-r1b", "t-r2b", "t-r2a"])
        log = "AXRB_NULLXR_LOG=1"  # the same on both sides
        self.assertEqual([o[1] for o in order], [[log], [log, "X=1"], [log, "X=1"], [log]])
        self.assertEqual({o[2:] for o in order}, {(20000.0, 2, True)})
        self.assertEqual((self.tmp / "hle" / "data" / "northstar" / "save").read_text(), "1")
        self.assertEqual({json.dumps(run["swapchains"]) for s in "ab" for run in sides[s]}, {json.dumps(EYES)})
        result = compare.analyse(sides, 0.1, 3, require_images=True)
        self.assertTrue(result["valid"], result["failures"])
        self.assertEqual(result["metrics"]["fps"]["verdict"], "no clear difference")
        self.assertEqual([(e["round"], e["same"]) for e in result["xr_images"]], [(1, True), (2, True)])
        # One run fell back to another eye image size, one wrote no notes.
        notes["t-r2b"] = NULLXR_LOG.replace("2064x2208", "1440x1584")
        notes["t-r1a"] = ""
        order.clear()
        failures = " ".join(compare.analyse(compare.run_pairs(args, directory, execute), 0.1, 3, require_images=True)["failures"])
        self.assertIn("round 2: XR images differ", failures)
        self.assertIn("round 1 A: no notes", failures)

    def test_a_setting_of_both_sides_can_turn_the_notes_off(self):
        seen = []

        def execute(options):
            seen.append(options.env)
            return run_game.execute(options, launch_prefix=[sys.executable, HERE / "fake_game.py"])

        args = compare.build_parser().parse_args(["northstar", "--label", "off", "--rounds", "1", "--seconds", "2", "--data", "shared",
                                                  "--env", "AXRB_NULLXR_LOG=0", "--a-exe", str(self.tmp / "axrb-direct.exe")])
        args.b_exe, args.skip = args.a_exe, 1
        sides = compare.run_pairs(args, compare.compare_directory("northstar", "off"), execute)
        self.assertEqual(seen, [["AXRB_NULLXR_LOG=0"]] * 2)
        self.assertIsNone(sides["a"][0]["swapchains"])
        result = compare.analyse(sides, 0.1, 3, require_images=True)
        self.assertFalse(result["valid"])
        self.assertIn("not proven equal", " ".join(result["failures"]))


class Analyse(unittest.TestCase):
    def test_faster_side_is_found(self):
        sides = {"a": [side(), side(fps=201.0), side(fps=199.5)],
                 "b": [side(sha="b", fps=220.0, main=3.2), side(sha="b", fps=221.0, main=3.2), side(sha="b", fps=219.0, main=3.2)]}
        result = compare.analyse(sides, 0.1, 6)
        self.assertTrue(result["valid"], result["failures"])
        self.assertEqual((result["rounds"], result["windows_per_run"]), (3, 10))
        self.assertEqual(result["metrics"]["fps"]["verdict"], "B better")
        self.assertEqual(result["metrics"]["main_ms"]["verdict"], "B better")
        self.assertEqual(result["metrics"]["process_ms"]["verdict"], "B better")
        self.assertAlmostEqual(result["metrics"]["fps"]["ratio"], 1.1, 2)
        self.assertEqual(result, compare.analyse(sides, 0.1, 6))  # reproducible
        swapped = compare.analyse({"a": sides["b"], "b": sides["a"]}, 0.1, 6)
        self.assertEqual(swapped["metrics"]["fps"]["verdict"], "B worse")
        self.assertIn("B better", compare.table(result))

    def test_same_runtime_and_noise(self):
        result = compare.analyse({"a": [side(), side(fps=204.0)], "b": [side(fps=202.0), side(fps=201.0)]}, 0.1, 6)
        self.assertTrue(result["valid"])
        self.assertEqual(result["metrics"]["fps"]["verdict"], "no clear difference")
        self.assertTrue(any("noise only" in w for w in result["warnings"]))

    def test_one_round_is_not_confirmed(self):
        result = compare.analyse({"a": [side()], "b": [side(sha="b", fps=240.0)]}, 0.1, 6)
        self.assertIn("not confirmed", result["metrics"]["fps"]["verdict"])

    def test_less_render_work_is_invalid(self):
        result = compare.analyse({"a": [side()], "b": [side(sha="b", fps=400.0, render_calls=10.0)]}, 0.1, 6)
        self.assertFalse(result["valid"])
        self.assertIn("render thread calls per frame differ", " ".join(result["failures"]))
        other_scene = compare.analyse({"a": [side()], "b": [side(sha="b", main_calls=2000.0)]}, 0.1, 6)
        self.assertIn("main thread calls per frame differ", " ".join(other_scene["failures"]))
        b = side(sha="b")
        for w in b["windows"]:
            w["render_calls"] = None
        self.assertIn("busy on one side", " ".join(compare.analyse({"a": [side()], "b": [b]}, 0.1, 6)["failures"]))

    def test_different_pacing_time_or_failed_run_is_invalid(self):
        self.assertIn("frame pacing", " ".join(compare.analyse({"a": [side()], "b": [side(hz=120.0)]}, 0.1, 6)["failures"]))
        b = side()
        b["summary"]["seconds"] = 40
        self.assertIn("run time", " ".join(compare.analyse({"a": [side()], "b": [b]}, 0.1, 6)["failures"]))
        b = side()
        b["summary"]["env"] = {"AXRB_NULLXR_SIZE": "16x16"}
        self.assertIn("AXRB_NULLXR_SIZE", " ".join(compare.analyse({"a": [side()], "b": [b]}, 0.1, 6)["failures"]))
        b = side()
        b["summary"].update(ok=False, failures=["hung: no frames in the last 20 s of the run"])
        self.assertIn("hung", " ".join(compare.analyse({"a": [side()], "b": [b]}, 0.1, 6)["failures"]))
        b = side()
        b["skip"] = 0
        self.assertIn("skip", " ".join(compare.analyse({"a": [side()], "b": [b]}, 0.1, 6)["failures"]))
        self.assertFalse(compare.analyse({"a": [side()], "b": [side(count=4)]}, 0.1, 6)["valid"])
        self.assertFalse(compare.analyse({"a": [side(), side()], "b": [side()]}, 0.1, 6)["valid"])

    def test_another_scene_in_one_round_is_not_hidden_by_the_others(self):
        # Round 2 of B renders another scene; pooled over three rounds the medians agree.
        sides = {"a": [side(), side(), side()],
                 "b": [side(sha="b"), side(sha="b", main_calls=400.0, render_calls=300.0), side(sha="b")]}
        result = compare.analyse(sides, 0.1, 6)
        self.assertFalse(result["valid"])
        self.assertEqual((result["calls_per_frame"]["main"]["a"], result["calls_per_frame"]["main"]["b"]), (986.0, 986.0))
        self.assertEqual([r["b"] for r in result["calls_per_frame"]["main"]["rounds"]], [986.0, 400.0, 986.0])
        failures = " ".join(result["failures"])
        self.assertIn("round 2: main thread calls per frame differ", failures)
        self.assertIn("round 2: render thread calls per frame differ", failures)
        self.assertNotIn("round 1", failures)
        self.assertNotIn("round 3", failures)
        # Both sides changing alike in a round is the same work.
        both = {"a": [side(), side(main_calls=400.0)], "b": [side(sha="b"), side(sha="b", main_calls=410.0)]}
        self.assertTrue(compare.analyse(both, 0.1, 6)["valid"])
        # The render thread missing in one round only.
        b = side(sha="b")
        for w in b["windows"]:
            w["render_calls"] = None
        a = side()
        for w in a["windows"]:
            w["render_calls"] = None
        result = compare.analyse({"a": [side(), a], "b": [side(sha="b"), b]}, 0.1, 6)
        self.assertTrue(result["valid"], result["failures"])
        self.assertTrue(any("render thread not among the busiest threads in round 2" in w for w in result["warnings"]))

    def test_swapchain_notes_are_parsed(self):
        self.assertEqual(EYES, [chain(), chain(516, 552, 97), chain(516, 552, 129), chain()])
        self.assertEqual(compare.swapchain_groups(EYES),
                         [dict(chain(), count=2), dict(chain(516, 552, 97), count=1), dict(chain(516, 552, 129), count=1)])
        self.assertIsNone(compare.parse_swapchains(""))  # notes off, or another OpenXR runtime
        self.assertIsNone(compare.parse_swapchains("E/loader: something\nnot nullxr: swapchain format 1 2x3 x3 samples 1 layers 1\n"))
        self.assertEqual(compare.parse_swapchains("nullxr: instance for x\n"), [])  # notes on, no swapchain
        self.assertEqual(compare.parse_swapchains("nullxr: swapchain format 43 2064x2208 x3 samples 1\n"), [])  # cut off
        with tempfile.TemporaryDirectory() as tmp:
            self.assertIsNone(compare.read_swapchains(tmp))
            pathlib.Path(tmp, "err.txt").write_bytes(NULLXR_LOG.encode() + b"\xff\n")
            self.assertEqual(compare.read_swapchains(tmp), EYES)

    def test_same_images_are_valid_and_reported(self):
        # The order in which a game makes its swapchains is not the work.
        result = compare.analyse({"a": [side()], "b": [side(sha="b", swapchains=EYES[::-1])]}, 0.1, 6, require_images=True)
        self.assertTrue(result["valid"], result["failures"])
        self.assertEqual(result["warnings"], [])
        entry = result["xr_images"][0]
        self.assertEqual((entry["round"], entry["same"], entry["a"]), (1, True, entry["b"]))
        self.assertEqual(entry["a"][0], dict(chain(), count=2))
        self.assertIn("XR images, the same on both sides in every round: 2x 2064x2208 format 43", compare.table(result))

    def test_different_images_are_invalid(self):
        for what, other in (("size", chain(1440, 1584)), ("format", chain(format=37)), ("samples", chain(samples=4)),
                            ("layers", chain(layers=1)), ("images per swapchain", chain(images=1))):
            result = compare.analyse({"a": [side(swapchains=[chain()])], "b": [side(sha="b", swapchains=[other])]}, 0.1, 6)
            self.assertFalse(result["valid"], what)
            self.assertIn("round 1: XR images differ", result["failures"][0], what)
            self.assertFalse(result["xr_images"][0]["same"])
            self.assertNotIn("the same on both sides", compare.table(result))
        # Another number of swapchains.
        more = compare.analyse({"a": [side(swapchains=[chain()])], "b": [side(sha="b", swapchains=[chain(), chain()])]}, 0.1, 6)
        self.assertIn("B only [2x 2064x2208", more["failures"][0])
        # Only the round that differs is named, also when too few windows end the analysis early.
        sides = {"a": [side(), side()], "b": [side(sha="b"), side(sha="b", swapchains=[chain(1440, 1584)])]}
        failures = compare.analyse(sides, 0.1, 6)["failures"]
        self.assertEqual(len(failures), 1)
        self.assertIn("round 2: XR images differ: A only [", failures[0])
        self.assertIn("B only [1x 1440x1584 format 43 samples 1 layers 2 images 3]", failures[0])
        short = compare.analyse({"a": [side(count=3)], "b": [side(count=3, swapchains=[chain(8, 8)])]}, 0.1, 6)
        self.assertIn("XR images differ", " ".join(short["failures"]))
        self.assertFalse(short["xr_images"][0]["same"])

    def test_missing_images_are_said(self):
        for b, text in ((side(sha="b", swapchains=None), "round 1 B: no notes of the null OpenXR runtime"),
                        (side(sha="b", swapchains=[]), "round 1 B: the null OpenXR runtime noted no swapchain")):
            existing = compare.analyse({"a": [side()], "b": [b]}, 0.1, 6)  # existing runs: said, not fatal
            self.assertTrue(existing["valid"], existing["failures"])
            self.assertTrue(any("not proven equal" in w and text in w for w in existing["warnings"]), existing["warnings"])
            self.assertIsNone(existing["xr_images"][0]["same"])
            self.assertIn("warning: XR image sizes not proven equal", compare.table(existing))
            new = compare.analyse({"a": [side()], "b": [b]}, 0.1, 6, require_images=True)  # new runs: no proof, no result
            self.assertFalse(new["valid"])
            self.assertTrue(any(text in f for f in new["failures"]), new["failures"])
        neither = compare.analyse({"a": [side(swapchains=None)], "b": [side(sha="b", swapchains=None)]}, 0.1, 6)
        self.assertEqual((neither["xr_images"], len(neither["warnings"])), ([{"round": 1, "a": None, "b": None, "same": None}], 1))
        self.assertIn("round 1 A", neither["warnings"][0])
        self.assertIn("round 1 B", neither["warnings"][0])

    def test_images_changing_between_rounds_are_a_warning(self):
        small = [chain(1440, 1584)]
        result = compare.analyse({"a": [side(), side(swapchains=small)], "b": [side(sha="b"), side(sha="b", swapchains=small)]}, 0.1, 6)
        self.assertTrue(result["valid"], result["failures"])
        self.assertTrue(any("differ between rounds" in w for w in result["warnings"]))

    def test_same_windows_on_both_sides(self):
        result = compare.analyse({"a": [side(count=20)], "b": [side(count=9, sha="b")]}, 0.1, 6)
        self.assertEqual(result["windows_per_run"], 7)

    def test_work_settings_cannot_differ_per_side(self):
        for key in ("AXRB_XR_FREERUN", "AXRB_NULLXR_SIZE", "xr_runtime_json", "AXRB_XR_SPACEWARP", "AXRB_NULLXR_LOG"):
            with self.assertRaises(run_game.Invalid):
                compare.parse_env([f"{key}=1"], True)
        self.assertEqual(compare.parse_env(["AXRB_NULLXR_SIZE=1x1"], False), {"AXRB_NULLXR_SIZE": "1x1"})
        self.assertEqual(compare.parse_env(["AXRB_DIRECT_FAST_FP=1"], True), {"AXRB_DIRECT_FAST_FP": "1"})
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(compare.main(["northstar", "--label", "x"]), 1)
            self.assertEqual(compare.main(["northstar", "--label", "../x", "--a-runs", "a", "--b-runs", "b"]), 1)


RUNS = run_game.WORK / "runs"


class PriorRuns(unittest.TestCase):
    """Runs made by the earlier run_game.py still read the same."""

    def check(self, name):
        run = RUNS / name
        if not (run / "summary.json").is_file():
            self.skipTest(f"{run} not present")
        old = json.loads((run / "summary.json").read_text())
        game = run_game.GAMES[old["game"]]
        parsed = run_game.parse((run / "direct.log").read_text(errors="replace"), game["main"], game["render"])
        fields, failures, _ = run_game.measure(parsed, 2, 3)
        self.assertEqual(failures, [])
        for key in ("windows", "fps", "process_ms", "guest_ms", "threads"):
            self.assertEqual(fields[key], old[key], key)
        return old, fields

    def test_northstar_and_manta_unchanged(self):
        for name in ("northstar-final1000", "manta-final1000"):
            old, fields = self.check(name)
            self.assertEqual(fields["main_ms"], old["main_ms"])

    def test_pinball_main_thread_now_measured(self):
        old, fields = self.check("pinball-final1000")
        self.assertIsNone(old["main_ms"])
        self.assertEqual(fields["main_ms"], old["threads"]["main"])
        self.assertEqual(fields["main_thread"], "main")

    def test_exception_loop_of_an_existing_run_is_found(self):
        log = RUNS / "manta-audit-strict-ab-r1b" / "direct.log"
        if not log.is_file():
            self.skipTest("run not present")
        found = run_game.scan_exceptions(log)
        self.assertGreater(found.total, 200000)
        self.assertRegex(found.failure(), r"^guest exception loop: \d+ exceptions logged, 9 places 1000 times or more: "
                                          r"\d+ x NullReferenceException at Manta\.MantaApplication\.EvaluateCurrentGameContextState \(\)")
        self.assertLess(len(found.failure()), 400)

    def test_existing_runs_without_a_loop_stay_valid(self):
        logs = [run / "direct.log" for run in sorted(RUNS.glob("*-final1000")) + sorted(RUNS.glob("*-smoke-audit-1213a"))]
        logs = [log for log in logs if log.is_file()]
        if not logs:
            self.skipTest("runs not present")
        for log in logs:
            self.assertIsNone(run_game.scan_exceptions(log).failure(), log)

    def test_compare_existing_runs(self):
        if not all((RUNS / f"manta-{n}" / "direct.log").is_file() for n in ("ab-opt3", "ab-opt4")):
            self.skipTest("runs not present")
        a, b = compare.load_run("manta", "ab-opt3"), compare.load_run("manta", str(RUNS / "manta-ab-opt4"))
        self.assertTrue(a["legacy"])
        for run in (a, b):
            run["skip"] = 2
        result = compare.analyse({"a": [a], "b": [b]}, 0.1, 6)
        self.assertTrue(result["valid"], result["failures"])
        self.assertTrue(any("older run_game.py" in w for w in result["warnings"]))
        self.assertEqual(len(result["xr_images"]), 1)
        if a["swapchains"] is None or b["swapchains"] is None:  # made without the runtime's notes
            self.assertTrue(any("not proven equal" in w for w in result["warnings"]))
        with self.assertRaises(run_game.Invalid):
            compare.load_run("manta", "no-such-run")

    def test_images_of_an_existing_run(self):
        if not (RUNS / "northstar-first" / "err.txt").is_file():
            self.skipTest("run not present")
        chains = compare.load_run("northstar", "first")["swapchains"]
        self.assertTrue(chains)
        self.assertEqual(sorted(chains[0]), sorted(compare.SWAPCHAIN_FIELDS))
        self.assertIn((2064, 2208, 2), {(c["width"], c["height"], c["layers"]) for c in chains})


def find_bash():
    for candidate in (r"C:\Program Files\Git\bin\bash.exe", r"C:\Program Files\Git\usr\bin\bash.exe"):
        if os.path.exists(candidate):
            return candidate
    found = shutil.which("bash")
    return None if found and "system32" in found.lower() else found  # not WSL's launcher


@unittest.skipUnless(find_bash(), "no bash")
class Bench(unittest.TestCase):
    """bench.sh beside a stand-in run_game.py that fails for the games in FAIL."""

    def setUp(self):
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="axrb-hle-bench-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        shutil.copy(HERE.parent / "bench.sh", self.tmp / "bench.sh")
        (self.tmp / "run_game.py").write_text(
            "import json, os, sys\n"
            "game = sys.argv[1]\n"
            "if '--check' in sys.argv: print('ok', game); sys.exit(game in os.environ.get('FAIL', ''))\n"
            "bad = game in os.environ.get('FAIL', '')\n"
            "print('converting ...', file=sys.stderr)\n"
            "print('noise')\n"
            "print(json.dumps({'game': game, 'ok': not bad, 'argv': sys.argv[2:]}))\n"
            "if bad: print('FAILED ' + game, file=sys.stderr)\n"
            "sys.exit(1 if bad else 0)\n")

    def bench(self, *arguments, **env):
        environment = {k: v for k, v in os.environ.items() if k not in ("PY", "BENCH_GAMES", "FAIL")}
        environment.update(env)
        return subprocess.run([find_bash(), str(self.tmp / "bench.sh"), *arguments], capture_output=True, text=True, env=environment)

    def test_all_games_pass(self):
        done = self.bench("lbl", "--skip", "3", PY=sys.executable)
        self.assertEqual(done.returncode, 0, done.stderr)
        lines = done.stdout.splitlines()
        self.assertEqual([json.loads(line)["game"] for line in lines], ["northstar", "manta", "pinball"])
        self.assertEqual(json.loads(lines[1])["argv"], ["--label", "lbl", "--seconds", "110", "--hz", "20000", "--skip", "3"])

    def test_a_failure_is_not_lost(self):
        done = self.bench("lbl", PY=sys.executable, FAIL="manta")
        self.assertEqual(done.returncode, 1)
        lines = done.stdout.splitlines()
        self.assertEqual(len(lines), 3)  # the other games still ran
        self.assertTrue(lines[1].startswith("FAILED(1) {"), lines[1])
        self.assertFalse(lines[2].startswith("FAILED"))
        self.assertIn("failed: manta", done.stderr)

    def test_python_is_found_without_py(self):
        done = self.bench("lbl", BENCH_GAMES="northstar:5")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(json.loads(done.stdout)["argv"][:4], ["--label", "lbl", "--seconds", "5"])

    def test_usage_and_broken_python(self):
        self.assertEqual(self.bench(PY=sys.executable).returncode, 2)
        self.assertEqual(self.bench("--hz", PY=sys.executable).returncode, 2)
        self.assertEqual(self.bench("lbl", PY=str(self.tmp / "nopython.exe")).returncode, 2)

    def test_check(self):
        self.assertEqual(self.bench("--check", PY=sys.executable).returncode, 0)
        self.assertEqual(self.bench("--check", PY=sys.executable, FAIL="pinball").returncode, 1)


if __name__ == "__main__":
    unittest.main()
