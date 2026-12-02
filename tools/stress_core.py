#!/usr/bin/env python3
"""Read the Atari's memory out of a main core dump, and decode stress.c's state.

When main serves the Atari's base RAM, a core dump of main (stash/<prefix>
.core.bin, written after a failure exit; CONFIG_ESP_COREDUMP_CAPTURE_DRAM)
holds that RAM. This finds where each Atari page lives in main's memory from
the run's exit report (the "0000   0x3fca6480   (basemem at ...)" map in
<prefix>.output), and prints:

  - stress.c's RAM test state (spiffs/stress.c, memtestRound()): the round,
    region, bank, and the page under test with its parameters (mtW), the
    error counts;
  - the OS-off trap's record (mtInstallTrap()): the first NMI, RESET or
    IRQ/BRK taken with the OS ROM off, its registers, pushed P and PC (a
    BRK's PC is its address + 2), S and PORTB;
  - the RAM vectors under the OS, $0000-$0003, the top of the stack;
  - with --dump ADDR[:LEN] (hex), any Atari memory.

Usage:
  tools/stress_core.py <stash/<prefix>(.core.bin|.output|.)> [--elf <stress.rom.elf>]
                       [--dump 0800:40 ...]

--elf defaults to the capture's checkout's spiffs/.build/stress.rom.elf:
symbols move between builds, so it must be the build the run booted (the
tool warns when the ELF is newer than the run). Without stress (another
cartridge), use --no-stress and --dump.
"""
import argparse
import gzip
import os
import re
import struct
import sys


def load_core(path):
    data = open(path, 'rb').read()
    if path.endswith('.gz'):
        data = gzip.decompress(data)
    off = data.find(b'\x7fELF')
    if off < 0:
        sys.exit(f'{path}: no ELF core in it')
    e = data[off:]
    phoff, = struct.unpack_from('<I', e, 28)
    phentsize, phnum = struct.unpack_from('<HH', e, 42)
    segs = []
    for i in range(phnum):
        p_type, p_off, p_va, _, p_fs, _, _, _ = struct.unpack_from('<8I', e, phoff + i * phentsize)
        if p_type == 1:          # PT_LOAD
            segs.append((p_va, p_fs, p_off))
    return e, segs


def elf_symbols(path):
    """{name: value} from an ELF32 little-endian symbol table."""
    e = open(path, 'rb').read()
    shoff, = struct.unpack_from('<I', e, 32)
    shentsize, shnum = struct.unpack_from('<HH', e, 46)
    sections = [struct.unpack_from('<10I', e, shoff + i * shentsize) for i in range(shnum)]
    syms = {}
    for sh in sections:
        if sh[1] != 2:           # SHT_SYMTAB
            continue
        strtab = sections[sh[6]]
        for j in range(sh[5] // 16):
            st_name, st_value, _, _, _, _ = struct.unpack_from('<IIIBBH', e, sh[4] + j * 16)
            end = e.index(b'\0', strtab[4] + st_name)
            name = e[strtab[4] + st_name:end].decode(errors='replace')
            if name:
                syms[name] = st_value
    return syms


def memory_map(output_path):
    """[(atari start, host address or None, description)] from the exit report's first map."""
    entries = []
    started = False
    for line in open(output_path, 'rb').read().decode(errors='replace').splitlines():
        m = re.match(r'^([0-9a-f]{4})   0x([0-9a-f]{8})   \((.*)\)', line)
        if m:
            start = int(m.group(1), 16)
            if started and start <= entries[-1][0]:
                break            # the next map
            started = True
            host = int(m.group(2), 16) if m.group(3).startswith('basemem') else None
            entries.append((start, host, m.group(3)))
        elif started and line.strip() != '...':
            break
    return entries


class AtariMem:
    def __init__(self, core, segs, mapping):
        self.core, self.segs, self.mapping = core, segs, mapping

    def host(self, addr):
        found = None
        for start, host, _ in self.mapping:
            if start <= addr:
                found = (start, host)
        if not found or found[1] is None:
            return None
        return found[1] + addr - found[0]

    def read(self, addr, n=1):
        out = bytearray()
        for a in range(addr, addr + n):
            h = self.host(a & 0xffff)
            b = None
            if h is not None:
                for va, fs, off in self.segs:
                    if va <= h < va + fs:
                        b = self.core[off + h - va]
                        break
            if b is None:
                return None
            out.append(b)
        return bytes(out)

    def u(self, addr, n=1):
        b = self.read(addr, n)
        return None if b is None else int.from_bytes(b, 'little')


def hexs(b):
    return '(not in the core: native RAM or unmapped)' if b is None else b.hex(' ')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('capture', help='stash/<prefix>.core.bin, <prefix>.output, or <prefix>.')
    ap.add_argument('--elf', help='the run\'s stress.rom.elf')
    ap.add_argument('--no-stress', action='store_true', help='not a stress run: --dump only')
    ap.add_argument('--dump', action='append', default=[], help='ADDR[:LEN] in hex (default LEN 10)')
    args = ap.parse_args()

    prefix = re.sub(r'\.(core\.bin(\.gz)?|output|)$', '', args.capture)
    prefix = prefix.rstrip('.')
    core_path = next((p for p in (prefix + '.core.bin', prefix + '.core.bin.gz') if os.path.exists(p)), None)
    output_path = prefix + '.output'
    if not core_path or not os.path.exists(output_path):
        sys.exit(f'need {prefix}.core.bin and {prefix}.output')
    core, segs = load_core(core_path)
    mapping = memory_map(output_path)
    if not mapping:
        sys.exit(f'{output_path}: no memory map in the exit report')
    mem = AtariMem(core, segs, mapping)

    if not args.no_stress:
        elf = args.elf or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(output_path))),
                                       'spiffs', '.build', 'stress.rom.elf')
        if os.path.getmtime(elf) > os.path.getmtime(output_path):
            print(f'warning: {elf} is newer than the run: its symbols may not match', file=sys.stderr)
        sym = elf_symbols(elf)
        w = sym['mtW']
        W = mem.read(w, 0x100)
        if W is None:
            sys.exit('the RAM test workspace (mtW) is not in the core')
        region = mem.u(sym['mtRegion'])
        print('RAM test: round %d, region %s, bank %d; %d errors (bits %02x), %d logged' % (
            mem.u(sym['mtRound']), repr(chr(region)) if region else '-', mem.u(sym['mtBank']),
            mem.u(sym['mtErrors'], 4), mem.u(sym['mtBitsAll']), mem.u(sym['mtLogged'])))
        print('  page under test (mtW): flags %02x page $%02x lo %02x end %02x PORTB %02x '
              'patterns %d save $%02x00; this page: %d errors' % (
                  W[0], W[1], W[2], W[3], W[4], W[5], W[12], W[14] | W[15] << 8))
        rec = W[0xa0:0xb0]
        kinds = {1: 'NMI', 2: 'RESET', 3: 'IRQ/BRK'}
        if rec[0] == 0xa5:
            pc = rec[6] | rec[7] << 8
            what = kinds.get(rec[1], '?%d' % rec[1])
            brk = ' (B set: a BRK at $%04x)' % ((pc - 2) & 0xffff) if what == 'IRQ/BRK' and rec[5] & 0x10 else ''
            print('OS-off trap: %s, A %02x X %02x Y %02x P %02x PC $%04x%s S %02x PORTB %02x' % (
                what, rec[2], rec[3], rec[4], rec[5], pc, brk, rec[8], rec[10]))
        else:
            print('OS-off trap: not taken (record: %s)' % rec[:11].hex(' '))
        for name in ('swapErrors', 'osErrors', 'cartBankErrors', 'memErrors'):
            if name in sym:
                print('  %s %d' % (name, mem.u(sym[name], 4)))

    print('RAM vectors under the OS, $FFFA-$FFFF:', hexs(mem.read(0xfffa, 6)))
    print('$0000-$0003:', hexs(mem.read(0, 4)), '  $01F0-$01FF:', hexs(mem.read(0x1f0, 16)))
    for d in args.dump:
        addr, _, n = d.partition(':')
        addr, n = int(addr, 16), int(n or '10', 16)
        for a in range(addr, addr + n, 16):
            print('%04x: %s' % (a, hexs(mem.read(a, min(16, addr + n - a)))))


if __name__ == '__main__':
    main()
