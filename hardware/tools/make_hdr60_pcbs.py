#!/usr/bin/python3
"""Build the two 2x30 bus header boards from their schematics' netlists (make_hdr60_schematics.py).

    bus_adapter_pbi60: bus_adapter_pbi with the 2x30 header: J1 the XL
        board's PBI socket footprint (on F.Cu, the connector soldered from
        the back), J2 the 2x30 header on the front, pin 1 over J1's pin 1 as
        before, so pins 51-60 run five columns past J1's end. Tracks drawn
        here (route_pbi60()), as on bus_adapter_pbi; the new columns add
        only grounds (51/53/57/59 stay open).
    devkitc_hdr60: one DevKitC-1 (U1, espBusBang's footprint, on the front
        on 2x22 female headers) lengthwise above the 2x30 socket (J1, its
        body on the back, along the bottom edge), checked against the
        adapter's header: seen from the front, socket pin n lies over header
        pin n (bus_header_pattern(), as make_sidecar_hdr_pcb.py does). J1
        sits beside U1, not under it, so a stackable socket's tails stay
        clear (hardware/NEXT_SPIN.md: J1's outline clear on both faces).
        Unrouted: autoroute.sh it.

    S=$(mktemp -d)
    for b in bus_adapter_pbi60 devkitc_hdr60; do kicad-cli sch export netlist -o $S/$b.net hardware/$b/$b.kicad_sch; done
    /usr/bin/python3 hardware/tools/make_hdr60_pcbs.py hardware/sidecar_pcb_xl/sidecar_pcb_xl.kicad_pcb \\
        hardware/espBusBang/atariEspBusBang3.kicad_pcb $S/bus_adapter_pbi60.net $S/devkitc_hdr60.net hardware
    hardware/tools/autoroute.sh hardware/devkitc_hdr60/devkitc_hdr60.kicad_pcb $S/dk.kicad_pcb 30
    cp $S/dk.kicad_pcb hardware/devkitc_hdr60/devkitc_hdr60.kicad_pcb
"""
import os
import sys

from kicad_compat import pcbnew   # KiCad 9 and 10 (kicad_compat.py)
from make_bus_adapter_pcbs import HEADER_ROT, V, bus_header_pattern, link, note, outline, strip, track

mm = pcbnew.FromMM
P, H = 2.54, 1.27


def silk_dot(board, x, y, r=0.3, layer=pcbnew.F_SilkS):
    dot = pcbnew.PCB_SHAPE(board, pcbnew.SHAPE_T_CIRCLE)
    dot.SetLayer(layer)
    dot.SetFilled(True)
    dot.SetCenter(V(x, y))
    dot.SetEnd(V(x + r, y))
    dot.SetWidth(mm(0.1))
    board.Add(dot)


def back_note(board, text, x, y):
    """A note on the back silkscreen, mirrored (it reads right from the back)."""
    t = pcbnew.PCB_TEXT(board)
    t.SetText(text)
    t.SetLayer(pcbnew.B_SilkS)
    t.SetMirrored(True)
    t.SetTextSize(V(1.0, 1.0))
    t.SetTextThickness(mm(0.15))
    t.SetPosition(V(x, y))
    board.Add(t)


def to_fab(fp, layers=(pcbnew.F_SilkS, pcbnew.B_SilkS)):
    for g in fp.GraphicalItems():
        if g.GetLayer() in layers:
            g.SetLayer(pcbnew.F_Fab)


def build_adapter(xl_pcb, net, dst):
    board = pcbnew.LoadBoard(xl_pcb)
    strip(board, keep=("J1",))
    pcbnew.SaveBoard(dst, board)
    link(dst, net)
    board = pcbnew.LoadBoard(dst)
    j1, j2 = board.FindFootprintByReference("J1"), board.FindFootprintByReference("J2")
    # As bus_adapter_pbi (make_bus_adapter_pcbs.py build_pbi()): J1's pins
    # along +x from (X, Y), even row 4.85 mm below; J2's odd row GAP above
    # J1's, pin 1 over pin 1. The left edge as before (1.395 mm left of pin
    # 1's column); the right edge as far past J2's last column (pin 59/60).
    X, Y, GAP = 100.0, 100.0, 3.5
    j1.SetOrientationDegrees(0)
    j1.SetPosition(V(X, Y))
    j2.SetOrientationDegrees(HEADER_ROT)
    j2.SetPosition(V(X, Y - GAP))
    j2.Move(V(X, Y - GAP) - {p.GetNumber(): p.GetPosition() for p in j2.Pads()}["1"])
    EDGE = 63.75 / 2 - 24 * P / 2
    x0, x1 = X - EDGE, X + 29 * P + EDGE
    y0, y1 = Y - GAP - P - 0.85 - 0.6, Y + 7.4
    outline(board, [V(x0, y0), V(x1, y0), V(x1, y1), V(x0, y1), V(x0, y0)])
    cx = X + 24 * P / 2
    note(board, "J1: mount on BACK side", cx, Y + 2.425)
    note(board, "bus_adapter_pbi60", X + 26 * P, Y + 2.425)
    j1.Reference().SetLayer(pcbnew.F_Fab)
    for g in j1.GraphicalItems():
        if g.GetLayer() == pcbnew.F_CrtYd:
            g.SetLayer(pcbnew.B_CrtYd)
    to_fab(j1)
    to_fab(j2)
    silk_dot(board, X, Y - 1.75)          # pin 1 of both, between them
    route(board, j1, j2, X, Y, GAP)
    pcbnew.SaveBoard(dst, board)
    return board


def route(board, j1, j2, X, Y, GAP):
    """make_bus_adapter_pcbs.py's route_pbi() over J2's 30 columns.

    Columns 0-24 as there: odd pins straight down on F.Cu, even pins on B.Cu
    through the gap right of their column, pin 50 (GND) to J1 45 between J1's
    rows, J1 47 into pin 48's run. Columns 25-29 (pins 51-60) have no J1 pin:
    their grounds join the F.Cu GND bus between J2's rows, which now runs to
    column 29; MAIN_TRIG, SC_TRIG and the spares stay open.
    """
    F, B = pcbnew.F_Cu, pcbnew.B_Cu
    pad1 = {p.GetNumber(): p for p in j1.Pads()}
    pad2 = {p.GetNumber(): p for p in j2.Pads()}
    yo2, ye2, yo1, ye1 = Y - GAP, Y - GAP - P, Y, Y + 4.85
    gnd = pad2["1"].GetNet()
    is_gnd = lambda pad: pad.GetNetCode() == gnd.GetNetCode()
    for k in range(30):
        x = X + P * k
        o, e = str(2 * k + 1), str(2 * k + 2)
        if k < 25:
            net = pad2[o].GetNet()
            if pad1[o].GetNet().GetNetCode() == net.GetNetCode():
                wide = is_gnd(pad2[o]) or pad2[o].GetNetname().endswith("VCC50")
                track(board, net, F, 0.8 if wide else 0.25, (x, yo2), (x, yo1))
            if k < 24:
                track(board, pad2[e].GetNet(), B, 0.25, (x, ye2), (x + H, ye2 + H), (x + H, ye1 - H), (x, ye1))
        for n, y in ((o, yo2), (e, ye2)):
            if is_gnd(pad2[n]):
                track(board, gnd, F, 0.35, (x, y), (x, yo2 - H))
            elif k >= 25:
                assert pad2[n].GetNetname().startswith("unconnected-"), (n, pad2[n].GetNetname())   # the new signals: open
    gx = [X + P * k for k in range(30) for n in (str(2 * k + 1), str(2 * k + 2)) if is_gnd(pad2[n])]
    track(board, gnd, F, 0.35, (min(gx), yo2 - H), (max(gx), yo2 - H))
    x23, x24, x25 = X + P * 22, X + P * 23, X + P * 24
    assert is_gnd(pad1["50"]) and is_gnd(pad1["45"])
    track(board, gnd, F, 0.5, (x25, ye1), (x25, (yo1 + ye1) / 2), (x23, (yo1 + ye1) / 2), (x23, yo1))
    assert pad1["47"].GetNetCode() == pad1["48"].GetNetCode()
    track(board, pad1["47"].GetNet(), B, 0.25, (x24, yo1), (x24 + H, yo1 + H))


def build_carrier(esp_pcb, net, adapter_board, dst):
    board = pcbnew.LoadBoard(esp_pcb)
    strip(board, keep=("U1",))
    pcbnew.SaveBoard(dst, board)
    link(dst, net)
    board = pcbnew.LoadBoard(dst)
    u1, j1 = board.FindFootprintByReference("U1"), board.FindFootprintByReference("J1")
    want = bus_header_pattern(adapter_board.FindFootprintByReference("J2"))
    # The board, top view: W x HT mm from (X0, Y0). J1 along the bottom edge,
    # its pads centred on CX; U1 above it, turned so its pin rows run along x
    # (pins 1-22 on top; whichever way that turns it, printed below),
    # its lower row ROWGAP above J1's upper row: the channel the bus nets
    # take from U1's rows (and from under U1) to J1.
    X0, Y0, W = 100.0, 100.0, 80.0
    CX = X0 + W / 2
    U_TOP = Y0 + 3.0                    # U1's upper pin row
    ROWS = 25.0                         # U1's row spacing (the footprint's)
    ROWGAP = 6.5
    J_ROW1 = U_TOP + ROWS + ROWGAP      # J1's upper row
    HT = J_ROW1 + P + 2.6 - Y0
    u1.SetOrientationDegrees(90)
    pads = {p.GetNumber(): p.GetPosition() for p in u1.Pads()}
    # Rows along x now; put the row of pins 1-22 on top, centred on CX.
    p1, p22, p23 = pads["1"], pads["22"], pads["23"]
    if p23.y < p1.y:                    # pins 23-44 on top: turn the other way
        u1.SetOrientationDegrees(270)
        pads = {p.GetNumber(): p.GetPosition() for p in u1.Pads()}
        p1, p22, p23 = pads["1"], pads["22"], pads["23"]
    mid = pcbnew.VECTOR2I((p1.x + p22.x) // 2, p1.y)
    u1.Move(V(CX, U_TOP) - mid)
    j1.SetPosition(V(CX, J_ROW1))
    j1.Flip(j1.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
    for rot in (0, 90, 180, 270):
        j1.SetOrientationDegrees(rot)
        if bus_header_pattern(j1) == want:
            break
    else:
        raise SystemExit(f"no socket orientation matches the header's {want}")
    pb = [p.GetBoundingBox() for p in j1.Pads()]
    j1.Move(V(CX, J_ROW1 + P / 2) - pcbnew.VECTOR2I((min(b.GetLeft() for b in pb) + max(b.GetRight() for b in pb)) // 2,
                                                   (min(b.GetTop() for b in pb) + max(b.GetBottom() for b in pb)) // 2))
    outline(board, [V(X0, Y0), V(X0 + W, Y0), V(X0 + W, Y0 + HT), V(X0, Y0 + HT), V(X0, Y0)])
    jp = {p.GetNumber(): p.GetPosition() for p in j1.Pads()}
    up = {p.GetNumber(): p.GetPosition() for p in u1.Pads()}
    T = pcbnew.ToMM
    # Silkscreen. The front between U1's rows is under the DevKitC once
    # assembled (and its footprint's pin labels fill it): the notes go on
    # the back, beside J1's body, where they stay readable. Pin 1 marks: just
    # outside each part's pin 1, away from pin 2 (J1's on the back too).
    for i, text in enumerate(("devkitc_hdr60   BOARD_VERSION=4   ESP32-S3-DevKitC-1-N8R2 only",
                              "J1: the 2x30 bus socket, mounted on THIS side",
                              "D0-D7 GPIO35-42  MPD 43  PHI2 44  RDY 45  IRQ 46  EXTSEL 47  TRIG 18")):
        back_note(board, text, CX, U_TOP + 6 + 4 * i)
    for pads, fpad, layer in ((jp, "1", pcbnew.B_SilkS), (up, "1", pcbnew.F_SilkS)):
        a, b = pads[fpad], pads["3" if pads is jp else "2"]
        dx, dy = T(a.x) - T(b.x), T(a.y) - T(b.y)
        n = max(abs(dx), abs(dy))
        silk_dot(board, T(a.x) + 1.9 * dx / n, T(a.y) + 1.9 * dy / n, layer=layer)
    j1.Reference().SetLayer(pcbnew.B_Fab)
    u1.Reference().SetLayer(pcbnew.F_Fab)
    pcbnew.SaveBoard(dst, board)
    print(f"  U1 turned {u1.GetOrientationDegrees():g}: pin 1 at {T(up['1'].x):.2f},{T(up['1'].y):.2f}, "
          f"pin 23 at {T(up['23'].x):.2f},{T(up['23'].y):.2f}; J1 on the back, turned {rot}: "
          f"pin 1 at {T(jp['1'].x):.2f},{T(jp['1'].y):.2f}, pin 59 at {T(jp['59'].x):.2f}")
    return board


if __name__ == "__main__":
    xl_pcb, esp_pcb, adapter_net, carrier_net, outdir = sys.argv[1:6]
    out = {}
    for name, build in (("bus_adapter_pbi60", lambda d: build_adapter(xl_pcb, adapter_net, d)),
                        ("devkitc_hdr60", lambda d: build_carrier(esp_pcb, carrier_net, out["bus_adapter_pbi60"], d))):
        dst = os.path.join(outdir, name, name + ".kicad_pcb")
        print(name)
        board = build(dst)
        out[name] = board
        bb = board.GetBoardEdgesBoundingBox()
        nets = sum(1 for fp in board.GetFootprints() for p in fp.Pads() if p.GetNetCode())
        print(f"  outline {pcbnew.ToMM(bb.GetWidth()):.2f} x {pcbnew.ToMM(bb.GetHeight()):.2f} mm; {nets} pads on nets")
    sys.stdout.flush()
    os._exit(0)
