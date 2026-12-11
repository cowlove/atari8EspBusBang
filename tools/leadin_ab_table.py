#!/usr/bin/env python3
"""The lead-in suite's A/B table (2026-12-11): every suite run in a test-pool
checkout's stash/, by halt_ path (APB, or -DHALT_DEDIC=1), boot configuration
(LEADIN / LEADIN64) and ANTIC's DMA during the shots (the suite's per-boot
coin flip). Per cell: runs, minutes, failures (DONE < 0, with their flags and
seconds), and flipped/shots per target from each run's exit report. The two
ctl: columns (suite v8+) are controls that should never flip: ctl:$60 main
serving a light byte (an RTS), ctl:ROM the Atari's own OS ROM ($FFFE).
The L: columns (v9+) are the same held reads with main serving $00 through
the hold and the real byte only for its last 50 us.

Usage: leadin_ab_table.py SLOT_DIR [--since YYYYMMDD.HHMMSS] [--runs]"""
import argparse, collections, glob, os, re


def target(sid, held, name):
    if sid == 47:
        return 'ctl:$60'   # v8 control: main serves a light byte
    if sid == 48:
        return 'ctl:ROM'   # v8 control: the Atari's OS ROM ($FFFE, BRK)
    if sid in (56, 57, 30):
        return {56: 'v10:$D7 $00', 57: 'v10:$D7 none', 30: 'v10:$90 DRAM'}[sid]
    if 52 <= sid <= 55:
        return {52: 'L:$DA0A', 53: 'L:cart', 54: 'L:$D7xx', 55: 'L:$90xx'}[sid]   # v9: $00 through the hold
    if held == 'da0a':
        return '$DA0A'
    if name.startswith('cart'):
        return 'cart'
    if held.startswith('d7'):
        return '$D7xx'
    return '$90xx'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('slot')
    ap.add_argument('--since', default='00000000.000000')
    ap.add_argument('--runs', action='store_true', help='list each run too')
    a = ap.parse_args()
    cells = collections.defaultdict(lambda: dict(runs=0, sec=0.0, fails=[], flips=collections.Counter(),
                                                 shots=collections.Counter()))
    for fn in sorted(glob.glob(os.path.join(a.slot, 'stash', '*.mainapp.output'))):
        base = os.path.basename(fn)
        if base[:15] < a.since:
            continue
        t = open(fn, errors='replace').read()
        if '-DHALT_LEADIN=1' not in t:
            continue
        done = re.search(r'^DONE\s+([\d.]+)\s+(-?\d+)\s+(.*)$', t, re.M)
        if not done:
            continue   # still running
        cfg = re.search(r'boot config: (LEADIN64|LEADIN)\b', t)
        dma = re.search(r'DMA off for (\d+) shots, on for (\d+)', t)
        if not cfg or not dma or (int(dma.group(1)) + int(dma.group(2))) == 0:
            key = ('?', cfg.group(1) if cfg else '?', '?')
        else:
            key = ('DEDIC' if '-DHALT_DEDIC=1' in t else 'APB',
                   cfg.group(1), 'off' if int(dma.group(1)) else 'on')
        c = cells[key]
        c['runs'] += 1
        c['sec'] += float(done.group(1))
        if int(done.group(2)) < 0:
            c['fails'].append(f'{done.group(2)}@{float(done.group(1)):.0f}s')
        for m in re.finditer(r'LEADIN:\s+(\d+) (.{36,44}?) held \$(\w+): (\d+) shots, (\d+) flipped', t):
            tg = target(int(m.group(1)), m.group(3), m.group(2).strip())
            c['shots'][tg] += int(m.group(4))
            c['flips'][tg] += int(m.group(5))
        if a.runs:
            print(f'{base[:15]} {key[0]:5} {key[1]:8} dma {key[2]:3} DONE {done.group(1):>8} {done.group(2):>3} '
                  f'{done.group(3)[:50]}')
    targets = ['$DA0A', '$D7xx', '$90xx', 'cart', 'ctl:$60', 'ctl:ROM', 'L:$DA0A', 'L:cart', 'L:$D7xx', 'L:$90xx', 'v10:$D7 $00', 'v10:$D7 none', 'v10:$90 DRAM']
    print(f"{'path':5} {'config':8} {'dma':3} {'runs':>4} {'min':>6}  failures            "
          + ''.join(f'{t:>14}' for t in targets))
    for key in sorted(cells):
        c = cells[key]
        fails = f"{len(c['fails'])}" + (f" ({', '.join(c['fails'][:3])}{'...' if len(c['fails']) > 3 else ''})"
                                         if c['fails'] else '')
        rates = ''.join((f"{100 * c['flips'][t] / c['shots'][t]:5.0f}% of{c['shots'][t]:>5}"
                         if c['shots'][t] else f"{'-':>14}") for t in targets)
        print(f"{key[0]:5} {key[1]:8} {key[2]:3} {c['runs']:4} {c['sec'] / 60:6.1f}  {fails:19.19} {rates}")


if __name__ == '__main__':
    main()
