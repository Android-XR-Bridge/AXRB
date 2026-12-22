"""Tests of jit_analyze.py against profiles the tests make; no game is run.

usage: python -m unittest discover -s direct/tools/hle/tests -v
"""
import contextlib
import io
import pathlib
import struct
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import jit_analyze  # noqa: E402

# libunity.so of Unity 2022.3.62f3 (arm64): (file offset, virtual address, file size).
UNITY = [(0x0, 0x0, 0x3E6AF4), (0x3E6B00, 0x3EAB00, 0xEF1C80), (0x12D8780, 0x12E0780, 0x4A288), (0x1322A10, 0x132EA10, 0x19FE0)]
# The run of out/hle/runs/northstar-audit2-profile-r3: the executable mapping.
START, END, OFFSET = 0x55D274E000, 0x55D3641000, 0x3E6000
LOAD_ADDRESS = 0x55D2364000

STP = bytes.fromhex("fe5fbda9")  # stp x30, x23, [sp, #-0x30]!
LDR = bytes.fromhex("008040f9")  # ldr x0, [x0, #0x100]
RET = bytes.fromhex("c0035fd6")
NOP = bytes.fromhex("1f2003d5")


def elf(loads, size, code=()):
    """An ELF64 file of `size` bytes with these PT_LOAD segments (a PT_DYNAMIC
    header between them) and `code`: (file offset, bytes)."""
    data = bytearray(size)
    data[:7] = b"\x7fELF\x02\x01\x01"
    struct.pack_into("<Q", data, 0x20, 64)
    struct.pack_into("<HH", data, 0x36, 56, len(loads) + 1)
    headers = [(1, *load) for load in loads]
    headers.insert(1, (2, 0x100, 0x100, 0x40))
    for i, (kind, offset, vaddr, file_size) in enumerate(headers):
        struct.pack_into("<IIQQQQQQ", data, 64 + 56 * i, kind, 5, offset, vaddr, vaddr, file_size, file_size, 0x4000)
    for offset, content in code:
        data[offset:offset + len(content)] = content
    return bytes(data)


class ElfTest(unittest.TestCase):
    def test_loads(self):
        self.assertEqual(jit_analyze.elf_loads(elf(UNITY, 4096)), UNITY)

    def test_not_a_library(self):
        data = elf(UNITY, 4096)
        self.assertEqual(jit_analyze.elf_loads(b""), [])
        self.assertEqual(jit_analyze.elf_loads(b"MZ" + data[2:]), [])
        self.assertEqual(jit_analyze.elf_loads(data[:4] + b"\x01" + data[5:]), [])  # 32-bit
        self.assertEqual(jit_analyze.elf_loads(data[:64 + 56 * 2]), [])  # program headers cut off

    def test_delta_is_the_segments(self):
        delta = jit_analyze.vaddr_delta(UNITY, OFFSET, END - START)
        self.assertEqual(delta, 0x4000)
        self.assertEqual(0x480108 + delta, 0x484108)
        self.assertEqual(jit_analyze.vaddr_delta(UNITY, 0, 0x3E7000), 0)
        self.assertEqual(jit_analyze.vaddr_delta(UNITY, 0x12D8000, 0x4B000), 0x8000)
        self.assertEqual(jit_analyze.vaddr_delta(UNITY, 0x1322000, 0x1B000), 0xC000)
        # The page two segments share goes to the one with more of it.
        self.assertEqual(jit_analyze.vaddr_delta(UNITY, 0x3E6000, 0x1000), 0)
        self.assertIsNone(jit_analyze.vaddr_delta(UNITY, 0x2000000, 0x1000))
        self.assertIsNone(jit_analyze.vaddr_delta([], 0, 0x1000))


class LocationsTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.libs = pathlib.Path(self.directory.name)
        # The function a crash was logged in, libunity.so+0x484108, at its file
        # offset; something else where the virtual address would be if it were one.
        (self.libs / "libunity.so").write_bytes(elf(UNITY, 0x490000, [(0x480108, STP + LDR + RET), (0x484108, NOP * 3)]))
        self.maps = [(START, END, OFFSET, "libunity.so"), (0x55D3FFF000, 0x55D4FFF000, 0, "[axrb-hle-code]"),
                     (0x55D5000000, 0x55D5001000, 0, "[axrb-hle-code]")]
        self.pc = LOAD_ADDRESS + 0x484108

    def tearDown(self):
        self.directory.cleanup()

    def test_virtual_address_from_the_profile(self):
        locations = jit_analyze.Locations(self.maps, {START: LOAD_ADDRESS})
        self.assertEqual(locations.where(self.pc), "libunity.so+0x484108")
        self.assertEqual(locations.code(self.pc, 12), b"")  # no library files
        self.assertEqual(locations.warnings, [])

    def test_virtual_address_from_the_library(self):
        """A profile of a runtime that wrote no load addresses."""
        locations = jit_analyze.Locations(self.maps, {}, self.libs)
        self.assertEqual(locations.where(self.pc), "libunity.so+0x484108")
        self.assertEqual(locations.where(START + 0x1000), "libunity.so+0x3eb000")

    def test_file_offset_is_marked(self):
        locations = jit_analyze.Locations(self.maps)
        self.assertEqual(locations.where(self.pc), "libunity.so+0x480108(file offset)")

    def test_guest_code_is_read_at_the_file_offset(self):
        for bases in ({START: LOAD_ADDRESS}, {}):
            locations = jit_analyze.Locations(self.maps, bases, self.libs)
            self.assertEqual(locations.code(self.pc, 12), STP + LDR + RET)
            self.assertEqual(locations.warnings, [])

    def test_code_ends_with_the_segment(self):
        locations = jit_analyze.Locations([(START, END, OFFSET, "libunity.so")], {}, self.libs)
        (self.libs / "libunity.so").write_bytes(elf([(0, 0, 0x1000), (0x3E6B00, 0x3EAB00, 0x99610)], 0x490000, [(0x480108, STP + LDR + RET)]))
        self.assertEqual(locations.code(self.pc, 64), STP + LDR)  # the segment's file content ends at 0x480110
        self.assertEqual(locations.code(self.pc + 8, 64), b"")

    def test_another_build_is_not_read(self):
        locations = jit_analyze.Locations(self.maps, {START: LOAD_ADDRESS - 0x4000}, self.libs)
        self.assertEqual(locations.where(self.pc), "libunity.so+0x488108")  # what the run had
        self.assertEqual(locations.code(self.pc, 12), b"")
        self.assertEqual(locations.where(self.pc), "libunity.so+0x488108")
        self.assertEqual(len(locations.warnings), 1)
        self.assertIn("another build", locations.warnings[0])

    def test_the_runtimes_own_code(self):
        locations = jit_analyze.Locations(self.maps, {}, self.libs)
        self.assertEqual(locations.where(0x55D3FFF000 + 0x40), "[axrb-hle-code]+0x40")
        self.assertEqual(locations.where(0x55D5000010), "[axrb-hle-code]+0x1001010")
        self.assertEqual(locations.where(0x1234), "0x1234")
        self.assertEqual(locations.code(0x55D3FFF040, 8), b"")
        self.assertEqual(locations.code(0x1234, 8), b"")

    def test_missing_library(self):
        locations = jit_analyze.Locations([(START, END, OFFSET, "libil2cpp.so")], {START: LOAD_ADDRESS}, self.libs)
        self.assertEqual(locations.where(self.pc), "libil2cpp.so+0x484108")
        self.assertEqual(locations.code(self.pc, 8), b"")
        self.assertEqual(locations.warnings, [])

    def test_not_a_library_file(self):
        (self.libs / "libunity.so").write_bytes(b"not a library")
        locations = jit_analyze.Locations(self.maps, {START: LOAD_ADDRESS}, self.libs)
        self.assertEqual(locations.code(self.pc, 8), b"")
        self.assertEqual(locations.where(self.pc), "libunity.so+0x484108")
        self.assertEqual(len(locations.warnings), 1)


class ProfileTest(unittest.TestCase):
    """A whole profile: two host blocks, one sampled on two threads."""

    HOT = 0x1F660C2BED0
    COLD = 0x1F660C2C000
    # mov rax, [r15+0x10]; mov rbx, [rax+0x100]; add rax, 4; mov [r15+0x10], rax; ret
    HOT_CODE = bytes.fromhex("498b4710" "488b9800010000" "4883c004" "49894710" "c3")
    COLD_CODE = bytes.fromhex("4889d8" "c3")  # mov rax, rbx; ret

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        root = pathlib.Path(self.directory.name)
        self.libs = root / "libs"
        self.libs.mkdir()
        (self.libs / "libunity.so").write_bytes(elf(UNITY, 0x490000, [(0x480108, STP + LDR + RET)]))
        self.profile = root / "profile.txt"
        pc = LOAD_ADDRESS + 0x484108
        (root / "profile.txt.code").write_bytes(self.HOT_CODE + self.COLD_CODE)
        lines = [f"R {self.HOT:x} {len(self.HOT_CODE)} 0",
                 f"R {self.COLD:x} {len(self.COLD_CODE)} {len(self.HOT_CODE)}",
                 f"M {START:x} {END:x} {OFFSET:x} libunity.so",
                 f"B {START:x} {LOAD_ADDRESS:x} libunity.so",
                 "X a line of a later version",
                 # Weights are microseconds. The ip is the instruction after the one that ran.
                 f"S UnityMain#4243|{self.HOT + 11:x}|{self.HOT:x}|{pc:x}|1|6000|97e699a2",   # after the guest load
                 f"S UnityMain#4243|{self.HOT + 4:x}|{self.HOT:x}|{pc:x}|1|1500|97e699a2",    # after the state load
                 f"S Job|Worker 1#4253|{self.HOT + 19:x}|{self.HOT:x}|{pc:x}|1|500|97e699a2",  # after the state store
                 f"S UnityMain#4243|{self.COLD + 3:x}|{self.COLD:x}|{pc + 0x40:x}|1|1000|0",
                 f"S UnityMain#4243|{self.COLD:x}|{0xDEAD000:x}|{pc:x}|1|1000|0"]            # its region was not written
        (root / "profile.txt.jit").write_text("\n".join(lines) + "\n")

    def tearDown(self):
        self.directory.cleanup()

    def run_tool(self, *arguments):
        out, err = io.StringIO(), io.StringIO()
        argv = sys.argv
        sys.argv = ["jit_analyze.py", str(self.profile), *arguments]
        try:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                jit_analyze.main()
        finally:
            sys.argv = argv
        return out.getvalue(), err.getvalue()

    def test_read_profile(self):
        regions, maps, bases, samples, code = jit_analyze.read_profile(self.profile)
        self.assertEqual(regions, {self.HOT: (len(self.HOT_CODE), 0), self.COLD: (len(self.COLD_CODE), len(self.HOT_CODE))})
        self.assertEqual(maps, [(START, END, OFFSET, "libunity.so")])
        self.assertEqual(bases, {START: LOAD_ADDRESS})
        self.assertEqual(len(samples), 5)
        self.assertEqual(sum(s[3] for s in samples), 10000)
        self.assertEqual(code, self.HOT_CODE + self.COLD_CODE)
        # A thread name with the separator in it keeps its fields; prefixes select.
        self.assertEqual(len(jit_analyze.read_profile(self.profile, "Job|Worker")[3]), 1)
        self.assertEqual(len(jit_analyze.read_profile(self.profile, "UnityMain")[3]), 4)

    def test_units_and_percentages(self):
        out, err = self.run_tool("--top", "5")
        self.assertEqual(err, "")
        self.assertIn("5 samples, 10 ms in translated code (10.0% without a region)", out)
        kinds = out.split("== by kind of host instruction")[1].split("== by mnemonic")[0]
        self.assertRegex(kinds, r"\n +6 +60\.0%  guest load\n")
        self.assertRegex(kinds, r"\n +2 +15\.0%  state load\n")
        self.assertRegex(kinds, r"\n +0 +5\.0%  state store\n")
        self.assertRegex(kinds, r"\n +1 +10\.0%  move\n")
        # No share exceeds the whole, and with the unattributed tenth they are all of it.
        shares = [float(m) for m in __import__("re").findall(r"([\d.]+)%  \w", kinds)]
        self.assertAlmostEqual(sum(shares), 90.0)
        blocks = out.split("== blocks: 2 sampled; the hottest")[1]
        self.assertRegex(blocks, r"\n +8 +80\.0%  \(cum 80\.0%\)  libunity\.so\+0x484108  20 host bytes\n")
        self.assertRegex(blocks, r"\n +1 +10\.0%  \(cum 90\.0%\)  libunity\.so\+0x484148  4 host bytes\n")

    def test_thread_prefix(self):
        out, _ = self.run_tool("--thread", "Job")
        self.assertIn("1 samples, 0 ms in translated code (0.0% without a region), thread prefix 'Job'", out)
        self.assertRegex(out, r"\n +0 100\.0%  state store\n")

    def test_block_with_guest_code(self):
        out, err = self.run_tool("--block", "libunity.so+0x484108", "--libs", str(self.libs))
        self.assertEqual(err, "")
        dump = out.split("---- libunity.so+0x484108: 8 ms 80.0%, 20 host bytes")[1]
        self.assertIn("   0: stp x30, x23, [sp, #-0x30]!", dump)
        self.assertIn("   4: ldr x0, [x0, #0x100]", dump)
        self.assertIn("   8: ret", dump)
        # Shares of the block: the load the sample after it stands for.
        self.assertRegex(dump, r" 75\.0%    4: mov rbx, qword ptr \[rax \+ 0x100\]")
        self.assertRegex(dump, r" 18\.8%    0: mov rax, qword ptr \[r15 \+ 0x10\]")
        self.assertRegex(dump, r"  6\.2%    f: mov qword ptr \[r15 \+ 0x10\], rax")

    def test_block_by_file_offset_is_not_found(self):
        out, _ = self.run_tool("--block", "libunity.so+0x480108")
        self.assertIn("no sampled block at libunity.so+0x480108", out)
        self.assertNotIn("----", out)

    def test_hottest_blocks(self):
        out, _ = self.run_tool("--blocks", "2")
        self.assertEqual(out.count("\n---- "), 2)
        self.assertNotIn("stp x30", out)  # no --libs: host code only


if __name__ == "__main__":
    unittest.main()
