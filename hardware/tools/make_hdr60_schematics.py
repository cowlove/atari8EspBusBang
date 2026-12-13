#!/usr/bin/env python3
"""Generate the two 2x30 bus header boards' schematics (the next spin's header, bus_header.PINS60).

    bus_adapter_pbi60: J1 the PBI card-edge socket (600XL/800XL), J2 the
        2x30 header. As bus_adapter_pbi: header pin n = PBI pin n for 1-50
        (the PBI's NC pins open on J1, GND on the header); of 51-60 the
        grounds join GND and the signals (MAIN_TRIG, SC_TRIG, the spares)
        stay open: none reaches the Atari.
    devkitc_hdr60: a standalone main on one ESP32-S3-DevKitC-1 (N8R2), on
        board version 4's pin map (hardware/NEXT_SPIN.md, "Boot-pin
        hazards": D0-D7 on GPIO35-42, MPD on GPIO43; firmware on branch
        exp-gpio43-mpd), with the 2x30 socket. Based on espBusBang (the
        original standalone PBI board), with nothing but the bus (the user,
        2026-12-13): no RESET drive, no audio, no jumpers or select
        resistors; the DevKitC's USB pins (GPIO19/20) carry USB only.
        MAIN_TRIG (pin 51) is GPIO18, the link's RX on Sidecar boards and
        idle here. The DevKitC's 5V pin takes the Atari's 5 V (VCC50), as on
        espBusBang (its USB then back-feeds the Atari's 5 V: unplug one).

    python3 hardware/tools/make_hdr60_schematics.py hardware/symbols \\
        hardware/sidecar_pcb_xl/sidecar_pcb_xl.kicad_sch hardware/espBusBang/atariEspBusBang3.kicad_sch hardware

The 2x30 symbol comes from the installed KiCad library
(/usr/share/kicad/symbols), as it is: KiCad 10 (KiCad 9 is no longer a
target, the user 2026-12-13). Deterministic UUIDs:
reruns only show changes. Prints the carrier's pin map.
"""
import os
import re
import sys

import bus_header
import sch_gen as g

symdir, xl_sch, esp_sch, outdir = sys.argv[1:5]
SYS_SYMDIR = "/usr/share/kicad/symbols"


HDR_LIB = g.lib_from_symdir(SYS_SYMDIR, "Connector_Generic", "Conn_02x30_Odd_Even")
HDR_PINS = g.pins(HDR_LIB)
assert sorted(HDR_PINS, key=int) == [str(n) for n in range(1, 61)]
HDR_ID = "Connector_Generic:Conn_02x30_Odd_Even"
PBI_ID = "CONN50_5530843-5_TEC:5530843-5"
DEVKITC_ID = "Espressif:ESP32-S3-DevKitC"


def write(name, root, libs, items):
    path = os.path.join(outdir, name, name + ".kicad_sch")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "w").write(g.new_schematic(root, libs, items))
    print("wrote", path)


hdr_nets = {str(n): s for n, s in bus_header.PINS60.items()}
NEW_SIGNALS = ("MAIN_TRIG", "SC_TRIG", "SPARE_MAIN", "SPARE_SC")

# --- PBI adapter, 2x30.
U = g.Uuids("atari8EspBusBang/bus_adapter_pbi60")
root = U()
pbi_lib = g.lib_from_sch(xl_sch, PBI_ID)
pbi_pins = g.pins(pbi_lib)
items = []
JX, JY = 63.5, 40.64
items.append(g.symbol(U, root, PBI_ID, "J1", "5530843-5", "footprints:CONN50_5530843-5_TEC",
                      "PBI card-edge socket, 50 way (TE 5530843-5)", JX, JY, sorted(pbi_pins, key=int)))
items += g.pin_labels(U, JX, JY, pbi_pins,
                      {p: (None if int(p) in bus_header.PBI_NC else bus_header.PINS[int(p)]) for p in pbi_pins})
HX, HY = 165.1, 101.6
items.append(g.symbol(U, root, HDR_ID, "J2", "Bus header 2x30", bus_header.HEADER60_FP,
                      "Bus header 2x30 (hardware/tools/bus_header.py PINS60): mates the board's J1 socket",
                      HX, HY, sorted(HDR_PINS, key=int)))
items += g.pin_labels(U, HX, HY, HDR_PINS, {p: (None if s in NEW_SIGNALS else s) for p, s in hdr_nets.items()})
items.append(g.text(U, "bus_adapter_pbi60: the 600XL/800XL PBI to the 2x30 bus header (hardware/tools/bus_header.py PINS60). "
                    "Header pin n = PBI pin n for 1-50; the PBI's NC pins (33, 37, 39) stay open, the header's are GND. "
                    "Pins 51-60: grounds to GND; MAIN_TRIG, SC_TRIG and the spares open (they never reach the Atari).",
                    25.4, 190.5))
write("bus_adapter_pbi60", root, [pbi_lib, HDR_LIB], items)

# --- The standalone DevKitC carrier, board version 4, 2x30 socket.
# Board version 4's main pins (exp-gpio43-mpd's pinDefs.h): GPIO -> PBI signal.
V4 = {**{n + 1: f"A{n}" for n in range(14)},          # A0-A13 on GPIO1-14
      15: "READ", 16: "A14", 17: "A15",                  # R/W, A14-A15 (version 2's address map)
      **{35 + n: f"D{n}" for n in range(8)},             # D0-D7 on GPIO35-42
      43: "MPD", 44: "PHI2", 45: "READY", 46: "IRQ", 47: "EXTSEL",
      21: "REFRESH",                                     # refresh_, as on every board since 2026-11-18
      18: "MAIN_TRIG"}                                   # header pin 51 (the link's RX on Sidecar boards)
U = g.Uuids("atari8EspBusBang/devkitc_hdr60")
root = U()
dk_lib = g.lib_from_sch(esp_sch, DEVKITC_ID)
dk_pins = g.pins(dk_lib)
dk_nets = {}
for num, (_, _, _, name) in dk_pins.items():
    m = re.match(r"GPIO(\d+)", name)
    if m:
        dk_nets[num] = V4.get(int(m.group(1)))     # None: a no-connect (GPIO0, 19, 20, 48)
    elif name == "5V":
        dk_nets[num] = "VCC50"
    elif name == "GND":
        dk_nets[num] = "GND"
    else:
        dk_nets[num] = None                       # 3V3, CHIP_PU
assert sorted(s for s in dk_nets.values() if s and s not in ("GND", "VCC50")) == sorted(V4.values())
items = []
UX, UY = 76.2, 88.9
items.append(g.symbol(U, root, DEVKITC_ID, "U1", "ESP32-S3-DevKitC-1 (N8R2)", "Espressif:ESP32-S2-DevKitC-1",
                      "Main: ESP32-S3-DevKitC-1-N8R2 (the N8R2 module only), on 2x22 female headers",
                      UX, UY, sorted(dk_pins, key=int)))
items += g.pin_labels(U, UX, UY, dk_pins, dk_nets)
used = set(V4.values()) | {"GND", "VCC50"}
items.append(g.symbol(U, root, HDR_ID, "J1", "Bus socket 2x30", bus_header.SOCKET60_FP,
                      "Bus socket 2x30 (hardware/tools/bus_header.py PINS60), body on the back: mates the adapter's J2",
                      HX, HY, sorted(HDR_PINS, key=int)))
items += g.pin_labels(U, HX, HY, HDR_PINS, {p: (s if s in used else None) for p, s in hdr_nets.items()})
items.append(g.text(U, "devkitc_hdr60: a standalone main (ESP32-S3-DevKitC-1-N8R2) on the 2x30 bus socket, "
                    "board version 4 (D0-D7 GPIO35-42, MPD 43, PHI2 44, READY 45, IRQ 46, EXTSEL 47; A0-A13 GPIO1-14, "
                    "R/W 15, A14-A15 16-17; REFRESH 21; MAIN_TRIG 18). "
                    "Not connected: RESET, AUDIO, EXTDEC, CAS, RAS, SC_TRIG, the spares; GPIO0, GPIO48, the USB pins GPIO19/20. "
                    "The DevKitC's 5V = the Atari's 5 V (VCC50).", 25.4, 190.5))
write("devkitc_hdr60", root, [dk_lib, HDR_LIB], items)

by_gpio = {int(re.match(r"GPIO(\d+)", dk_pins[n][3]).group(1)): (n, s) for n, s in dk_nets.items()
           if re.match(r"GPIO\d", dk_pins[n][3])}
print("devkitc_hdr60:", " ".join(f"GPIO{k}(U1.{n})={s or '-'}" for k, (n, s) in sorted(by_gpio.items())))
