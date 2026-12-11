#!/usr/bin/env python3
"""Address-bit drift through one long hold, from a low-rate analyzer capture
(2026-12-11: .8's lead-in suite with 1 s holds, la_capture.py at ~90 kHz:
la.8's --freq 90000 --pre 2000, the hold's start marked, -DLA_TRIGGER=1).

At ~90 kHz the samples land anywhere in bus cycles. The held address is the
commonest address among the hold's first ~20 samples (~0.2 ms: A15 can go
within a few ms; RDY low, refresh_ high); later samples within 4 bits of it
are the held 6502's (ANTIC's DMA fetches, far away, and refresh cycles are
left out). Per window (2 ms default), per address bit: the share of those
samples with the bit flipped from the held value. A bit that decays shows a
share rising from 0 toward 100%; each bit's first window at 50% or more is
its onset. tools/la_drift_summary.py runs this over a slot's captures.

Usage: la_hold_drift.py CAPTURE.csv [--trigger-row N] [--freq HZ] [--win-ms MS]
  --trigger-row: the mark's sample (la_capture.py prints it; default 2000)
  --freq: the capture's rate (default 90000)"""
import argparse, collections, sys


class NoHold(Exception):
    pass


def analyze(csv, trigger_row=2000, freq=90000.0, win_ms=2.0):
    """The hold at trigger_row: dict(held, start, end, hold_ms, released,
    us, windows=[(ms, n, [flipped % per bit 0-15])], onsets={bit: ms}).
    Raises NoHold if RDY is high there or the hold has no usable samples."""
    f = open(csv)
    hdr = f.readline().strip().split(',')
    ix = {n: i for i, n in enumerate(hdr)}
    A = [ix[f'A{i}'] for i in range(16)]
    rdy, ref = ix['RDY'], ix.get('REFRESH')
    rows = []
    for line in f:
        p = line.split(',')
        addr = 0
        for b in range(16):
            if p[A[b]] == '1':
                addr |= 1 << b
        rows.append((p[rdy] == '1', ref is None or p[ref] == '1', addr))
    n = len(rows)
    us = 1e6 / freq
    t = min(trigger_row, n - 1)
    if rows[t][0]:
        raise NoHold(f'RDY is high at the trigger row {t}: no hold there')
    start = t
    while start > 0 and not rows[start - 1][0]:
        start -= 1
    end = t
    while end < n and not rows[end][0]:
        end += 1
    early = collections.Counter(r[2] for r in rows[start:start + 20] if r[1] and not r[0])
    if not early:
        raise NoHold('no non-refresh samples at the hold start')
    held = early.most_common(1)[0][0]
    win = max(1, int(round(win_ms * 1000 / us)))
    windows, onsets = [], {}
    for w0 in range(start, end, win):
        cnt = [0] * 16
        tot = 0
        for r in rows[w0:min(w0 + win, end)]:
            if not r[1] or r[0]:
                continue
            d = r[2] ^ held
            if bin(d).count('1') > 4:
                continue   # ANTIC's DMA
            tot += 1
            for b in range(16):
                if d >> b & 1:
                    cnt[b] += 1
        if tot == 0:
            continue
        ms = (w0 - start) * us / 1000
        for b in range(16):
            if b not in onsets and cnt[b] * 2 >= tot:
                onsets[b] = ms
        windows.append((ms, tot, [100 * c // tot if c else -1 for c in cnt]))
    return dict(held=held, start=start, end=end, hold_ms=(end - start) * us / 1000, released=end < n, us=us,
                early=early, windows=windows, onsets=onsets)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('csv')
    ap.add_argument('--trigger-row', type=int, default=2000)
    ap.add_argument('--freq', type=float, default=90000)
    ap.add_argument('--win-ms', type=float, default=2)
    a = ap.parse_args()
    try:
        r = analyze(a.csv, a.trigger_row, a.freq, a.win_ms)
    except NoHold as e:
        sys.exit(str(e))
    tail = 'released' if r['released'] else 'still held at the capture end'
    print(f"{a.csv}: hold from sample {r['start']} to {r['end']} ({r['hold_ms']:.1f} ms, {tail}); "
          f"{r['us']:.1f} us per sample")
    e = r['early']
    print(f"held address ${r['held']:04x} ({e.most_common(1)[0][1]} of the first {sum(e.values())} samples); "
          f"next commonest: {', '.join(f'${x:04x}:{c}' for x, c in e.most_common(4)[1:])}")
    print(f"{'ms':>7} {'n':>5}  " + ' '.join(f'A{b:<3}' for b in range(15, -1, -1)) + '   (% of samples with the bit flipped)')
    for ms, tot, pct in r['windows']:
        print(f'{ms:7.1f} {tot:5}  ' + ' '.join(f'{pct[b]:3d} ' if pct[b] >= 0 else '  . ' for b in range(15, -1, -1)))
    o = r['onsets']
    print('onsets (first window >= 50%): ' + (', '.join(f'A{b} {o[b]:.1f} ms' for b in sorted(o, key=o.get)) if o else 'none'))


if __name__ == '__main__':
    main()
