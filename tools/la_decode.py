#!/usr/bin/env python3
"""Decode a tools/la_capture.py capture (CSV: a header of channel names, then
one row of 0/1 per sample) into 6502 bus cycles.

Channels are found by name (la_capture.py --names): A0-A15, D0-D7, PHI2 and
RW are needed; RDY (main's halt_), and any others named (IRQ, EXTSEL, MPD,
REFRESH, HALT, RESET...) are shown as levels. A cycle is one PHI2 period, from
a falling edge to the next; per cycle: its start (ns from the trigger row),
the address and R/W sampled --addr-at ns after the fall, the data sampled
--data-before ns before the closing fall (where the 6502 latches a read),
RDY's level at PHI2's rise and at the fall and when it changed in the cycle
(ns after the fall), and the other named lines' levels at the fall.

Usage: tools/la_decode.py CAPTURE.csv [--freq 100e6] [--trigger-row N]
       [--around NS:NS] (default the whole capture) [--addr-at 200]
       [--data-before 20] [--rdy-edges] (only cycles where RDY changes, +-3)
"""
import argparse
import csv
import sys


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("capture")
    ap.add_argument("--freq", type=float, default=100e6)
    ap.add_argument("--trigger-row", type=int, help="sample index of the trigger (la_capture.py prints it)")
    ap.add_argument("--around", help="START:END in ns relative to the trigger")
    ap.add_argument("--addr-at", type=float, default=200.0)
    ap.add_argument("--data-before", type=float, default=20.0)
    ap.add_argument("--rdy-edges", action="store_true")
    ap.add_argument("--check-skew", action="store_true",
                    help="the PBI adapter: D0-D1 (J3 board) against D2-D7 (J4): edge offsets in samples")
    a = ap.parse_args()

    with open(a.capture) as f:
        r = csv.reader(f)
        hdr = next(r)
        rows = [bytes(int(x) for x in row) for row in r]
    col = {n.upper(): i for i, n in enumerate(hdr)}
    need = [f"A{i}" for i in range(16)] + [f"D{i}" for i in range(8)] + ["PHI2", "RW"]
    missing = [n for n in need if n not in col]
    if missing:
        sys.exit(f"channels not named in the capture: {' '.join(missing)}")
    ns = 1e9 / a.freq
    trig = a.trigger_row if a.trigger_row is not None else 0
    phi2 = col["PHI2"]
    rdy = col.get("RDY")
    extra = [n for n in hdr if n.upper() not in set(need) | {"RDY"} and not n.startswith("ch") and "_NC" not in n]

    def word(s, names):
        return sum(rows[s][col[n]] << i for i, n in enumerate(names))

    if a.check_skew:
        import collections
        def edges(names):
            return [i for i in range(1, len(rows)) if any(rows[i][col[n]] != rows[i - 1][col[n]] for n in names)]
        ea, eb = edges(["D0", "D1"]), edges([f"D{i}" for i in range(2, 8)])
        d = collections.Counter()
        j = 0
        for e in ea:
            while j + 1 < len(eb) and abs(eb[j + 1] - e) <= abs(eb[j] - e):
                j += 1
            if eb and abs(eb[j] - e) < 15:
                d[eb[j] - e] += 1
        print("D2-D7 edge minus nearest D0-D1 edge (samples): count:", " ".join(f"{k}:{v}" for k, v in sorted(d.items())))
        return
    falls = [s for s in range(1, len(rows)) if rows[s - 1][phi2] == 1 and rows[s][phi2] == 0]
    cycles = []
    for k in range(len(falls) - 1):
        s0, s1 = falls[k], falls[k + 1]
        rise = next((s for s in range(s0, s1) if rows[s][phi2] == 1), None)
        sa = min(s1 - 1, s0 + int(a.addr_at / ns))
        sd = max(s0, s1 - 1 - int(a.data_before / ns))
        c = {
            "t": (s0 - trig) * ns, "len": (s1 - s0) * ns,
            "addr": word(sa, [f"A{i}" for i in range(16)]),
            "rw": "R" if rows[sa][col["RW"]] else "W",
            "data": word(sd, [f"D{i}" for i in range(8)]),
            "rise": None if rise is None else (rise - s0) * ns,
        }
        if rdy is not None:
            c["rdy_rise"] = rows[rise][rdy] if rise is not None else None
            c["rdy_fall"] = rows[s1 - 1][rdy]
            c["rdy_edges"] = [((s - s0) * ns, rows[s][rdy]) for s in range(s0 + 1, s1) if rows[s][rdy] != rows[s - 1][rdy]]
        c["extra"] = {n: rows[s1 - 1][col[n.upper()]] for n in extra}
        cycles.append(c)

    lo, hi = -1e18, 1e18
    if a.around:
        lo, hi = (float(x) for x in a.around.split(":"))
    show = set()
    for i, c in enumerate(cycles):
        if not (lo <= c["t"] <= hi):
            continue
        if a.rdy_edges:
            if c.get("rdy_edges"):
                show.update(range(max(0, i - 3), min(len(cycles), i + 4)))
        else:
            show.add(i)
    print(f"{len(rows)} samples at {a.freq / 1e6:g} MHz, {len(cycles)} PHI2 cycles; t = ns from row {trig}")
    print(f"{'t ns':>10} {'len':>4} {'phi2^':>5} addr R/W data" + ("  RDY@rise/@fall edges" if rdy is not None else "")
          + ("  " + " ".join(extra) if extra else ""))
    last = None
    for i in sorted(show):
        if last is not None and i != last + 1:
            print("   ...")
        c = cycles[i]
        line = f"{c['t']:10.0f} {c['len']:4.0f} {c['rise'] if c['rise'] is not None else -1:5.0f} " \
               f"{c['addr']:04x}  {c['rw']}   {c['data']:02x}"
        if rdy is not None:
            e = " ".join(f"{'^' if v else 'v'}{t:.0f}" for t, v in c["rdy_edges"])
            line += f"   {c['rdy_rise']}/{c['rdy_fall']} {e}"
        if extra:
            line += "  " + " ".join(str(c["extra"][n]) for n in extra)
        print(line)
        last = i


if __name__ == "__main__":
    main()
