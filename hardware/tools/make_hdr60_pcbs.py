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
# The silkscreen's revision stamp, literal: OSH Park takes the .kicad_pcb as
# is, so a ${GIT_REV} text variable (sidecar_pcb_xl's, filled by
# export_pcbway.sh) would go unfilled. HDR60_STAMP overrides it; set it to
# the commit of the copper being ordered and the date.
STAMP = os.environ.get("HDR60_STAMP", "REV a95415fb 2026-12-13")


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
    # J1's, pin 1 over pin 1. The socket's ears need the board between them
    # (the user, 2026-12-13): at J1 the board keeps the 2x25 adapter's width,
    # 63.75 mm centred on J1's pins, and only above the socket's body (its
    # courtyard reaches 2.64 mm above J1's row) does it widen to the right
    # for J2's last five columns (pins 51-60). GAP 5.0 (3.5 on the 2x25
    # adapter): J2's odd row then sits far enough up for that step to clear
    # the body by ~0.75 mm with its pads 0.75 mm inside the edge.
    X, Y, GAP = 100.0, 100.0, 5.0
    j1.SetOrientationDegrees(0)
    j1.SetPosition(V(X, Y))
    j2.SetOrientationDegrees(HEADER_ROT)
    j2.SetPosition(V(X, Y - GAP))
    j2.Move(V(X, Y - GAP) - {p.GetNumber(): p.GetPosition() for p in j2.Pads()}["1"])
    EDGE = 63.75 / 2 - 24 * P / 2
    x0, x1, xw = X - EDGE, X + 24 * P + EDGE, X + 29 * P + EDGE
    y0, y1 = Y - GAP - P - 0.85 - 0.6, Y + 7.4
    ystep = Y - GAP + 0.85 + 0.75
    body_top = min(pcbnew.ToMM(g.GetBoundingBox().GetTop()) for g in j1.GraphicalItems()
                   if g.GetLayer() == pcbnew.F_CrtYd)
    assert ystep < body_top - 0.5, (ystep, body_top)
    outline(board, [V(x0, y0), V(xw, y0), V(xw, ystep), V(x1, ystep), V(x1, y1), V(x0, y1), V(x0, y0)])
    cx = X + 24 * P / 2
    note(board, "J1: mount on BACK side", cx - 8, Y + 2.425)
    # "UP": the socket is symmetric and unkeyed, so the board would also go
    # on upside down (header below the Atari's edge): pins 1-50 reversed.
    note(board, "bus_adapter_pbi60  UP \u2191", cx + 17, Y + 2.425)
    note(board, STAMP, cx, Y - GAP / 2)   # between J2's and J1's rows
    j1.Reference().SetLayer(pcbnew.F_Fab)
    for g in j1.GraphicalItems():
        if g.GetLayer() == pcbnew.F_CrtYd:
            g.SetLayer(pcbnew.B_CrtYd)
    to_fab(j1)
    to_fab(j2)
    silk_dot(board, X, Y - GAP / 2)       # pin 1 of both, between them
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
    # As espBusBang (the user, 2026-12-13): J1 (on the back) between U1's two
    # pin rows, which run along x, U1 on the front over it: a narrow board,
    # the DevKitC centred over the PBI slot. The 2x30 is longer than U1's
    # rows (73.7 mm of pins against 53.3): U1 is centred on J1's pins 1-50
    # (the PBI's own, so over the adapter's PBI socket), and pins 51-60 run
    # past U1's end. (A stackable J1's tails would meet the DevKitC: this
    # board takes the plain socket, the user's call.)
    CY = 100.0                           # J1's centre line, midway between U1's rows
    j1.SetPosition(V(100.0, CY))
    j1.Flip(j1.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
    for rot in (0, 90, 180, 270):
        j1.SetOrientationDegrees(rot)
        if bus_header_pattern(j1) == want:
            break
    else:
        raise SystemExit(f"no socket orientation matches the header's {want}")
    jp = {p.GetNumber(): p.GetPosition() for p in j1.Pads()}
    ymid = (jp["1"].y + jp["2"].y) // 2
    j1.Move(pcbnew.VECTOR2I(0, mm(CY) - ymid))
    jp = {p.GetNumber(): p.GetPosition() for p in j1.Pads()}
    pbi_cx = pcbnew.ToMM((jp["1"].x + jp["49"].x) // 2)     # the PBI pins' centre
    u1.SetOrientationDegrees(90)
    pads = {p.GetNumber(): p.GetPosition() for p in u1.Pads()}
    p1, p22, p23 = pads["1"], pads["22"], pads["23"]
    if p23.y < p1.y:                    # pins 1-22 on top (either way works; this matches the first layout)
        u1.SetOrientationDegrees(270)
        pads = {p.GetNumber(): p.GetPosition() for p in u1.Pads()}
        p1, p22, p23 = pads["1"], pads["22"], pads["23"]
    centre = pcbnew.VECTOR2I((p1.x + p22.x) // 2, (p1.y + p23.y) // 2)
    u1.Move(V(pbi_cx, CY) - centre)
    up = {p.GetNumber(): p.GetPosition() for p in u1.Pads()}
    T = pcbnew.ToMM
    # The outline: around every pad, 1.6 mm out (espBusBang: ~1.5 around
    # its DevKitC rows); the DevKitC's ends overhang, as on espBusBang.
    allp = list(jp.values()) + list(up.values())
    X0 = T(min(p.x for p in allp)) - 1.6
    X1 = T(max(p.x for p in allp)) + 1.6
    Y0 = T(min(p.y for p in allp)) - 1.6
    Y1 = T(max(p.y for p in allp)) + 1.6
    outline(board, [V(X0, Y0), V(X1, Y0), V(X1, Y1), V(X0, Y1), V(X0, Y0)])
    # Silkscreen. The front between U1's rows is under the DevKitC once
    # assembled (and its footprint's pin labels fill it): the notes go on
    # the back, either side of J1's body, where they stay readable. Pin 1
    # marks: just outside each part's pin 1, away from pin 2 (J1's on the back).
    for text, dy in (("devkitc_hdr60   BOARD_VERSION=4   ESP32-S3-DevKitC-1-N8R2 only", -8.0),
                     ("J1: the 2x30 bus socket, mounted on THIS side", -5.0),
                     ("D0-D7 GPIO35-42  MPD 43  PHI2 44  RDY 45  IRQ 46  EXTSEL 47  TRIG 18", 5.5)):
        back_note(board, text, pbi_cx, CY + dy)
    back_note(board, STAMP, pbi_cx, CY + 8.5)
    # Which way the DevKitC goes in (it fits either way round on its
    # headers): its USB end, on the front at the left, under the DevKitC.
    note(board, "\u2190 USB", T(up["22"].x) + 3.5, (T(up["22"].y) + T(jp["2"].y)) / 2)
    for pads, fpad, layer in ((jp, "1", pcbnew.B_SilkS), (up, "1", pcbnew.F_SilkS)):
        a, b = pads[fpad], pads["2"]
        dx, dy = T(a.x) - T(b.x), T(a.y) - T(b.y)
        n = max(abs(dx), abs(dy))
        silk_dot(board, T(a.x) + 1.9 * dx / n, T(a.y) + 1.9 * dy / n, layer=layer)
    j1.Reference().SetLayer(pcbnew.B_Fab)
    # U1's own silkscreen (its outline, past the board's ends where the
    # DevKitC overhangs, and its pin labels, now over J1's pads) is hidden
    # under the DevKitC anyway: to F.Fab, with its reference and value.
    to_fab(u1)
    u1.Reference().SetLayer(pcbnew.F_Fab)
    u1.Value().SetLayer(pcbnew.F_Fab)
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
