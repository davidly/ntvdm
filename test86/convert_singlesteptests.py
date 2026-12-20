#!/usr/bin/env python3
"""
Converts the SingleStepTests 8088 JSON test corpus (V1 or V2) into the compact binary
files (.t86) that test86.cxx reads from tests/ and tests/undocumented/.

Background
----------
tests/ and tests/undocumented/ hold ~10,000 hardware-validated before/after
test cases per opcode. That data is not checked into this repo (see
.gitignore -- it's about 140 MB, or 2.4 GB as JSON) and has to be fetched and converted
separately; this script does the conversion.

The original source of this data is Tom Harte's ProcessorTests project
(github.com/TomHarte/ProcessorTests -- now archived, redirects to
github.com/SingleStepTests/ProcessorTests). The V1 8088 test set used here
was generated with Folkert van Heusden's assistance and is in that repo's
8088/v1 folder (325 gzipped files, about 850 MB).

https://github.com/SingleStepTests/8088 now holds V2, which was produced later
with different hardware. This script converts its JSON files too, and test86
passes them. sample/ holds the first 1,000 tests of each V2 file.

File format
-----------
JSON took about 770 bytes per test, mostly field names, numbers as text, and
registers and RAM that the instruction didn't change. A .t86 file holds the
same tests in about 47. All numbers are little-endian:

    "T86", 1        magic and version
    u32             number of tests, followed by that many of:

    u16 x 14        initial registers, in REG_ORDER
    u8              low 5 bits: instruction length including prefixes;
                    high 3 bits: how many NOPs follow it
    u8 x length     the instruction, which starts at cs:ip
    runs            the rest of the initial RAM
    u16             which registers changed: bit n is REG_ORDER[n]
    u16 x changed   their final values, in REG_ORDER
    runs            the RAM that changed, including addresses that were written but
                    aren't in the initial RAM

    runs is a u16 count, then for each run of consecutive addresses a u24
    address, a u8 length, and that many bytes.

As in the JSON, a file's name starts with its opcode, which test86 relies on.
Names, hashes, bus cycles and the (always empty) queue aren't kept: test86
reports failures by test number and disassembles the instruction. Test n is the
nth test of the JSON file. --show prints one.

Upstream has two forms of V1: some copies repeat unchanged registers and RAM in
`final`, and some list only what changed. Both work. Every file is decoded
again after it is written and compared with the JSON.

Usage
-----
    git clone --depth 1 --filter=blob:none --sparse https://github.com/SingleStepTests/ProcessorTests
    git -C ProcessorTests sparse-checkout set 8088/v1
    python3 convert_singlesteptests.py ProcessorTests/8088/v1 --split

    python3 convert_singlesteptests.py <source-dir> [output-dir] [--split] [--first=N]
    python3 convert_singlesteptests.py --show tests/00.t86 701
<source-dir> should contain the upstream *.json.gz (or already decompressed
*.json) files directly, or *.t86 files. --first=N keeps only the first N tests
of each file. output-dir defaults to `tests` next to this script.

Every converted opcode file is written flat into output-dir; this repo's
own split into tests/undocumented/ (see UNDOCUMENTED_OPCODES below) is
purely this project's own organizational choice for readability, not an
upstream distinction -- runall.py globs both tests/*.json and
tests/undocumented/*.json, so a single flat directory works identically as
far as the test runner is concerned. Pass --split to reproduce the same
split this repo uses.
"""
import gzip
import itertools
import json
import os
import re
import struct
import sys
from concurrent.futures import ProcessPoolExecutor

# The subset of opcode files this repo happens to keep separate in
# tests/undocumented/ purely for readability -- not an upstream distinction.
UNDOCUMENTED_OPCODES = {
    "0F", "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "6A",
    "6B", "6C", "6D", "6E", "6F", "C0", "C1", "C8", "C9", "D0.6", "D1.6",
    "D2.6", "D3.1", "D3.5", "D3.6", "D6", "F6.1", "F7.1", "FF.7",
}

# Upstream test files are named for their opcode, with a ModRM reg field for group opcodes (00, D0.6).
# v1 also holds metadata.json, which isn't a test file. test86 needs the opcode in the file name too.
OPCODE_FILE = re.compile(r"^[0-9A-F]{2}(\.[0-7])?\.(json(\.gz)?|t86)$")

REG_ORDER = ["ax", "bx", "cx", "dx", "cs", "ss", "ds", "es",
             "sp", "bp", "si", "di", "ip", "flags"]


MAGIC = b"T86\x01"
NOP = 0x90


def code_address(regs, offset):
    return ((regs["cs"] << 4) + ((regs["ip"] + offset) & 0xffff)) & 0xfffff


def normalize(test):
    """The parts of a JSON test that are kept: (initial regs, final regs, bytes, initial ram, final ram)."""
    initial, final = test["initial"], test["final"]
    regs = {r: initial["regs"][r] for r in REG_ORDER}
    ram = {addr: value for addr, value in initial["ram"]}
    final_ram = {addr: value for addr, value in final["ram"]}
    return regs, {**regs, **final["regs"]}, list(test["bytes"]), ram, {**ram, **final_ram}


def encode_runs(ram):
    runs = []
    for addr, value in sorted(ram.items()):
        if runs and addr == runs[-1][0] + len(runs[-1][1]) and len(runs[-1][1]) < 255:
            runs[-1][1].append(value)
        else:
            runs.append((addr, bytearray([value])))
    return struct.pack("<H", len(runs)) + b"".join(
        struct.pack("<I", addr)[:3] + bytes([len(values)]) + values for addr, values in runs)


def encode_test(regs, final_regs, code, ram, final_ram):
    rest = dict(ram)
    for i, value in enumerate(code):
        if rest.pop(code_address(regs, i), None) != value:
            raise ValueError("the instruction isn't in ram at cs:ip")
    nops = 0
    while nops < 7 and rest.get(code_address(regs, len(code) + nops)) == NOP:
        del rest[code_address(regs, len(code) + nops)]
        nops += 1
    if len(code) > 31:
        raise ValueError("instruction too long")
    changed = [n for n, r in enumerate(REG_ORDER) if final_regs[r] != regs[r]]
    return b"".join([
        struct.pack("<14H", *(regs[r] for r in REG_ORDER)),
        bytes([len(code) | nops << 5]), bytes(code), encode_runs(rest),
        struct.pack("<H", sum(1 << n for n in changed)),
        b"".join(struct.pack("<H", final_regs[REG_ORDER[n]]) for n in changed),
        encode_runs({addr: value for addr, value in final_ram.items() if ram.get(addr) != value})])


def decode_file(path):
    """Yields each test in a .t86 file in the form normalize() returns."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != MAGIC:
        raise ValueError("%s isn't a .t86 file" % path)
    pos = 8

    def take(fmt):
        nonlocal pos
        values = struct.unpack_from("<" + fmt, data, pos)
        pos += struct.calcsize("<" + fmt)
        return values

    def take_runs():
        ram = {}
        for _ in range(take("H")[0]):
            low, high, length = take("HBB")
            for i, value in enumerate(take("%dB" % length)):
                ram[(high << 16 | low) + i] = value
        return ram

    for _ in range(struct.unpack_from("<I", data, 4)[0]):
        regs = dict(zip(REG_ORDER, take("14H")))
        lengths = take("B")[0]
        code = list(take("%dB" % (lengths & 31)))
        ram = {code_address(regs, i): value for i, value in enumerate(code + [NOP] * (lengths >> 5))}
        ram.update(take_runs())
        changed = take("H")[0]
        final_regs = {r: take("H")[0] if changed >> n & 1 else regs[r] for n, r in enumerate(REG_ORDER)}
        yield regs, final_regs, code, ram, {**ram, **take_runs()}
    if pos != len(data):
        raise ValueError("%s has extra data at the end" % path)


def convert_file(src_path, dst_path, first=None):
    if src_path.endswith(".t86"):
        tests = list(itertools.islice(decode_file(src_path), first))
    else:
        opener = gzip.open if src_path.endswith(".gz") else open
        with opener(src_path, "rt") as f:
            tests = [normalize(t) for t in json.load(f)[:first]]
    # Write under another name first, so an interrupted run doesn't leave a partial file.
    temp_path = dst_path + ".tmp"
    with open(temp_path, "wb") as f:
        f.write(MAGIC + struct.pack("<I", len(tests)))
        for t in tests:
            f.write(encode_test(*t))
    if list(decode_file(temp_path)) != tests:
        raise ValueError("%s doesn't decode back to %s" % (temp_path, src_path))
    os.replace(temp_path, dst_path)
    return len(tests)


def show(path, number):
    for n, (regs, final_regs, code, ram, final_ram) in enumerate(decode_file(path), 1):
        if n == number:
            print(json.dumps({
                "bytes": code,
                "initial": {"regs": regs, "ram": sorted(ram.items())},
                "changed": {"regs": {r: v for r, v in final_regs.items() if v != regs[r]},
                            "ram": sorted((a, v) for a, v in final_ram.items() if v != ram.get(a))}}))
            return
    sys.exit("%s has no test %d" % (path, number))


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        print(__doc__)
        sys.exit(1)
    if "--show" in sys.argv:
        show(args[0], int(args[1]) if len(args) > 1 else 1)
        return
    src_dir = args[0]
    dst_dir = args[1] if len(args) > 1 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "tests")
    split_undocumented = "--split" in sys.argv
    first = next((int(a[len("--first="):]) for a in sys.argv if a.startswith("--first=")), None)

    os.makedirs(dst_dir, exist_ok=True)
    undoc_dir = os.path.join(dst_dir, "undocumented")
    if split_undocumented:
        os.makedirs(undoc_dir, exist_ok=True)

    src_files = sorted(f for f in os.listdir(src_dir) if OPCODE_FILE.match(f))
    if not src_files:
        print(f"no opcode .json, .json.gz or .t86 files found in {src_dir}")
        sys.exit(1)

    jobs = []
    # Each worker holds one file's tests, up to a few hundred MB, so don't use every core.
    with ProcessPoolExecutor(min(8, os.cpu_count() or 1)) as pool:
        for fname in src_files:
            base = re.sub(r"\.(json(\.gz)?|t86)$", "", fname)
            target_dir = undoc_dir if (split_undocumented and base in UNDOCUMENTED_OPCODES) else dst_dir
            dst_path = os.path.join(target_dir, base + ".t86")
            jobs.append((fname, dst_path, pool.submit(convert_file, os.path.join(src_dir, fname), dst_path, first)))
        total = 0
        for i, (fname, dst_path, job) in enumerate(jobs, 1):
            total += job.result()
            print(f"[{i}/{len(jobs)}] {fname} -> {dst_path}", flush=True)

    print(f"done: {len(jobs)} files, {total} tests written under {dst_dir}")


if __name__ == "__main__":
    main()
