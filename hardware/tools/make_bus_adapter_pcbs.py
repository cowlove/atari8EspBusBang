#!/usr/bin/python3
"""Build the two bus adapter boards from their schematics' netlists.

    bus_adapter_pbi: J1 the XL board's PBI socket footprint (5530843-5;
        footprint on F.Cu, connector soldered from the back, as on the XL
        board), J2 the 2x25 header on the front, its pins in line with J1's
        (header pin n above socket pin n, so each net is a short vertical run).
    bus_adapter_eci: J1 the eci2Pbi adapter's cartridge + ECI fingers, turned
        as on sidecar_pcb_xe (tabs down), J2 the header on the front of a body
        as wide as the tabs.

Both headers have the same rotation and side, so one socket orientation on
sidecar_pcb_hdr mates both (make_sidecar_hdr_pcb.py checks its pads
against bus_header_pattern() here).

    for b in pbi eci; do kicad-cli sch export netlist -o /tmp/$b.net hardware/bus_adapter_$b/bus_adapter_$b.kicad_sch; done
    /usr/bin/python3 hardware/tools/make_bus_adapter_pcbs.py hardware/sidecar_pcb_xl/sidecar_pcb_xl.kicad_pcb \\
        hardware/eci2Pbi/atari8EciToPbi.kicad_pcb /tmp/pbi.net /tmp/eci.net hardware

Then autoroute.sh the ECI board (the PBI board's tracks are drawn here,
route_pbi()). The base board (layers, rules) is the XL
board with everything removed.
"""
import os
import subprocess
import sys

from kicad_compat import pcbnew   # KiCad 9 and 10 (kicad_compat.py)

mm = pcbnew.FromMM
TOOLS = os.path.dirname(os.path.abspath(__file__))
HEADER_ROT = 90      # pins along +x, pin 2's row above pin 1's (-y)


def V(x, y):
    return pcbnew.VECTOR2I(mm(x), mm(y))


def bus_header_pattern(fp):
    """Unit directions pin 1 -> pin 2 (across the rows) and pin 1 -> pin 3 (along them), board coordinates (top view)."""
    pads = {p.GetNumber(): p.GetPosition() for p in fp.Pads()}

    def unit(a, b):
        dx, dy = pads[b].x - pads[a].x, pads[b].y - pads[a].y
        return (round(dx / max(abs(dx), abs(dy))), round(dy / max(abs(dx), abs(dy))))
    return unit("1", "2"), unit("1", "3")


def strip(board, keep=()):
    for t in list(board.GetTracks()):
        board.Delete(t)
    for z in list(board.Zones()):
        board.Delete(z)
    for d in list(board.GetDrawings()):
        board.Delete(d)
    for fp in list(board.GetFootprints()):
        if fp.GetReference() not in keep:
            board.Delete(fp)


def outline(board, pts):
    for p, q in zip(pts, pts[1:]):
        seg = pcbnew.PCB_SHAPE(board, pcbnew.SHAPE_T_SEGMENT)
        seg.SetLayer(pcbnew.Edge_Cuts)
        seg.SetWidth(mm(0.1))
        seg.SetStart(p)
        seg.SetEnd(q)
        board.Add(seg)


def note(board, text, x, y):
    t = pcbnew.PCB_TEXT(board)
    t.SetText(text)
    t.SetLayer(pcbnew.F_SilkS)
    t.SetTextSize(V(1.0, 1.0))
    t.SetTextThickness(mm(0.15))
    t.SetPosition(V(x, y))
    board.Add(t)


def link(dst, net):
    out = subprocess.run([sys.executable, os.path.join(TOOLS, "netlist_to_pcb.py"), dst, net],
                         check=True, capture_output=True, text=True).stdout
    print("  netlist_to_pcb:", " / ".join(out.strip().splitlines()))


def build_pbi(xl_pcb, net, dst):
    board = pcbnew.LoadBoard(xl_pcb)
    strip(board, keep=("J1",))
    pcbnew.SaveBoard(dst, board)
    link(dst, net)                      # J1's symbol link and nets; J2 from the library
    board = pcbnew.LoadBoard(dst)
    j1, j2 = board.FindFootprintByReference("J1"), board.FindFootprintByReference("J2")
    # J1: pins along +x from (X, Y), even row 4.85 mm below. J2: its odd
    # row 3.5 mm above J1's (its pads just clear of J1's silkscreen box),
    # even row above that. The outline is the original single-DevKitC
    # board's (espBusBang) length along J1, 63.75 mm, centred on J1's pins:
    # the connector's ears fit around those edges. Top: J2's pads plus a
    # margin; bottom: J1's silkscreen box (the connector body all on board).
    X, Y, GAP = 100.0, 100.0, 3.5
    j1.SetOrientationDegrees(0)
    j1.SetPosition(V(X, Y))
    j2.SetOrientationDegrees(HEADER_ROT)
    j2.SetPosition(V(X, Y - GAP))
    p1 = {p.GetNumber(): p.GetPosition() for p in j2.Pads()}["1"]
    j2.Move(V(X, Y - GAP) - p1)         # pad 1 exactly over socket pad 1's column
    cx = X + 24 * 2.54 / 2
    x0, x1, y0, y1 = cx - 63.75 / 2, cx + 63.75 / 2, Y - GAP - 2.54 - 0.85 - 0.6, Y + 7.4
    outline(board, [V(x0, y0), V(x1, y0), V(x1, y1), V(x0, y1), V(x0, y0)])
    note(board, "J1: mount on BACK side", cx, Y + 2.425)
    # J1's silkscreen box is longer than the board and J2's outline runs
    # along the edges: both go to F.Fab; a dot between J2 pin 1 and J1 pin 1 marks
    # pin 1 of each. J1's reference sits on the note.
    j1.Reference().SetLayer(pcbnew.F_Fab)
    # J1's body is on the back (soldered in from there): its courtyard too.
    for g in j1.GraphicalItems():
        if g.GetLayer() == pcbnew.F_CrtYd:
            g.SetLayer(pcbnew.B_CrtYd)
    for fp in (j1, j2):
        for g in fp.GraphicalItems():
            if g.GetLayer() in (pcbnew.F_SilkS, pcbnew.B_SilkS):
                g.SetLayer(pcbnew.F_Fab)      # (removing them upsets pcbnew's Python objects)
    dot = pcbnew.PCB_SHAPE(board, pcbnew.SHAPE_T_CIRCLE)
    dot.SetLayer(pcbnew.F_SilkS)
    dot.SetFilled(True)
    dot.SetCenter(V(X, Y - 1.75))
    dot.SetEnd(V(X + 0.3, Y - 1.75))
    dot.SetWidth(mm(0.1))
    board.Add(dot)
    route_pbi(board, j1, j2, X, Y, GAP)
    pcbnew.SaveBoard(dst, board)
    return board


def track(board, net, layer, width, *pts):
    for a, b in zip(pts, pts[1:]):
        t = pcbnew.PCB_TRACK(board)
        t.SetStart(V(*a))
        t.SetEnd(V(*b))
        t.SetLayer(layer)
        t.SetWidth(mm(width))
        t.SetNet(net)
        board.Add(t)


def route_pbi(board, j1, j2, X, Y, GAP):
    """The PBI adapter's tracks, drawn (no autorouter: it left GND pour islands).

    Column k (x = X + 2.54 k) holds pins 2k+1 (odd: J2's lower row, J1's
    upper) and 2k+2 (even: J2's upper row, J1's lower). Odd pins: a straight
    F.Cu run, J2 to J1. Even pins: B.Cu, from J2's pad into the gap right of
    the column (x + 1.27), down through both odd rows, into J1's pad. GND: an
    F.Cu bus midway between J2's rows (nothing else uses F.Cu there), a stub
    to each J2 GND pad. The last column's gap is the board edge: pin 50 (GND)
    joins J1 45 on F.Cu between J1's rows instead. VCC50: J1 47 joins pin
    48's B.Cu run. J1's NC pins (33, 37, 39) stay open.
    """
    P, H = 2.54, 1.27
    F, B = pcbnew.F_Cu, pcbnew.B_Cu
    pad1 = {p.GetNumber(): p for p in j1.Pads()}
    pad2 = {p.GetNumber(): p for p in j2.Pads()}
    yo2, ye2, yo1, ye1 = Y - GAP, Y - GAP - P, Y, Y + 4.85
    gnd = pad2["1"].GetNet()
    for k in range(25):
        x = X + P * k
        o, e = str(2 * k + 1), str(2 * k + 2)
        net = pad2[o].GetNet()
        if pad1[o].GetNet().GetNetCode() == net.GetNetCode():
            wide = net.GetNetCode() == gnd.GetNetCode() or pad2[o].GetNetname().endswith("VCC50")
            track(board, net, F, 0.8 if wide else 0.25, (x, yo2), (x, yo1))
        if k < 24:
            track(board, pad2[e].GetNet(), B, 0.25, (x, ye2), (x + H, ye2 + H), (x + H, ye1 - H), (x, ye1))
        for n, y in ((o, yo2), (e, ye2)):
            if pad2[n].GetNet().GetNetCode() == gnd.GetNetCode():
                track(board, gnd, F, 0.35, (x, y), (x, yo2 - H))
    gx = [X + P * k for k in range(25) for n in (str(2 * k + 1), str(2 * k + 2))
          if pad2[n].GetNet().GetNetCode() == gnd.GetNetCode()]
    track(board, gnd, F, 0.35, (min(gx), yo2 - H), (max(gx), yo2 - H))
    x23, x24, x25 = X + P * 22, X + P * 23, X + P * 24
    assert pad1["50"].GetNetCode() == gnd.GetNetCode() == pad1["45"].GetNetCode()
    track(board, gnd, F, 0.5, (x25, ye1), (x25, (yo1 + ye1) / 2), (x23, (yo1 + ye1) / 2), (x23, yo1))
    assert pad1["47"].GetNetCode() == pad1["48"].GetNetCode()
    track(board, pad1["47"].GetNet(), B, 0.25, (x24, yo1), (x24 + H, yo1 + H))


def build_eci(xl_pcb, eci_pcb, net, dst):
    board = pcbnew.LoadBoard(xl_pcb)
    strip(board)
    src = pcbnew.LoadBoard(eci_pcb)     # keep: the footprint belongs to it
    j1 = pcbnew.FOOTPRINT(src.FindFootprintByReference("J1"))
    board.Add(j1)
    pcbnew.SaveBoard(dst, board)
    link(dst, net)
    board = pcbnew.LoadBoard(dst)
    j1, j2 = board.FindFootprintByReference("J1"), board.FindFootprintByReference("J2")
    # J1 as on sidecar_pcb_xe: turned 180, tabs down, x 100..180.64. Its
    # tabs reach 20 mm below the body, but only their last 7 mm carry
    # contacts, and the cards go in only that far: the tab roots and the
    # relief between the tabs move to RELIEF mm above the contacts. J2's
    # nearer row is GAP_E mm above that, the board's top edge just above J2.
    X0, X1, YTAB = 100.0, 180.64, 100.0
    RELIEF, GAP_E = 2.0, 12.5
    j1.SetOrientationDegrees(180)
    j1.SetPosition(V(X1 + 0.016, YTAB - 0.055))
    root = min(p.GetBoundingBox().GetTop() for p in j1.Pads()) - mm(RELIEF)
    for g in j1.GraphicalItems():
        if g.GetLayer() == pcbnew.Edge_Cuts and g.GetShape() == pcbnew.SHAPE_T_SEGMENT:
            for get, put in ((g.GetStart, g.SetStart), (g.GetEnd, g.SetEnd)):
                p = get()
                if abs(p.y - mm(YTAB)) < mm(0.01):
                    put(pcbnew.VECTOR2I(p.x, root))
    j2.SetOrientationDegrees(HEADER_ROT)
    pin1 = V((X0 + X1) / 2 - 30.48, pcbnew.ToMM(root) - GAP_E)
    j2.SetPosition(pin1)
    j2.Move(pin1 - {p.GetNumber(): p.GetPosition() for p in j2.Pads()}["1"])
    YTOP = pcbnew.ToMM(root) - GAP_E - 2.54 - 0.85 - 0.6
    # Close the tabs' open outline around the body.
    ends = {}
    for g in j1.GraphicalItems():
        if g.GetLayer() == pcbnew.Edge_Cuts:
            for p in (g.GetStart(), g.GetEnd()):
                ends[(p.x, p.y)] = ends.get((p.x, p.y), 0) + 1
    (ax, ay), (bx, by) = sorted(k for k, n in ends.items() if n == 1)
    top = mm(YTOP)
    outline(board, [pcbnew.VECTOR2I(ax, ay), pcbnew.VECTOR2I(ax, top), pcbnew.VECTOR2I(bx, top),
                    pcbnew.VECTOR2I(bx, by)])
    pcbnew.SaveBoard(dst, board)
    return board


if __name__ == "__main__":
    xl_pcb, eci_pcb, pbi_net, eci_net, outdir = sys.argv[1:6]
    pats = []
    for name, build in (("bus_adapter_pbi", lambda d: build_pbi(xl_pcb, pbi_net, d)),
                        ("bus_adapter_eci", lambda d: build_eci(xl_pcb, eci_pcb, eci_net, d))):
        dst = os.path.join(outdir, name, name + ".kicad_pcb")
        print(name)
        board = build(dst)
        bb = board.GetBoardEdgesBoundingBox()
        j2 = board.FindFootprintByReference("J2")
        pats.append(bus_header_pattern(j2))
        nets = sum(1 for fp in board.GetFootprints() for p in fp.Pads() if p.GetNetCode())
        print(f"  outline {pcbnew.ToMM(bb.GetWidth()):.2f} x {pcbnew.ToMM(bb.GetHeight()):.2f} mm; "
              f"{nets} pads on nets; header pattern (1->2, 1->3) {pats[-1]}")
    assert pats[0] == pats[1], pats
    sys.stdout.flush()
    os._exit(0)
