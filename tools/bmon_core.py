#!/usr/bin/env python3
"""Print main's bmon rings, oldest first, from a core dump.

The core dump has .data, .bss and the heap, not core 1's hot section
(.dram0.core1_hot: mmuState with the ring heads, both rings, d000Read/Write,
pbiROM...). The exit path copies that section whole into a PSRAM block
(core1HotCopy, main.cpp), which the core has; this reads the rings and heads
from it, and the freeze and wedge-detector/BRK-trap heads (core1Frozen*, wedge*).
Cores from before that copy have no core1HotCopy: nothing to print.

Usage: tools/bmon_core.py [--board 1|2|3|4] [--gdb GDB] <core.bin|core.elf> <main.elf>
  core.bin: the stash's .core.bin (a 12-byte header before the ELF core) or a
  bare ELF core. main.elf: the build that wrote it (stash/elf/<sha>.elf.gz,
  gunzipped; tools/core_app_sha.py names it).
Entries: R/W and address only (core 1 records GPIO_IN at P1; no data).
"""
import argparse
import glob
import os
import struct
import subprocess
import sys
import tempfile


def find_gdb():
    hits = sorted(glob.glob(os.path.expanduser(
        "~/.espressif/tools/xtensa-esp-elf-gdb/*/xtensa-esp-elf-gdb/bin/xtensa-esp32s3-elf-gdb")))
    return hits[-1] if hits else "xtensa-esp32s3-elf-gdb"


def gdb_values(gdb, elf, core, exprs, dumps):
    cmds = ["set pagination off"]
    for e in exprs:
        cmds.append(f"printf \"VAL %u\\n\", (unsigned)({e})")
    for path, start, end in dumps:
        cmds.append(f"dump binary memory {path} {start} {end}")
    with tempfile.NamedTemporaryFile("w", suffix=".gdb", delete=False) as f:
        f.write("\n".join(cmds) + "\n")
        script = f.name
    try:
        res = subprocess.run([gdb, "-batch", "-nx", "-x", script, elf, core],
                             capture_output=True, text=True)
        out = res.stdout
        if "No symbol" in res.stderr:
            sys.exit("the ELF lacks " + res.stderr.split('No symbol')[1].split()[0]
                     + ": a build from before the exit copied core1_hot (or the wrong ELF)")
    finally:
        os.unlink(script)
    vals = [int(l.split()[1]) for l in out.splitlines() if l.startswith("VAL ")]
    if len(vals) != len(exprs):
        sys.exit(f"gdb gave {len(vals)} of {len(exprs)} values:\n{out[-2000:]}")
    return vals


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", type=int, default=1, choices=(1, 2, 3, 4), help="BOARD_VERSION (default 1; 3 and 4 have 2's address pins)")
    ap.add_argument("--gdb", default=find_gdb())
    ap.add_argument("core")
    ap.add_argument("elf")
    a = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="bmon_core.")
    core = a.core
    with open(core, "rb") as f:
        head = f.read(16)
    if head[:4] != b"\x7fELF":
        if head[12:16] != b"\x7fELF":
            sys.exit(f"{core}: neither an ELF core nor a stash .core.bin")
        core = os.path.join(tmp, "core.elf")
        with open(a.core, "rb") as src, open(core, "wb") as dst:
            src.seek(12)
            dst.write(src.read())

    if a.board >= 2:   # A0-A13 GPIO1-14, R/W GPIO15, A14-A15 GPIO16-17
        rw_bit = 1 << 15
        addr = lambda r: ((r >> 1) & 0x3fff) | (((r >> 16) & 3) << 14)
    else:              # A0-A15 GPIO1-16, R/W GPIO17
        rw_bit = 1 << 17
        addr = lambda r: (r >> 1) & 0xffff

    names = ["(unsigned)core1HotCopy", "core1HotCopyBase", "core1HotCopySize",
             "(unsigned)&core1Hot.bmonWr - core1HotCopyBase", "(unsigned)&core1Hot.bmonRd - core1HotCopyBase",
             "(unsigned)&core1Hot.mmu.wrHead - core1HotCopyBase", "core1Frozen", "core1FrozenWrHead",
             "core1FrozenRdHead", "sizeof(core1Hot.bmonWr)/4", "sizeof(core1Hot.bmonRd)/4"]
    v = gdb_values(a.gdb, a.elf, core, names, [])
    copy, base, size, wr_off, rd_off, heads_off, frozen, fz_wr, fz_rd, wr_n, rd_n = v
    if copy == 0:
        sys.exit("core1HotCopy is null: a core from before the exit copied core1_hot (or no PSRAM block)")
    blob = os.path.join(tmp, "core1hot.bin")
    gdb_values(a.gdb, a.elf, core, [], [(blob, copy, copy + size)])
    data = open(blob, "rb").read()
    wr_head, rd_head = struct.unpack_from("<II", data, heads_off)
    wedge = None
    try:
        w = gdb_values(a.gdb, a.elf, core, ["wedgeFired", "wedgeAddr", "wedgeHits", "wedgeRdHead"], [])
        if w[0]:
            wedge = w[1:]
    except SystemExit:
        pass   # a WEDGE_DETECT=0 build
    brk = False
    if wedge:
        try:
            brk = bool(gdb_values(a.gdb, a.elf, core, ["wedgeBrk"], [])[0])
        except SystemExit:
            pass   # a build from before the BRK trap

    def ring(name, off, n, head, fz_head, det_head):
        ents = struct.unpack_from(f"<{n}I", data, off)
        print(f"{name} ring, oldest first (head {head}"
              f"{f', |F| freeze at {fz_head}' if frozen else ''}"
              f"{f', |D| detector at {det_head}' if det_head is not None else ''}):")
        line = []
        for k in range(n):
            idx = (head - n + k) & 0xffffffff
            if frozen and idx == fz_head:
                line.append("|F|")
            if det_head is not None and idx == det_head:
                line.append("|D|")
            r = ents[idx % n]
            line.append(f"{'R' if r & rw_bit else 'W'}{addr(r):04x}")
            if k % 16 == 15:
                print("  " + " ".join(line))
                line = []
        if line:
            print("  " + " ".join(line))

    if brk:
        print(f"BRK trap: JMP ($0206) at read {wedge[2]}")
    elif wedge:
        print(f"wedge detector: reads stuck at ${wedge[0]:04x} ({wedge[1]} of 64), read head {wedge[2]}")
    ring("writes", wr_off, wr_n, wr_head, fz_wr, None)
    ring("reads", rd_off, rd_n, rd_head, fz_rd, wedge[2] if wedge else None)


if __name__ == "__main__":
    main()
