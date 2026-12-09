# The next board spin

Started 2026-12-09. A running list of what the next revision of the boards should change, and what to vet first.

## Where we are

**On order:** the unified board [sidecar_pcb_hdr](sidecar_pcb_hdr/) (main and Sidecar as bare modules, with a 2x25 through-hole bus socket), plus its two adapters:
- [bus_adapter_pbi](bus_adapter_pbi/): 600XL/800XL PBI edge → the bus header;
- [bus_adapter_eci](bus_adapter_eci/): 130XE/65XE cartridge + ECI → the bus header.

The header pinout is in `tools/bus_header.py` and the hdr README. Header pin n = PBI pin n.

**In use:**
- [sidecar_pcb_xl](sidecar_pcb_xl/) (PCBWay, REV 6d0de9f6, 5 delivered 2026-12-07);
- the DevKitC carrier [espBusBangSidecar](espBusBangSidecar/);
- the original espBusBang boards (version 1) in the pool;
- the analyzer adapter [pbiLogicAnalyzerAdapter](pbiLogicAnalyzerAdapter/).

**Plan:** vet the header idea on the arriving boards, then spin again quickly with the items below.

## 1. Vet on the boards that are coming

The header approach is new; prove these before spinning.

- **Fit and stack.** Stack height (about 8.5 mm estimated), fit behind each machine (800XL, 600XL, 130XE), and the ECI adapter's fit in the XE's cartridge opening and which way the stack faces. All unchecked (hdr and ECI READMEs).
- **Seating.** The XL board's loose card-edge seating caused failures that looked like a bad board and code-layout effects (2026-12-08, 28:84:85:BA:BA:CC). The adapters now carry the card edge. Check that they seat positively and visibly, and that the header and socket hold under a USB-C insertion at J9 (the socket carries the board's weight and that strain).
- **Keying.** Plain 2x25 pins can go in reversed or one row off, with 5 V on the header. Decide between a shrouded header and a key pin. Until then, mark pin 1 loudly on both parts.
- **Signal integrity through the extra connector.** Two mated connectors and the adapter's traces now sit between the Atari and the ESP32.
  - Run `BOARD_SELFTEST` on the analyzer fixture.
  - Soak SDX in the pool next to an XL board on the same Atari (.2 is the demanding one: D5-sensitive).
  - Compare core 1's timing margins (`tools/core1_cycle_count.py` is static; what changes is the bus edges). Watch for `-16`/`-17`/`-3` rates against the XL board.
- **The link on the new layout.** The rate's clean maximum moved with every wiring change so far. Run `tools/link_sweep.sh` on the hdr board: rising and falling edges per end, up to 468,750 and LINK_FAST's 1,250,000.
- **RESET both ways.** R22 (Sidecar IO3) and R1/J3 (main GPIO19) drive RESET. Confirm:
  - that the Sidecar can sense the Atari's RESET key on the XL's PBI pin 34 and through the ECI adapter (TODO.md: "a reset during a PBI request");
  - that driving it works on both machine families.
- **The XE's READY.** ECI C1 is ANTIC's HALT output, not the 6502's RDY. Bank swaps on an XE need the RDY bodge (ANTIC pin 15). Check whether the ECI adapter is the right place to give that bodge a home (below).

## 2. Changes wanted on the main/Sidecar board

### Boot-pin hazards
- **D5 on GPIO43 (U0TXD).** The ROM drives it high through every reset of main. On the 800XLs this beats the DRAM and derails a parked 6502. Today only parks with bit 5 set survive (`BCS *`). Options:
  - move D5 to a non-strap, non-UART pin (the board is out of pins: it would need one freed);
  - a series resistor on D5, so the DRAM wins during reset. It costs edge speed on a line core 1 drives with tens of ns of margin: measure;
  - a buffer. It adds delay on every data line, and core 1's timing is tight.
  - Decide with the analyzer: capture D5 during a main reset on an 800XL.
- **GPIO45 = D7 is the VDD_SPI strap.** Main modules seem to ship with the eFuse burned (2 of 2), and `flash efuse` covers the rest. Keep the 3.3 V burn in the bring-up steps; no board change unless a pin frees up.
- **GPIO46 = MPD is a strap.** ROM download mode needs the Atari off. Fine as long as main is only serial-flashed off the Atari (the user's rule). Note it on the silkscreen.

### Supply monitoring
- **Monitor the Atari's 5 V.** Two pool problems (.5, .7) were sagging supplies, found late. Add a divider from VCC50 to a Sidecar ADC pin and report the voltage in the 20 s stats line and the boot report. Header pin 48 (`VCC50_2`) is unused on the hdr board and is a natural source.

### Debug and analyzer access
- **A firmware trigger line (FWTRIG).** The Sidecar's IO8, IO18, IO21 and IO38 are already on J7 (behind R18-R21). Wire one to the analyzer as FWTRIG before any spin. It replaces LA_TRIGGER's extSel_ trick, which disturbs the bus it marks. On the next spin, give it a labelled pad or a pin on the analyzer header.
- **Test points** for PHI2, R/W, RDY, EXTSEL, REFRESH and the link's three lines, for the scope and the ascope. These are cheaper than another interposer.
- **Main's console.** The bare main module has no USB: it talks over the link or J5. Keep a reachable UART pad for bench bring-up.

### The link
- Keep TX, RX and BCLK short and ground-guarded, away from the bus lines. RX next to R/W relocked at 312,500 on the carrier.
- Consider series termination pads (22-33 Ω, 0 Ω by default) at each source: the Sidecar's slave TX timing, as seen by main's RX, decided the clean rates (`docs/LINK_TIMING.md`).

### Loading on the address lines
- The halted 6502 lost A15 (1→0) late in halts of ~0.5 ms or more (2026-12-07, .1/.8). Firmware now keeps halts short. On the hardware side, keep the load on the address lines low: count the taps (main, the Sidecar's taps, an analyzer) and avoid stubs.

### Carry-overs from the XL/XE boards
- GPIO19's RESET option (J3) stays a jumper; the firmware can't see it.
- AUDIO (pin 49) is driven by the Sidecar's IO47 through R7. Keep main's GPIO0 (link TX) away from it: on the version 1 board they shared a net and the link reached PBI audio.
- Check the Sidecar module's pins against `sidecar/main/` (link TX 46, RX 9, BCLK 10, main EN 11, serial-flash TX/RX 12/13, RESET drive 3, SD 1/2/39-42, LED 48, audio 47).

## 3. Changes wanted on the adapters

- **PBI adapter:** a straight pass-through, CAS/RAS/EXTDEC included. Nothing wanted yet beyond keying and seating (section 1).
- **ECI adapter:** give the XE's RDY bodge a home.
  - A pad for a flying lead from ANTIC pin 15 (RDY), and a jumper choosing what reaches header pin 36: ECI C1 (HALT) or the bodge.
  - Without the bodge, main must know it can't halt on an XE (the PORTB-write halts would do nothing useful).
- **A third adapter, the analyzer interposer.** The 2x25 header makes the logic analyzer a stackable interposer: header in, socket out, the analyzer's taps in between. One analyzer card then serves the XL and the XE, and the main board is unchanged. This is where the next analyzer adapter belongs. Its plan is in [`docs/LOGIC_ANALYZER.md`](../docs/LOGIC_ANALYZER.md):
  - PHI2, RW, RDY, EXTSEL, REFRESH and IRQ on both analyzer boards;
  - A0-A15 on one board's trigger channels, and data plus control on the other's;
  - FWTRIG;
  - short stubs, with no buffers of our own: the analyzer boards' TXU0104 front ends already buffer every input;
  - an ascope header.
  - Note: an interposer adds another connector pair. Measure it with `BOARD_SELFTEST` and soak runs against the plain stack.

## 4. Open questions

- What do PBI pins 33, 37 and 39 carry on the 600XL/800XL? (GND on the header today.)
- Does the XE's ECI carry RESET usably, and does the XL's PBI RESET follow the key?
- Is 2.54 mm pitch right for the bus header, or 2.0 mm (about 12 mm less strip)?
- Is there a pin to free for D5? This depends on whether GPIO19 (the RESET option) or another pin can be given up.

## How to add to this

Add items where they belong, with the date and the evidence (a stash run, a capture, a commit). When a spin is ordered, move its items into the board's README ("what this revision changed") and start the list again.
