#!/usr/bin/env python3
"""Hold a failure's SIO_RING (main's last sector writes, pbi.h) against the
disk images the Sidecar saved at the failure.

  tools/sio_ring_check.py <log> D2=<prefix>.D2.atr.gz [D1=...]

For each drive given, the last write in the ring to each sector is compared
with that sector in the image: the Fletcher-16 main computed of the data it
sent, against the same sum of the image's bytes. A match: the image holds
what main sent, so damage there was already in what main gathered (the
6502's buffer, or main's gather from it). A mismatch: main sent other bytes
than the image holds (the link, the Sidecar's write), or the sector was
written again after the ring's record. Records flagged split, unmapped or
copied are the transfers the board didn't serve from one mapped run.
"""
import gzip
import re
import sys

LINE = re.compile(r"SIO_RING: #(\d+) D(\d+) ([RW]) cmd ([0-9a-f]{2}) sector (\d+) \$([0-9a-f]{4})\+(\d+) "
                  r"run (\d+) portb ([0-9a-f]{2}) sum ([0-9a-f]{4})([a-z ]*) \((\d+) s\)")


def fletcher16(data):
    a = b = 0
    for x in data:
        a = (a + x) % 255
        b = (b + a) % 255
    return b << 8 | a


def load_atr(path):
    raw = gzip.open(path).read() if path.endswith(".gz") else open(path, "rb").read()
    if raw[:2] != b"\x96\x02":
        sys.exit(f"{path}: not an ATR image")
    return raw[16:], raw[4] | raw[5] << 8


def sector_bytes(img, secsize, sector, length):
    # Double density: sectors 1-3 are stored as 128 bytes, the rest secsize.
    if secsize == 128 or sector <= 3:
        off = (sector - 1) * 128
    else:
        off = 3 * 128 + (sector - 4) * secsize
    return img[off:off + length]


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    images = {}
    for arg in sys.argv[2:]:
        unit, _, path = arg.partition("=")
        images[int(unit.lstrip("Dd"))] = load_atr(path)
    last = {}
    for line in open(sys.argv[1], errors="replace"):
        m = LINE.search(line)
        if not m or m.group(3) != "W":
            continue
        n, unit, sector, length = int(m.group(1)), int(m.group(2)), int(m.group(5)), int(m.group(7))
        last[(unit, sector)] = (n, m.group(6), length, int(m.group(8)), m.group(9), int(m.group(10), 16),
                                m.group(11).strip(), int(m.group(12)))
    if not last:
        sys.exit("no SIO_RING write records in the log (a failure exit lists them)")
    counts = {}
    for (unit, sector), (n, addr, length, run0, portb, sum_, flags, sec) in sorted(last.items()):
        if unit not in images:
            continue
        img, secsize = images[unit]
        data = sector_bytes(img, secsize, sector, length)
        got = fletcher16(data)
        ok = got == sum_
        counts[ok] = counts.get(ok, 0) + 1
        if not ok or flags:
            print(f"D{unit} sector {sector}: #{n} ${addr}+{length} run {run0} portb {portb} {flags or '-'} "
                  f"({sec} s): main sent {sum_:04x}, image {got:04x} {'ok' if ok else 'MISMATCH'}")
    print(f"{counts.get(True, 0)} sectors match the image, {counts.get(False, 0)} don't "
          f"(the last write to each sector in the ring, drives {sorted(images)})")


if __name__ == "__main__":
    main()
