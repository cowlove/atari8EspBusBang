#!/usr/bin/env python3
"""Decode a -DBUS_TRACE=1 run's bus trace (exp-deadboard).

A BUS_TRACE build's core 1 listens only (iloop_trace(), main/core1.cpp):
every bus cycle from power-on, refresh and ANTIC DMA cycles included, as one
word, printed by the exit report as "BT <index> <16 words>" lines. This
prints a summary, compares every OS ROM read with an image of the ROM (per
data line: stuck-high/stuck-low counts; per address line: how often the byte
read is the ROM's byte at the address with that line flipped; how often it
is just the byte left on the bus by the cycle before), and lists cycles.

Usage:
  tools/bus_trace.py <stash/<prefix>(.output|.)> [--rom ROM] [--list START[:COUNT]]
                     [--errors N] [--no-summary]

--rom: a 16 KB XL/XE OS image (default ~/atari-roms/REV02.ROM, the XL OS
rev 2), mapped at $C000-$CFFF and $D800-$FFFF, the self test ($D000-$D7FF
of the image) at $5000-$57FF when PORTB bit 7 is 0. The OS is taken as
enabled until the trace shows a PORTB write turning it off (the PIA's
PBCTL and DDRB are followed from their writes; at reset port B is all
inputs, pulled up: OS on).

The word: A0-15 | data<<16 | R/W<<24 (1 read) | refresh_<<25 (0: refresh) |
halt_<<26 (0: DMA) | 1<<27 early (~P1) and late address/RW samples differ |
1<<28 in A0 | 1<<29 in R/W; bit 31 set: a marker, bits 0-30 cycles lost.

-DBUS_TRACE_STOP=1 captures into a ring and stops once the CPU hasn't
written for BUS_TRACE_STOP_IDLE cycles: the summary's "last at word" is
then where the CPU stopped.
"""
import argparse
import os
import re
import sys
from collections import Counter

LINE = re.compile(r'^(?:\[\d{5}\] )?BT ([0-9a-f]{6})((?: [0-9a-f]{8})+)\s*$')


def load(path):
    prefix = re.sub(r'\.(output|)$', '', path).rstrip('.')
    out = prefix + '.output' if os.path.exists(prefix + '.output') else path
    words, header, expect = [], [], 0
    gaps = 0
    end = None
    for line in open(out, 'rb').read().decode(errors='replace').splitlines():
        m = LINE.match(line)
        if m:
            idx = int(m.group(1), 16)
            if idx != expect:
                gaps += 1
                words.extend([None] * max(0, idx - expect))
            ws = [int(w, 16) for w in m.group(2).split()]
            words.extend(ws)
            expect = idx + len(ws)
            continue
        s = re.sub(r'^\[\d{5}\] ', '', line)
        if s.startswith('BUS_TRACE_END'):
            end = int(s.split()[1])
        elif s.startswith('BUS_TRACE:') or s.startswith('BOARD_VERSION') or s.startswith('DONE'):
            header.append(s)
    return out, words, header, gaps, end


class Os:
    """The OS ROM and PORTB, followed through the trace."""

    def __init__(self, rom):
        self.rom = rom
        self.pbctl = 0
        self.ddrb = 0
        self.portb = 0xff

    def write(self, addr, d):
        if (addr & 0xff03) == 0xd303:      # the PIA repeats every 4 bytes in $D3xx
            self.pbctl = d
        elif (addr & 0xff03) == 0xd301:
            if self.pbctl & 0x04:
                self.portb = d
            else:
                self.ddrb = d

    def pb(self):
        # Inputs read high (pull-ups); outputs as written.
        return (self.portb & self.ddrb) | (~self.ddrb & 0xff)

    def expected(self, addr):
        """The OS ROM's byte at addr, or None where the ROM isn't mapped."""
        if self.rom is None:
            return None
        pb = self.pb()
        if not pb & 0x01:
            return None
        if 0xc000 <= addr < 0xd000:
            return self.rom[addr - 0xc000]
        if 0xd800 <= addr <= 0xffff:
            return self.rom[addr - 0xc000]
        if 0x5000 <= addr < 0x5800 and not pb & 0x80:
            return self.rom[0x1000 + addr - 0x5000]
        return None


def kind(w):
    if not (w >> 25) & 1:
        return 'F'      # refresh
    if not (w >> 26) & 1:
        return 'D'      # ANTIC DMA (halt_ low)
    return 'R' if (w >> 24) & 1 else 'W'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('capture')
    ap.add_argument('--rom', default=os.path.expanduser('~/atari-roms/REV02.ROM'))
    ap.add_argument('--list', default='0:200', help='START[:COUNT] cycles to list (default 0:200)')
    ap.add_argument('--errors', type=int, default=40, help='ROM read errors to list (default 40)')
    ap.add_argument('--no-summary', action='store_true')
    args = ap.parse_args()

    out, words, header, gaps, end = load(args.capture)
    rom = open(args.rom, 'rb').read() if args.rom and os.path.exists(args.rom) else None
    if rom is not None and len(rom) != 16384:
        sys.exit(f'{args.rom}: {len(rom)} bytes, not a 16 KB XL/XE OS')
    if not words:
        sys.exit(f'{out}: no BT lines')

    os_ = Os(rom)
    exp = [None] * len(words)
    for i, w in enumerate(words):
        if w is None or w >> 31:
            continue
        a, d = w & 0xffff, (w >> 16) & 0xff
        k = kind(w)
        if k == 'W':
            os_.write(a, d)
        elif k in 'RD':
            exp[i] = os_.expected(a)

    if not args.no_summary:
        for h in header:
            print(h)
        print(f'{out}: {len(words)} words{"" if end is None else f" (BUS_TRACE_END {end})"}'
              f'{f", {gaps} gaps in the BT lines (lost console output)" if gaps else ""}')
        kinds = Counter(kind(w) for w in words if w is not None and not w >> 31)
        markers = [w & 0x7fffffff for w in words if w is not None and w >> 31]
        print('cycles: %d reads, %d writes, %d refresh, %d DMA; %d markers (%d cycles lost)' % (
            kinds['R'], kinds['W'], kinds['F'], kinds['D'], len(markers), sum(markers)))
        lw = [i for i, w in enumerate(words) if w is not None and not w >> 31 and kind(w) == 'W']
        if lw:
            print('CPU writes: first at word %d, last at word %d (%d words from the end; list it with '
                  '--list %d:80)' % (lw[0], lw[-1], len(words) - 1 - lw[-1], max(0, lw[-1] - 60)))
        ew = [w for w in words if w is not None and not w >> 31 and (w >> 27) & 1]
        print('early/late address samples differ: %d cycles (A0 in %d, R/W in %d)' % (
            len(ew), sum((w >> 28) & 1 for w in ew), sum((w >> 29) & 1 for w in ew)))

        # The reset: the first reads of the RESET vector.
        for i, w in enumerate(words):
            if w is not None and not w >> 31 and kind(w) == 'R' and w & 0xffff == 0xfffc:
                lo = (w >> 16) & 0xff
                hi = (words[i + 1] >> 16) & 0xff if i + 1 < len(words) and words[i + 1] is not None else None
                nxt = words[i + 2] & 0xffff if i + 2 < len(words) and words[i + 2] is not None else None
                e = '' if rom is None else ' (the ROM has $%02x%02x)' % (rom[0x3ffd], rom[0x3ffc])
                print('first RESET vector read at cycle %d: $FFFC=%02x $FFFD=%s%s; next fetch $%s' % (
                    i, lo, '--' if hi is None else '%02x' % hi, e, '----' if nxt is None else '%04x' % nxt))
                break
        else:
            print('no read of $FFFC (the RESET vector) in the trace: the capture began after the reset?')

        if rom is not None:
            n = bad = floating = 0
            hi_bits, lo_bits = [0] * 8, [0] * 8
            addr_flip = [0] * 16
            for i, w in enumerate(words):
                e = exp[i]
                if e is None:
                    continue
                n += 1
                d = (w >> 16) & 0xff
                if d == e:
                    continue
                bad += 1
                for b in range(8):
                    if (d ^ e) >> b & 1:
                        (hi_bits if d >> b & 1 else lo_bits)[b] += 1
                a = w & 0xffff
                for b in range(16):
                    alt = os_.expected(a ^ (1 << b))   # (PORTB as at the end)
                    if alt is not None and alt == d and alt != e:
                        addr_flip[b] += 1
                prev = words[i - 1] if i else None
                if prev is not None and not prev >> 31 and (prev >> 16) & 0xff == d:
                    floating += 1
            print('OS ROM reads: %d, %d wrong (%.1f%%)' % (n, bad, 100.0 * bad / n if n else 0))
            if bad:
                print('  data line   read 1, ROM 0   read 0, ROM 1')
                for b in range(7, -1, -1):
                    print('  D%d          %8d        %8d' % (b, hi_bits[b], lo_bits[b]))
                flips = ', '.join('A%d %d' % (b, c) for b, c in enumerate(addr_flip) if c)
                print('  wrong bytes equal to the ROM byte at the address with one line flipped: %s' % (
                    flips or 'none'))
                print('  wrong bytes equal to the previous cycle\'s data (nothing driving the bus?): %d' % floating)
                shown = 0
                print('  first wrong reads: cycle addr read rom xor')
                for i, w in enumerate(words):
                    if shown >= args.errors:
                        break
                    e = exp[i]
                    if e is None or (w >> 16) & 0xff == e:
                        continue
                    d = (w >> 16) & 0xff
                    print('    %7d %s $%04x %02x %02x %02x' % (i, kind(w), w & 0xffff, d, e, d ^ e))
                    shown += 1

    start, _, count = args.list.partition(':')
    start, count = int(start, 0), int(count or '200', 0)
    if count > 0:
        print('cycle    k addr data rom  flags   (k: R read, W write, F refresh, D DMA; '
              'flags: e early/late differ, 0 in A0, w in R/W)')
    for i in range(start, min(len(words), start + count)):
        w = words[i]
        if w is None:
            print('%7d  (lost in the console output)' % i)
            continue
        if w >> 31:
            print('%7d  -- %d cycles lost (core 0 behind) --' % (i, w & 0x7fffffff))
            continue
        e = exp[i]
        d = (w >> 16) & 0xff
        rom_s = '  ' if e is None else ('%02x' % e)
        mark = '' if e is None or e == d else ' <<'
        flags = ''.join(c for c, bit in (('e', 27), ('0', 28), ('w', 29)) if (w >> bit) & 1)
        print('%7d  %s $%04x  %02x  %s   %-3s%s' % (i, kind(w), w & 0xffff, d, rom_s, flags, mark))


if __name__ == '__main__':
    main()
