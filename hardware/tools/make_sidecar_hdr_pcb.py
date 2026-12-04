#!/usr/bin/python3
"""Build the sidecar_pcb_hdr board from sidecar_pcb_xe's (unrouted).

The XE board's parts, placed afresh (PLACE below; 2026-12-04), with its
card edge J1 and tabs gone: J1 is now the 2x25 bus header socket
(bus_header.py), through-hole, its body on the back (the face toward the
Atari; the modules face away, as on the XL board), along the bottom edge.
Its pads are checked against the adapters' header (make_bus_adapter_pcbs.py):
seen from the front, socket pin n lies over header pin n.

    kicad-cli sch export netlist -o /tmp/hdr.net hardware/sidecar_pcb_hdr/sidecar_pcb_hdr.kicad_sch
    /usr/bin/python3 hardware/tools/make_sidecar_hdr_pcb.py hardware/sidecar_pcb_xe/sidecar_pcb_xe.kicad_pcb \\
        /tmp/hdr.net hardware/bus_adapter_pbi/bus_adapter_pbi.kicad_pcb hardware/sidecar_pcb_hdr/sidecar_pcb_hdr.kicad_pcb

The netlist also brings the 2026-11-18 re-spin's main pins, which the XE
board never had (J3: RESET on main IO19; GPIO18 link RX; GPIO21 REFRESH):
reroute everything (autoroute.sh).
"""
import os
import subprocess
import sys

from kicad_compat import pcbnew   # KiCad 9 and 10 (kicad_compat.py)
from make_bus_adapter_pcbs import V, bus_header_pattern, outline, strip

mm = pcbnew.FromMM
xe_pcb, net, adapter_pcb, dst = sys.argv[1:5]

board = pcbnew.LoadBoard(xe_pcb)
keep = tuple(fp.GetReference() for fp in board.GetFootprints() if fp.GetReference() != "J1")
strip(board, keep=keep)
pcbnew.SaveBoard(dst, board)
out = subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "netlist_to_pcb.py"),
                      dst, net], check=True, capture_output=True, text=True).stdout
print("netlist_to_pcb:", " / ".join(out.strip().splitlines()))

board = pcbnew.LoadBoard(dst)
j1 = board.FindFootprintByReference("J1")
want = bus_header_pattern(pcbnew.LoadBoard(adapter_pcb).FindFootprintByReference("J2"))
# Placement (2026-12-04): the XE board's parts, with its right wing gone.
# The top half is the XE board's: U1, the microSD slot and U2 along the top
# edge (antennas and the card off the edge; the modules 60 mm apart, clear
# of each other's antenna keep-out, 24 mm either side of a module's centre),
# the EN/decoupling parts and SD pull-ups between them. Below: J8 (do not
# populate) on the left edge, J9 on the right by U2, the headers, and J1 (the
# socket, its body on the back) along the bottom edge. Regulators on the back.
# ref: (x, y, rotation, back)
X0, XR, YTOP, YBOT = 100.0, 180.64, 60.0, 109.0
CX, CY = (X0 + XR) / 2, 104.0
PLACE = {
    # top half: as on the XE board
    "U1": (110.1, 67.62, 0, False), "U2": (170.54, 67.62, 0, False),
    "J2": (140.32, 70.16, 180, False),
    "C3": (122.5, 64.5, 90, False), "R8": (122.5, 68.5, 90, False), "C4": (122.5, 72.5, 90, False),
    "R15": (127.5, 64.5, 90, False), "R16": (127.5, 68.5, 90, False), "R9": (127.5, 72.5, 90, False),
    "R2": (152.5, 63.0, 90, False), "R3": (152.5, 67.0, 90, False), "R4": (152.5, 71.0, 90, False),
    "R5": (152.5, 75.0, 90, False), "R6": (152.5, 79.0, 90, False),
    "C7": (157.0, 63.0, 90, False), "R10": (157.0, 67.0, 90, False), "C8": (157.0, 71.0, 90, False),
    "R14": (157.0, 75.0, 90, False), "R11": (157.0, 79.0, 90, False),
    # header row: J8 (do not populate) on the left edge, J9 on the right, by U2
    "J8": (X0 + 1.5, 87.5, 0, False),
    "J5": (114.5, 84.0, 0, False), "J6": (121.0, 84.0, 0, False), "J3": (125.0, 84.0, 0, False),
    "R1": (129.5, 84.0, 0, False), "R17": (133.5, 84.0, 0, False), "D2": (137.5, 84.0, 0, False),
    "R12": (144.0, 84.0, 0, False), "R13": (148.5, 84.0, 0, False),
    "C10": (134.5, 88.0, 0, False), "R22": (139.5, 88.0, 0, False), "R7": (144.0, 88.0, 0, False),
    "D1": (149.5, 89.0, 0, False),
    "J4": (156.5, 84.0, 0, False),
    "R18": (166.5, 82.8, 0, False), "R19": (166.5, 85.4, 0, False),
    "R20": (166.5, 88.0, 0, False), "R21": (166.5, 90.6, 0, False),
    "J9": (XR - 3.68, 86.6, 90, False),
    # below
    "C1": (115.5, 94.0, 0, False), "C2": (115.5, 97.5, 0, False),
    "J7": (150.5, 97.0, 90, False),
    "R23": (170.5, 94.0, 0, False), "R24": (170.5, 97.4, 0, False), "C6": (170.5, 100.8, 0, False),
    "C5": (177.0, 94.0, 0, False), "C9": (177.0, 97.4, 0, False), "D3": (177.0, 101.6, 0, False),
    "U3": (108.0, 95.5, 180, True), "U4": (175.8, 97.0, 180, True),
}
for ref, (x, y, rot, back) in PLACE.items():
    fp = board.FindFootprintByReference(ref)
    if fp.IsFlipped() != back:
        fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
    fp.SetOrientationDegrees(rot)
    fp.SetPosition(V(x, y))
# Reference texts beside their part where the default (above) collides.
for ref in ("R18", "R19", "R20", "R21"):
    fp = board.FindFootprintByReference(ref)
    fp.Reference().SetTextAngleDegrees(0)
    fp.Reference().SetPosition(fp.GetPosition() + V(-3.4, 0))
unplaced = [fp.GetReference() for fp in board.GetFootprints() if fp.GetReference() not in PLACE and fp.GetReference() != "J1"]
assert not unplaced, unplaced
j1.SetPosition(V(CX, CY))
j1.Flip(j1.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
for j1_rot in (0, 90, 180, 270):
    j1.SetOrientationDegrees(j1_rot)
    if bus_header_pattern(j1) == want:
        break
else:
    raise SystemExit(f"no socket orientation matches the header's {want}")
# The through-hole socket's origin is pin 1: centre its pads on (CX, CY).
pb = [p.GetBoundingBox() for p in j1.Pads()]
j1.Move(V(CX, CY) - pcbnew.VECTOR2I((min(b.GetLeft() for b in pb) + max(b.GetRight() for b in pb)) // 2,
                                    (min(b.GetTop() for b in pb) + max(b.GetBottom() for b in pb)) // 2))
outline(board, [V(X0, YTOP), V(XR, YTOP), V(XR, YBOT), V(X0, YBOT), V(X0, YTOP)])
pcbnew.SaveBoard(dst, board)
pads = {p.GetNumber(): p.GetPosition() for p in j1.Pads()}
print(f"J1 on the back at {CX},{CY}, rotation {j1_rot}: pin 1 at x {pcbnew.ToMM(pads['1'].x):.2f}, "
      f"pin 49 at x {pcbnew.ToMM(pads['49'].x):.2f}; outline {XR - X0:.1f} x {YBOT - YTOP:.1f} mm")
sys.stdout.flush()
os._exit(0)
