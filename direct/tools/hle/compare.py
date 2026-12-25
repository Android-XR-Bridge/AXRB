"""Paired A/B comparison of two runtimes (or two settings) on one game.

usage: compare.py GAME --label L --b-exe B.exe [--a-exe A.exe]
                  [--a-env K=V]... [--b-env K=V]... [--env K=V]...
                  [--rounds 3] [--seconds N] [--hz 20000] [--skip 2]
       compare.py GAME --a-runs LABEL[,LABEL...] --b-runs LABEL[,LABEL...]

The first form runs the game `--rounds` times per side with run_game.py, in
the order A B, B A, A B, ... so that drift of the machine (temperature, other
programs) falls on both sides. Both sides get the same game, time, frame
pacing, measurement windows and settings; only the runtime and the --a-env /
--b-env settings differ. Every run starts from its own copy of the game's
data directory (out/hle/data/<game>), which is itself left unchanged.

The second form compares runs that already exist in out/hle/runs (also ones
made before this script; what those cannot prove is listed as a warning).

A comparison is valid only if every run is a valid measurement and both sides
did the same work per frame. Two things are checked for every pair of runs
(round), not for all rounds pooled, so that one round with another scene
cannot hide behind the others:
- the main and render threads' calls into the runtime per frame must agree
  within --calls-tolerance;
- the images the game really rendered into must be the same. New runs set
  AXRB_NULLXR_LOG=1 on both sides; the null OpenXR runtime then notes every
  swapchain it makes in err.txt ("nullxr: swapchain format ..."). Size,
  format, samples, layers, images per swapchain and the number of swapchains
  must agree. The settings alone do not prove this: a runtime may fall back
  to another eye image size than the one asked for.
A side that renders less, another scene, other images or at another frame
pacing is reported, not measured. New runs without that evidence are invalid;
for existing runs it is a warning that says what could not be checked.
Settings that change the work (frame pacing, eye image size, OpenXR runtime)
cannot be given per side.

Each side's value is the median over its measurement windows. Per round the
ratio B/A is taken; the result is the median ratio, its range over the rounds
and a bootstrap interval. "noise" is how far runs of the same side differ.
B counts as better or worse only if all rounds agree, the interval excludes
no change and the change exceeds the noise.

Output: out/hle/compare/<game>-<label>/report.json, a table on stdout and the
exit code 0 for a valid comparison (whichever side wins), 1 otherwise.
"""

import argparse
import json
import pathlib
import random
import re
import shutil
import statistics
import sys

import run_game

# metric -> (window field, True if larger is better)
METRICS = {"fps": ("fps", True), "main_ms": ("main", False), "process_ms": ("process", False), "guest_ms": ("guest", False)}
# Settings that change how much work a frame is; never different per side.
WORKLOAD_KEYS = {"AXRB_XR_FREERUN", "AXRB_NULLXR_HZ", "AXRB_NULLXR_SIZE", "AXRB_XR_SPACEWARP", "XR_RUNTIME_JSON",
                 "AXRB_DIRECT_LOG", "AXRB_DIRECT_DATA", "AXRB_NULLXR_LOG"}
BOOTSTRAP_SAMPLES = 2000
# The null OpenXR runtime's note of a swapchain it made (nullxr.cpp, CreateSwapchain).
SWAPCHAIN = re.compile(r"^nullxr: swapchain format (-?\d+) (\d+)x(\d+) x(\d+) samples (\d+) layers (\d+)\s*$", re.M)
SWAPCHAIN_FIELDS = ("format", "width", "height", "images", "samples", "layers")


def parse_env(items, per_side):
    result = {}
    for item in items:
        key, separator, value = item.partition("=")
        if not key or not separator:
            raise run_game.Invalid(f"{item!r}: expected KEY=VALUE")
        if per_side and key.upper() in WORKLOAD_KEYS:
            raise run_game.Invalid(f"{key} changes the work per frame; it cannot differ between the sides (use --env)")
        result[key] = value
    return result


def median(values):
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else None


def ratio_of(a_windows, b_windows, field):
    a, b = median(w[field] for w in a_windows), median(w[field] for w in b_windows)
    return b / a if a and b is not None else None


def compare_metric(rounds, field, larger_is_better, rng):
    """`rounds`: [(A windows, B windows)] of the aligned measured windows."""
    ratios = [ratio_of(a, b, field) for a, b in rounds]
    if any(r is None for r in ratios):
        return None
    a_runs = [median(w[field] for w in a) for a, _ in rounds]
    b_runs = [median(w[field] for w in b) for _, b in rounds]
    estimate = statistics.median(ratios)
    result = {"a": round(statistics.median(a_runs), 3), "b": round(statistics.median(b_runs), 3),
              "a_runs": [round(v, 3) for v in a_runs], "b_runs": [round(v, 3) for v in b_runs],
              "ratio": round(estimate, 4), "change_percent": round((estimate - 1) * 100, 2),
              "round_ratios": [round(r, 4) for r in ratios]}
    samples = []
    for _ in range(BOOTSTRAP_SAMPLES):
        drawn = [ratio_of(rng.choices(a, k=len(a)), rng.choices(b, k=len(b)), field) for a, b in rounds]
        if all(r is not None for r in drawn):
            samples.append(statistics.median(drawn))
    samples.sort()
    low = run_game.percentile(samples, 0.025) if samples else None
    high = run_game.percentile(samples, 0.975) if samples else None
    result["interval95"] = [round(low, 4), round(high, 4)] if samples else None
    noise = None
    if len(rounds) >= 2:
        noise = max((max(runs) - min(runs)) / statistics.median(runs) for runs in (a_runs, b_runs) if statistics.median(runs))
        result["noise_percent"] = round(noise * 100, 2)
    agree = all(r > 1 for r in ratios) or all(r < 1 for r in ratios)
    clear = agree and samples and (low > 1 or high < 1) and (noise is None or abs(estimate - 1) > noise)
    if not clear:
        result["verdict"] = "no clear difference"
    else:
        result["verdict"] = "B better" if (estimate > 1) == larger_is_better else "B worse"
        if len(rounds) < 2:
            result["verdict"] += " (one round: not confirmed)"
    return result


def parse_swapchains(text):
    """The swapchains the null OpenXR runtime noted in `text` (a run's err.txt),
    in the order they were made, or None if the runtime's notes were off or it
    was not the null runtime (then nothing is known about the images)."""
    if not re.search(r"^nullxr: ", text, re.M):
        return None
    return [dict(zip(SWAPCHAIN_FIELDS, map(int, match.groups()))) for match in SWAPCHAIN.finditer(text)]


def read_swapchains(run):
    """parse_swapchains of the run directory `run`; None without err.txt."""
    path = pathlib.Path(run, "err.txt")
    return parse_swapchains(path.read_text(errors="replace")) if path.is_file() else None


def swapchain_groups(swapchains):
    """Equal swapchains counted: [{format, width, height, images, samples, layers, count}], sorted."""
    counts = {}
    for chain in swapchains:
        key = tuple(chain[field] for field in SWAPCHAIN_FIELDS)
        counts[key] = counts.get(key, 0) + 1
    return [dict(zip(SWAPCHAIN_FIELDS, key), count=count) for key, count in sorted(counts.items())]


def describe_swapchains(groups):
    return ", ".join(f"{g['count']}x {g['width']}x{g['height']} format {g['format']} samples {g['samples']} "
                     f"layers {g['layers']} images {g['images']}" for g in groups) or "none"


def xr_images(sides, required):
    """Whether both runs of every round rendered into the same images:
    (details, failures, warnings). `required`: missing evidence is a failure."""
    details, failures, unknown = [], [], []
    for index, (a, b) in enumerate(zip(sides["a"], sides["b"]), 1):
        entry = {"round": index}
        for side, run in (("a", a), ("b", b)):
            chains = run.get("swapchains")
            entry[side] = None if chains is None else swapchain_groups(chains)
            if chains is None:
                unknown.append(f"round {index} {side.upper()}: no notes of the null OpenXR runtime in err.txt")
            elif not chains:
                unknown.append(f"round {index} {side.upper()}: the null OpenXR runtime noted no swapchain")
        if entry["a"] and entry["b"]:
            entry["same"] = entry["a"] == entry["b"]
            if not entry["same"]:
                only_a = [g for g in entry["a"] if g not in entry["b"]]
                only_b = [g for g in entry["b"] if g not in entry["a"]]
                failures.append(f"round {index}: XR images differ: A only [{describe_swapchains(only_a)}], "
                                f"B only [{describe_swapchains(only_b)}]: not the same work per frame")
        else:
            entry["same"] = None
        details.append(entry)
    warnings = []
    if unknown:
        message = ("XR image sizes not proven equal (needs AXRB_NULLXR_LOG=1 and the null OpenXR runtime on both sides): "
                   + "; ".join(unknown))
        (failures if required else warnings).append(message)
    known = [json.dumps(entry[side]) for entry in details for side in "ab" if entry[side]]
    if not failures and len(set(known)) > 1:
        warnings.append("XR images agree within every round but differ between rounds")
    return details, failures, warnings


def workload(rounds, tolerance):
    """Whether both sides did the same work per frame, round by round:
    (details, failures, warnings). The pooled medians are kept for the report."""
    details, failures, warnings = {}, [], []
    for what, field in (("main", "main_calls"), ("render", "render_calls")):
        pooled_a = [w[field] for pair in rounds for w in pair[0] if w[field] is not None]
        pooled_b = [w[field] for pair in rounds for w in pair[1] if w[field] is not None]
        entry = {"a": median(pooled_a), "b": median(pooled_b), "a_windows": len(pooled_a), "b_windows": len(pooled_b), "rounds": []}
        if entry["a"] and entry["b"] is not None:
            entry["difference_percent"] = round((entry["b"] - entry["a"]) / entry["a"] * 100, 2)
        details[what] = entry
        unchecked = []
        for index, (a_windows, b_windows) in enumerate(rounds, 1):
            name = f"round {index}: " if len(rounds) > 1 else ""
            a = [w[field] for w in a_windows if w[field] is not None]
            b = [w[field] for w in b_windows if w[field] is not None]
            pair = {"a": median(a), "b": median(b), "a_windows": len(a), "b_windows": len(b)}
            entry["rounds"].append(pair)
            if len(a) >= min(3, len(a_windows)) and len(b) >= min(3, len(b_windows)) and a and b:
                pair["difference_percent"] = round((pair["b"] - pair["a"]) / pair["a"] * 100, 2) if pair["a"] else None
                if not pair["a"] or abs(pair["b"] - pair["a"]) / pair["a"] > tolerance:
                    failures.append(f"{name}{what} thread calls per frame differ: A {pair['a']:g}, B {pair['b']:g} "
                                    f"(more than {tolerance * 100:g} %): not the same work per frame")
            elif (len(a) >= len(a_windows) / 2 and not b) or (len(b) >= len(b_windows) / 2 and not a):
                failures.append(f"{name}{what} thread is busy on one side and not among the busiest threads on the other")
            else:
                unchecked.append(index)
        if unchecked:
            where = "" if len(unchecked) == len(rounds) else f" in round {', '.join(map(str, unchecked))}"
            if what == "main":
                failures.append(f"main thread not among the busiest threads{where}; cannot check that both sides did the same work")
            else:
                warnings.append(f"render thread not among the busiest threads{where}; work per frame checked on the main thread only")
    return details, failures, warnings


def analyse(sides, tolerance, min_windows, seed=0, require_images=False):
    """`sides`: {"a": [run], "b": [run]}, a run being {"summary", "windows", "skip"}
    and "swapchains" (parse_swapchains of its err.txt; absent: not known).
    `require_images`: without the images of both sides the comparison is invalid.
    Returns the report's result part."""
    failures, warnings = [], []
    if len(sides["a"]) != len(sides["b"]) or not sides["a"]:
        failures.append(f"need the same number of runs per side (A {len(sides['a'])}, B {len(sides['b'])})")
        return {"valid": False, "failures": failures, "warnings": warnings}
    for side in "ab":
        for run in sides[side]:
            name = f"{side.upper()} {run['summary'].get('label', '?')}"
            for failure in run["summary"].get("failures", []):
                failures.append(f"{name}: {failure}")
            if run.get("legacy"):
                warnings.append(f"{name}: made by an older run_game.py; full run time, frame pacing and settings not recorded")
    skips = {run["skip"] for side in "ab" for run in sides[side]}
    if len(skips) > 1:
        failures.append(f"runs skip different numbers of windows: {sorted(skips)}")
    for key, what in (("hz", "frame pacing"), ("seconds", "run time"), ("real_xr", "OpenXR runtime")):
        values = {json.dumps(run["summary"].get(key)) for side in "ab" for run in sides[side] if key in run["summary"]}
        if len(values) > 1:
            failures.append(f"runs differ in {what}: {', '.join(sorted(values))}")
    for key in sorted(WORKLOAD_KEYS):
        values = {json.dumps({k.upper(): v for k, v in {**run["summary"].get("inherited_env", {}), **run["summary"].get("env", {})}.items()}.get(key))
                  for side in "ab" for run in sides[side] if "env" in run["summary"]}
        if len(values) > 1:
            failures.append(f"runs differ in {key}: {', '.join(sorted(values))}")
    images, image_failures, image_warnings = xr_images(sides, require_images)
    failures += image_failures
    warnings += image_warnings
    # The same stretch of the game on both sides: the same window numbers.
    count = min(len(run["windows"]) - run["skip"] for side in "ab" for run in sides[side])
    if count < max(1, min_windows):
        failures.append(f"{max(count, 0)} measurement windows common to all runs; need {max(1, min_windows)}")
        return {"valid": False, "failures": failures, "warnings": warnings, "windows_per_run": max(count, 0), "xr_images": images}
    rounds = [(a["windows"][a["skip"]:a["skip"] + count], b["windows"][b["skip"]:b["skip"] + count])
              for a, b in zip(sides["a"], sides["b"])]
    details, work_failures, work_warnings = workload(rounds, tolerance)
    failures += work_failures
    warnings += work_warnings
    long = sum(1 for pair in rounds for windows in pair for w in windows if w["seconds"] > run_game.WINDOW_SECONDS * 1.5)
    if long:
        warnings.append(f"{long} measured windows contain a stall")
    rng = random.Random(seed)
    metrics = {name: compare_metric(rounds, field, better, rng) for name, (field, better) in METRICS.items()}
    hz = next((run["summary"].get("hz") for run in sides["a"] if run["summary"].get("hz")), None)
    if hz and metrics["fps"] and max(metrics["fps"]["a"], metrics["fps"]["b"]) >= 0.97 * hz:
        warnings.append(f"frame rate is capped by --hz {hz:g}: fps says nothing, compare CPU ms per frame")
    exes = [{run["summary"].get("exe", {}).get("sha256") for run in sides[side]} for side in "ab"]
    envs = [{json.dumps(run["summary"].get("env"), sort_keys=True) for run in sides[side]} for side in "ab"]
    if None not in exes[0] | exes[1] and exes[0] == exes[1] and envs[0] == envs[1]:
        warnings.append("both sides are the same runtime with the same settings: this measures noise only")
    return {"valid": not failures, "failures": failures, "warnings": warnings, "rounds": len(rounds),
            "windows_per_run": count, "calls_per_frame": details, "xr_images": images, "metrics": metrics}


def load_run(game_key, name):
    """An existing run by label or directory."""
    path = pathlib.Path(name)
    if not path.is_dir():
        path = run_game.WORK / "runs" / (name if name.startswith(game_key + "-") else f"{game_key}-{name}")
    if not (path / "direct.log").is_file():
        raise run_game.Invalid(f"no run at {path} (direct.log missing)")
    game = run_game.GAMES[game_key]
    summary = json.loads((path / "summary.json").read_text()) if (path / "summary.json").is_file() else {}
    if summary.get("game", game_key) != game_key:
        raise run_game.Invalid(f"{path} is a run of {summary['game']}, not {game_key}")
    windows = run_game.parse((path / "direct.log").read_text(errors="replace"), game["main"], game.get("render", ()))
    legacy = "ok" not in summary
    if legacy:
        summary = dict(summary, label=summary.get("label", path.name), failures=[])
        if summary.get("exit") is not None:
            summary["failures"].append(f"game exited with code {summary['exit']}")
    return {"summary": summary, "windows": windows, "skip": summary.get("skip"), "legacy": legacy, "run": str(path),
            "swapchains": read_swapchains(path)}


def compare_directory(game_key, label):
    if not run_game.LABEL.fullmatch(label) or label.endswith("."):
        raise run_game.Invalid(f"label {label!r}: use letters, digits and . _ + = - only (no path)")
    base = (run_game.WORK / "compare").resolve()
    directory = (base / f"{game_key}-{label}").resolve()
    if directory.parent != base:
        raise run_game.Invalid(f"label {label!r} leaves {base}")
    return directory


def fresh_copy(source, target, directory):
    """`target` (inside this comparison's directory) as a copy of `source`."""
    target = target.resolve()
    if target.parent != directory.resolve():
        raise run_game.Invalid(f"{target} is outside {directory}")
    if target.exists():
        shutil.rmtree(target)
    if source.is_dir():
        # Without the translated code of earlier starts: it is large, and each
        # build makes its own (docs/hle_runtime.md).
        shutil.copytree(source, target, ignore=lambda folder, names: {"code-cache"} & set(names) if pathlib.Path(folder) == source else set())
    else:
        target.mkdir(parents=True)


def run_pairs(args, directory, execute=run_game.execute):
    game = run_game.GAMES[args.game]
    exes = {"a": run_game.resolve_exe(args.a_exe), "b": run_game.resolve_exe(args.b_exe)}
    # The null OpenXR runtime's notes, the same on both sides: the images really rendered into.
    common = {"AXRB_NULLXR_LOG": "1", **parse_env(args.env, False)}
    envs = {"a": parse_env(args.a_env, True), "b": parse_env(args.b_env, True)}
    seconds = args.seconds or game["seconds"]
    source = run_game.WORK / "data" / args.game
    sides = {"a": [], "b": []}
    for index in range(args.rounds):
        for side in ("ab" if index % 2 == 0 else "ba"):
            label = f"{args.label}-r{index + 1}{side}"
            if args.data == "copy":
                data = directory / "data"
                fresh_copy(source, data, directory)
            else:
                data = None
            options = run_game.build_parser().parse_args(
                [args.game, "--label", label, "--seconds", str(seconds), "--hz", f"{args.hz:g}", "--skip", str(args.skip),
                 "--min-windows", str(args.min_windows), "--stall-seconds", f"{args.stall_seconds:g}", "--exe", str(exes[side]),
                 "--clean-env", *(["--data", str(data)] if data else []),
                 *[f"--env={k}={v}" for k, v in {**common, **envs[side]}.items()]])
            print(f"round {index + 1}/{args.rounds} {side.upper()}: {exes[side].name} {envs[side] or ''} ({seconds} s) ...",
                  file=sys.stderr, flush=True)
            summary = execute(options)
            print("  " + json.dumps(run_game.brief(summary))[:300], file=sys.stderr, flush=True)
            windows = run_game.parse(pathlib.Path(summary["run"], "direct.log").read_text(errors="replace")
                                     if pathlib.Path(summary["run"], "direct.log").is_file() else "",
                                     game["main"], game.get("render", ()))
            sides[side].append({"summary": summary, "windows": windows, "skip": args.skip, "run": summary["run"],
                                "swapchains": read_swapchains(summary["run"])})
    if args.data == "copy" and (directory / "data").exists():
        shutil.rmtree(directory / "data")
    return sides


def table(result):
    lines = []
    if result.get("metrics"):
        lines.append(f"{'':11}{'A':>10}{'B':>10}{'B/A':>9}{'change':>9}{'95 % interval':>18}{'noise':>8}  verdict")
        for name, m in result["metrics"].items():
            if not m:
                lines.append(f"{name:11}{'-':>10}{'-':>10}  not measured in every run")
                continue
            interval = f"{m['interval95'][0]:.3f}..{m['interval95'][1]:.3f}" if m["interval95"] else "-"
            noise = f"{m['noise_percent']:.1f} %" if "noise_percent" in m else "-"
            lines.append(f"{name:11}{m['a']:>10.2f}{m['b']:>10.2f}{m['ratio']:>9.3f}{m['change_percent']:>+8.1f}%{interval:>18}{noise:>8}  {m['verdict']}")
        lines.append(f"{result['rounds']} rounds, {result['windows_per_run']} windows per run; calls per frame: " +
                     ", ".join(f"{k} A {v['a']} B {v['b']}" for k, v in result["calls_per_frame"].items()))
    images = result.get("xr_images") or []
    if images and all(entry["same"] for entry in images):
        kinds = list(dict.fromkeys(describe_swapchains(entry["a"]) for entry in images))
        lines.append("XR images, the same on both sides in every round: " + " | ".join(kinds))
    for warning in result["warnings"]:
        lines.append(f"warning: {warning}")
    for failure in result["failures"]:
        lines.append(f"INVALID: {failure}")
    return "\n".join(lines)


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("game", choices=sorted(run_game.GAMES))
    parser.add_argument("--label", default="compare")
    parser.add_argument("--a-exe", default=str(run_game.BUILD / "Release" / "axrb-direct.exe"))
    parser.add_argument("--b-exe")
    parser.add_argument("--a-env", action="append", default=[], help="setting of side A only")
    parser.add_argument("--b-env", action="append", default=[], help="setting of side B only")
    parser.add_argument("--env", action="append", default=[], help="setting of both sides")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--seconds", type=int, help="per run (default: the game's benchmark time)")
    parser.add_argument("--hz", type=float, default=20000.0, help="frame pacing of both sides (default: uncapped)")
    parser.add_argument("--skip", type=int, help="windows left out at the start (default 2, or what existing runs used)")
    parser.add_argument("--min-windows", type=int, default=6)
    parser.add_argument("--stall-seconds", type=float, default=15.0)
    parser.add_argument("--calls-tolerance", type=float, default=0.10,
                        help="largest relative difference in calls per frame that still counts as the same work")
    parser.add_argument("--data", choices=("copy", "shared"), default="copy",
                        help="copy: each run on its own copy of out/hle/data/<game>; shared: all runs in that directory")
    parser.add_argument("--a-runs", help="existing runs of side A, comma separated, instead of running")
    parser.add_argument("--b-runs")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        directory = compare_directory(args.game, args.label)
        if bool(args.a_runs) != bool(args.b_runs):
            raise run_game.Invalid("--a-runs and --b-runs go together")
        if args.a_runs:
            sides = {side: [load_run(args.game, name) for name in names.split(",") if name]
                     for side, names in (("a", args.a_runs), ("b", args.b_runs))}
            for run in sides["a"] + sides["b"]:
                run["skip"] = args.skip if args.skip is not None else (run["skip"] if run["skip"] is not None else 2)
            mode = "existing runs"
        else:
            if not args.b_exe and not args.a_env and not args.b_env:
                raise run_game.Invalid("nothing to compare: give --b-exe or --a-env/--b-env")
            if args.rounds < 1:
                raise run_game.Invalid("--rounds must be at least 1")
            args.b_exe = args.b_exe or args.a_exe
            args.skip = 2 if args.skip is None else args.skip
            missing = [f"{what}: {path}" for exe in (args.a_exe, args.b_exe)
                       for what, path, present in run_game.preflight(args.game, exe) if not present]
            if missing:
                raise run_game.Invalid("missing " + "; ".join(dict.fromkeys(missing)))
            directory.mkdir(parents=True, exist_ok=True)
            sides = run_pairs(args, directory)
            mode = "paired runs"
        result = analyse(sides, args.calls_tolerance, args.min_windows, require_images=not args.a_runs)
    except run_game.Invalid as error:
        print(f"compare: {error}", file=sys.stderr)
        return 1
    report = {"game": args.game, "label": args.label, "mode": mode, "calls_tolerance": args.calls_tolerance, **result,
              "runs": {side: [{"run": run["run"], "skip": run["skip"],
                               **{k: run["summary"].get(k) for k in ("label", "ok", "exit", "windows", "hz", "seconds", "env", "exe")}}
                              for run in sides[side]] for side in "ab"}}
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "report.json").write_text(json.dumps(report, indent=1))
    print(table(result))
    print(f"report: {directory / 'report.json'}")
    return 0 if result["valid"] else 1


if __name__ == "__main__":
    sys.exit(main())
