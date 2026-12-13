# devkitc_hdr60: a standalone main on one DevKitC, 2x30 bus socket, board version 4 (draft)

A standalone main board, one ESP32-S3-DevKitC-1-**N8R2** on the next spin's
2x30 bus socket (`../tools/bus_header.py`, `PINS60`), mated to
[bus_adapter_pbi60](../bus_adapter_pbi60/) on a 600XL/800XL. Two jobs (the
user, 2026-12-13), each found out for $20 and a week instead of a full board
spin:

1. **Validate the 60-pin header scheme** (the adapter, the socket, the
   stack's fit and signal integrity) before the main/Sidecar board moves to it.
2. **The hardware test of board version 4's pin map**, the D5 fix
   (`hardware/NEXT_SPIN.md`, "Boot-pin hazards"): D0-D7 on GPIO35-42 and
   MPD on GPIO43, so the ROM's UART0 TX high through main's reset lands on
   MPD (inactive high) instead of D5. Firmware on branch `exp-gpio43-mpd`
   (`-DBOARD_VERSION=4`), csim-tested, never run on hardware.

Based on [espBusBang](../espBusBang/) (the original standalone PBI board),
with nothing but the bus: no RESET drive, no audio, no jumpers or select
resistors. The DevKitC's USB pins (GPIO19/20) carry USB only (the user).

## Main's pins (board version 4)

| GPIO | Signal | Header pin | | GPIO | Signal | Header pin |
|---|---|---|---|---|---|---|
| 1-14 | A0-A13 | 3-9, 11-17 | | 35-42 | D0-D7 | 21-28 |
| 15 | R/W (READ) | 46 | | 43 | MPD | 43 |
| 16 | A14 | 18 | | 44 | PHI2 | 31 |
| 17 | A15 | 20 | | 45 | READY (RDY) | 36 |
| 18 | `MAIN_TRIG` | 51 | | 46 | IRQ | 35 |
| 21 | REFRESH | 40 | | 47 | EXTSEL | 2 |
| 5V | VCC50 (the Atari's 5 V) | 47, 48 | | GND | GND | the header's grounds |

Not connected: GPIO0, GPIO48 (the DevKitC's RGB LED), GPIO19/20 (USB), 3V3,
EN; header RESET (34), AUDIO (49), EXTDEC, CAS, RAS, `SC_TRIG` (53), the
spares (57, 59).

**`MAIN_TRIG` is GPIO18 here**, the i2slink's RX pin on Sidecar boards, idle
with no Sidecar (the user, 2026-12-13). On the next main/Sidecar board it is
GPIO20 (NEXT_SPIN.md), so main's trigger pin is per board version. Nothing
drives `MAIN_TRIG` yet (`-DLA_TRIGGER` marks the bus itself).

## Things to know before building

- **N8R2 only** (quad PSRAM): with octal PSRAM, GPIO35-37 are PSRAM lines.
- **HALT_DEDIC doesn't apply** (the default on master since 2026-12-13): it
  needs halt_ on GPIO35, whose ENABLE1 bit doubles as dedicated channel 3;
  version 4 puts D0 there and RDY on GPIO45. Build version 4 with
  `-DHALT_DEDIC=0` (RDY by the APB path) until the branch merges with a
  mechanism of its own (NEXT_SPIN.md).
- **Straps:** GPIO45 (RDY, idle high) is the VDD_SPI strap: the module's
  flash-voltage eFuse must be burned (`tools/efuse_check.sh`, run by
  `boot.sh`). GPIO46 (IRQ, idle high from the Atari) is harmless with GPIO0
  high; ROM download mode (BOOT held) needs the Atari off, as today.
- **The DevKitC's UART port** (its USB-UART bridge) sits on GPIO43/44, now MPD
  and PHI2. On the older maps these were D5/D6, data lines the Atari drives
  both ways, and every DevKitC board has run clean there, so the bridge
  doesn't drive GPIO44 with its USB unplugged (a driven D6 would have
  corrupted reads). Leave that port unplugged under an Atari anyway, and
  scope PHI2 at GPIO44 on the first board for any loading.
- **Power:** the DevKitC's 5V pin is the Atari's 5 V, as on espBusBang: its
  USB port then back-feeds the Atari's 5 V. Use one or the other.

## The board

76.96 x 28.30 mm, two layers. As espBusBang (the user, 2026-12-13): J1 (the
2x30 socket, its body on the **back**) runs between the DevKitC's two pin
rows, and U1 (the DevKitC, on 2x22 female headers on the front) sits over
it: a narrow board, the DevKitC centred over the PBI slot. The 2x30's pins
are longer than the DevKitC's rows (73.7 mm against 53.3), so U1 is centred
on J1's pins 1-50 (the PBI's own, over the adapter's PBI socket) and pins
51-60 run past U1's antenna end. Its 3V3/antenna end is to the right, USB to
the left (seen from the front); the DevKitC's ends overhang, as on
espBusBang. **A stackable socket doesn't fit here** (its tails would meet the
DevKitC): this board takes the plain socket, the user's call, an exception
to NEXT_SPIN.md's "J1's outline clear on both faces". J1's pads are checked
against the adapter's header: seen from the front, socket pin n lies over
header pin n. The DevKitC footprint's own silkscreen (outline, pin labels)
went to F.Fab: it would lie over J1's pads and past the board's ends, and
the DevKitC hides it anyway. Notes on the back silkscreen, either side of
J1's body; pin 1 dots by both parts' pin 1, "REV <commit> <date>"
on the back below the pin note (literal), and "← USB" on the front at the
left (under the DevKitC: it fits its headers either way round).

Autorouted (`../tools/autoroute.sh`, Freerouting: 37 vias, GND poured on both
layers). DRC with schematic parity: 5 `starved_thermal` (GND pads with one
spoke on a layer; connected through the other) and `lib_footprint_issues`
(the DevKitC footprint embedded from espBusBang's board): nothing else.

Generated: `devkitc_hdr60.kicad_sch` by
[`../tools/make_hdr60_schematics.py`](../tools/make_hdr60_schematics.py), the
board by [`../tools/make_hdr60_pcbs.py`](../tools/make_hdr60_pcbs.py), then
autorouted; the command lines are in
[bus_adapter_pbi60's README](../bus_adapter_pbi60/README.md). Ordering:
upload `devkitc_hdr60.kicad_pcb` to OSH Park as is.

## Bring-up

1. DevKitC alone on USB: `boot.sh` builds `-DBOARD_VERSION=4 -DHALT_DEDIC=0`
   from `exp-gpio43-mpd` merged with master, eFuse checked. Tried
   2026-12-13 (in a scratch clone, not pushed): the merge conflicts only in
   docs and a `pinDefs.h` comment; with master's 2bb35b91 (the ctrl-word
   check names PHI2's bit) it builds with every post-build check passing and
   runs SDX in bus-cycle csim (1,214 I/Os in 60 s, `DONE 0`).
2. On the stack, Atari off: `-DBOARD_SELFTEST=1` (pins by net).
3. SDX: a pool-style soak against an XL board on the same Atari; the D5
   tests in NEXT_SPIN.md section 2 (restarts under a parked 6502).
