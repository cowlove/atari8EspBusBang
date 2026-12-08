#!/usr/bin/env python3
"""Judge a board self-test walk (main's -DBOARD_SELFTEST, main/boardSelftest.cpp)
from a logic-analyzer capture of the PBI adapter (tools/la_capture.py CSV:
a header of channel names, then one row of 0/1 per sample).

The walk, from its marker (D0 PHI2 A14 A10 A6 A2 A1 A5 high, the rest low): 500 us of
marker, 200 us all low, then for each of the 31 pins 200 us with that pin
high for the first 100 us among lows, 200 us all high, then each pin low for
100 us among highs, 200 us all low. Each step is read 50 us into its driven
half: the pin under test must be there at the connector (else: an open joint,
or the net held), and no other pin may follow it (else: a short).

--fast (a 100 MHz capture of the fast walk, its marker REFRESH EXTSEL A12 A8
A4 A0 A3 A7 high): 20 us of marker, 4 us steps (2 us driven), each pin high
among lows, all high, each low among highs, all low, then D0-D7, A0-A15 and
all 31 toggled together 4 times. Each pin's edges are timed from the marker's
own leading edge and compared with the other pins' (the median): a pin more
than --skew-ns late, or missing an edge, has a resistive joint or weak
driver; any other pin that moves while one switches (or while a group
toggles) shows crosstalk, a marginal short, or ground bounce.

Usage: tools/board_selftest_check.py CAPTURE.csv [--freq 1e6]
       tools/board_selftest_check.py --fast CAPTURE.csv [--freq 100e6] [--skew-ns 40]
Exit 0: every step as expected.
"""
import statistics
import argparse
import csv
import sys

# main/boardSelftest.cpp's kPinList order, by the adapter's channel names.
PINS = ["A0", "A1", "A2", "A3", "A4", "A5", "A6", "A7", "A8", "A9", "A10", "A11", "A12", "A13", "A14",
        "A15", "D0", "D1", "D2", "D3", "D4", "D5", "D6", "D7", "RW", "PHI2", "EXTSEL", "MPD", "RDY", "IRQ",
        "REFRESH"]
MARKER = {"D0", "PHI2", "A14", "A10", "A6", "A2", "A1", "A5"}
MARKER_US, GAP_US, STEP_US, DRIVEN_US, READ_AT_US = 500, 200, 200, 100, 50


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv")
    ap.add_argument("--freq", type=float)
    ap.add_argument("--fast", action="store_true")
    ap.add_argument("--skew-ns", type=float, default=40)
    a = ap.parse_args()
    if a.freq is None:
        a.freq = 100e6 if a.fast else 1e6
    with open(a.csv) as f:
        r = csv.reader(f)
        header = next(r)
        rows = [[int(x) for x in row] for row in r if row]
    col = {name: i for i, name in enumerate(header)}
    missing = [p for p in PINS if p not in col]
    if missing:
        sys.exit(f"capture lacks channels {missing} (names file?)")
    per_us = a.freq / 1e6

    def at(row, name):
        return rows[row][col[name]]

    if a.fast:
        sys.exit(check_fast(a, rows, col, per_us))

    marker = None
    for i, row in enumerate(rows):
        if all(row[col[p]] == (p in MARKER) for p in PINS):
            marker = i
            break
    if marker is None:
        sys.exit(f"no marker ({' '.join(sorted(MARKER))} high, the rest low) in the capture: did the walk run, and is the "
                 "board on the adapter?")
    n = len(PINS)
    end_us = MARKER_US + GAP_US + n * STEP_US + GAP_US + n * STEP_US + GAP_US
    if marker + int(end_us * per_us) >= len(rows):
        sys.exit(f"the capture ends {len(rows) - marker} samples after the marker; the walk needs "
                 f"{int(end_us * per_us)} (--post)")

    def state(us):
        row = marker + int(round(us * per_us))
        return {p: at(row, p) for p in PINS}

    problems = []
    never = {}      # pin -> phases where it didn't reach its driven level
    follows = {}    # (pin, other) -> phases where other moved with it
    base1 = MARKER_US + GAP_US
    base2 = base1 + n * STEP_US + GAP_US
    idle_lo = state(MARKER_US + GAP_US / 2)
    idle_hi = state(base2 - GAP_US / 2)
    stuck_lo = [p for p in PINS if idle_hi[p] == 0]
    stuck_hi = [p for p in PINS if idle_lo[p] == 1]
    for phase, base, level in (("high among lows", base1, 1), ("low among highs", base2, 0)):
        for k, pin in enumerate(PINS):
            s = state(base + k * STEP_US + READ_AT_US)
            if s[pin] != level:
                never.setdefault(pin, []).append(phase)
            for other in PINS:
                if other != pin and s[other] == level and other not in (stuck_lo if level == 0 else stuck_hi):
                    follows.setdefault((pin, other), []).append(phase)
    if stuck_hi:
        problems.append(f"high while everything is driven low: {' '.join(stuck_hi)}")
    if stuck_lo:
        problems.append(f"low while everything is driven high: {' '.join(stuck_lo)}")
    for pin, phases in never.items():
        if pin in stuck_hi or pin in stuck_lo:
            continue
        problems.append(f"{pin}: not at its driven level at the connector ({', '.join(phases)}): "
                        f"an open joint between main's pin and J1, or the net held")
    seen = set()
    for (pin, other), phases in follows.items():
        key = tuple(sorted((pin, other)))
        if key in seen:
            continue
        seen.add(key)
        problems.append(f"{pin} and {other} move together ({', '.join(phases)}): shorted")
    print(f"board self-test walk, {a.csv}: marker at row {marker}, {n} pins, both polarities")
    for p in problems:
        print("  " + p)
    print("  PASS: every pin reaches the connector alone" if not problems else f"  FAIL: {len(problems)} problem(s)")
    sys.exit(1 if problems else 0)


# Main's pins on GPIO32-48 (GPIO_OUT1): a write there lands a few tens of ns
# after the GPIO_OUT write of a group toggle (two register writes), and its
# path runs ~20 ns later even alone: edges are compared within each bank.
BANK1 = {"D0", "D1", "D2", "D3", "D4", "D5", "D6", "D7", "PHI2", "EXTSEL", "MPD", "RDY", "IRQ"}
FAST_MARKER = {"REFRESH", "EXTSEL", "A12", "A8", "A4", "A0", "A3", "A7"}
F_MARKER, F_STEP, F_DRIVEN, F_TOGGLES = 20000, 4000, 2000, 4   # ns


def check_fast(a, rows, col, per_us):
    ns = 1e9 / a.freq   # per sample
    n = len(PINS)
    idx = [col[p] for p in PINS]
    marker = None
    for i, row in enumerate(rows):
        if all(row[col[p]] == (p in FAST_MARKER) for p in PINS):
            marker = i
            break
    if marker is None:
        print(f"fast walk: no marker ({' '.join(sorted(FAST_MARKER))} high, the rest low) in {a.csv}")
        return 1
    total = F_MARKER + F_STEP + n * F_STEP + F_STEP + n * F_STEP + F_STEP + 3 * F_TOGGLES * F_STEP + F_STEP
    if marker + int(total / ns) >= len(rows):
        print(f"fast walk: the capture ends {len(rows) - marker} samples after the marker; it needs {int(total / ns)}")
        return 1

    def row_at(t_ns):
        return marker + int(round(t_ns / ns))

    def edge(pin, t_ns, to, window=600):
        """The first sample at or after t_ns - 100 where pin reaches `to`, in ns from t_ns; None if not
        within window ns."""
        c = col[pin]
        lo, hi = row_at(t_ns - 100), row_at(t_ns + window)
        for r in range(lo, hi):
            if rows[r][c] == to:
                return (r - marker) * ns - t_ns
        return None

    def glitches(t0_ns, t1_ns, idle, skip):
        """Pins (not in skip) that leave their idle level between t0 and t1."""
        out = {}
        for p in PINS:
            if p in skip:
                continue
            c = col[p]
            bad = sum(1 for r in range(row_at(t0_ns), row_at(t1_ns)) if rows[r][c] != idle)
            if bad:
                out[p] = bad
        return out

    problems = []
    timing = {}   # pin -> [rise1, fall1, fall2, rise2] (ns from the step's write)
    base1 = F_MARKER + F_STEP
    base2 = base1 + n * F_STEP + F_STEP
    # The marker's own leading edge is t = 0 for every pin; a pin's offsets
    # are its write-to-connector delay, the same for all on a good board.
    for k, pin in enumerate(PINS):
        t1 = base1 + k * F_STEP
        t2 = base2 + k * F_STEP
        e = [edge(pin, t1, 1), edge(pin, t1 + F_DRIVEN, 0), edge(pin, t2, 0), edge(pin, t2 + F_DRIVEN, 1)]
        timing[pin] = e
        missing = [w for w, v in zip(("rise among lows", "fall among lows", "fall among highs",
                                      "rise among highs"), e) if v is None]
        if missing:
            problems.append(f"{pin}: no edge at the connector for {', '.join(missing)}")
        g = glitches(t1 - 200, t1 + F_STEP - 200, 0, {pin})
        g.update(glitches(t2 - 200, t2 + F_STEP - 200, 1, {pin}))
        for other, cnt in g.items():
            problems.append(f"{other} moved ({cnt * ns:.0f} ns) while {pin} switched: crosstalk or a marginal short")
    def medians(pins):
        cols = list(zip(*[timing[p] for p in pins]))
        return [statistics.median([x for x in c if x is not None]) if any(x is not None for x in c) else 0
                for c in cols]
    bank_meds = {0: medians([p for p in PINS if p not in BANK1]), 1: medians([p for p in PINS if p in BANK1])}
    print(f"fast walk, {a.csv}: marker at row {marker}, {ns:.0f} ns a sample; edge offsets in ns "
          f"(rise/fall among lows, fall/rise among highs); medians GPIO0-31 "
          f"{' '.join(f'{m:.0f}' for m in bank_meds[0])}, GPIO32-48 {' '.join(f'{m:.0f}' for m in bank_meds[1])}:")
    line = []
    for pin, e in timing.items():
        meds = bank_meds[1 if pin in BANK1 else 0]
        late = [v is not None and abs(v - m) > a.skew_ns for v, m in zip(e, meds)]
        mark = " <-- " if any(late) else ""
        line.append(f"{pin:>7} {' '.join('  -- ' if v is None else f'{v:5.0f}' for v in e)}{mark}")
        if any(late):
            problems.append(f"{pin}: edges {', '.join(f'{v:.0f}' for v in e if v is not None)} ns against a median of "
                            f"{', '.join(f'{m:.0f}' for m in meds)}: more than {a.skew_ns:.0f} ns off: a resistive "
                            f"joint or a weak driver")
    for l in line:
        print("  " + l)
    # The groups toggled together: the others must stay low; report each
    # group member's worst offset from the group's median edge.
    tg = base2 + n * F_STEP + F_STEP
    groups = (("D0-D7", PINS[16:24]), ("A0-A15", PINS[0:16]), ("all 31", PINS))
    for gi, (gname, members) in enumerate(groups):
        worst = {}
        for k in range(F_TOGGLES):
            t = tg + (gi * F_TOGGLES + k) * F_STEP
            g = glitches(t - 200, t + F_STEP - 200, 0, set(members))
            for other, cnt in g.items():
                problems.append(f"{other} moved ({cnt * ns:.0f} ns) while {gname} toggled: ground bounce or crosstalk")
            for to, tt in ((1, t), (0, t + F_DRIVEN)):
                for bank in (0, 1):
                    es = {p: edge(p, tt, to) for p in members if (p in BANK1) == bool(bank)}
                    vals = [v for v in es.values() if v is not None]
                    if not vals:
                        continue
                    med = statistics.median(vals)
                    for p, v in es.items():
                        d = None if v is None else v - med
                        if d is None or abs(d) > abs(worst.get(p, 0) or 0):
                            worst[p] = d
        off = {p: d for p, d in worst.items() if d is None or abs(d) > a.skew_ns}
        print(f"  {gname} together: worst skew from its bank's median "
              f"{max((abs(d) for d in worst.values() if d is not None), default=0):.0f} ns")
        for p, d in off.items():
            problems.append(f"{p}: {'missed an edge' if d is None else f'{d:+.0f} ns from the others'} "
                            f"while {gname} toggled together")
    for p in problems:
        print("  " + p)
    print("  PASS: every pin's edges with the others', no crosstalk" if not problems
          else f"  FAIL: {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    main()
