#!/usr/bin/env python3
"""Scripted captures from Dr. Gusman's LogicAnalyzer, one board or several
chained (the GUI's multi-analyzer mode), which TerminalCapture can't do.

A port of the host side of the protocol from the LogicAnalyzer sources
(github.com/gusmanb/logicanalyzer, v6.0.0.1: Software/LogicAnalyzer/
SharedDriver/LogicAnalyzerDriver.cs and MultiAnalyzerDriver.cs, against
Firmware/LogicAnalyzer_V2), with one deliberate difference: the pre-trigger
may use most of the buffer. The driver caps it at a tenth (GetLimits()); the
firmware only checks that pre + post fit (StartCaptureComplex() etc.). We need
the long pre-trigger: the trigger (a BRK's JMP ($0206)) comes 150-300 us after
the event we want.

Chained boards (2-5): the first --dev is the master, the others are wired to
it with the 3-pin daisy-chain cables. As in MultiAnalyzerDriver: the master
must use a pattern trigger (complex: up to 16 bits, fast: up to 5, both
within its channels 0-15); the others are armed first with an edge trigger
on channel 24, the chain's trigger input. Global channel n is board n // 24,
its channel n % 24.

Usage:
  tools/la_capture.py --dev MASTER [--dev SLAVE ...] --trigger SPEC [options]
  tools/la_capture.py --dev PORT --info
Trigger SPEC:
  complex:BASE:BITS:VALUE   pattern on master channels BASE..BASE+BITS-1
                            (BASE+BITS <= 16), VALUE's bit 0 on BASE
  fast:BASE:BITS:VALUE      the same, BASE+BITS <= 5 (shorter trigger delay)
  edge:CH[:inv]             one board only: CH rising (inv: falling); 24 is
                            the external trigger input
Options:
  --freq HZ (default 100e6)  --pre N  --post N (samples per channel; default
  pre = 80% of what fits)  --channels N (per board; default all)
  --names FILE (one name per line, global channel order; '#' comments)
  --out PREFIX (default traces/la): PREFIX.<YYYYmmdd.HHMMSS>.csv, a header of
  channel names then one row of 0/1 per sample (the trigger's sample index
  is printed: la_decode.py --trigger-row); --loop: re-arm after each
  capture until Ctrl-C. Chained boards are aligned (--skew).
Ctrl-C or SIGTERM while armed stops every board (0xFF, as StopCapture());
a board left capturing is stopped at the next start.
"""
import argparse
import os
import re
import struct
import sys
import threading
import time

import serial

# CAPTURE_REQUEST (LogicAnalyzer_Structs.h; C# CaptureRequest, sequential,
# natural alignment): triggerType u8, trigger u8, inverted/count u8, (pad),
# triggerValue u16, channels[24], channelCount u8, (pad), frequency u32,
# preSamples u32, postSamples u32, loopCount u8, measure u8, captureMode u8,
# (pad to 48).
REQ_FMT = "<BBBxH24sBxIIIBBBx"
assert struct.calcsize(REQ_FMT) == 48
TRIG_EDGE, TRIG_COMPLEX, TRIG_FAST = 0, 1, 2
COMPLEX_DELAY, FAST_DELAY = 5, 3        # TriggerDelays (CaptureModes.cs)
CMD_INFO, CMD_CAPTURE = 0, 1


def frame(payload: bytes) -> bytes:
    """OutputPacket.Serialize(): 55 AA, payload with AA/55/F0 escaped as F0 (b ^ F0), AA 55."""
    out = bytearray(b"\x55\xaa")
    for b in payload:
        if b in (0xAA, 0x55, 0xF0):
            out += bytes((0xF0, b ^ 0xF0))
        else:
            out.append(b)
    out += b"\xaa\x55"
    return bytes(out)


def capture_mode(channels):
    m = max(channels) if channels else 0
    return 0 if m < 8 else (1 if m < 16 else 2)


class Board:
    def __init__(self, port):
        self.port = port
        # As InitSerialPort(): 115200 (USB CDC: ignored), DTR and RTS on.
        self.sp = serial.Serial(port, 115200, timeout=10, dsrdtr=False, rtscts=False)
        try:
            self.sp.dtr = True
            self.sp.rts = True
        except OSError:   # a pty (the test emulator): no modem lines
            pass
        # A board left capturing (a client killed while armed) ignores the
        # handshake: stop it first (0xFF, StopCapture()); idle, the firmware
        # drops the byte (not a frame start).
        self.sp.write(b"\xff")
        self.sp.flush()
        time.sleep(0.3)
        self.sp.reset_input_buffer()
        self.sp.write(frame(bytes((CMD_INFO,))))
        self.version = self._line()
        if not re.match(r".*?V(\d+)_(\d+)$", self.version or ""):
            raise RuntimeError(f"{port}: no LogicAnalyzer version line (got {self.version!r})")
        maj, mnr = map(int, re.match(r".*?V(\d+)_(\d+)$", self.version).groups())
        if (maj, mnr) < (6, 0):
            raise RuntimeError(f"{port}: firmware {self.version} older than V6_0")
        self.max_freq = self._num("FREQ")
        self.blast_freq = self._num("BLASTFREQ")
        self.buffer = self._num("BUFFER")
        self.channels = self._num("CHANNELS")
        self.ver = (maj, mnr)

    def _line(self):
        s = self.sp.readline()
        if not s:
            raise RuntimeError(f"{self.port}: timed out")
        return s.decode("ascii", "replace").strip()

    def _num(self, key):
        s = self._line()
        m = re.match(rf"^{key}:(\d+)$", s)
        if not m:
            raise RuntimeError(f"{self.port}: expected {key}:<n>, got {s!r}")
        return int(m.group(1))

    def max_samples(self, mode):
        return self.buffer // (1, 2, 4)[mode]

    def start(self, chans, freq, pre, post, ttype, trig, count_or_inv, value=0):
        mode = capture_mode(chans)
        req = struct.pack(REQ_FMT, ttype, trig, count_or_inv, value & 0xFFFF,
                          bytes(chans).ljust(24, b"\0"), len(chans), int(freq), pre, post, 0, 0, mode)
        self.sp.timeout = 10
        self.sp.write(frame(bytes((CMD_CAPTURE,)) + req))
        self.sp.flush()
        r = self._line()
        if r != "CAPTURE_STARTED":
            raise RuntimeError(f"{self.port}: capture refused ({r!r}): {len(chans)} channels, {freq} Hz, "
                               f"pre {pre} post {post}, trigger type {ttype} at {trig}")
        self.armed = (chans, mode, pre + post)

    def read_result(self):
        """ReadCapture(): u32 length, length samples of 1/2/4 bytes, a stamp-length byte (0 here)."""
        chans, mode, total = self.armed
        self.sp.timeout = None                     # waits for the trigger
        hdr = self._read_exact(4)
        length = struct.unpack("<I", hdr)[0]
        width = (1, 2, 4)[mode]
        data = self._read_exact(length * width + 1)
        if data[-1] != 0:                          # burst timestamps: never requested
            self._read_exact((data[-1]) * 4)
        fmt = {1: "B", 2: "H", 4: "I"}[width]
        samples = struct.unpack(f"<{length}{fmt}", data[:-1])
        return chans, samples

    def _read_exact(self, n):
        buf = bytearray()
        while len(buf) < n:
            chunk = self.sp.read(n - len(buf))
            if not chunk:
                raise RuntimeError(f"{self.port}: read timed out")
            buf += chunk
        return bytes(buf)

    def stop(self):
        try:
            self.sp.write(b"\xff")
            self.sp.flush()
        except Exception:
            pass


def offset_for(ttype, freq, max_freq, multi_slave=False):
    if ttype == TRIG_EDGE:
        return 0
    delay = FAST_DELAY if ttype == TRIG_FAST else COMPLEX_DELAY
    period = 1e9 / freq
    if multi_slave:   # MultiAnalyzerDriver: the delay in ns as written there
        return int(round(delay / period + 0.3))
    return int(round(((1.0 / max_freq) * 1e9 * delay) / period + 0.3))   # ComposeRequest()


def parse_trigger(spec):
    p = spec.split(":")
    if p[0] in ("complex", "fast") and len(p) == 4:
        t = TRIG_COMPLEX if p[0] == "complex" else TRIG_FAST
        base, bits, val = int(p[1], 0), int(p[2], 0), int(p[3], 0)
        lim = 16 if t == TRIG_COMPLEX else 5
        if not (0 <= base <= 15 and 1 <= bits <= lim and base + bits <= lim):
            sys.exit(f"{p[0]} trigger: BASE+BITS must be <= {lim}")
        return t, base, bits, val
    if p[0] == "edge" and len(p) in (2, 3):
        return TRIG_EDGE, int(p[1], 0), int(len(p) == 3 and p[2] == "inv"), 0
    sys.exit(f"bad --trigger {spec!r}")


def load_names(path, n):
    names = [f"ch{i}" for i in range(n)]
    if path:
        i = 0
        for line in open(path):
            line = line.split("#")[0].strip()
            if not line:
                continue
            m = re.match(r"^(\d+)\s+(\S+)$", line)
            if m:
                names[int(m.group(1))] = m.group(2)
            elif i < n:
                names[i] = line
            i += 1
    return names


def main():
    import signal
    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))   # stop the boards on kill too
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dev", action="append", required=True, help="serial port; repeat for chained boards (master first)")
    ap.add_argument("--info", action="store_true")
    ap.add_argument("--trigger")
    ap.add_argument("--freq", type=float, default=100e6)
    ap.add_argument("--pre", type=int)
    ap.add_argument("--post", type=int)
    ap.add_argument("--channels", type=int)
    ap.add_argument("--names")
    ap.add_argument("--out", default="traces/la")
    ap.add_argument("--loop", action="store_true")
    ap.add_argument("--skew", type=int, help="rows to drop from the master's start to align the boards "
                    "(default: the arming offsets' difference; 4 at 100 MHz with a complex trigger)")
    a = ap.parse_args()

    if not 1 <= len(a.dev) <= 5:
        sys.exit("1 to 5 --dev ports")
    boards = [Board(p) for p in a.dev]
    for i, b in enumerate(boards):
        print(f"{'master' if i == 0 else 'board ' + str(i)}: {b.port}: {b.version}, {b.channels} channels, "
              f"max {b.max_freq} Hz, buffer {b.buffer} bytes", flush=True)
    if a.info:
        return
    if len(boards) > 1 and len({b.ver for b in boards}) != 1:
        sys.exit("boards run different firmware versions")
    if not a.trigger:
        sys.exit("--trigger is required")
    ttype, trig, cnt, val = parse_trigger(a.trigger)
    if len(boards) > 1 and ttype == TRIG_EDGE:
        sys.exit("chained boards need a complex or fast trigger on the master (MultiAnalyzerDriver)")
    per = min(b.channels for b in boards)
    nch = a.channels or per
    chans = list(range(nch))
    mode = capture_mode(chans)
    fit = min(b.max_samples(mode) for b in boards)
    max_freq = min(b.max_freq for b in boards)
    if a.freq > max_freq:
        sys.exit(f"--freq above the boards' {max_freq}")
    off_m = offset_for(ttype, a.freq, max_freq)
    off_s = offset_for(ttype, a.freq, max_freq, multi_slave=True)
    pre = a.pre if a.pre is not None else int(fit * 0.8)
    post = a.post if a.post is not None else fit - pre - 2
    if pre < 2 or post < 2 + max(off_m, off_s) or pre + post + 0 > fit:
        sys.exit(f"pre {pre} + post {post} must fit {fit} samples (both >= 2)")
    names = load_names(a.names, per * len(boards))
    os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
    print(f"{len(boards) * nch} channels at {a.freq / 1e6:g} MHz: {pre} samples before the trigger "
          f"({pre / a.freq * 1e6:.1f} us), {post} after ({post / a.freq * 1e6:.1f} us)", flush=True)

    try:
        while True:
            # Others first, the master last (MultiAnalyzerDriver.StartCapture()).
            for b in boards[1:]:
                b.start(chans, a.freq, pre + off_s, post - off_s, TRIG_EDGE, 24, 0)
            if ttype == TRIG_EDGE:
                boards[0].start(chans, a.freq, pre, post, TRIG_EDGE, trig, cnt)
            else:
                boards[0].start(chans, a.freq, pre + off_m, post - off_m, ttype, trig, cnt, val)
            print(f"ARMED {time.strftime('%Y%m%d.%H%M%S')}", flush=True)
            results = [None] * len(boards)
            errors = []

            def rd(i):
                try:
                    results[i] = boards[i].read_result()
                except Exception as e:
                    errors.append(e)
            th = [threading.Thread(target=rd, args=(i,), daemon=True) for i in range(len(boards))]
            for t in th:
                t.start()
            while any(t.is_alive() for t in th):
                for t in th:
                    t.join(0.2)
            if errors:
                raise errors[0]
            ts = time.strftime("%Y%m%d.%H%M%S")
            # Align: the master was armed with off_m extra pre-trigger samples,
            # the others with off_s, so the same instant is off_m - off_s rows
            # later in the master's data (measured on hardware, 2026-12-06: the
            # J4 board's data edges 4-5 samples before the J3 master's; the
            # vendor's GUI leaves this in). Drop that many master rows.
            skew = (a.skew if a.skew is not None else off_m - off_s) if len(boards) > 1 else 0
            results[0] = (results[0][0], results[0][1][skew:])
            n = min(len(r[1]) for r in results)
            path = f"{a.out}.{ts}.csv"
            with open(path, "w") as f:
                f.write(",".join(names[bi * per + c] for bi in range(len(boards)) for c in chans) + "\n")
                for s in range(n):
                    row = []
                    for (cl, samples) in results:
                        w = samples[s]
                        row.extend("1" if (w >> k) & 1 else "0" for k in range(len(cl)))
                    f.write(",".join(row) + "\n")
            trig_row = pre + off_m - skew
            print(f"CAPTURED {ts} {path}: {n} samples, the trigger at sample {trig_row} "
                  f"(la_decode.py --trigger-row {trig_row}; boards aligned by {skew})", flush=True)
            if not a.loop:
                break
    except KeyboardInterrupt:
        for b in boards:
            b.stop()
        print("stopped", flush=True)


if __name__ == "__main__":
    main()
