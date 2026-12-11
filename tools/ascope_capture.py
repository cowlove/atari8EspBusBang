#!/usr/bin/env python3
"""Capture from the ascope firmware (tools/ascope/: a spare Gusman analyzer
board's Pico 2 as a slow analog scope, ADC0-2 on GPIO26-28, triggered by the
analyzers' chain trigger on GPIO1). Arms it, waits for the trigger, and writes
the pre-roll and post-trigger samples as CSV next to the analyzers' captures.

Also the ESP32 version (tools/ascope_esp32/, a classic ESP32 at up to 2 MS/s:
ADC1 channels by number, each result tagged with its channel): --esp32
[--adc-chans 0,3] (ADC1 channel numbers: 0 = GPIO36, 3 = GPIO39, 4-7 =
GPIO32-35; --names in the same order), 921600 baud.

Usage: tools/ascope_capture.py --dev PORT [--chans 3] [--names A15,A13,RDY]
         [--divider 2.0] [--post N] [--out traces/ascope/as] [--loop]
       tools/ascope_capture.py --dev PORT --pins     (levels, for wiring checks)
       tools/ascope_capture.py --dev PORT --test     (arm, software trigger)

CSV (one row a sample; '#' lines are metadata): t_us (from the trigger: the
first sample at or after it is 0), ch, name, raw (12-bit), volts (at the bus:
raw * 3.3 / 4096 * divider), err (the ADC's conversion error flag). The ADC
samples round robin, 500 kS/s in all: each channel's samples are nch * 2 us
apart, channel k's offset k * 2 us from channel 0's. Not synchronized to the
bus clock: a sample lands anywhere in a bus cycle (a 6502 cycle or ANTIC's).
"""
import argparse
import os
import sys
import time

import serial

RATE_DEFAULT = 500000


def read_line(s):
    b = bytearray()
    while True:
        c = s.read(1)
        if not c:
            continue
        if c == b"\n":
            return b.decode(errors="replace").rstrip("\r")
        b += c


def cmd(s, line):
    s.write((line + "\n").encode())
    s.flush()


def capture(s, a, names, out_prefix):
    cmd(s, f"chans {a.adc_chans}" if a.esp32 else f"chans {a.chans}")
    while not read_line(s).startswith("CHANS"):
        pass
    cmd(s, f"arm {a.post}" if a.post else "arm")
    while True:
        l = read_line(s)
        if l.startswith("ARMED"):
            print(time.strftime("ARMED %Y%m%d.%H%M%S"), l, flush=True)
            break
    if a.test:
        time.sleep(0.5)
        cmd(s, "trig")
    while True:
        l = read_line(s)
        if "CAPTURED" in l:
            l = l[l.index("CAPTURED"):]
            break
        if l.startswith("TRIG"):
            continue
        if l.endswith("END"):
            # A capture whose CAPTURED header was garbled on the serial line
            # (seen on .1, 2026-12-11: bytes lost at its start): its data
            # went by as text; re-arm, or this waits forever.
            print("ascope: lost a capture's header; re-arming", flush=True)
            return
        if l:
            print("ascope:", l[:200], flush=True)
    meta = dict(kv.split("=", 1) for kv in l.split()[1:])
    n, trig, first, nch = int(meta["n"]), int(meta["trig"]), int(meta["first_ch"]), int(meta["nch"])
    rate = int(meta.get("rate", RATE_DEFAULT))
    type1 = meta.get("fmt") == "type1"   # ESP32: bits 12-15 the ADC1 channel
    if type1:
        order = [int(c) for c in a.adc_chans.split(",")]
        fullscale = 3.1   # 12 dB attenuation, uncalibrated
    else:
        fullscale = 3.3
    data = bytearray()
    while len(data) < 2 * n:
        data += s.read(2 * n - len(data))
    while read_line(s) != "END":
        pass
    stamp = time.strftime("%Y%m%d.%H%M%S")
    path = f"{out_prefix}.{stamp}.csv"
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    errs = 0
    lo = {}
    hi = {}
    with open(path, "w") as f:
        f.write(f"# {l}\n# names {','.join(names)} divider {a.divider}\n")
        f.write("t_us,ch,name,raw,volts,err\n")
        for i in range(n):
            w = data[2 * i] | data[2 * i + 1] << 8
            if type1:
                raw, err = w & 0xFFF, 0
                ch = order.index(w >> 12) if (w >> 12) in order else len(names) - 1
            else:
                raw, err = w & 0xFFF, w >> 15
                ch = (first + i) % nch
            errs += err
            v = raw * fullscale / 4096 * a.divider
            t = (i - trig) * 1e6 / rate
            f.write(f"{t:.1f},{ch},{names[ch]},{raw},{v:.3f},{err}\n")
            if t < 0:
                lo[ch] = min(lo.get(ch, 99), v)
                hi[ch] = max(hi.get(ch, -1), v)
    span = " ".join(f"{names[c]} {lo[c]:.2f}-{hi[c]:.2f} V" for c in sorted(lo))
    print(f"CAPTURED {stamp} {path}: {n} samples, trigger at {trig} ({trig * 1e6 / rate:.0f} us of pre-roll), "
          f"{errs} ADC errors; before the trigger: {span}", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dev", required=True)
    ap.add_argument("--chans", type=int, default=3, help="Pico: channels ADC0..")
    ap.add_argument("--esp32", action="store_true", help="the ESP32 firmware (tools/ascope_esp32/)")
    ap.add_argument("--adc-chans", default="0", help="ESP32: ADC1 channel numbers, comma separated")
    ap.add_argument("--baud", type=int, help="default 921600 with --esp32 (the Pico's USB ignores it)")
    ap.add_argument("--names", default="ADC0,ADC1,ADC2")
    ap.add_argument("--divider", type=float, default=2.0, help="bus volts per pin volt")
    ap.add_argument("--post", type=int, help="samples after the trigger (default the firmware's: a fifth of the ring)")
    ap.add_argument("--out", default="traces/ascope/as")
    ap.add_argument("--loop", action="store_true")
    ap.add_argument("--pins", action="store_true")
    ap.add_argument("--test", action="store_true", help="software trigger 0.5 s after arming")
    a = ap.parse_args()
    names = a.names.split(",")
    names += [f"ADC{i}" for i in range(len(names), 8)] + ["?"]
    # DTR/RTS released before the open: on an ESP32 board they're its EN and
    # GPIO0 (the auto-reset circuit), and asserting them resets it.
    s = serial.Serial(None, a.baud or (921600 if a.esp32 else 115200), timeout=1)
    s.port = a.dev
    s.dtr = False
    s.rts = False
    s.open()
    if a.esp32:
        # Opening the port can reset the board anyway (a CP2102's DTR/RTS
        # pulse EN as the port opens, whatever pyserial is told first): wait
        # for its banner, or 2 s, so the first command isn't lost to its boot.
        t = time.time()
        seen = b""
        while time.time() - t < 2.0 and b"ASCOPE" not in seen:
            seen += s.read(256)
        if b"ASCOPE" in seen:
            time.sleep(0.1)
    s.reset_input_buffer()
    if a.pins:
        cmd(s, "pins")
        while True:
            l = read_line(s)
            if l.startswith("PINS"):
                print(l)
                return
    while True:
        capture(s, a, names, a.out)
        if not a.loop:
            break


if __name__ == "__main__":
    main()
