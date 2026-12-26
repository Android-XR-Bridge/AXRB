"""Translated code kept between starts (direct/src/code_store.h), from outside:
starts tests/hle/code_store_test.cpp with and without its file, and does to the
file what happens to files.

usage: test_code_store.py --program axrb-direct.exe --companion libaxrb_libc.so
                          --library libaxrb_code_store_test.so --work FOLDER [--only NAME,...]

Every start must end with the same hash and no failure, whatever became of the
file. Prints CODE_STORE_PASS at the end; about a minute.
"""

import argparse
import concurrent.futures
import os
import pathlib
import random
import re
import shutil
import struct
import subprocess
import sys
import time

HEADER = 56  # FileHeader of code_store_file.h
RUNS = 4     # at a time


class Failure(Exception):
    pass


def expect(condition, what):
    if not condition:
        raise Failure(what)


class App:
    """The guest program with a data folder of its own."""

    def __init__(self, options, name, library=None):
        self.options = options
        self.data = options.work / name
        self.library = library or options.library_copy
        shutil.rmtree(self.data, ignore_errors=True)
        self.data.mkdir(parents=True)
        self.cache = self.data / "code-cache"

    def command(self, wait_ms, extra, reachable):
        o = self.options
        return [str(o.program), "--data", str(self.data), "--hle-companion", str(o.companion), "--env", f"CODE_STORE_TEST_WAIT_MS={wait_ms}",
                *(() if reachable else ("--env", f"CODE_STORE_TEST_FOLDER={self.cache}")), *extra, "--hle", str(self.library), "--hle-entry", "axrb_code_store_test"]

    def spawn(self, mode=None, wait_ms=0, extra=(), reachable=False, translator=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith("AXRB_DIRECT_")}
        if mode is not None:
            env["AXRB_DIRECT_CODE_CACHE"] = mode
        if translator is not None:
            env["AXRB_DIRECT_TRANSLATOR"] = translator
        return subprocess.Popen(self.command(wait_ms, extra, reachable), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)

    def result(self, process):
        try:
            text = process.communicate(timeout=120)[0].decode("utf-8", "replace")
        except subprocess.TimeoutExpired:
            process.kill()
            raise Failure("does not end")
        hash_ = re.search(r"^hash (\w+)", text, re.M)
        if process.returncode or not hash_ or "code store test: 0 failure(s)" not in text:
            raise Failure(f"exit code {process.returncode:#x}\n{text[-3000:]}")
        expect(self.options.hash in (None, hash_[1]), f"hash {hash_[1]} and not {self.options.hash}")
        numbers = re.search(r"code cache: (\d+) blocks taken from it \(\d+ ms\), (\d+) added", text)
        state = re.search(r"code cache: (new|not used|off|\d+ blocks, )", text)
        return {"hash": hash_[1], "text": text, "taken": int(numbers[1]) if numbers else 0, "added": int(numbers[2]) if numbers else 0,
                "state": state[1].split()[0] if state else "", "version": re.search(r"^version (\w+)", text, re.M)[1]}

    def run(self, *args, **kw):
        return self.result(self.spawn(*args, **kw))

    # Long enough for all blocks to be in the file.
    def fill(self):
        out = self.run(wait_ms=1800)
        expect(out["state"] == "new" and out["added"] > 5000, f"nothing was stored: {out['text'][-1500:]}")
        return out

    def file(self):
        files = list(self.cache.glob("*/*.axrbcode"))
        expect(len(files) == 1, f"{len(files)} files")
        return files[0]


def starts(o):
    """Without the file, with it, compared with fresh translations, and switched off."""
    app = App(o, "starts")
    first = app.fill()
    second = app.run()
    expect(second["taken"] > 5000 and second["taken"] > first["added"] // 2, f"{second['taken']} blocks were taken, of {first['added']}")
    checked = app.run("check")
    expect(checked["taken"] > 5000, "no block was compared")
    # The next one also has what the checking run added.
    size = app.file().stat().st_size
    for _ in range(3):
        app.run("check", wait_ms=1300)
    grown = app.file().stat().st_size - size
    expect(grown < size // 4, f"the file grew by {grown} of {size} bytes")
    off = App(o, "off")
    out = off.run("0")
    expect(not off.cache.exists() and not out["state"] and not out["taken"], "switched off, and there is a store")
    return f"{first['added']} blocks stored, {second['taken']} taken, {size >> 10} KiB"


def together(o):
    """Several instances at once, without a file and with one."""
    app = App(o, "together")
    for turn in range(3):
        outs = [app.result(p) for p in [app.spawn(wait_ms=1000) for _ in range(3)]]
    expect(all(out["taken"] > 5000 for out in outs), f"{[out['taken'] for out in outs]} blocks were taken")
    app.run("check")
    return f"{[out['taken'] for out in outs]} blocks taken by three at a time"


def killed(o):
    """Ended at any moment while the file is written."""
    def one(number):
        rng = random.Random(number)
        app = App(o, f"killed{number}")
        for _ in range(8):
            process = app.spawn(wait_ms=3000)
            time.sleep(rng.uniform(0.05, 2.2))
            process.kill()
            process.wait()
        out = app.run("check", wait_ms=1300)
        out = app.run()
        expect(out["taken"] > 5000, f"{out['taken']} blocks were taken after that")
    with concurrent.futures.ThreadPoolExecutor(RUNS) as pool:
        list(pool.map(one, range(RUNS)))
    return f"{RUNS * 8} times"


def damaged(o):
    """Changed bytes, cut off, zeros, garbage: what is damaged is not used."""
    source = App(o, "damaged")
    source.fill()
    good = source.file().read_bytes()
    relative = source.file().relative_to(source.data)

    def flip(data, rng, count):
        for _ in range(count):
            data[rng.randrange(len(data))] ^= 1 << rng.randrange(8)

    def cut(data, rng, _):
        del data[rng.randrange(len(data)):]

    def zeros(data, rng, _):
        at = rng.randrange(len(data)) & ~4095
        data[at:at + 65536] = bytes(len(data[at:at + 65536]))

    def garbage(data, rng, _):
        at = rng.randrange(HEADER, len(data))
        data[at:at + 5000] = rng.randbytes(len(data[at:at + 5000]))

    def swap(data, rng, _):
        a, b = (rng.randrange(len(data) - 8192) & ~7 for _ in range(2))
        data[a:a + 4096], data[b:b + 4096] = data[b:b + 4096], data[a:a + 4096]

    def head(data, rng, _):
        data[rng.randrange(HEADER)] ^= 1 << rng.randrange(8)

    def longer(data, rng, _):
        data += rng.randbytes(100000)

    kinds = [(flip, 1), (flip, 100), (flip, 5000), (cut, 0), (cut, 0), (zeros, 0), (garbage, 0), (swap, 0), (head, 0), (longer, 0)]

    def one(number):
        rng = random.Random(number)
        change, count = kinds[number % len(kinds)]
        app = App(o, f"damaged{number}")
        data = bytearray(good)
        change(data, rng, count)
        file = app.data / relative
        file.parent.mkdir(parents=True)
        file.write_bytes(data)
        try:
            if change is head:
                expect(app.run()["state"] == "new", "a file with another header was used")
            app.run("check", wait_ms=1300 if number % 3 == 0 else 0)
            out = app.run()
            expect(change is not longer or out["taken"] > 5000, "a file with something behind it was not used")
        except Failure as failure:
            raise Failure(f"{change.__name__} {number}: {failure}")
        shutil.rmtree(app.data, ignore_errors=True)
    count = 40
    with concurrent.futures.ThreadPoolExecutor(RUNS) as pool:
        list(pool.map(one, range(count)))
    return f"{count} files"


def changed(o):
    """Another library with the name, size and time of the one the file was made for."""
    folder = o.work / "changed-library"
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    library = folder / o.library.name
    shutil.copy2(o.library, library)
    app = App(o, "changed", library)
    expect(app.fill()["version"] == "4321", "the library is not the one expected")
    before = library.stat()
    code = library.read_bytes()
    places = [m.start() for register in range(32) for m in re.finditer(re.escape(struct.pack("<I", 0x52800000 | 0x4321 << 5 | register)), code)
              if m.start() % 4 == 0]
    expect(places, "the number to change is not in the library")
    code = bytearray(code)
    for at in places:
        word, = struct.unpack_from("<I", code, at)
        struct.pack_into("<I", code, at, word + (1 << 5))
    library.write_bytes(code)
    os.utime(library, ns=(before.st_atime_ns, before.st_mtime_ns))
    app.file()  # still the same name
    for mode in (None, "check", None):
        out = app.run(mode, wait_ms=1300)
        expect(out["taken"] > 5000, "the rest of the code was not taken from the file")
        expect(out["version"] == "4322", f"version {out['version']}: code of the old library ran")
    # A version with another time has another file, and the old one goes.
    old, stranger = app.file(), app.file().with_name("stranger.txt")
    stranger.write_text("not the store's")
    os.utime(library, ns=(before.st_atime_ns, before.st_mtime_ns + 10**9))
    expect(app.fill() and app.file() != old, "the old version's file is still used")
    expect(stranger.exists(), "a file that is not the store's was deleted")
    return "its own code ran"


def refused(o):
    """The store is not wanted, no file can be made, or the app could reach it."""
    folder = o.work / "refused" / "lib"
    app = App(o, "refused")
    for out in (app.run("0"), app.run(translator="digitalis")):
        expect(not out["state"] and not app.cache.exists(), "a file was made without need")
    app.fill()
    file = app.file()
    file.unlink()
    file.mkdir()
    expect(app.run()["state"] == "not", "a folder was used as the file")
    file.rmdir()
    file.write_bytes(b"")
    file.chmod(0o444)
    out = app.run()
    file.chmod(0o666)
    expect(out["state"] == "not" and file.stat().st_size == 0, "a file that cannot be written was used")
    file.unlink()
    app.fill()
    out = app.run(extra=("--mount-ro", f"/mnt/host={app.data}"), reachable=True)
    expect(out["state"] == "off" and not out["taken"], "used, and the app can read it")
    # The library's folder is mounted, and others can name that differently.
    below = App(o, "refused/lib/data", folder / o.library.name)
    shutil.copy2(o.library, below.library)
    out = below.run(reachable=True)
    expect(out["state"] == "off", "used, and it is below the library's folder")
    link = o.work / "refused" / "link"
    if subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(app.data)], capture_output=True).returncode == 0:
        out = app.run(extra=("--mount-ro", f"/mnt/host={link}"), reachable=True)
        link.rmdir()
        expect(out["state"] == "off" and not out["taken"], "used, and the app can read it by another name")
    return "not used"


TESTS = [starts, together, killed, damaged, changed, refused]


def main():
    parser = argparse.ArgumentParser()
    for name in ("program", "companion", "library", "work"):
        parser.add_argument("--" + name, type=pathlib.Path, required=True)
    parser.add_argument("--only")
    options = parser.parse_args()
    for name in ("program", "companion", "library", "work"):
        setattr(options, name, getattr(options, name).resolve())
    # Its folder is mounted for the program, so no data folder is in it.
    options.library_copy = options.work / "library" / options.library.name
    options.library_copy.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(options.library, options.library_copy)
    options.hash = None
    options.hash = App(options, "plain").run("0")["hash"]
    failures = 0
    for test in TESTS:
        if options.only and test.__name__ not in options.only.split(","):
            continue
        started = time.monotonic()
        try:
            result = test(options)
        except Failure as failure:
            failures += 1
            result = f"FAILED: {failure}"
        print(f"{test.__name__}: {result} ({time.monotonic() - started:.1f} s)", flush=True)
    if not failures:
        shutil.rmtree(options.work, ignore_errors=True)
        print("CODE_STORE_PASS")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
