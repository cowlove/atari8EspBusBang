#!/usr/bin/env python3
"""The RDY edge's timing against the lead-in suite's flips (2026-12-11).

With -DHALT_LEADIN=1 -DLA_TRIGGER=1, main marks one hold every
HALT_LEADIN_LA_SEC for the logic analyzer (main.cpp, leadinHold()) and logs
it: "LEADIN_LA: mark N at S s: shot ID held $XXXX, result R, onset U us, ...".
Each capture (tools/la_capture.py's CSV) then holds that hold's start: the
halting write's RDY fall, which on .1 lands 0-39 ns before PHI2 rises. This
pairs captures with marks, in order within each run (a capture's held address
must match its mark's), and prints each pair's RDY margin (ns from RDY's fall
to the next PHI2 rise; negative: it fell just after the rise) and outcome, then the margins of flipped and clean
holds side by side, per shot.

Usage: la_rdy_margin.py SLOT_DIR [--since YYYYMMDD.HHMMSS]
  SLOT_DIR: a test-pool checkout (its stash/ and traces/la.*.csv)."""
import argparse, bisect, collections, datetime, glob, os, re, sys


def stamp(name):
    m = re.search(r'(\d{8}\.\d{6})', os.path.basename(name))
    return datetime.datetime.strptime(m.group(1), '%Y%m%d.%H%M%S') if m else None


def capture_hold(fn):
    """The capture's last RDY fall before the trigger that starts a hold:
    (margin ns, held address) or None."""
    f = open(fn)
    hdr = f.readline().strip().split(',')
    ix = {n: i for i, n in enumerate(hdr)}
    if 'RDY' not in ix or 'PHI2' not in ix:
        return None
    A = [ix[f'A{i}'] for i in range(16)]
    r, ph = ix['RDY'], ix['PHI2']
    rows = [l.split(',') for l in f]
    R = [p[r] == '1' for p in rows]
    P = [p[ph] == '1' for p in rows]
    rises = [k for k in range(1, len(P)) if P[k] and not P[k - 1]]
    falls = [k for k in range(1, len(R)) if R[k - 1] and not R[k]]
    best = None
    for k in falls:
        i = bisect.bisect_left(rises, k)
        if i + 2 >= len(rises):
            continue
        # held: RDY still low two PHI2 rises later (a hold, not a one-cycle halt)
        if R[rises[i + 2] + 5]:
            continue
        margin = (rises[i] - k) * 10
        if i > 0 and k - rises[i - 1] < 15:   # fell just after PHI2 rose: a negative margin
            margin = (rises[i - 1] - k) * 10
            i -= 1
        # the held read: the commonest address of the held cycles (ANTIC's
        # DMA takes some of them: its character fetches can come first)
        cnt = collections.Counter()
        for rr in rises[i + 1:i + 201]:
            if R[min(rr + 10, len(R) - 1)]:
                break
            ad = sum(int(rows[rr + 10][A[b]]) << b for b in range(16))
            if 0xe000 <= ad < 0xe400 or ad >= 0xff00:
                continue   # ANTIC: the character set (a blank row repeats one address), refresh
            cnt[ad] += 1
        if not cnt:
            continue
        held = cnt.most_common(1)[0][0]
        best = (margin, held, k)
    return best


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('slot')
    ap.add_argument('--since', default='00000000.000000')
    a = ap.parse_args()
    since = datetime.datetime.strptime(a.since, '%Y%m%d.%H%M%S')
    runs = []
    for fn in sorted(glob.glob(os.path.join(a.slot, 'stash', '*.mainapp.output'))):
        st = stamp(fn)
        if st is None or st < since:
            continue
        marks = []
        text = open(fn, errors='replace').read()
        dedic = 'dedicated channel 3 (HALT_DEDIC)' in text
        for l in text.splitlines():
            m = re.search(r'LEADIN_LA: mark (\d+) at (\d+) s: shot (\d+) held \$([0-9a-f]+), result (\d+), onset (\d+) us, '
                          r'ctrl mode (\d+), dma (\d+)', l)
            if m:
                marks.append(dict(n=int(m.group(1)), sec=int(m.group(2)), id=int(m.group(3)), held=int(m.group(4), 16),
                                  result=int(m.group(5)), onset=int(m.group(6)), mode=int(m.group(7)), dmaoff=int(m.group(8)), dedic=dedic))
        if marks:
            runs.append((st, fn, marks))
    caps = sorted(c for c in glob.glob(os.path.join(a.slot, 'traces', 'la.*.csv')) if stamp(c) and stamp(c) >= since)
    pairs, unmatched = [], 0
    for ri, (st, fn, marks) in enumerate(runs):
        end = runs[ri + 1][0] if ri + 1 < len(runs) else datetime.datetime.max
        mi = 0
        for c in caps:
            ct = stamp(c)
            if not (st <= ct < end):
                continue
            h = capture_hold(c)
            if h is None:
                continue
            margin, held, _ = h
            # the next mark (in order) with this held address
            j = next((j for j in range(mi, len(marks)) if marks[j]['held'] == held), None)
            if j is None:
                unmatched += 1
                continue
            mi = j + 1
            pairs.append((c, margin, marks[j]))
    print(f'{len(pairs)} captures paired with marks ({unmatched} captures with a hold matched no mark)')
    for c, margin, mk in pairs:
        res = {0: 'clean', 1: 'recovered', 2: 'ENDED FLIPPED', 3: 'wrong halt', 4: 'unseen'}.get(mk['result'], '?')
        print(f"  {os.path.basename(c)}: RDY {margin:3d} ns before PHI2 rise; shot {mk['id']:2d} held ${mk['held']:04x} "
              f"{'DEDIC' if mk['dedic'] else 'apb  '} dma {'off' if mk['dmaoff'] else 'on '} mode {mk['mode']}: {res}" + (f" at {mk['onset']} us" if mk['result'] in (1, 2) else ''))
    by = collections.defaultdict(lambda: ([], []))
    for c, margin, mk in pairs:
        by[(mk['dedic'], mk['id'])][0 if mk['result'] in (1, 2) else 1].append(margin)
    print('\nper halt_ path and shot: RDY margins (ns) of flipped / clean holds (DEDIC: -DHALT_DEDIC=1)')
    for key in sorted(by):
        f, cl = by[key]
        fmt = lambda v: (f'n={len(v)} median {sorted(v)[len(v) // 2]} range {min(v)}-{max(v)}' if v else 'n=0')
        print(f"  {'DEDIC' if key[0] else 'apb  '} shot {key[1]:2d}: flipped {fmt(f)}; clean {fmt(cl)}")


if __name__ == '__main__':
    main()
