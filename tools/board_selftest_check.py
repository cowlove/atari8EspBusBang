#!/usr/bin/env python3
"""Judge a board self-test walk (main's -DBOARD_SELFTEST, main/boardSelftest.cpp)
from a logic-analyzer capture of the PBI adapter (tools/la_capture.py CSV:
a header of channel names, then one row of 0/1 per sample).

The walk, from its marker (D0 and PHI2 high, everything else low): 500 us of
marker, 200 us all low, then for each of the 31 pins 200 us with that pin
high for the first 100 us among lows, 200 us all high, then each pin low for
100 us among highs, 200 us all low. Each step is read 50 us into its driven
half: the pin under test must be there at the connector (else: an open joint,
or the net held), and no other pin may follow it (else: a short).

Usage: tools/board_selftest_check.py CAPTURE.csv [--freq 1e6]
Exit 0: every step as expected.
"""
import argparse
import csv
import sys

# main/boardSelftest.cpp's kPinList order, by the adapter's channel names.
PINS = ["A0", "A1", "A2", "A3", "A4", "A5", "A6", "A7", "A8", "A9", "A10", "A11", "A12", "A13", "A14",
        "A15", "D0", "D1", "D2", "D3", "D4", "D5", "D6", "D7", "RW", "PHI2", "EXTSEL", "MPD", "RDY", "IRQ",
        "REFRESH"]
MARKER_US, GAP_US, STEP_US, DRIVEN_US, READ_AT_US = 500, 200, 200, 100, 50


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv")
    ap.add_argument("--freq", type=float, default=1e6)
    a = ap.parse_args()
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

    marker = None
    for i, row in enumerate(rows):
        if (row[col["D0"]] and row[col["PHI2"]] and not row[col["REFRESH"]] and not row[col["EXTSEL"]]
                and sum(row[col[p]] for p in PINS) == 2):
            marker = i
            break
    if marker is None:
        sys.exit("no marker (D0+PHI2 high, the rest low) in the capture: did the walk run, and is the "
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


if __name__ == "__main__":
    main()
