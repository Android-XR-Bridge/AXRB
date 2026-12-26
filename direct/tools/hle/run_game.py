"""Runs a game on the HLE runtime against the headless OpenXR runtime and
reports its frame rate and CPU time per frame.

usage: run_game.py GAME [--label L] [--seconds N] [--hz 120] [--real-xr]
                        [--exe axrb-direct.exe] [--env K=V]... [--profile]
       run_game.py GAME --check

GAME is a key of GAMES below. Frames are paced by AXRB_XR_FREERUN (default
120 Hz), so results do not depend on a compositor. Output goes to
out/hle/runs/<game>-<label>/ (direct.log, out.txt, err.txt, summary.json).
--real-xr uses the PC's active OpenXR runtime (SteamVR) and shows frames.

The last line on stdout is a one-line JSON summary. The exit code is 0 only
for a valid measurement: the game ran for the whole time, was still producing
frames at the end and left at least --min-windows measurement windows after
--skip, and no place in the guest logged an exception 1000 times or more (a
game that throws every frame still renders). Repeated invalid tracked camera
transforms (100 or more) also fail the run. Failures exit 1 with
"ok": false and the reasons in "failures".
--check only reports whether the game's files and the runtime are present.

compare.py (beside this file) runs paired A/B comparisons with these runs.
"""

import argparse
import ctypes
import hashlib
import json
import math
import os
import pathlib
import re
import shutil
import statistics
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parents[3]
BUILD = ROOT / "build" / "direct"
WORK = ROOT / "out" / "hle"
DOWNLOADS = pathlib.Path(os.path.expanduser("~")) / "Downloads" / "AXRB-Emulatorless"
NULLXR = ROOT / "build" / "nullxr" / "Release" / "axrb_nullxr.json"

# "main": names the game's main loop thread can have, first match wins.
# "render": its render thread. "seconds": how long a benchmark run takes to
# reach and measure the first scene.
GAMES = {
    "northstar": {
        "apk": DOWNLOADS / "28679538058299918" / "34155698877350448" / "base.apk",
        "package": "com.meta.samples.NorthStar",
        "activity": "com.meta.northstar.NorthStarActivity",
        "label": "North Star",
        "main": ("UnityMain",),
        "render": ("UnityGfxDeviceW",),
        "seconds": 80,
    },
    "manta": {
        "apk": DOWNLOADS / "imports" / "a62ca1ab-193f-458e-99e3-75bd5cd98164" / "base.apk",
        "obb": DOWNLOADS / "imports" / "a62ca1ab-193f-458e-99e3-75bd5cd98164" / "Android" / "obb" / "com.camouflaj.manta",
        "package": "com.camouflaj.manta",
        "activity": "com.unity3d.player.UnityPlayerActivity",
        "label": "Batman: Arkham Shadow",
        "main": ("UnityMain",),
        "render": ("UnityGfxDeviceW",),
        "seconds": 110,
    },
    "pinball": {
        "apk": DOWNLOADS / "imports" / "3aa4a4e4-2d30-4810-9f6b-195fcde7e327" / "base.apk",
        "obb": DOWNLOADS / "imports" / "3aa4a4e4-2d30-4810-9f6b-195fcde7e327",
        "package": "com.zenstudios.PFXVRQuest",
        "activity": "com.epicgames.unreal.GameActivity",
        "label": "Pinball FX VR",
        # Unreal's game thread is the thread android_main runs on; the runtime
        # reports it as "main" (never "GameThread", which stays as a fallback).
        "main": ("GameThread", "main"),
        "render": ("RenderThread 1", "RenderThread"),
        "seconds": 130,
    },
}

# Files a run writes into its directory; only these are removed before a rerun.
RUN_FILES = ("direct.log", "out.txt", "err.txt", "summary.json", "command.txt", "profile.txt")
LABEL = re.compile(r"[A-Za-z0-9][A-Za-z0-9._+=-]{0,79}")
WINDOW_SECONDS = 5.0  # length of one measurement window in the runtime's log


class Invalid(Exception):
    """A run that cannot start: bad arguments or missing files."""


def find_jdk():
    for candidate in [os.environ.get("AXRB_JDK"), os.environ.get("JAVA_HOME")]:
        if candidate and (pathlib.Path(candidate) / "bin" / "server" / "jvm.dll").exists():
            return pathlib.Path(candidate)
    for jdk in sorted(pathlib.Path("C:/Program Files/Java").glob("jdk-21*"), reverse=True):
        if (jdk / "bin" / "server" / "jvm.dll").exists():
            return jdk
    raise Invalid("no JDK 21 found (set AXRB_JDK)")


def app_jar(game, jdk):
    """The APK's DEX code converted for the JVM, made once per APK."""
    apk = game["apk"]
    jar = WORK / "apps" / (game["package"] + ".jar")
    stamp = jar.with_suffix(".stamp")
    key = f"{apk}|{apk.stat().st_size}|{apk.stat().st_mtime_ns}"
    if jar.exists() and stamp.exists() and stamp.read_text() == key:
        return jar
    jar.parent.mkdir(parents=True, exist_ok=True)
    framework = BUILD / "framework"
    classpath = os.pathsep.join([str(framework / "axrb-converter.jar"), str(framework / "lib" / "*")])
    print(f"converting {apk.name} ...", file=sys.stderr, flush=True)
    subprocess.run([str(jdk / "bin" / "java.exe"), "-Xmx4g", "-XX:TieredStopAtLevel=1", "-cp", classpath, "com.axrb.converter.Main", str(apk), str(jar)],
                   check=True, stdout=sys.stderr)
    stamp.write_text(key)
    return jar


def resolve_exe(exe):
    """Absolute path of the runtime: the game is started with the run
    directory as its working directory, so a relative path would not be found."""
    path = pathlib.Path(exe).expanduser()
    if not path.is_absolute():
        path = pathlib.Path.cwd() / path
    path = path.resolve()
    if not path.is_file():
        raise Invalid(f"runtime not found: {path}")
    return path


def file_identity(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
    return {"path": str(path), "sha256": digest.hexdigest(), "size": path.stat().st_size}


def run_directory(game_key, label):
    """out/hle/runs/<game>-<label>; the label must be a plain name so that the
    directory (which is cleaned before the run) cannot be anywhere else."""
    if not LABEL.fullmatch(label) or label.endswith("."):
        raise Invalid(f"label {label!r}: use letters, digits and . _ + = - only (no path)")
    runs = (WORK / "runs").resolve()
    run = (runs / f"{game_key}-{label}").resolve()
    if run.parent != runs:
        raise Invalid(f"label {label!r} leaves {runs}")
    return run


def clean_run_directory(run):
    run.mkdir(parents=True, exist_ok=True)
    for old in run.iterdir():
        if old.is_file() and not old.is_symlink() and (old.name in RUN_FILES or old.name.startswith("profile.txt")):
            old.unlink()


def preflight(game_key, exe=None, real_xr=False):
    """The files a run needs and whether each is there: [(what, path, present)]."""
    game = GAMES[game_key]
    items = [("apk", game["apk"], game["apk"].is_file())]
    if game.get("obb"):
        obb = game["obb"]
        items.append(("obb", obb, obb.is_dir() and (any(obb.glob("*.obb")) or any(obb.glob("**/*.obb")))))
    exe = pathlib.Path(exe) if exe else BUILD / "Release" / "axrb-direct.exe"
    items.append(("runtime", exe, exe.is_file()))
    for what, path in [("framework", BUILD / "framework" / "framework.jar"),
                       ("converter", BUILD / "framework" / "axrb-converter.jar"),
                       ("companion", BUILD / "guest" / "lib64" / "libaxrb_libc.so")]:
        items.append((what, path, path.is_file()))
    if not real_xr:
        items.append(("null OpenXR runtime", NULLXR, NULLXR.is_file()))
    try:
        jdk = find_jdk()
        items.append(("jdk", jdk, True))
    except Invalid:
        items.append(("jdk", "JDK 21 (AXRB_JDK)", False))
    return items


FPS = re.compile(r"(?:^\s*([\d.]+)\s+\d+\s+)?I/xr\s*:?\s*([\d.]+) fps \((\d+) frames in ([\d.]+) s\); "
                 r"CPU ms/frame: process ([\d.]+), guest threads ([\d.]+); (.*)")
THREAD = re.compile(r"\s*(.+?) ([\d.]+) \(([\d.]+) calls\)(?:,|$)")


def parse(log_text, main, render=()):
    """The measurement windows of a direct.log. `main` and `render` are a
    thread name or the names to try in order.

    Several threads can share a name (the log lists the five busiest by CPU
    time, busiest first): the first keeps the name, later ones become
    "name#2", ..., so none is lost and the busiest stands for the name."""
    mains = (main,) if isinstance(main, str) else tuple(main or ())
    renders = (render,) if isinstance(render, str) else tuple(render or ())
    windows = []
    for line in log_text.splitlines():
        m = FPS.search(line)
        if not m:
            continue
        threads, calls, seen = {}, {}, {}
        for name, ms, n in THREAD.findall(m.group(7)):
            name = name.strip()
            seen[name] = seen.get(name, 0) + 1
            key = name if seen[name] == 1 else f"{name}#{seen[name]}"
            threads[key] = float(ms)
            calls[key] = float(n)
        main_name = next((n for n in mains if n in threads), None)
        render_name = next((n for n in renders if n in threads), None)
        windows.append({"at": float(m.group(1)) if m.group(1) else None,
                        "fps": float(m.group(2)), "frames": int(m.group(3)), "seconds": float(m.group(4)),
                        "process": float(m.group(5)), "guest": float(m.group(6)),
                        "main": threads.get(main_name), "main_name": main_name,
                        "main_calls": calls.get(main_name), "render_calls": calls.get(render_name),
                        "threads": threads, "calls": calls})
    return windows


def percentile(ordered, fraction):
    if not ordered:
        return None
    position = (len(ordered) - 1) * fraction
    low, high = math.floor(position), math.ceil(position)
    return ordered[low] + (ordered[high] - ordered[low]) * (position - low)


def robust(values):
    """Median and spread of a sample; no assumption about its distribution."""
    values = sorted(v for v in values if v is not None)
    if not values:
        return None
    median = statistics.median(values)
    return {"n": len(values), "median": round(median, 3),
            "mad": round(statistics.median(abs(v - median) for v in values), 3),
            "p10": round(percentile(values, 0.10), 3), "p90": round(percentile(values, 0.90), 3),
            "min": values[0], "max": values[-1]}


METRICS = {"fps": "fps", "main_ms": "main", "process_ms": "process", "guest_ms": "guest"}


def measure(windows, skip, min_windows=1, hz=None):
    """Summary fields, failures and warnings for parsed windows."""
    measured = windows[skip:]
    fields = {"windows": len(windows), "skip": skip, "measured": len(measured)}
    failures, warnings = [], []
    if not windows:
        failures.append("no XR frames")
    elif len(measured) < max(1, min_windows):
        failures.append(f"{len(measured)} measured windows ({len(windows)} in the log, {skip} skipped); need {max(1, min_windows)}")
    if not measured:
        return fields, failures, warnings
    stats = {key: robust(w[source] for w in measured) for key, source in METRICS.items()}
    for key in METRICS:
        fields[key] = stats[key]["median"] if stats[key] else None
    names = {}
    for w in measured:
        for name, ms in w["threads"].items():
            names.setdefault(name, []).append(ms)
    fields["threads"] = {n: round(statistics.median(v), 3)
                         for n, v in sorted(names.items(), key=lambda kv: -statistics.median(kv[1]))[:6]}
    fields["stats"] = stats
    main_names = sorted({w["main_name"] for w in measured if w["main_name"]})
    fields["main_thread"] = main_names[0] if len(main_names) == 1 else (main_names or None)
    fields["main_windows"] = sum(1 for w in measured if w["main"] is not None)
    fields["calls_per_frame"] = {"main": (robust(w["main_calls"] for w in measured) or {}).get("median"),
                                 "render": (robust(w["render_calls"] for w in measured) or {}).get("median")}
    if fields["main_windows"] == 0:
        warnings.append("main thread not found among the busiest threads; main_ms is missing")
    elif fields["main_windows"] < len(measured):
        warnings.append(f"main thread among the busiest threads in only {fields['main_windows']} of {len(measured)} windows")
    if len(main_names) > 1:
        warnings.append(f"main thread matched different names: {', '.join(main_names)}")
    long = sum(1 for w in measured if w["seconds"] > WINDOW_SECONDS * 1.5)
    if long:
        fields["long_windows"] = long
        warnings.append(f"{long} measured windows contain a stall (longer than {WINDOW_SECONDS * 1.5:.1f} s)")
    if hz and fields["fps"] and fields["fps"] >= 0.97 * hz:
        warnings.append(f"frame rate is capped by --hz {hz:g}; compare CPU ms per frame, not fps")
    return fields, failures, warnings


EXCEPTION_LOOP = 1000  # one exception from one place this often is a loop, not an incident
EXCEPTION_SITES = 512
EXCEPTION = re.compile(rb"(?:\s*[\d.]+\s+\d+\s+)?E/[^:(]+(?:\(\s*\d+\))?:\s*"
                       rb"((?:[A-Za-z_]\w*\.)*[A-Za-z_]\w*(?:Exception|Error))(?::|\s*$)")
EXCEPTION_FRAME = re.compile(rb"\s+at (.+?)(?: \[0x[0-9a-fA-F]+\].*)?\s*$")


class GuestExceptions:
    """Counts the exceptions the guest logs, line by line, by where they were
    thrown: the type in an error line that starts with one ("E/Unity(4243):
    NullReferenceException: ...") and the first stack frame after it. A game
    whose scripts throw every frame keeps rendering, so its frame times look
    valid while they measure a broken scene."""

    def __init__(self):
        self.total, self.line, self.sites, self.pending = 0, 0, {}, None
        self.other = 0  # from places past EXCEPTION_SITES: counted, never taken for one place

    def feed(self, line):
        self.line += 1
        if self.pending:
            frame = EXCEPTION_FRAME.match(line)
            self.count(frame.group(1) if frame else b"")
            if frame:
                return
        if b"E/" in line[:48] and (b"Exception" in line or b"Error" in line):
            m = EXCEPTION.match(line)
            if m:
                self.pending = (m.group(1), self.line)

    def count(self, frame):
        (kind, line), self.pending = self.pending, None
        key = (kind, frame[:160])
        self.total += 1
        if key not in self.sites and len(self.sites) >= EXCEPTION_SITES:
            self.other += 1
            return
        self.sites.setdefault(key, [0, line])[0] += 1

    def finish(self):
        if self.pending:
            self.count(b"")
        return self

    def top(self, limit=3):
        ordered = sorted(self.sites.items(), key=lambda item: (-item[1][0], item[1][1]))
        return [{"count": count, "type": kind.decode("utf-8", "replace"), "at": frame.decode("utf-8", "replace"), "line": line}
                for (kind, frame), (count, line) in ordered[:limit]]

    def summary(self):
        """None without exceptions, else the total and the commonest places."""
        if not self.total:
            return None
        return {"total": self.total, "sites": len(self.sites), **({"other": self.other} if self.other else {}), "top": self.top()}

    def failure(self, limit=EXCEPTION_LOOP):
        """The failure text when one place threw `limit` times or more."""
        looping = [site for site in self.top(len(self.sites)) if site["count"] >= limit]
        if not looping:
            return None
        shown = "; ".join(f"{s['count']} x {s['type']}" + (f" at {s['at']}" if s["at"] else "") + f" (first at direct.log line {s['line']})"
                          for s in looping[:2])
        more = f"; {len(looping) - 2} more places" if len(looping) > 2 else ""
        return f"guest exception loop: {self.total} exceptions logged, {len(looping)} places {limit} times or more: {shown}{more}"


def scan_exceptions(path):
    """GuestExceptions of a finished log, read line by line."""
    found = GuestExceptions()
    with open(path, "rb") as f:
        for line in f:
            found.feed(line)
    return found.finish()


class LogFollower:
    """Counts the measurement windows and guest exceptions in a growing log."""

    def __init__(self, path):
        self.path, self.offset, self.rest, self.windows = path, 0, b"", 0
        self.exceptions = GuestExceptions()
        self.invalid_camera = 0

    def camera_failure(self):
        if self.invalid_camera >= 100:
            return f"invalid tracked camera transform repeated {self.invalid_camera} times"

    def poll(self):
        try:
            with open(self.path, "rb") as f:
                f.seek(self.offset)
                data = f.read()
        except OSError:
            return False
        if not data:
            return False
        self.offset += len(data)
        lines = (self.rest + data).split(b"\n")
        self.rest = lines.pop()
        for line in lines:
            self.exceptions.feed(line)
            if b"Infinity or NaN" in line and b"TrackedHeadset/Camera" in line:
                self.invalid_camera += 1
        found = sum(1 for line in lines if b" fps (" in line and FPS.search(line.decode("utf-8", "replace")))
        self.windows += found
        return found > 0


def ask_to_end(event):
    """Ends the session as the launcher does. The game need not come to its end:
    from here on the run counts as one that ended in order (the store of
    translated code starts anew after one that did not)."""
    k = ctypes.WinDLL("kernel32")
    k.OpenEventW.restype = ctypes.c_void_p
    handle = k.OpenEventW(2, 0, event)  # EVENT_MODIFY_STATE
    if handle:
        k.SetEvent(ctypes.c_void_p(handle))
        k.CloseHandle(ctypes.c_void_p(handle))
        time.sleep(0.5)


def kill_tree(process):
    subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        process.wait(timeout=30)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()


def clean_environment(environ):
    """`environ` without the variables that configure the runtime, so that a
    run depends only on its own options."""
    keep = {"AXRB_JDK"}
    return {k: v for k, v in environ.items()
            if k.upper() in keep or not (k.upper().startswith("AXRB_") or k.upper() == "XR_RUNTIME_JSON")}


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("game", choices=sorted(GAMES))
    parser.add_argument("--label", default="run")
    parser.add_argument("--seconds", type=int, default=90)
    parser.add_argument("--hz", type=float, default=120.0)
    parser.add_argument("--real-xr", action="store_true")
    parser.add_argument("--exe", default=str(BUILD / "Release" / "axrb-direct.exe"))
    parser.add_argument("--env", action="append", default=[])
    parser.add_argument("--profile", action="store_true", help="AXRB_DIRECT_PROFILE into the run directory")
    parser.add_argument("--skip", type=int, default=2, help="measurement windows (5 s each) left out at the start of the XR loop")
    parser.add_argument("--min-windows", type=int, default=3, help="measured windows a valid run needs")
    parser.add_argument("--stall-seconds", type=float, default=15.0,
                        help="a run whose last frames are older than this when it ends has hung")
    parser.add_argument("--fresh-data", action="store_true", help="start from an empty data directory")
    parser.add_argument("--data", help="data directory instead of out/hle/data/<game>")
    parser.add_argument("--clean-env", action="store_true", help="do not inherit AXRB_* settings from the environment")
    parser.add_argument("--check", action="store_true", help="only report whether the files the run needs are present")
    return parser


def execute(args, launch_prefix=()):
    """Runs the game and returns its summary (also written to summary.json).
    `launch_prefix` goes before the runtime in the command line (tests)."""
    if args.seconds <= 0:
        raise Invalid("--seconds must be positive")
    if not args.real_xr and not args.hz > 0:
        raise Invalid("--hz must be positive")
    if args.skip < 0:
        raise Invalid("--skip must not be negative")
    overrides = {}
    for item in args.env:
        key, separator, value = item.partition("=")
        if not key or not separator:
            raise Invalid(f"--env {item!r}: expected KEY=VALUE")
        overrides[key] = value
    game = GAMES[args.game]
    run = run_directory(args.game, args.label)
    exe = resolve_exe(args.exe)
    if not game["apk"].is_file():
        raise Invalid(f"APK not found: {game['apk']}")
    if game.get("obb") and not game["obb"].is_dir():
        raise Invalid(f"OBB folder not found: {game['obb']}")
    if not args.real_xr and not NULLXR.is_file():
        raise Invalid(f"null OpenXR runtime not found: {NULLXR}")
    jdk = find_jdk()
    jar = app_jar(game, jdk)
    clean_run_directory(run)
    if args.data:
        if args.fresh_data:
            raise Invalid("--fresh-data applies to the default data directory only")
        data = pathlib.Path(args.data).expanduser().resolve()
    else:
        data = WORK / "data" / args.game
        if args.fresh_data and data.exists():
            shutil.rmtree(data)
    data.mkdir(parents=True, exist_ok=True)

    command = [*map(str, launch_prefix), str(exe), "--data", str(data), "--hle-apk", str(game["apk"]),
               "--package", game["package"], "--launch", game["activity"], "--label", game["label"], "--jdk", str(jdk),
               "--framework", str(BUILD / "framework"), "--app-jar", str(jar),
               "--hle-companion", str(BUILD / "guest" / "lib64" / "libaxrb_libc.so")]
    if game.get("obb"):
        command += ["--hle-obb", str(game["obb"])]
    env = clean_environment(os.environ) if args.clean_env else dict(os.environ)
    inherited = {k: v for k, v in sorted(env.items())
                 if (k.upper().startswith("AXRB_") and k.upper() != "AXRB_JDK") or k.upper() == "XR_RUNTIME_JSON"}
    env["AXRB_DIRECT_LOG"] = str(run / "direct.log")
    env["AXRB_DIRECT_STOP_EVENT"] = f"Local\\AXRB-run-game-{os.getpid()}-{time.monotonic_ns()}"
    if not args.real_xr:
        env["XR_RUNTIME_JSON"] = str(NULLXR)
        env["AXRB_XR_FREERUN"] = f"{args.hz:g}"
    if args.profile:
        env["AXRB_DIRECT_PROFILE"] = str(run / "profile.txt")
    env.update(overrides)
    (run / "command.txt").write_text(" ".join(f'"{c}"' for c in command) + "\n" + "\n".join(args.env) + "\n")

    summary = {"game": args.game, "label": args.label, "ok": False, "exit": None}
    failures, warnings = [], []
    follower = LogFollower(run / "direct.log")
    started = time.monotonic()
    last_frames = None
    exited = None
    with open(run / "out.txt", "wb") as out, open(run / "err.txt", "wb") as err:
        try:
            process = subprocess.Popen(command, stdout=out, stderr=err, env=env, cwd=str(run))
        except OSError as error:
            process = None
            failures.append(f"could not start {exe}: {error}")
        if process:
            try:
                while time.monotonic() - started < args.seconds and process.poll() is None:
                    time.sleep(min(1.0, max(0.05, args.seconds - (time.monotonic() - started))))
                    if follower.poll():
                        last_frames = time.monotonic()
            finally:
                exited = process.poll()
                ended = time.monotonic()
                if exited is None:
                    if os.name == "nt":
                        ask_to_end(env["AXRB_DIRECT_STOP_EVENT"])
                    kill_tree(process)
    elapsed = (ended if process else time.monotonic()) - started
    if process and follower.poll():
        last_frames = ended
    exceptions = follower.exceptions
    if follower.rest:
        exceptions.feed(follower.rest)
    exceptions.finish()

    log = (run / "direct.log").read_text(errors="replace") if (run / "direct.log").exists() else ""
    windows = parse(log, game["main"], game.get("render", ()))
    fields, measure_failures, measure_warnings = measure(windows, args.skip, args.min_windows, None if args.real_xr else args.hz)
    summary["exit"] = exited
    summary.update(fields)
    if process and exited is not None:
        failures.append(f"game exited with code {exited} after {elapsed:.0f} of {args.seconds} s")
    failures += [f for f in measure_failures if not (process is None and f == "no XR frames")]
    if process and exited is None and windows and last_frames is not None and ended - last_frames > args.stall_seconds:
        failures.append(f"hung: no frames in the last {ended - last_frames:.0f} s of the run")
    if follower.camera_failure():
        failures.append(follower.camera_failure())
    if exceptions.failure():
        failures.append(exceptions.failure())
    if exceptions.summary():
        summary["guest_exceptions"] = exceptions.summary()
    warnings += measure_warnings
    if inherited and not args.real_xr:
        warnings.append("runtime settings inherited from the environment: " + ", ".join(inherited))
    summary.update(ok=not failures, failures=failures, warnings=warnings, seconds=args.seconds,
                   elapsed=round(elapsed, 1), hz=None if args.real_xr else args.hz, real_xr=args.real_xr,
                   profile=args.profile, env=overrides, inherited_env=inherited, data=str(data), run=str(run))
    summary["exe"] = file_identity(exe)
    (run / "summary.json").write_text(json.dumps(summary, indent=1))
    return summary


BRIEF = ("game", "label", "ok", "exit", "windows", "measured", "fps", "main_ms", "process_ms", "guest_ms",
         "failures", "warnings", "threads")


def brief(summary):
    return {key: summary[key] for key in BRIEF if key in summary and summary[key] not in ([], None) or key == "exit" and key in summary}


def check(game_key, exe, real_xr):
    items = preflight(game_key, resolve_exe(exe) if pathlib.Path(exe).exists() else exe, real_xr)
    for what, path, present in items:
        print(f"{'ok     ' if present else 'MISSING'} {game_key} {what}: {path}")
    return 0 if all(present for _, _, present in items) else 1


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        if args.check:
            return check(args.game, args.exe, args.real_xr)
        summary = execute(args)
    except Invalid as error:
        print(json.dumps({"game": args.game, "label": args.label, "ok": False, "exit": None, "windows": 0,
                          "failures": [str(error)]}))
        print(f"run_game: {error}", file=sys.stderr)
        return 1
    print(json.dumps(brief(summary)), flush=True)
    for failure in summary["failures"]:
        print(f"FAILED {args.game}-{args.label}: {failure}; see {summary['run']}", file=sys.stderr)
    return 0 if summary["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
