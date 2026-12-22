"""Instruction-level view of a profile taken with AXRB_DIRECT_PROFILE_JIT=1.

usage: jit_analyze.py PROFILE.txt [--thread PREFIX] [--top N] [--blocks N] [--libs DIR] [--block LOCATION]

Reads PROFILE.txt.jit (samples, regions) and PROFILE.txt.code (the regions'
host code) and prints where the translated code's time goes: by kind of host
instruction, by mnemonic, and the hottest blocks disassembled (with the guest
code beside them when --libs names the directory of the game's extracted
libraries). A sample's instruction pointer is the instruction after the one
that was executing, so samples count for the preceding instruction.

Guest locations are written as in the runtime's log and the profile itself:
library+virtual address. That is not the file offset where a segment's two
differ (libunity.so+0x484108 is at file offset 0x480108), so the guest code
is read through the library's program headers. Weights are microseconds of
CPU in the files and milliseconds in the output.
"""

import argparse
import collections
import pathlib
import struct
import sys

import capstone
from capstone import x86_const as x86

JITSTATE = x86.X86_REG_R15


def classify(insn):
    """A coarse kind for one host instruction."""
    mnemonic = insn.mnemonic
    memory = [op for op in insn.operands if op.type == x86.X86_OP_MEM]
    if mnemonic.startswith("j") or mnemonic in ("call", "ret"):
        if mnemonic in ("jmp", "call") and insn.operands and insn.operands[0].type != x86.X86_OP_IMM:
            return "branch indirect"
        return "branch"
    if mnemonic.startswith("cmov") or mnemonic.startswith("set"):
        return "flags select"
    if memory and mnemonic != "lea":
        mem = memory[0].mem
        write = insn.operands[0].type == x86.X86_OP_MEM and mnemonic not in ("cmp", "test", "ucomiss", "ucomisd", "comiss", "comisd", "bt")
        if mem.base == JITSTATE:
            return "state store" if write else "state load"
        if mem.base == x86.X86_REG_RSP:
            return "spill store" if write else "spill load"
        if mem.base == x86.X86_REG_RIP:
            return "constant load"
        return "guest store" if write else "guest load"
    vector = any(op.type == x86.X86_OP_REG and x86.X86_REG_XMM0 <= op.reg <= x86.X86_REG_XMM31 for op in insn.operands)
    if vector or mnemonic.startswith("v"):
        return "vector"
    if mnemonic in ("mov", "movzx", "movsx", "movsxd", "movabs", "xchg"):
        return "move"
    if mnemonic in ("lahf", "sahf", "seto", "cmc", "stc", "clc", "pushfq", "popfq"):
        return "flags"
    return "integer"


def elf_loads(data):
    """The PT_LOAD segments of an ELF64 little-endian file: [(offset, vaddr, file size)]."""
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return []
    table, = struct.unpack_from("<Q", data, 0x20)
    entry_size, count = struct.unpack_from("<HH", data, 0x36)
    loads = []
    for i in range(count):
        at = table + i * entry_size
        if entry_size < 56 or at + 56 > len(data):
            return []
        kind, _, offset, vaddr, _, file_size = struct.unpack_from("<IIQQQQ", data, at)
        if kind == 1:
            loads.append((offset, vaddr, file_size))
    return loads


def vaddr_delta(loads, file_offset, length):
    """What to add to a file offset for its virtual address, for a mapping of
    `length` bytes from `file_offset`: the difference of the segment the mapping
    has most of (its first and last page can hold bytes of the neighbouring
    segments too). None if it has nothing of any segment."""
    best, most = None, 0
    for offset, vaddr, file_size in loads:
        overlap = min(offset + file_size, file_offset + length) - max(offset, file_offset)
        if overlap > most:
            best, most = vaddr - offset, overlap
    return best


class Locations:
    """Where guest addresses are: in which library, at which virtual address
    and at which offset of its file.

    `maps` are the profile's M lines (start, end, file offset of start, name),
    `bases` its B lines (mapping start -> the library's load address; profiles
    of older runtimes have none) and `libs` the directory of the libraries."""

    def __init__(self, maps, bases=None, libs=None):
        self.maps, self.bases, self.libs = maps, bases or {}, libs
        self.files, self.warnings = {}, []
        self.checked = set()

    def mapping(self, guest):
        for entry in self.maps:
            if entry[0] <= guest < entry[1]:
                return entry
        return None

    def file(self, name):
        """(the file's bytes, its PT_LOAD segments), or (None, []) without one."""
        if name not in self.files:
            data, loads = None, []
            path = pathlib.Path(self.libs) / name if self.libs and not name.startswith("[") else None
            if path and path.is_file():
                data = path.read_bytes()
                loads = elf_loads(data)
                if not loads:
                    self.warnings.append(f"{path}: not an ELF64 library; no guest code from it")
                    data = None
            self.files[name] = (data, loads)
        return self.files[name]

    def load_address(self, entry):
        """The address the mapping's library is loaded at, or None if unknown.
        The runtime's (from the library in memory) counts; a library file that
        maps the code elsewhere is another build, and is not read."""
        start, end, offset, name = entry
        known = self.bases.get(start)
        data, loads = self.file(name)
        delta = vaddr_delta(loads, offset, end - start)
        from_file = start - (offset + delta) if delta is not None else None
        if known is not None and from_file is not None and known != from_file and start not in self.checked:
            self.warnings.append(f"{name}: the file in {self.libs} maps its code at +0x{start - from_file:x}, "
                                 f"the run had it at +0x{start - known:x}: another build, no guest code from it")
            self.files[name] = (None, [])
        self.checked.add(start)
        return known if known is not None else from_file

    def where(self, guest):
        entry = self.mapping(guest)
        if not entry:
            return f"0x{guest:x}"
        start, end, offset, name = entry
        if name.startswith("["):  # the runtime's own code, not from a file
            return f"{name}+0x{guest - min(s for s, e, o, n in self.maps if n == name):x}"
        base = self.load_address(entry)
        if base is None:
            # Neither the profile nor a library file says: a virtual address cannot be told.
            return f"{name}+0x{offset + guest - start:x}(file offset)"
        return f"{name}+0x{guest - base:x}"

    def code(self, guest, size):
        """Up to `size` bytes of the library's file at a guest address (b"" if unknown)."""
        entry = self.mapping(guest)
        if not entry:
            return b""
        start, end, offset, name = entry
        self.load_address(entry)  # drops a file of another build
        data, loads = self.file(name)
        if data is None:
            return b""
        # The file offset of the mapping's first page plus the distance into it,
        # as far as a segment has file content there.
        at = offset + (guest - start)
        for segment_offset, vaddr, file_size in loads:
            if segment_offset <= at < segment_offset + file_size:
                return data[at:min(at + size, segment_offset + file_size)]
        return b""


def read_profile(profile, thread=""):
    """(regions, maps, bases, samples, host code) of PROFILE.jit and PROFILE.code."""
    base = pathlib.Path(profile)
    code = pathlib.Path(str(base) + ".code").read_bytes()
    regions, maps, bases, samples = {}, [], {}, []
    for line in pathlib.Path(str(base) + ".jit").read_text(errors="replace").splitlines():
        if line.startswith("R "):
            _, start, size, offset = line.split()
            regions[int(start, 16)] = (int(size), int(offset))
        elif line.startswith("M "):
            _, start, end, offset, name = line.split(" ", 4)
            maps.append((int(start, 16), int(end, 16), int(offset, 16), name))
        elif line.startswith("B "):
            _, start, load_address, name = line.split(" ", 3)
            bases[int(start, 16)] = int(load_address, 16)
        elif line.startswith("S "):
            # A thread's name can have any character; the six fields after it cannot.
            label, ip, region, guest, tier, weight, before = line[2:].rsplit("|", 6)
            if label.startswith(thread):
                samples.append((int(ip, 16), int(region, 16), int(guest, 16), int(weight)))
    return regions, maps, bases, samples, code


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("profile")
    parser.add_argument("--thread", default="", help="thread name prefix (default: all threads)")
    parser.add_argument("--top", type=int, default=25)
    parser.add_argument("--blocks", type=int, default=0, help="disassemble the N hottest blocks")
    parser.add_argument("--libs", help="directory of the game's extracted .so files, for guest disassembly")
    parser.add_argument("--block", help="disassemble the block of this guest location (lib.so+0xaddress, as printed)")
    args = parser.parse_args()

    regions, maps, bases, samples, code = read_profile(args.profile, args.thread)
    locations = Locations(maps, bases, args.libs)
    where = locations.where

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    decoded = {}

    def instructions(region):
        if region not in decoded:
            size, offset = regions[region]
            decoded[region] = list(md.disasm(code[offset:offset + size], region))
        return decoded[region]

    kinds = collections.Counter()
    mnemonics = collections.Counter()
    by_block = collections.Counter()
    block_guest = {}
    per_insn = collections.defaultdict(collections.Counter)
    total = lost = 0
    for ip, region, guest, weight in samples:
        total += weight
        if region not in regions:
            lost += weight
            continue
        previous = None
        for insn in instructions(region):
            if insn.address >= ip:
                break
            previous = insn
        if previous is None:
            insns = instructions(region)
            previous = insns[0] if insns else None
        if previous is None:
            lost += weight
            continue
        kinds[classify(previous)] += weight
        mnemonics[previous.mnemonic] += weight
        by_block[region] += weight
        block_guest[region] = guest
        per_insn[region][previous.address] += weight

    def pct(n):
        return f"{100.0 * n / max(total, 1):5.1f}%"

    print(f"{len(samples)} samples, {total / 1e3:.0f} ms in translated code ({pct(lost).strip()} without a region), thread prefix '{args.thread}'")
    print("\n== by kind of host instruction")
    for kind, n in kinds.most_common():
        print(f"{n / 1e3:9.0f} {pct(n)}  {kind}")
    print("\n== by mnemonic")
    for mnemonic, n in mnemonics.most_common(args.top):
        print(f"{n / 1e3:9.0f} {pct(n)}  {mnemonic}")
    print(f"\n== blocks: {len(by_block)} sampled; the hottest")
    cumulative = 0
    for rank, (region, n) in enumerate(by_block.most_common(args.top)):
        cumulative += n
        size = regions[region][0]
        print(f"{n / 1e3:9.0f} {pct(n)}  (cum {pct(cumulative).strip()})  {where(block_guest[region])}  {size} host bytes")

    guest_md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)

    def guest_text(guest):
        out = []
        for insn in guest_md.disasm(locations.code(guest, 4 * 64), guest):
            out.append(f"    {insn.address - guest:4x}: {insn.mnemonic} {insn.op_str}")
            if insn.mnemonic in ("b", "br", "blr", "bl", "ret", "cbz", "cbnz", "tbz", "tbnz", "svc") or insn.mnemonic.startswith("b."):
                break
        return out

    def dump(region):
        n = by_block[region]
        print(f"\n---- {where(block_guest[region])}: {n / 1e3:.0f} ms {pct(n).strip()}, {regions[region][0]} host bytes")
        for line in guest_text(block_guest[region]):
            print(line)
        print("  host:")
        for insn in instructions(region):
            w = per_insn[region].get(insn.address, 0)
            mark = f"{100.0 * w / max(n, 1):5.1f}%" if w else "      "
            print(f"  {mark} {insn.address - region:4x}: {insn.mnemonic} {insn.op_str}")

    for region, _ in by_block.most_common(args.blocks):
        dump(region)
    if args.block:
        found = False
        for region, guest in block_guest.items():
            if where(guest) == args.block:
                dump(region)
                found = True
        if not found:
            print(f"\nno sampled block at {args.block} (locations are library+0xvirtual address, as listed above)")
    for warning in locations.warnings:
        print(f"warning: {warning}", file=sys.stderr)


if __name__ == "__main__":
    main()
