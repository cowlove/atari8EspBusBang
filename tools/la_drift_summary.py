#!/usr/bin/env python3
"""Per-address-bit drift across a slot's long-hold analyzer captures
(2026-12-11), from tools/la_hold_drift.py's analysis of each: how many holds
each bit drifted in, its onsets (min / median / max), and the same split by
held-address class. A bit's onset is its first window with half or more of
the held 6502's samples flipped.

Usage: la_drift_summary.py SLOT_DIR|CAPTURE.csv... [--since YYYYMMDD.HHMMSS]
                           [--freq HZ] [--win-ms MS] [--trigger-row N] [--holds] [--by-shot]
  SLOT_DIR: a test-pool checkout (its traces/la.*.csv)
  --holds: one line per hold too (held address, length, onsets)
  --no-cache: analyze every capture afresh (by default each result is kept in
             <traces>/la_drift_cache.json, keyed by name, size, mtime and the
             analysis options, so a capture is analyzed once)
  --by-shot: pair each capture with its run's LEADIN_LA: mark (in order within
             the run, by held address, as la_rdy_margin.py; SLOT_DIR's
             stash/), and summarize per suite shot (its exit-report name)"""
import argparse, collections, glob, json, os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import la_hold_drift  # noqa: E402


def held_class(a):
    if a == 0xda0a:
        return '$DA0A (PBI ROM, MPD)'
    if 0xa000 <= a < 0xc000:
        return 'cartridge'
    if 0xd600 <= a < 0xd800:
        return '$D6-$D7xx'
    if a >= 0xc000:
        return 'OS ROM / high'
    return 'RAM'


def stamp(name):
    import datetime
    m = re.search(r'(\d{8}\.\d{6})', os.path.basename(name))
    return datetime.datetime.strptime(m.group(1), '%Y%m%d.%H%M%S') if m else None


def load_marks(slot, since):
    """[(run start, [(shot id, held, result)])] per run, and {id: name}."""
    import datetime
    runs, names = [], {}
    lim = datetime.datetime.strptime(since, '%Y%m%d.%H%M%S')
    for fn in sorted(glob.glob(os.path.join(slot, 'stash', '*.mainapp.output'))):
        st = stamp(fn)
        if st is None or st < lim:
            continue
        marks = []
        for line in open(fn, errors='replace'):
            m = re.search(r'LEADIN_LA: mark \d+ at \d+ s: shot (\d+) held \$([0-9a-f]+), result (\d+)', line)
            if m:
                marks.append((int(m.group(1)), int(m.group(2), 16), int(m.group(3))))
                continue
            m = re.search(r'LEADIN:\s+(\d+) (.{36,44}?) held \$', line)
            if m:
                names[int(m.group(1))] = m.group(2).strip()
        if marks:
            runs.append((st, marks))
    return runs, names


class Cache:
    """Per-capture results by name, size, mtime and options, one JSON file per
    traces directory. A capture still being written changes size or mtime."""

    def __init__(self, enabled, opts):
        self.enabled, self.opts, self.files, self.dirty = enabled, opts, {}, set()

    def _load(self, d):
        if d not in self.files:
            try:
                self.files[d] = json.load(open(os.path.join(d, 'la_drift_cache.json')))
            except (OSError, ValueError):
                self.files[d] = {}
        return self.files[d]

    def get(self, f, compute):
        if not self.enabled:
            return compute()
        st = os.stat(f)
        key = f'{os.path.basename(f)}|{st.st_size}|{int(st.st_mtime)}|{self.opts}'
        d = os.path.dirname(os.path.abspath(f))
        c = self._load(d)
        if key not in c:
            try:
                r = compute()
                c[key] = dict(held=r['held'], hold_ms=r['hold_ms'], onsets={str(b): ms for b, ms in r['onsets'].items()})
            except la_hold_drift.NoHold:
                c[key] = None
            except (KeyError, ValueError, IndexError):
                return None   # unreadable (still being written?): not cached
            self.dirty.add(d)
        v = c[key]
        if v is None:
            raise la_hold_drift.NoHold('cached: no hold')
        return dict(held=v['held'], hold_ms=v['hold_ms'], onsets={int(b): ms for b, ms in v['onsets'].items()})

    def save(self):
        for d in self.dirty:
            tmp = os.path.join(d, 'la_drift_cache.json.tmp')
            try:
                json.dump(self.files[d], open(tmp, 'w'))
                os.replace(tmp, os.path.join(d, 'la_drift_cache.json'))
            except OSError:
                pass


def stats(v):
    v = sorted(v)
    return f'min {v[0]:7.1f} median {v[len(v) // 2]:7.1f} max {v[-1]:7.1f} ms'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('paths', nargs='+')
    ap.add_argument('--since', default='19700101.000000')
    ap.add_argument('--freq', type=float, default=90000)
    ap.add_argument('--win-ms', type=float, default=2)
    ap.add_argument('--trigger-row', type=int, default=2000)
    ap.add_argument('--holds', action='store_true')
    ap.add_argument('--by-shot', action='store_true')
    ap.add_argument('--no-cache', action='store_true')
    a = ap.parse_args()
    files = []
    for p in a.paths:
        files += sorted(glob.glob(os.path.join(p, 'traces', 'la.*.csv'))) if os.path.isdir(p) else [p]
    files = [f for f in files if (re.search(r'(\d{8}\.\d{6})', os.path.basename(f)) or [None, '9'])[1] >= a.since]
    bits = collections.defaultdict(list)
    cls_bits = collections.defaultdict(lambda: collections.defaultdict(list))
    cls_n = collections.Counter()
    lengths, skipped = [], 0
    runs, names = ([], {})
    if a.by_shot:
        slots = [p for p in a.paths if os.path.isdir(p)]
        if not slots:
            sys.exit('--by-shot needs a SLOT_DIR (its stash/ holds the marks)')
        runs, names = load_marks(slots[0], a.since)
    run_next = {}   # run index -> next mark index
    shot_bits = collections.defaultdict(lambda: collections.defaultdict(list))
    shot_n = collections.Counter()
    unpaired = 0
    cache = Cache(not a.no_cache, f'{a.trigger_row},{a.freq},{a.win_ms}')
    for f in files:
        try:
            r = cache.get(f, lambda: la_hold_drift.analyze(f, a.trigger_row, a.freq, a.win_ms))
        except (la_hold_drift.NoHold, KeyError, ValueError, IndexError):
            r = None
        if r is None:
            skipped += 1
            continue
        c = held_class(r['held'])
        cls_n[c] += 1
        if a.by_shot:
            ct = stamp(f)
            ri = max((i for i, (st, _) in enumerate(runs) if st <= ct), default=None) if ct else None
            sid = None
            if ri is not None:
                marks = runs[ri][1]
                j = next((j for j in range(run_next.get(ri, 0), len(marks)) if marks[j][1] == r['held']), None)
                if j is not None:
                    run_next[ri] = j + 1
                    sid = marks[j][0]
            if sid is None:
                unpaired += 1
            else:
                shot_n[sid] += 1
                for b, ms in r['onsets'].items():
                    shot_bits[sid][b].append(ms)
        lengths.append(r['hold_ms'])
        for b, ms in r['onsets'].items():
            bits[b].append(ms)
            cls_bits[c][b].append(ms)
        if a.holds:
            o = r['onsets']
            print(f"{os.path.basename(f)}: ${r['held']:04x} {r['hold_ms']:7.1f} ms | "
                  + (', '.join(f'A{b} {o[b]:.1f}' for b in sorted(o, key=o.get)) or 'no drift'))
    cache.save()
    n = sum(cls_n.values())
    if n == 0:
        sys.exit(f'no holds in {len(files)} captures ({skipped} without one)')
    print(f'{n} holds ({skipped} captures without one), {stats(lengths).replace(" ms", "")} ms long; '
          f'by held address: ' + ', '.join(f'{k} {v}' for k, v in cls_n.most_common()))
    print('per bit (all holds):')
    for b in sorted(bits, key=lambda b: (-len(bits[b]), b)):
        print(f'  A{b:<2} drifted in {len(bits[b]):4} of {n} holds ({100 * len(bits[b]) // n:3d}%); onset {stats(bits[b])}')
    if a.by_shot:
        print(f'by shot ({sum(shot_n.values())} holds paired with marks, {unpaired} not):')
        for sid in sorted(shot_n):
            cb = shot_bits[sid]
            a15 = cb.get(15, [])
            slow = sorted(b for b in cb if b != 15 and len(cb[b]) * 20 >= shot_n[sid])
            print(f"  {sid:2} {names.get(sid, '?'):38} {shot_n[sid]:3} holds: A15 {len(a15):3}"
                  + (f' ({stats(a15)})' if a15 else '')
                  + (' | others: ' + ', '.join(f'A{b} {len(cb[b])}' for b in slow) if slow else ''))
        return
    for c, cb in sorted(cls_bits.items(), key=lambda kv: -cls_n[kv[0]]):
        print(f'{c} ({cls_n[c]} holds):')
        for b in sorted(cb, key=lambda b: (-len(cb[b]), b)):
            if len(cb[b]) * 20 >= cls_n[c]:   # 5% of the class's holds or more
                print(f'  A{b:<2} {len(cb[b]):4} ({100 * len(cb[b]) // cls_n[c]:3d}%); onset {stats(cb[b])}')


if __name__ == '__main__':
    main()
