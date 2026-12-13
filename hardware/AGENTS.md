# Hardware: agent workflow notes

How the KiCad work in this directory gets done headless (from a shell, no
KiCad GUI). The repo-root AGENTS.md covers firmware; this file covers boards.

## Tools (on miner6)

| Tool | Where | Notes |
|---|---|---|
| KiCad 9 or 10 | PPA (9 on miner6) or distro (10.0.6 on a24): `kicad-cli` in `/usr/bin` | not the snap (no Python, missing ICU); see "KiCad 9 and 10" below |
| pcbnew Python | `/usr/bin/python3` only | a venv or other Python won't find `pcbnew` |
| Symbol library | `hardware/symbols` | the generators' `<symbols dir>`: the KiCad 9.0.7 symbols they use, vendored so the output doesn't depend on the installed KiCad (10's differ) |
| Freerouting 2.5 | `~/opt/freerouting/freerouting.jar` | needs Java 25+ (class file 69) |
| Java 25 | `~/opt/jre25/bin/java` | portable Temurin JRE |

`setup-hardware-tools.sh` installs all three (KiCad from the PPA with sudo;
Freerouting and the JRE into `~/opt`, pinned versions); each step skips what
is already there.

`autoroute.sh` honours `FREEROUTING_JAR`, `JAVA`, `ROUTE_TIMEOUT` (s),
`OPTIMIZE=true` and `SKIP_NETS`.

## KiCad 9 and 10

The scripts run on both. What differs, and where it's handled:

- **pcbnew's SWIG iterators** (10): `board.GetTracks()`, `GetDrawings()` and
  `footprint.GraphicalItems()` raise `AttributeError ... 'next'`. Import
  pcbnew through `tools/kicad_compat.py` (`from kicad_compat import pcbnew`),
  which aliases it back. `GetBoardPolygonOutlines()` gained a required
  argument: use `kicad_compat.board_polygon_outlines()`.
- **Netlist layout** (10 pretty-prints it): read netlists with
  `tools/kicad_netlist.py`, which normalizes both to 9's compact form for the
  regexes. 10 also suffixes some pin functions with the pin number
  ("GND_22"); make_sidecar_xl_schematic.py strips that.
- **Library symbols** (10's differ): the generators embed the vendored
  9.0.7 symbols in `symbols/`, so their output is the same on both.
- **Footprint fields**: 10's DRC compares Datasheet/Description with the
  schematic, where 9 wrote "~" and 10 reads an empty field;
  netlist_to_pcb.py copies both from the netlist.
- **Library tables**: headless 10 has none until seeded
  (`setup-hardware-tools.sh` copies KiCad's templates), else DRC flags every
  footprint's library.
- **File format**: a board saved by 10's pcbnew is in 10's format
  (version 20260206), which KiCad 9 can't open. Commit boards from one
  version at a time; moving the repo's boards to 10 means miner6 needs 10
  too.

## The next spin

What the next revision should change, and what to vet on the boards now on order: [NEXT_SPIN.md](NEXT_SPIN.md). Add to it as findings come in.

## Boards and who generates what

| Directory | Schematic | Board |
|---|---|---|
| `espBusBang/` | by hand (the original) | by hand |
| `eci2Pbi/` | by hand; the ECI ↔ PBI mapping reference | by hand |
| `espBusBangSidecar/` (DevKitC carrier) | `tools/make_sidecar_schematic.py` from espBusBang | `tools/netlist_to_pcb.py`, `tools/place_sidecar_devkitc.py`, `autoroute.sh` |
| `sidecar_pcb_xl/` (bare modules, PBI) | `tools/make_sidecar_xl_schematic.py` from espBusBangSidecar + its netlist | placed by hand/script, `autoroute.sh` |
| `sidecar_pcb_xe/` (bare modules, cart + ECI) | `tools/make_sidecar_xe_schematic.py` from an XL schematic built with `--sidecar-usbc` (the XL board itself is built without the Sidecar USB-C/RESET parts since the 2026-11-18 re-spin) | `tools/make_sidecar_xe_pcb.py` from the XL board, `autoroute.sh` |

| `bus_adapter_pbi/`, `bus_adapter_eci/` (PBI or cart + ECI to the 2x25 bus header) | `tools/make_bus_adapters.py` (pinout from `tools/bus_header.py`) | `tools/make_bus_adapter_pcbs.py` (it draws the PBI board's tracks); `autoroute.sh` for the ECI board |
| `bus_adapter_pbi60/`, `devkitc_hdr60/` (the 2x30 header: PBI adapter; a standalone DevKitC main, board version 4) | `tools/make_hdr60_schematics.py` (pinout `bus_header.PINS60`; the 2x30 symbol from the installed KiCad 10 library) | `tools/make_hdr60_pcbs.py` (draws the adapter's tracks); `autoroute.sh` for the carrier |
| `sidecar_pcb_hdr/` (bare modules, 2x25 bus header socket) | `tools/make_sidecar_hdr_schematic.py` from an XL schematic built with `--sidecar-usbc` | `tools/make_sidecar_hdr_pcb.py` (the XE board's parts, placed by its `PLACE` table), `autoroute.sh`, `silk_labels.py` |

The chain is espBusBang → espBusBangSidecar → sidecar_pcb_xl → sidecar_pcb_xe.
A change to a generated schematic goes into its generator, then flows down:
regenerate every schematic below it, in order. sidecar_pcb_hdr
hangs off the XL schematic (like the XE board); its placement is its own
(`PLACE` in make_sidecar_hdr_pcb.py), from the XE board's parts. Each README has its
generator's command line.

- **Generated schematics are never hand-edited.** After changing a generator,
  regenerate and check: `kicad-cli sch erc`, `kicad-cli sch export netlist`,
  and compare the netlist with the previous one (the XE generator's job is to
  change only J1: diff every non-J1 pin's net).
- **A refactor must reproduce the committed file byte for byte** (`cmp`). The
  generators use deterministic UUID5s, so reruns only differ where the
  circuit does.
- **Never change a generator's UUID namespace string** (e.g.
  `atari8EspBusBang/sidecar_smd/` in make_sidecar_xl_schematic.py, kept
  across the rename): the board's footprints link to schematic symbols by
  UUID, and new UUIDs orphan every footprint.
- **Check the link after any schematic or board change:**
  `kicad-cli pcb drc --schematic-parity <board>` must report 0 parity issues.

## Editing boards

- **No GUI "Update PCB from Schematic"**: `tools/netlist_to_pcb.py <board> <netlist>`
  does it headless (adds missing footprints from /usr/share/kicad/footprints
  or copies of ones on the board, swaps changed ones in place, links them to
  their symbols, sets every pad's net). New parts land in a staging row
  below the board for a placement script.
- **The DevKitC carrier's sidecar parts are additions after its note**
  (make_sidecar_schematic.py): new symbols there keep every earlier UUID,
  so the board's links survive. make_sidecar_xl_schematic.py strips the
  DevKitC-only parts (J4, J5, J7, R15, R16) and builds its own.
- Prefer pcbnew Python (`LoadBoard`, `FindFootprintByReference`,
  `SetPosition`, `SetOrientationDegrees`, `Flip`, `SaveBoard`) over text edits.
  `tools/pcb_place.py` does text-level moves for when pcbnew isn't available
  (footprint children are stored relative to the footprint, but pad and text
  angles are absolute, so a rotation has to touch every child).
- pcbnew Python gotchas:
  - Remove items with `board.Delete(item)`; `board.Remove()` dies on
    `thisown`.
  - Copy a footprint from another board with `pcbnew.FOOTPRINT(src_fp)` and
    keep the source board referenced until done (`Duplicate()` crashed).
  - An uncaught exception segfaults in garbage collection while Ubuntu's
    apport hook runs, hiding the traceback. To see it, run the script under
    `try: exec(...) except: traceback.print_exc()` then `os._exit(0)`.
  - Pads on no net trip schematic parity: give unconnected pads the
    `unconnected-(...)` net names the netlist uses.
- **Fab limits (OSH Park, 2-layer):** 0.254 mm (10 mil) minimum drill,
  0.127 mm annular ring, 0.152 mm (6 mil) trace and space, 0.381 mm copper to
  edge. The boards' rules (0.3 mm hole, 0.2 mm clearance, 0.5 mm edge) sit
  inside those. KiCad's ESP32-S3-WROOM-1 footprint has 0.2 mm thermal vias:
  after placing one from the library, widen them to 0.3 mm (same 0.6 mm
  pads), e.g. `pad.SetDrillSize(VECTOR2I(FromMM(0.3), FromMM(0.3)))`.
- Parts to hand-solder (the user's preference): R/C 0805 hand-solder
  footprints; regulators on the **back**.
- Placement constraints so far: antennas and the microSD slot point off the
  top edge (antenna region overhanging the edge, its keep-out clear).
  - **XL J1 (PBI)**: footprint on F.Cu, connector soldered from the back,
    odd row (pin 1, GND, left) on top. Never flip it to B.Cu: that mirrors the
    holes.
  - **DevKitC carrier**: the PBI connector and the DevKitCs go on opposite
    sides of the board, the DevKitCs facing out from the Atari. There's no
    clearance for them on the PBI connector's side.
- See it: `kicad-cli pcb render -o top.png --side top -w 1600 -h 900 <board>`
  (and `--side bottom`, `--zoom`), then read the PNG.

## Silkscreen labels and revision stamp

`tools/silk_labels.py <board>` adds plain-English header labels from its
LABELS table: a short name right against each header where it fits, J3's
RFSH/LINK pin labels where they fit, and always a `J<n>: name` legend
block (with pin maps for J2/J7) in the largest open area, front first,
then back. Vias are tented, so silkscreen may cross them. The labels live
in a KiCad group named `silk_labels`; a rerun replaces it, so rerun after
any placement change. Silkscreen only: routing and DRC are unaffected
(check that DRC's silk categories don't change).

It also places `REV ${GIT_REV} ${CURRENT_DATE}`. `CURRENT_DATE` is KiCad's;
`GIT_REV` is a project text variable ("(unreleased)" in the .kicad_pro)
that `tools/export_pcbway.sh` overrides with `git describe` when it plots
Gerbers. A .kicad_pcb uploaded straight to a fab shows the placeholder.

## Fabrication and assembly files

How to fill in PCBWay's order forms, and the answers to their engineers'
review questions: `hardware/gerbers/pcbway/README.md`.

`tools/export_pcbway.sh` writes `hardware/gerbers/pcbway/<board>.zip`
(copper, paste, mask, silk, outline, drill) for every board in `boards`,
and for those in `assembled` also `<board>-bom.csv` and `<board>-cpl.csv`
from `tools/assembly_files.py`. Export from a clean tree (the stamp says
`-dirty` otherwise; the tracked zips themselves count, so `git checkout`
them first). The schematics carry no part numbers: `assembly_files.py`'s
PARTS table maps (Value, Footprint) to a manufacturer part, and it fails on
any placed part without an entry, so a new part needs a line there. SKIP
lists footprints that aren't parts (the XE's edge fingers);
BOTTOM_INSERTED lists through-hole parts on the top layer that go in from
the back (the PBI connector), which the CPL marks Bottom.

## Autorouting

```
ROUTE_TIMEOUT=1200 hardware/tools/autoroute.sh <board.kicad_pcb> ~/kicad-check/<run>/<name>-routed.kicad_pcb 60
```

It never touches the input. Work in a scratch directory (`~/kicad-check/`),
look at the DRC summary it prints, render the result, then copy the routed
board over the original and commit. What it does, and why:

1. **Export DSN** through pcbnew (`tools/specctra.py export`). Routing
   boundary inset 0.5 mm (KiCad's edge clearance: Freerouting doesn't know
   it), following the real outline, plus keepouts over the off-board parts
   of its box and a fence around it. Freerouting cuts concave corners (the
   XE's tab notch) and strays a little past straight edges without them.
2. **Route** with Freerouting, headless, pass limit plus `timeout`. It writes
   the session only at the end, so a run the timeout stops yields nothing.
   The optimizer stage is off: on these boards it took 90 s a pass and
   improved nothing. Typical runs take 1.5–6 min.
3. **Route GND too, then pour.** Leaving GND to the pours alone
   (`SKIP_NETS=GND`) left about 20 islands the stitching couldn't join.
   Routing it and then pouring GND on both layers (`specctra.py import
   --pour GND`, with stitching vias where they join islands) leaves nothing
   unconnected.
4. **Clean up**: GND tracks that DRC flags for clearance are deleted
   (`specctra.py cleanup`); the pour carries GND there.
5. **DRC** with the board's `.kicad_pro`/`.kicad_dru` copied alongside.

Expected DRC leftovers (not errors to chase): `lib_footprint_mismatch` on
the WROOM modules (thermal vias widened, below), `silk_edge_clearance` (module
silkscreen over the antenna overhang), a few `starved_thermal`,
`lib_footprint_issues` for footprints embedded from libraries not in the
table. Anything in `clearance`, `copper_edge_clearance`, `hole_to_hole`,
`unconnected_items` or schematic parity is real.

If routing doesn't complete, move parts rather than raising passes: the
log's `pass #N ... (K unrouted` lines show whether it's converging.

## Shell hazards

- `pkill -f <pattern>` matches the shell running it when the pattern
  appears in its own command line, and kills your command. Use
  `pgrep -f` to get PIDs and `kill` them, or a pattern that can't match
  itself.

## Rules from the user

- Serial flashing of the main ESP32 (J5 or the Sidecar's UART) only with the
  Atari unplugged; unattended test-farm machines flash main by OTA only.
- Boot-pin hazards (GPIO43 = D5 = U0TXD, GPIO45 = D7 = VDD_SPI strap): see the
  repo-root AGENTS.md.
