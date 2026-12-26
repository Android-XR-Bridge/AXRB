"""Translated code kept between starts (direct/src/code_store.h), from outside:
starts tests/hle/code_store_test.cpp with and without its file, and does to the
file what happens to files.

usage: test_code_store.py --program axrb-direct.exe --companion libaxrb_libc.so
                          --library libaxrb_code_store_test.so --work FOLDER [--only NAME,...]
                          [--env AXRB_DIRECT_...=VALUE]...

Every start must end with the same hash and no failure, whatever became of the
file. Prints CODE_STORE_PASS at the end; two to four minutes. --env is for all
starts, for instance --env AXRB_DIRECT_COMPACT_TABLES=check.
"""

import argparse
import concurrent.futures
import ctypes
import ctypes.wintypes
import os
import pathlib
import random
import re
import shutil
import struct
import subprocess
import sys
import time

HEADER, SESSION = 56, 16  # FileHeader and Session of code_store_file.h
RUNS = 4     # at a time
# HostFeature's bits (Dynarmic) of processors with these and nothing newer.
_SSE4 = 1 << 0 | 1 << 1 | 1 << 2 | 1 << 17                     # SSSE3, SSE4.1, SSE4.2, POPCNT
_AVX = _SSE4 | 1 << 3 | 1 << 12 | 1 << 15                      # AVX, PCLMULQDQ, AES
_AVX2 = _AVX | 1 << 4 | 1 << 13 | 1 << 14 | 1 << 18 | 1 << 19 | 1 << 20  # AVX2, F16C, FMA, BMI1, BMI2, LZCNT
PROCESSORS = {"avx2": _AVX2, "avx": _AVX, "sse4": _SSE4, "sse2": 0}


class Failure(Exception):
    pass


class NoPlace(Exception):
    """Windows has put something where the libraries go, as it does in about one of
    200 starts. That run has no store: the test starts again."""


def output(process):
    text = process.communicate(timeout=120)[0].decode("utf-8", "replace")
    if "code cache: off in this run, the libraries' addresses are in use" in text:
        raise NoPlace
    return text


def expect(condition, what):
    if not condition:
        raise Failure(what)


class App:
    """The guest program with a data folder of its own."""

    def __init__(self, options, name, library=None):
        self.options = options
        self.data = options.work / f"{name}{options.turn or ''}"
        self.library = library or options.library_copy
        shutil.rmtree(self.data, ignore_errors=True)
        self.data.mkdir(parents=True)
        self.cache = self.data / "code-cache"

    def command(self, wait_ms, extra, reachable):
        o = self.options
        return [str(o.program), "--data", str(self.data), "--hle-companion", str(o.companion), "--env", f"CODE_STORE_TEST_WAIT_MS={wait_ms}",
                *(() if reachable else ("--env", f"CODE_STORE_TEST_FOLDER={self.cache}")), *extra, "--hle", str(self.library), "--hle-entry", "axrb_code_store_test"]

    # `mode`: AXRB_DIRECT_CODE_CACHE, or None for a run without the variable.
    def spawn(self, mode="1", wait_ms=0, extra=(), reachable=False, translator=None, features=None, crash=False, options=(), program=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith("AXRB_DIRECT_")}
        env.update(item.split("=", 1) for item in (*self.options.env, *options))
        if mode is not None:
            env["AXRB_DIRECT_CODE_CACHE"] = mode
        if translator is not None:
            env["AXRB_DIRECT_TRANSLATOR"] = translator
        if features is not None:
            env["AXRB_DIRECT_HOST_FEATURES"] = f"{features:x}"
        if crash:
            extra = (*extra, "--env", "CODE_STORE_TEST_CRASH=1")
        command = self.command(wait_ms, extra, reachable)
        if program is not None:  # its libraries are beside the original
            command[0] = str(program)
            env["PATH"] = f"{self.options.program.parent}{os.pathsep}{env['PATH']}"
        return subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)

    def result(self, process):
        try:
            text = output(process)
        except subprocess.TimeoutExpired:
            process.kill()
            raise Failure("does not end")
        hash_ = re.search(r"^hash (\w+)", text, re.M)
        if process.returncode or not hash_ or "code store test: 0 failure(s)" not in text:
            raise Failure(f"exit code {process.returncode:#x}\n{text[-3000:]}")
        expect(self.options.hash in (None, hash_[1]), f"hash {hash_[1]} and not {self.options.hash}")
        numbers = re.search(r"code cache: (\d+) blocks taken from it \(\d+ ms\), (\d+) added", text)
        state = re.search(r"code cache: (new|off|\d+ blocks, )", text)
        return {"hash": hash_[1], "text": text, "taken": int(numbers[1]) if numbers else 0, "added": int(numbers[2]) if numbers else 0,
                "state": state[1].split()[0] if state else "", "thrown away": "code cache: thrown away" in text, "version": re.search(r"^version (\w+)", text, re.M)[1]}

    def run(self, *args, **kw):
        return self.result(self.spawn(*args, **kw))

    # Ends in a crash; what the log says of the store, unless a block of the file
    # was the reason: those are used from the first part of it on that is read.
    def crash(self, asked=True, **kw):
        process = self.spawn(crash=asked, **kw)
        text = output(process)
        expect(process.returncode and "failure(s)" not in text, "did not crash")
        said = re.search(r"code cache: (.*)", text)
        expect(said or not asked, "the log says nothing of the store")
        return said and said[1]

    # Until the blocks are in the file. On a busy machine the store's thread, of
    # low priority, may need more than one run for that.
    def fill(self, **kw):
        added = 0
        for _ in range(8):
            out = self.run(wait_ms=1800, **kw)
            added += out["added"]
            if added > 5000 or out["state"] != "new" and out["taken"] > 5000:
                return {**out, "added": added}
        raise Failure(f"nothing was stored: {out['text'][-1500:]}")

    # A run that takes blocks from the file: on a busy machine it may be over
    # before the file is read.
    def used(self, *args, **kw):
        for _ in range(8):
            out = self.run(*args, **kw)
            if out["taken"] > 5000:
                return out
        raise Failure(f"no blocks were taken from the file: {out['text'][-1500:]}")

    def file(self):
        files = list(self.cache.glob("*/*.axrbcode"))
        expect(len(files) == 1, f"{len(files)} files")
        return files[0]


def starts(o):
    """Without the file, with it, compared with fresh translations, and switched off."""
    app = App(o, "starts")
    added = app.fill()["added"]
    second = app.used()
    app.used("check")
    # The next one also has what the checking run added.
    size = app.file().stat().st_size
    for _ in range(3):
        app.run("check", wait_ms=1300)
    grown = app.file().stat().st_size - size
    expect(grown < size // 4, f"the file grew by {grown} of {size} bytes")
    off = App(o, "off")
    out = off.run("0")
    expect(not off.cache.exists() and not out["state"] and not out["taken"], "switched off, and there is a store")
    return f"{added} blocks stored, {second['taken']} taken, {size >> 10} KiB"


def together(o):
    """Several instances at once: one has the file, the others go without."""
    app = App(o, "together")
    for turn in range(3):
        outs = [app.result(p) for p in [app.spawn(wait_ms=2500) for _ in range(3)]]
        states = sorted(out["state"] for out in outs)
        expect(states[1:] == ["off", "off"] or states[:2] == ["new", "off"], f"{states}")
        used = [out["taken"] for out in outs if out["state"] != "off"]
    app.used("check")
    return f"{used[0]} blocks taken by one of three"


def killed(o):
    """Ended at any moment while the file is written: the next run starts another."""
    def one(number):
        rng = random.Random(number)
        app, bad = App(o, f"killed{number}"), 0
        for _ in range(6):
            process = app.spawn(wait_ms=3000)
            time.sleep(rng.uniform(0.05, 2.2))
            process.kill()
            process.wait()
            bad += 1
            out = app.run("check", wait_ms=rng.choice((0, 1300)))
            expect(out["state"] != "off" or bad > 1, f"the store is not used after one bad end:\n{out['text'][-1500:]}")
            if out["state"]:  # on a busy machine a run may be over before it has the file, and changes nothing then
                bad = 0
        app.fill()
        app.used("check")
    with concurrent.futures.ThreadPoolExecutor(RUNS) as pool:
        list(pool.map(one, range(RUNS)))
    return f"{RUNS * 6} times"


def crashed(o):
    """A run that crashes costs the file; after two in a row the next goes without."""
    app = App(o, "crashed")
    app.fill()
    expect(re.match(r"\d+ blocks", app.crash()), "the file was not used after a good end")
    out = app.run()
    expect("code cache: new, the last run did not end well" in out["text"], f"after a crash: {out['state']}")
    app.fill()
    app.used()
    app.crash()
    expect(app.crash().startswith("new, the last run did not end well"), "after one crash")
    for _ in range(2):
        expect(app.crash().startswith("off in this run, the last two runs did not end well"), "after two crashes")
    expect(app.run()["state"] == "off", "after three crashes")
    app.fill()
    app.used()
    return "another file, then none, then used again"


def checksum(data, seed):  # code_store_file.h's
    mask, k1, k2, k3 = 2**64 - 1, 0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9
    rotl = lambda v, n: (v << n | v >> (64 - n)) & mask
    round_ = lambda lane, v: rotl((lane + v * k2) & mask, 31) * k1 & mask
    words = struct.unpack(f"<{len(data) // 8}Q", data)  # only whole ones here
    value, at = (seed + k3 + len(data)) & mask, 0
    if len(words) >= 4:
        lanes = [(seed + k1 + k2) & mask, (seed + k2) & mask, seed & mask, (seed - k1) & mask]
        at = len(words) & ~3
        for i in range(at):
            lanes[i & 3] = round_(lanes[i & 3], words[i])
        for lane in lanes:
            value = ((rotl(value, 27) ^ round_(0, lane)) * k1 + k3) & mask
    for word in words[at:]:
        value = (rotl(value ^ round_(0, word), 27) * k1 + k3) & mask
    value = (value ^ value >> 33) * k2 & mask
    value = (value ^ value >> 29) * k3 & mask
    return value ^ value >> 32


def plant(file, change):
    """Changes the blocks in the file and gives them their checksums: how many."""
    data, at, count = bytearray(file.read_bytes()), HEADER + SESSION, 0
    while at + 32 <= len(data):
        _, blocks, size, _, _ = struct.unpack_from("<IIQQQ", data, at)
        record = at + 32
        for _ in range(blocks):
            location, bytes_, reserved, old = struct.unpack_from("<QIIQ", data, record)
            seed = location * 0x9E3779B97F4A7C15 % 2**64 ^ (reserved << 32 | bytes_)
            block = data[record + 24:record + 24 + bytes_]
            if not count:
                expect(checksum(block, seed) == old, "this test computes another checksum")
            if change(block):
                data[record + 24:record + 24 + bytes_] = block
                struct.pack_into("<Q", data, record + 16, checksum(block, seed))
                count += 1
            record += 24 + bytes_
        at += size
    file.write_bytes(data)
    return count


def wrong(o):
    """Blocks that are not what the translator makes, with the right checksum."""
    def parts(block):  # stored_block.h: where its references, accesses and code are
        _, _, _, _, _, _, all_words, values, runs, references, accesses = struct.unpack_from("<QIHHHHHHHHH", block)
        at = 40 + 8 * values + 8 * runs + 4 * all_words
        return at, at + 8 * references, accesses, at + 8 * references + 10 * accesses

    def harmless(block):  # an access that faults would have its block translated again, or not
        _, at, accesses, _ = parts(block)
        if accesses:
            block[at + 9] ^= 0x80
        return accesses

    def harmful(block):
        block[parts(block)[3]] = 0xCC  # int3, where the block begins
        return True

    app = App(o, "wrong")
    app.fill()
    planted = plant(app.file(), harmless)
    expect(any(app.run(wait_ms=1800)["thrown away"] for _ in range(8)), f"{planted} wrong blocks were not found")
    expect("code cache: new, the last run did not end well" in app.run(wait_ms=1800)["text"], "the file with wrong blocks is still there")
    app.fill()
    expect(not app.used(wait_ms=1200)["thrown away"], "the new file has wrong blocks in it")
    plant(app.file(), harmful)
    app.crash(asked=False)
    expect("code cache: new, the last run did not end well" in app.run(wait_ms=1800)["text"], "the file that made it crash is still there")
    app.fill()
    app.used()
    return f"{planted} blocks, found in one run; those that crash, gone after one"


def processors(o):
    """Blocks made for one processor are not used on another; each has its own."""
    def one(name):
        app, features = App(o, f"processor-{name}"), PROCESSORS[name]
        app.fill()
        out = app.run("check", features=features)
        expect(out["state"] == "new" or name == "avx2", f"{name}: another processor's blocks were used")
        app.fill(features=features)
        for mode in ("check", None):
            app.used(mode, features=features)
        expect(app.run()["state"] == "new" or name == "avx2", f"{name}: its blocks were used on this processor")
    with concurrent.futures.ThreadPoolExecutor(RUNS) as pool:
        list(pool.map(one, PROCESSORS))
    return ", ".join(PROCESSORS)


def settings(o):
    """What is noted about blocks is kept in one of two ways, and routines are made
    before or when they are needed: the same blocks for all of these."""
    kinds = {"compact": (), "maps": ("AXRB_DIRECT_COMPACT_TABLES=0",), "both compared": ("AXRB_DIRECT_COMPACT_TABLES=check",),
             "routines first": ("AXRB_DIRECT_FAST_THREAD_START=0",), "maps, routines first": ("AXRB_DIRECT_COMPACT_TABLES=0", "AXRB_DIRECT_FAST_THREAD_START=0")}

    def one(kind):
        app = App(o, f"settings-{kind}")
        app.fill(options=kinds[kind])
        for other in kinds:
            for mode in ("check", None):
                app.used(mode, options=kinds[other])
    with concurrent.futures.ThreadPoolExecutor(RUNS) as pool:
        list(pool.map(one, kinds))
    return "; ".join(kinds)


def base_of(process):
    """Where Windows has put a process's program."""
    info, base = (ctypes.c_void_p * 6)(), ctypes.c_uint64()
    handle = ctypes.c_void_p(int(process._handle))
    ctypes.WinDLL("ntdll").NtQueryInformationProcess(handle, 0, info, ctypes.sizeof(info), None)
    expect(ctypes.WinDLL("kernel32").ReadProcessMemory(handle, ctypes.c_void_p(info[1] + 16), ctypes.byref(base), ctypes.c_size_t(8), None), "no base")
    return base.value


def elsewhere(o):
    """The program lies at another address after a restart of the PC, and so does a
    copy of it: nothing in a block may depend on that."""
    app, copies = App(o, "elsewhere"), []
    app.fill()
    for number in range(3):
        copies.append(app.data / f"copy{number}.exe")
        shutil.copy(o.program, copies[-1])
    bases = set()
    for program in (o.program, *copies):
        for mode in ("check", None):
            process = app.spawn(mode, program=program)
            bases.add(base_of(process))
            expect(app.result(process)["state"] not in ("new", "off"), "the file is not used")
            app.used(mode, program=program)
    expect(len(bases) > 1, "the program lay at the same address each time")
    return f"{len(bases)} addresses"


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
    for mode in ("1", "check", "1"):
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


class ThreadEntry(ctypes.Structure):
    _fields_ = [("size", ctypes.wintypes.DWORD), ("usage", ctypes.wintypes.DWORD), ("thread", ctypes.wintypes.DWORD), ("process", ctypes.wintypes.DWORD),
                ("priority", ctypes.wintypes.LONG), ("delta", ctypes.wintypes.LONG), ("flags", ctypes.wintypes.DWORD)]


class ProcessorNumber(ctypes.Structure):
    _fields_ = [("group", ctypes.wintypes.WORD), ("number", ctypes.c_ubyte), ("reserved", ctypes.c_ubyte)]


class Region(ctypes.Structure):  # MEMORY_BASIC_INFORMATION
    _fields_ = [("base", ctypes.c_uint64), ("allocation", ctypes.c_uint64), ("allocated", ctypes.wintypes.DWORD), ("partition", ctypes.wintypes.WORD),
                ("size", ctypes.c_uint64), ("state", ctypes.wintypes.DWORD), ("protection", ctypes.wintypes.DWORD), ("type", ctypes.wintypes.DWORD)]


def windows():
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    handle, number, size = ctypes.wintypes.HANDLE, ctypes.wintypes.DWORD, ctypes.c_size_t
    for name, result, arguments in (
            ("CreateFileW", handle, [ctypes.c_wchar_p, number, number, ctypes.c_void_p, number, number, handle]),
            ("CreateFileMappingW", handle, [handle, ctypes.c_void_p, number, number, number, ctypes.c_wchar_p]),
            ("MapViewOfFile", ctypes.c_void_p, [handle, number, number, number, size]), ("UnmapViewOfFile", number, [ctypes.c_void_p]),
            ("CloseHandle", number, [handle]), ("CreateToolhelp32Snapshot", handle, [number, number]),
            ("Thread32First", number, [handle, ctypes.POINTER(ThreadEntry)]), ("Thread32Next", number, [handle, ctypes.POINTER(ThreadEntry)]),
            ("OpenThread", handle, [number, number, number]), ("OpenProcess", handle, [number, number, number]),
            ("GetThreadTimes", number, [handle] + [ctypes.POINTER(ctypes.c_uint64)] * 4),
            ("GetThreadIdealProcessorEx", number, [handle, ctypes.POINTER(ProcessorNumber)]),
            ("GetThreadDescription", ctypes.c_long, [handle, ctypes.POINTER(ctypes.c_wchar_p)]),
            ("VirtualQueryEx", size, [handle, ctypes.c_uint64, ctypes.POINTER(Region), size]),
            ("VirtualProtectEx", number, [handle, ctypes.c_uint64, size, number, ctypes.POINTER(number)]),
            ("K32GetMappedFileNameW", number, [handle, ctypes.c_uint64, ctypes.c_wchar_p, number])):
        function = getattr(k, name)
        function.restype, function.argtypes = result, arguments
    return k


def locked(o):
    """Others have the file open, for a moment or longer, mapped, or it cannot be read any more."""
    k = windows()
    READ, WRITE, DELETE, ALL = 0x80000000, 0x40000000, 0x10000, 7
    refused = ctypes.wintypes.HANDLE(-1).value

    def opened(file, access, share):
        handle = k.CreateFileW(str(file), access, share, None, 3, 0, None)
        return None if handle == refused else handle

    app = App(o, "locked")
    app.fill()
    file = app.file()
    # As a virus scanner that shares nothing, for longer than anybody waits and for a moment.
    handle = opened(file, READ, 0)
    out = app.run(wait_ms=2000)
    expect(out["state"] == "off" and "in use" in out["text"], f"nobody else could open the file: {out['state']}")
    process = app.spawn(wait_ms=1500)
    time.sleep(0.4)
    k.CloseHandle(handle)
    out = app.result(process)
    expect(out["state"] != "off", f"not waited for: {out['text'][:1500]}")
    # As one that lets others do anything.
    handle = opened(file, READ, ALL)
    app.used()  # while somebody reads it
    # While the app runs nobody can change, cut or delete it.
    process = app.spawn(wait_ms=3000)
    while process.poll() is None and (other := opened(file, WRITE, ALL)):
        k.CloseHandle(other)
        time.sleep(0.1)
    expect(process.poll() is None and not opened(file, DELETE, ALL), "the file can be changed while it is mapped")
    app.result(process)
    # Mapped by somebody: it cannot be made shorter, so no new one takes its place.
    mapping = k.CreateFileMappingW(handle, None, 2, 0, 0, None)
    view = k.MapViewOfFile(mapping, 4, 0, 0, 0)
    expect(view, "the test cannot map the file")
    out = app.run(features=0)
    expect(out["state"] == "off" and "cannot be written" in out["text"], f"mapped by somebody: {out['state']}")
    k.UnmapViewOfFile(view)
    k.CloseHandle(mapping)
    k.CloseHandle(handle)
    # A page that cannot be read (a disk that is gone): from any moment on.
    app = App(o, "unreadable")
    app.fill()
    taken = []
    for turn in range(8):
        process = app.spawn(wait_ms=2000)
        time.sleep(0.03 * turn)
        handle, name = k.OpenProcess(0x438, 0, process.pid), ctypes.create_unicode_buffer(1024)
        expect(handle, "the test cannot open the program")
        closed = 0
        while process.poll() is None and not closed:
            at, region, old = 0, Region(), ctypes.wintypes.DWORD()
            while k.VirtualQueryEx(handle, at, ctypes.byref(region), ctypes.sizeof(region)):
                if region.type == 0x40000 and region.state == 0x1000 and k.K32GetMappedFileNameW(handle, region.base, name, 1024) and name.value.endswith(".axrbcode"):
                    closed += k.VirtualProtectEx(handle, region.base, region.size, 1, ctypes.byref(old))
                at = region.base + region.size
        k.CloseHandle(handle)
        out = app.result(process)
        expect(closed, f"the file was not mapped: {out['text'][-1500:]}")
        taken.append(out["taken"])
    return f"{sorted(taken)} blocks taken before the file could not be read"


def threads_of(process):
    """Its threads now: when made, time used, processor, name."""
    k = windows()
    snapshot, entry, found = k.CreateToolhelp32Snapshot(4, 0), ThreadEntry(size=ctypes.sizeof(ThreadEntry)), []
    more = k.Thread32First(snapshot, ctypes.byref(entry))
    while more:
        if entry.process == process and (thread := k.OpenThread(0x840, 0, entry.thread)):
            times, number, name = [ctypes.c_uint64() for _ in range(4)], ProcessorNumber(), ctypes.c_wchar_p()
            if k.GetThreadTimes(thread, *map(ctypes.byref, times)) and k.GetThreadIdealProcessorEx(thread, ctypes.byref(number)):
                k.GetThreadDescription(thread, ctypes.byref(name))
                found.append((times[0].value, times[3].value, number.number, name.value or ""))
            k.CloseHandle(thread)
        more = k.Thread32Next(snapshot, ctypes.byref(entry))
    k.CloseHandle(snapshot)
    return found


def most_threads(process):
    """Its threads at the last time that all of them were there."""
    found = []
    while process.poll() is None:
        now = threads_of(process.pid)
        found = now if len(now) >= len(found) else found
        time.sleep(0.1)
    return found


STORE_THREAD = "AXRB code cache"


def off(o):
    """Nothing of it is there unless it is asked for, by --code-cache or by the
    variable, which wins. Off, a file from before is neither read nor changed."""
    ON, OFF = ("--code-cache", "on"), ("--code-cache", "off")
    app = App(o, "off")

    def nothing(mode, extra):
        process = app.spawn(mode, wait_ms=1000, extra=extra)
        names = [t[3] for t in most_threads(process)]
        out = app.result(process)
        expect(names and STORE_THREAD not in names, f"its thread is there: {names}")
        expect("code cache" not in out["text"], "the log speaks of it")
        return len(names)
    wanted = [(None, ()), (None, OFF), ("0", ON), ("", ()), ("maybe", ON)]
    counts = [nothing(*asked) for asked in wanted]
    expect(not app.cache.exists(), "it made a folder")
    for value in ("maybe", "ON", ""):
        process = app.spawn(None, extra=("--code-cache", value))
        text = output(process)
        expect(process.returncode and "--code-cache" in text and not app.cache.exists(), f"--code-cache {value!r} was taken")
    for asked in ((None, ON), ("", ON), ("1", OFF), ("check", OFF)):
        shutil.rmtree(app.cache, ignore_errors=True)
        expect(app.run(asked[0], extra=asked[1])["state"] == "new" and app.file(), f"{asked} did not turn it on")
    app.fill()
    expect(app.used(None, extra=ON)["taken"] > 5000, "not used with --code-cache on")
    file = app.file()
    before, content = file.stat(), file.read_bytes()
    k = windows()
    # Nobody else can open the file meanwhile, not even to read it.
    held = k.CreateFileW(str(file), 0x80000000, 0, None, 3, 0, None)
    expect(held and held != ctypes.c_void_p(-1).value, "cannot hold the file")
    try:
        counts += [nothing(*asked) for asked in wanted[:3]]
    finally:
        k.CloseHandle(held)
    after = file.stat()
    expect((before.st_mtime_ns, before.st_size, before.st_ctime_ns) == (after.st_mtime_ns, after.st_size, after.st_ctime_ns) and file.read_bytes() == content,
           "a file from before was changed")
    expect([p.name for p in app.cache.rglob("*")] == [file.parent.name, file.name], "something is beside the file")
    return f"no folder, no line, not one of {counts} threads"


def threads(o):
    """The store's thread takes no turn when Windows gives processors to threads:
    the first ones of the app, up to its main thread, have those they have
    without the store."""

    def processors_of(app, mode):
        process = app.spawn(mode, wait_ms=1500)
        found = most_threads(process)
        app.result(process)
        store = [t for t in found if t[3] == STORE_THREAD]
        expect(len(store) == (mode == "1"), "the store's thread is not there, or it is")
        others = sorted(t for t in found if t not in store)
        main = max(others, key=lambda t: t[1])
        expect(not store or store[0] < main, "the store's thread is not made before the main thread")
        return [t[2] for t in others[:others.index(main) + 1]]

    def one_order(orders):  # Windows makes a thread more or less for itself, before the main one
        longest = max(orders, key=len)
        return all(order == longest[:len(order)] for order in orders)
    without, with_store = ([processors_of(App(o, f"threads{turn}"), mode) for turn in range(3)] for mode in ("0", "1"))
    if not one_order(without):
        return f"not the same without the store either: {without}"
    expect(one_order(without + with_store), f"without the store {without}, with it {with_store}")
    return f"{without + with_store}"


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
    expect(app.run()["state"] == "off", "a folder was used as the file")
    file.rmdir()
    file.write_bytes(b"")
    file.chmod(0o444)
    out = app.run()
    file.chmod(0o666)
    expect(out["state"] == "off" and file.stat().st_size == 0, "a file that cannot be written was used")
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


TESTS = [off, starts, together, killed, crashed, wrong, damaged, changed, processors, settings, elsewhere, locked, threads, refused]


def main():
    parser = argparse.ArgumentParser()
    for name in ("program", "companion", "library", "work"):
        parser.add_argument("--" + name, type=pathlib.Path, required=True)
    parser.add_argument("--only")
    parser.add_argument("--env", action="append", default=[])
    options = parser.parse_args()
    for name in ("program", "companion", "library", "work"):
        setattr(options, name, getattr(options, name).resolve())
    # Its folder is mounted for the program, so no data folder is in it.
    options.library_copy = options.work / "library" / options.library.name
    options.library_copy.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(options.library, options.library_copy)
    options.hash, options.turn = None, 0
    options.hash = App(options, "plain").run("0")["hash"]
    failures = 0
    for test in TESTS:
        if options.only and test.__name__ not in options.only.split(","):
            continue
        started = time.monotonic()
        while True:
            try:
                result = test(options)
            except NoPlace:
                print(f"{test.__name__}: again, no place for the libraries", flush=True)
                options.turn += 1  # in other folders: this turn may have files open
                continue
            except Failure as failure:
                failures += 1
                result = f"FAILED: {failure}"
            break
        print(f"{test.__name__}: {result} ({time.monotonic() - started:.1f} s)", flush=True)
    if not failures:
        shutil.rmtree(options.work, ignore_errors=True)
        print("CODE_STORE_PASS")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
