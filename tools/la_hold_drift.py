#!/usr/bin/env python3
"""Address-bit drift through one long hold, from a low-rate analyzer capture
(2026-12-11: .8's lead-in suite with 1 s holds, la_capture.py at ~90 kHz:
la.8's --freq 90000 --pre 2000, the hold's start marked, -DLA_TRIGGER=1).

At ~90 kHz the samples land anywhere in bus cycles. The held address is the
commonest address among the hold's first samples (RDY low, refresh_ high);
later samples within 4 bits of it are the held 6502's (ANTIC's DMA fetches,
far away, and refresh cycles are left out). Per window (10 ms default), per
address bit: the share of those samples with the bit flipped from the held
value. A bit that decays shows a share rising from 0 toward 100%; each
bit's first window at 50% or more is its onset.

Usage: la_hold_drift.py CAPTURE.csv [--trigger-row N] [--freq HZ] [--win-ms MS]
  --trigger-row: the mark's sample (la_capture.py prints it; default 2000)
  --freq: the capture's rate (default 90000)"""
import argparse, collections, sys


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('csv')
    ap.add_argument('--trigger-row', type=int, default=2000)
    ap.add_argument('--freq', type=float, default=90000)
    ap.add_argument('--win-ms', type=float, default=10)
    a = ap.parse_args()
    f = open(a.csv)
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
    us = 1e6 / a.freq
    # The hold: from the mark back to RDY's fall, on to RDY's rise.
    t = min(a.trigger_row, n - 1)
    start = t
    while start > 0 and not rows[start - 1][0]:
        start -= 1
    end = t
    while end < n and not rows[end][0]:
        end += 1
    if rows[t][0]:
        sys.exit(f'RDY is high at the trigger row {t}: no hold there')
    held_for = (end - start) * us / 1000
    tail = 'released' if end < n else 'still held at the capture end'
    print(f'{a.csv}: hold from sample {start} to {end} ({held_for:.1f} ms, {tail}); '
          f'{us:.1f} us per sample')
    early = collections.Counter(r[2] for r in rows[start:start + 400] if r[1] and not r[0])
    if not early:
        sys.exit('no non-refresh samples at the hold start')
    held = early.most_common(1)[0][0]
    print(f'held address ${held:04x} ({early.most_common(1)[0][1]} of the first {sum(early.values())} samples); '
          f'next commonest: {", ".join(f"${x:04x}:{c}" for x, c in early.most_common(4)[1:])}')
    win = max(1, int(round(a.win_ms * 1000 / us)))
    onset = {}
    print(f"{'ms':>7} {'n':>5}  " + ' '.join(f'A{b:<3}' for b in range(15, -1, -1)) + '   (% of samples with the bit flipped)')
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
            if b not in onset and cnt[b] * 2 >= tot:
                onset[b] = ms
        print(f'{ms:7.1f} {tot:5}  ' + ' '.join(f'{100 * cnt[b] // tot:3d} ' if cnt[b] else '  . ' for b in range(15, -1, -1)))
    print('onsets (first window >= 50%): ' + (', '.join(f'A{b} {onset[b]:.1f} ms' for b in sorted(onset, key=onset.get))
                                               if onset else 'none'))


if __name__ == '__main__':
    main()
