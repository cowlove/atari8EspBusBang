#!/usr/bin/env python3
"""The light byte's A/B (2026-12-12, -DHALT_LIGHT=2; tools/testpool_run.sh's
LIGHT): every run in each slot's stash/ with a "HALT_HOLD: LIGHT n this boot"
line, by arm (light on/off): runs, minutes, failures (DONE < 0, by flag),
holds, lit and unlit holds (main serving the held byte or not), holds that
ended flipped / recovered (main's own classing), and the strict rule's flips.

Usage: light_ab_table.py SLOT_DIR... [--since YYYYMMDD.HHMMSS] [--runs]"""
import argparse, collections, glob, os, re

ap = argparse.ArgumentParser()
ap.add_argument('slots', nargs='+')
ap.add_argument('--since', default='00000000.000000')
ap.add_argument('--runs', action='store_true')
a = ap.parse_args()
for slot in a.slots:
    cells = collections.defaultdict(lambda: collections.Counter())
    fails = collections.defaultdict(collections.Counter)
    for fn in sorted(glob.glob(os.path.join(slot, 'stash', '*.mainapp.output'))):
        base = os.path.basename(fn)
        if base[:15] < a.since:
            continue
        txt = open(fn, errors='replace').read()
        m = re.search(r'HALT_HOLD: LIGHT (\d) this boot', txt)
        if not m:
            continue
        arm = 'on ' if m.group(1) == '1' else 'off'
        d = re.search(r'^(?:\[\d{5}\] )?DONE\s+([\d.]+)\s+(-?\d+)', txt, re.M)
        c = cells[arm]
        c['runs'] += 1
        if d:
            c['sec'] += float(d.group(1))
            if int(d.group(2)) < 0:
                c['fail'] += 1
                fails[arm][d.group(2)] += 1
        else:
            c['nodone'] += 1
        h = re.search(r'HALT_HOLD: (\d+) holds of \d+ us .*?, (\d+) flips seen', txt)
        if h:
            c['holds'] += int(h.group(1)); c['strict'] += int(h.group(2))
        l = re.search(r'HALT_HOLD: LIGHT \d \(knob \d\): (\d+) holds lit, (\d+) unlit', txt)
        if l:
            c['lit'] += int(l.group(1)); c['unlit'] += int(l.group(2))
        e = re.search(r'HALT_HOLD: by the held address: (\d+) holds ended flipped, (\d+) recovered', txt)
        if e:
            c['ended'] += int(e.group(1)); c['recov'] += int(e.group(2))
        if a.runs:
            print(f'  {base[:15]} light {arm} {d.group(0).split()[-2:] if d else "no DONE"} '
                  f'holds {h.group(1) if h else "?"} ended {e.group(1) if e else "?"}')
    print(f'=== {slot}')
    print('light runs    min  failures            holds    lit  unlit  ended-flipped  recovered  strict')
    for arm in ('on ', 'off'):
        c = cells[arm]
        if not c['runs']:
            continue
        f = f"{c['fail']}" + (' (' + ', '.join(f'{k} x{v}' for k, v in fails[arm].most_common()) + ')' if c['fail'] else '')
        print(f"{arm}  {c['runs']:5} {c['sec'] / 60:6.0f}  {f:18} {c['holds']:6} {c['lit']:6} {c['unlit']:6}"
              f"  {c['ended']:13}  {c['recov']:9}  {c['strict']:6}" + (f"  ({c['nodone']} still running)" if c['nodone'] else ''))
