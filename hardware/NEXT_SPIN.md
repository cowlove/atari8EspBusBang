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

**Drawn for OSH Park (2026-12-13), the 60-pin scheme's and version 4's cheap test:** [bus_adapter_pbi60](bus_adapter_pbi60/) (the PBI adapter with the 2x30 header) and [devkitc_hdr60](devkitc_hdr60/) (a standalone main on one DevKitC-1-N8R2, the 2x30 socket, board version 4's pin map; `MAIN_TRIG` on GPIO18, the USB pins USB only). Problems show up for $20 and a week instead of a full spin (the user).

**Decide before the next order** (a pin move can't wait for the spin after):
- **D5: adopt board version 4's pin map or not** (the data byte on GPIO35-42, MPD on GPIO43; firmware ready on `exp-gpio43-mpd`). If yes, the next main/Sidecar board routes it, and the branch merges with it. The inputs are section 2's "Boot-pin hazards": the prototype's hardware test, the power-on timing test, and whether a soft restart covers reboots under a running Atari.

## The agreed direction (the user, 2026-12-09)

### The bus header carries everything the analyzer could want
- **Every PBI line crosses the adapters to the header**, even those main never uses (RAS, CAS, EXTDEC, RESET, AUDIO), so the analyzer interposer can see them. Today's PBI adapter already passes all of them; the ECI adapter has no source for EXTDEC/CAS/RAS.
- **The header grows to 2x30 (60 pins), still two rows** (decided by the user, 2026-12-09):
  - **Why two rows:** the ECI adapter can then take a right-angle header, so the main/Sidecar board sits in the same orientation behind an XE as the XL board does behind an XL.
  - **Pins 1-50 stay PBI pins 1-50,** so the PBI adapter remains a straight pass-through. The PBI's pins 33, 37 and 39 are NC/reserved in the PBI spec (the user, 2026-12-09) and stay GND on the header.
  - **Pins 51-60 are new.** None reaches the Atari's bus: the adapters leave them off the edge. Only the main/Sidecar board and the analyzer interposer connect to them. Proposed:

| Pin | Signal | Pin | Signal |
|---|---|---|---|
| 51 | `MAIN_TRIG` (main GPIO20, active low) | 52 | GND |
| 53 | `SC_TRIG` (Sidecar IO38) | 54 | GND |
| 55 | GND | 56 | GND |
| 57 | spare (main side) | 58 | GND |
| 59 | spare (Sidecar side) | 60 | GND |

  - **Each new signal sits beside a ground** (its even-numbered partner), and the ground count goes from 12 to 18.
  - **Pin 55 is a plain ground** (the user, 2026-12-11). It was to be `MAIN_3V3_SENSE`, main's 3V3 for the analog sampler; dropped: main's 3V3 is trusted, and its brownout detector covers a doubt.
  - **The spares** are routed to pads on the main/Sidecar board, for whatever comes next (a second trigger, a sense line), so a future need doesn't force another header change.
- **Mechanics to recheck:**
  - **Pitch: 2.54 mm** (the user, 2026-12-09): easy to solder, and simple right-angle connectors are easy to find. A 2x30 at 2.54 mm is 76.2 mm long. The hdr board is 80.6 mm wide, which leaves ~2 mm a side; widen the board if routing or the socket's body needs it.
  - The adapters grow to match.
  - Keying (section 1) still applies.
  - **A stackable socket for J1** (the user, 2026-12-10): a long-tail female header (Arduino-shield style; e.g. Samtec's ESQ elevated sockets come in 2x30, to be sourced) in J1's footprint, soldered from the back as today. Its tails come out on the module side, on J1's strip, where nothing else goes (hdr README). Pin n of the tails lies over pin n of the socket, so another board, or an interposer, plugs straight into it, with no mirroring and no adapter. It's the same footprint as the plain socket, so it's an assembly-time choice; it serves the test fixture and the interposer (below).
    - **Decided (the user, 2026-12-10):**
      - **Every board keeps J1's outline clear on both faces,** so a stackable header always fits. This is a layout rule for every spin.
      - **Deployed boards get the plain socket.** One or two boards are assembled with the stackable socket as fixture boards.
      - **Insertion depth isn't a concern:** this is the use stackable headers are made for. Their tails are long enough to go through a 1.6 mm board and still seat fully in a standard socket.
    - **Keying** still works with a clipped tail and a plugged hole, as with a key pin. A shrouded header on the tails doesn't.
- **`tools/bus_header.py` stays the one source of the pinout.** The boards now on order stay 2x25; the 2x30 belongs to the next spin.

### Trigger lines everywhere they help
- **Main → the Sidecar's sampler.** Wire `MAIN_TRIG` to a Sidecar input too (**IO18**, the user, 2026-12-11), on the main/Sidecar board itself. The Sidecar's bus sampler (`sidecarSampler`) has always wanted a trigger or sample-mark line from main, and this one arrives with no link latency.
- **`SC_TRIG`** (Sidecar **IO38**, the user, 2026-12-11) marks the Sidecar's own events (a link stall, `MAIN_LINK_SILENT`, an OTA step). It goes to the analyzer through the header.
- **To the analyzer:** both, on the interposer's digital channels (`MAIN_TRIG` in a trigger group), and `MAIN_TRIG` also on the analog header.

### The Sidecar measures the Atari's 5 V
- A divider from the Atari's 5 V (header pin 48, `VCC50_2`, unused on the hdr board) to the Sidecar's **IO8**, its only spare ADC1 pin (ADC2 shares with WiFi). Then report it in the 20 s stats line, the boot report and the exit report, next to the die temperatures.
- Suggested divider: 47 kΩ over 68 kΩ (5.0 V → 2.96 V; 5.25 V → 3.10 V), with 100 nF at the pin (a supply: slow is fine). Calibrate with the ESP-IDF ADC calibration scheme.
- Why: sagging Atari supplies caused trouble on .5 and .7 and were found late.

### The analyzer interposer
- **Mechanics: the two analyzer boards inline, chained end to end** (the user, 2026-12-11). Orient the two analyzer headers so the boards sit in a line, end to end, so the 3-pin daisy-chain connectors on the analyzer boards' end edges meet directly, as the analyzer's design intends (no jumper wires between them). The header spacing comes from the user's caliper measurements of the V2 boards (pending: header-to-header pitch along the line, and where each board's chain connector sits relative to its input header).
- **The digital channel map:** `docs/LOGIC_ANALYZER.md`, "Proposed channel map". Board A carries A0-A15 on its trigger channels. Board B carries the control lines and `MAIN_TRIG` in its fast-trigger group, plus D0-D7. Both boards carry PHI2, RW, RDY, EXTSEL, REFRESH and IRQ.
- **An analog header for the analog sampler** (`tools/ascope_esp32/`: a classic ESP32, a D1 Mini clone; not the Pico 2 version in `tools/ascope/`). **Raw signals only on the interposer** (the user, 2026-12-11): the sampler is disconnected most of the time, so the interposer carries no dividers or capacitors, just the bus lines to the header, and nothing loads the bus when the sampler is off. The dividers live on the sampler's own carrier board (below).
  - The classic ESP32's ADC1 runs continuously through I2S DMA at up to 2 MS/s, shared round-robin over the channels in use. The S3's ADC tops out at 83 kS/s, which is why it's a classic ESP32.
  - It has 6 ADC1 inputs: GPIO36, 39, 32, 33, 34, 35. Rate per channel: 2 MS/s with one channel (500 ns a sample, about one bus cycle), 1 MS/s with two, ~333 kS/s with all six.
  - Status: built and run once on a24's board with a software trigger (77,824 samples at 2 MS/s, 2026-12-08). Nothing wired yet.
- **The header carries:**
  - 4 analog lines brought out first (the user, 2026-12-11: the 3-4 signals of most interest): A15, RDY, the 5 V rail, D5 (channels 1-4 below; the lead-in suite showed the data bus's content during a hold sets A15's decay, so a data line earns its place); channels 5-6 (RESET, MPD/D7) as unpopulated divider positions, fitted when wanted;
  - `MAIN_TRIG`, the analyzers' chain trigger (`TRIG`) and `SC_TRIG` as digital inputs;
  - GND.
- **Firmware change:** the sampler takes the chain trigger on GPIO16 (rising edge) today. It needs `MAIN_TRIG` on another pin (e.g. GPIO17, falling edge: it's active low) and a per-capture choice of trigger source.
- **The six channels.** Slow and medium phenomena: a bus cycle is 560 ns, so single cycles are visible only at the one-channel rate.

| Channel | Signal | What it would show |
|---|---|---|
| 1 | A15 | The halted 6502 losing A15 late in long holds (~0.5-1+ ms): whether the level sags slowly or drops |
| 2 | 5 V (header 47/48) | Supply sag and ripple under load; the power-on ramp |
| 3 | READY (RDY) | The held level during a halt (fully low?) and the open-drain release's rise |
| 4 | D5 | The contention during main's reset: the ROM driving U0TXD high against the DRAM shows as an intermediate level (the D5 decision, section 2) |
| 5 | RESET | The power-on reset ramp; on a modded Atari, the shared reset line |
| 6 | jumper: MPD or D7 | MPD (GPIO46) and D7 (GPIO45) are the other two strap pins on the bus, worth the same look as D5 during main's reset |

- **The sampler carrier board** (new, the user, 2026-12-11; not yet designed): super-simple, female headers for the D1 Mini ESP32 and the dividers with their ADC-pin capacitors (below); a cable or header to the interposer's analog header. Put each divider's top resistor right at the carrier's input connector, so the cable is the only stub on the bus line, and keep the cable short.
- **A15's divider loads the line it measures** (only while the sampler is connected). 130 kΩ to ground on the held 6502's A15, the very node that decays. A 10 kΩ pull-up on A15 (to 5 V, 2026-12-11) changed nothing, so a weaker pull-down probably doesn't either, but check: compare the suite's onsets with the divider fitted and not (a jumper or a DNP link in series), or use ~10x higher values for A15 (1.3 MΩ, with the capacitor sized for the resulting RC).
- **Dividers only, no followers** (the user, 2026-12-09). The sampler is for gradual changes over tens of microseconds and more (drain-down, sag, ramps). Fast analog edges get a real scope.
  - **Scale 5 V to ~2.4 V.** The classic ESP32's ADC is nonlinear above ~2.45 V even at its widest attenuation, and its pins aren't 5 V tolerant. Use a ratio of ~0.47:
    - bus lines: 68 kΩ over 62 kΩ (130 kΩ load on the line; 5.0 V → 2.38 V, 5.25 V → 2.50 V);
    - the 5 V rail: ten times lower, 6.8 kΩ over 6.2 kΩ (the rail doesn't mind the load).
    - The sampler's notes assume 2:1, which is a touch high; calibrate either way.
  - **A small capacitor at each ADC pin.** The round-robin switching makes the ADC's sampling capacitor pull charge from each input in turn, and a high-impedance divider can't refill it before the next sample. A local capacitor supplies that charge, keeping the error to a few percent and channels from bleeding into each other. Keep the RC (the divider's Thevenin resistance × C) a few microseconds, well under the timescales we want:
    - bus lines: ~32 kΩ × 220 pF ≈ 7 us;
    - the 5 V rail: ~3.2 kΩ × 1 nF ≈ 3 us.
  - Fewer channels in a capture means less switching and cleaner readings.
  - No 3V3 needed from the interposer: its header carries the raw signals, the triggers and GND; the carrier divides them.

## 1. Vet on the boards that are coming

The header approach is new; prove these before spinning.

- **Fit and stack.** Stack height (about 8.5 mm estimated), fit behind each machine (800XL, 600XL, 130XE), and the ECI adapter's fit in the XE's cartridge opening and which way the stack faces. All unchecked (hdr and ECI READMEs).
- **Seating.** The XL board's loose card-edge seating caused failures that looked like a bad board and code-layout effects (2026-12-08, 28:84:85:BA:BA:CC). The adapters now carry the card edge. Check that they seat positively and visibly, and that the header and socket hold under a USB-C insertion at J9 (the socket carries the board's weight and that strain).
- **Keying: left open** (the user, 2026-12-11). Plain 2-row pins (2x25 now, 2x30 next) can go in reversed or one row off, with 5 V on the header. Use shrouded, keyed connectors if suitable ones can be found; otherwise, for our own use, trim the end ground pin (pin 59/60's end) off the male header and fill that hole of the female header with hot glue. Either way, mark pin 1 loudly on both parts.
- **Signal integrity through the extra connector.** Two mated connectors and the adapter's traces now sit between the Atari and the ESP32.
  - Run `BOARD_SELFTEST` on the analyzer fixture.
  - Soak SDX in the pool next to an XL board on the same Atari (.2 is the demanding one: D5-sensitive).
  - Compare core 1's timing margins (`tools/core1_cycle_count.py` is static; what changes is the bus edges). Watch for `-16`/`-17`/`-3` rates against the XL board.
- **The link on the new layout.** The rate's clean maximum moved with every wiring change so far. Run `tools/link_sweep.sh` on the hdr board: rising and falling edges per end, up to 468,750 and LINK_FAST's 1,250,000.
- **RESET and the XE's HALT are Atari mods, not board features** (the user, 2026-12-09):
  - On both the PBI and the ECI, RESET is a buffered output. A board can't drive the Atari's reset or sense the key through it on any machine. The ECI's HALT (C1) is likewise ANTIC's buffered output, not the 6502's RDY. (The XL's PBI READY is the real RDY: halts work there.)
  - **The plan is an optional mod to the Atari:** cut the trace and bodge the PBI/ECI RESET pin to the **input** of the 74LS14 that drives the 6502's RESET, the node the reset button grounds, which is also the power-on RC delay (the user, 2026-12-09). The 74LS14's output is a totem pole on every machine: never drive that. Pulling the input node low resets the Atari like the button. The node also shows the button and the power-on ramp, so the same pin senses resets. Our drives must stay open drain (pull low only), as R1/R22 are. On an XE, also cut the ECI HALT trace and bodge it to RDY.
  - **The 800XL's bodge point** (2026-12-14, from the ezContents redrawn schematic, Rev 2, sheet PER_INTERFACE, which says it's based on the Field Service Manual; values match the FSM's parts list; https://ezcontents.org/sites/default/files/downloads/Atari800XL_schematics_rev2.pdf):
    - The circuit: +5V → R39 (56K) → the node → C49 (47 µF) → GND; CR1 (1N4148) from the node to +5V (dumps C49 at power-off). The node is U19E's input (74LS14 pin 11); pin 10 → U19D pin 9; **U19D pin 8 is the RST net**, one net to the 6502's RES (pin 40), the PIA's RST (U23 pin 34) and PBI pin 34. The PBI has no buffer of its own: cut pin 34's trace **at the edge finger**, so the CPU and PIA keep U19D.
    - The RESET key: node → R40 (100 Ω) → L14 (22 µH) → **J8 pin 23 (RST_SW)**, the keyboard connector; the key grounds it.
    - **Bodge PBI pin 34 to J8 pin 23** (or R40/L14's junction), not to C49 directly: our pull then goes through R40 as the key does. With our 220 Ω the pull discharges C49 with τ ≈ 15 ms, below the 74LS14's ~0.9 V threshold after ~25-30 ms: **hold it low ≥ 50 ms**. After release C49 recharges through 56K (τ ≈ 2.6 s): about 1 s of reset, as after the key.
    - Sensing: no current flows, so the pin reads the node: the key, the power-on ramp, our own pulls. Unpulled, the node sits at 5 V through 56K; the ESP32's clamp holds it at ~3.9 V (~20 µA), still far above the 74LS14's 1.7 V (better than stock: there the pin sees U19D's totem-pole 5 V through 220 Ω, ~5 mA into the clamp). The node's edges are slow (56K × 47 µF), and the S3's inputs have no hysteresis by default: debounce in software or turn on the pad's hysteresis.
    - Sams GridTrace (finding the parts): R40 and CR1 at M-23, R39 at L-22, C49 at I-17 (OCR reads it 1-17), U19 at J-16.
    - Before and after the cut, with an ohmmeter (Atari off): pin 34 to U19 pin 8 and 6502 pin 40 before; after, pin 34 open to U19 pin 8, and U19 pin 8 still reaching 6502 pin 40 and PIA pin 34. Test: the key drops pin 34 to ~0 V; pin 34 to GND through 220 Ω for ~100 ms resets the Atari.
    - **Other machines unchecked:** the 600XL's point is reportedly "74LS14 pin 3" (a gate input: probably the same node on another gate; https://blog.3b2.sk/igi/post/Atari-800XL-upraveny-povodny-cold-reset-Modify-cold-reset.aspx); the 130XE needs its own schematic: deferred until the user next has one open (2026-12-14).
  - So the boards just pass these pins through. R22 (Sidecar IO3) and R1/J3 (main GPIO19) matter only on a modded machine. **The only board change the mod needs is the 220 Ω below** (R1, R22); the boards built so far fit 0 Ω there (the BOMs: R1 on the XL board and the carrier, R1 and R22 on the XE). On a modded machine, 0 Ω leaves only R40 limiting C49's discharge into the ESP32 pin (~50 mA peak at J8 pin 23, unlimited at C49), over the pin's rating: **swap in 220 Ω by hand on any board that will drive a modded machine.**
  - **To vet:** that a modded XL's PBI pin 34 can be both sensed and driven, from the Sidecar and from main.

## 2. Changes wanted on the main/Sidecar board

### Boot-pin hazards
- **D5 on GPIO43 (U0TXD).**
  - **The problem:** the ROM sets up UART0 at every reset of main, so TX idles high and D5 is driven high from the reset until the bootloader hook makes the pin an input (the ROM's boot: a window, not a blip). On the 800XLs this beats the RAM: a parked 6502 fetching a byte with bit 5 clear reads it with bit 5 set, and leaves its loop (a `JMP $3000` park, within ~10 ms of every restart). The 130XEs and the 600XL never minded. Today only parks with bit 5 set survive (`BCS *`).
  - **The leading fix: move the data byte to GPIO35-42** (the user's idea, 2026-12-09). This frees GPIO43 for a signal whose reset-time high is harmless.
    - **Why it's possible:** core 1 drives D0-D7 as one contiguous field of `GPIO_OUT1_REG`. Main's usable pins there are GPIO35-48 (GPIO32 is the flash's; 33/34 have no pads). 35-42 is the only 8-pin window that avoids 43.
    - **Today's map:** RDY (`halt_`) 35, PHI2 36, IRQ 37, D0-D7 38-45, MPD 46, EXTSEL 47, BCLK 48.
    - **Proposed:** D0-D7 → 35-42; then **43 = MPD**, 44 = PHI2, 45 = RDY, 46/47 = IRQ and EXTSEL, 48 = BCLK.
    - **GPIO43** (driven high through main's reset): MPD's high is its inactive state, the level the Atari's pull-up gives it anyway. It matters only to a 6502 running in `$D800-$DFFF`, which no park does. EXTSEL would also be benign (high is inactive), but it's core 1's most timing-critical output. IRQ (wired-OR with POKEY/PIA), RDY (ANTIC pulls it low for WSYNC) and PHI2 (an input: the Atari's clock) must not be there.
    - **GPIO44** (U0RXD, an input at reset): PHI2, an input anyway.
    - **GPIO45** (the VDD_SPI strap): RDY idles high, so the 3.3 V eFuse becomes strictly mandatory, as it already is in practice (bring-up checks it; modules seem to ship burned).
    - **GPIO46** (boot-mode strap): harmless with GPIO0 pulled high, as today.
    - **The Sidecar's serial-flash lines stay on GPIO43/44** (UART0), now tapping MPD and PHI2 instead of D5/D6. They're high-impedance except while flashing, which needs the Atari off anyway.
    - **Firmware: done, untested on hardware** (branch `exp-gpio43-mpd`, da9dc653, 2026-12-09): `-DBOARD_VERSION=4` = version 2's address map (A0-A13 on GPIO1-14, R/W 15, A14-A15 16-17) with the pins above.
      - Core 1's loop is version 2's instruction for instruction but for the data shifts (6 → 3): the same cycle counts (P1 11, P2 25, P3 38, P5 69/70), literal pools and `l32r` placement; the post-build checks pass.
      - csim `BUS_CYCLE=1` (SDX, 60 s): identical to version 2 (1,037 I/Os, 32,669 halts, `DONE 0`).
      - The bootloader hook counts PHI2 edges on GPIO36 and GPIO44 and trusts the busier, so its park detection works on either map. The self-test's Sidecar flash-line taps, the boot log, `bmon_core.py --board 4` and csim's Makefile know version 4.
    - **HALT_DEDIC doesn't carry over (2026-12-13):** master's default halt_ path needs halt_ on GPIO35, whose GPIO_ENABLE1 bit 3 doubles as dedicated channel 3 in the ctrl words. Version 4 puts D0 on GPIO35 and RDY on GPIO45, and its ctrl words' bits 3-7 are data enables (channels 3-7). Version 4 builds run `-DHALT_DEDIC=0` (RDY by the APB store, 0-39 ns before PHI2 against DEDIC's 60-80 ns) until the merge finds another way (e.g. a channel bit that no ctrl word sets, written by core 1 separately: cycles in the loop). Weigh it in the D5 decision.
    - **Hardware test (to do; on [devkitc_hdr60](devkitc_hdr60/), drawn 2026-12-13, or the jumper-wire standalone prototype, rewired):**

      | Atari signal | Versions 1-3 | Version 4 |
      |---|---|---|
      | D0-D7 | GPIO38-45 | GPIO35-42 |
      | MPD | 46 | 43 |
      | PHI2 | 36 | 44 |
      | RDY (halt_) | 35 | 45 |
      | IRQ | 37 | 46 |
      | EXTSEL | 47 | 47 |

      - The address lines follow version 2 (a version 1 prototype moves A14, A15 and R/W too). The 3.3 V eFuse is required (GPIO45 = RDY idles high). Flash with the Atari off.
      - On an 800XL, the old failing park: `boot.sh -t 600 -DBOARD_VERSION=4 -DSLED_LOOP=5 -DSLED_LOOP_RESTART=20 -DSLED_PARK_JMP=1`. Versions 1-3 lost the `JMP $3000` park within ~10 ms of each restart; version 4 should pass all 20. Run it once on the old wiring for the before/after, then an SDX soak.
    - **It may not be needed** (the user, 2026-12-09). The hazard exists only when main boots or reboots under a 6502 that is already running.
      - **Deployed power-on:** both boards come up together on the PBI's 5 V. Main's D5-high window should then be over before the 6502 runs at all, hidden by the 6502's power-on and the Atari's reset delay (the 74LS14's RC). To test: power-on timing on each machine class, e.g. the analog sampler on D5 and RESET from a cold power-on.
        - **The Sidecar delays main** (2026-12-11): it holds main's EN until it is up itself, so main's ROM boot, and its D5 window, start only then. Measure the deployed sequence, not main alone.
        - **What's at stake at power-on:** no park exists yet; the 6502 runs the OS ROM natively. A corrupted boot that merely crashes is caught by main's sled anyway; one that hits a KIL (jam) opcode isn't (nothing resets the 6502). The capture shows whether the window and the 6502's run overlap at all.
      - **Reboots under a running Atari:** main resetting the Atari, or main handling a detected reset by rebooting itself (also a safe reboot, an OTA's restart). Every park main sets up already tolerates D5 high (`BCS *`, bit 5 set), so today it costs a design rule, not failures.
      - **A soft restart could remove the second case:** main re-initializes in place instead of resetting the chip, with no ROM boot and so no D5 window. It's also quicker and more visually seamless for the user.
        - **The direction: a warm restart** (the user, 2026-12-11): only the Atari half of setup redone, main running on; sketch in `TODO.md`.
        - **No reset skips the ROM** (brainstorm, 2026-12-11): every reset kind (chip, system, core, CPU) starts at the ROM's reset vector, and the ROM sets up UART0's pins whatever it then prints. So "skipping the first stage" means a software jump with no reset at all. Two ways:
          - **A warm restart in the app:** for the reboots that don't change the firmware (Boot now, a configuration change, a safe reboot), tear main's own state down and run its setup path again: tasks, the link, the MMU tables, core 1, statics, the heap. No ROM, no bootloader, the pads never change. All the work is in our own code; csim's coarse in-process reboot (globals and heap carried over) is a start, not the answer. A firmware change (OTA) still needs a real reset, but its 6502 is parked in `BCS *`, which tolerates D5 high.
          - **Load the 2nd-stage bootloader ourselves** (the user's idea): from RTC fast memory (where the sled runs, so the loads can't overwrite it), stop core 1, mask interrupts, return the caches, MMU, clocks and peripherals to the state the ROM leaves (but not the GPIO and IO_MUX registers: the Atari-facing pads stay as they are), read the bootloader from flash with the ROM's SPI routines into its own load addresses and jump to its entry. It then loads whichever app is current, OTA included. The fragile part is that "state the ROM leaves": IDF has no API for it, and each IDF or chip revision could change what the bootloader assumes.
        - **First experiment, cheap:** watch D5 on the sampler through each reset kind (`esp_restart()`, a CPU-only reset, a watchdog reset): whether any skips the UART0 setup, and how long the window lasts in each.
      - Keep version 4 as a ready option; decide before layout whether these hold for deployed use.
  - **Fallbacks** if the move hits a snag:
    - **A series resistor**: big enough that the RAM cleanly wins a conflict during reset, small enough that core 1 still drives D5 in time. Rough numbers, to be measured:
      - **To lose cleanly:** the RAM must pull D5 below the 6502's 0.8 V input low against our 3.3 V. With TTL-ish drive (~4 mA low), that's ≳1 kΩ.
      - **To drive in time:** 1 kΩ into ~50-100 pF of bus is an RC of 50-100 ns, so D5 reaches 2.0 V ~50-90 ns later. Core 1's margins are a few tens of ns.
      - **A smaller resistor** (~220 Ω) keeps the timing, but the RAM would need to sink >10 mA to win.
      - The window may not exist. It depends on what drives the 800XL's data bus (the DRAMs directly, or a buffer) and how hard.
    - **A FET bus switch on D5 only: dropped** (the user, 2026-12-11). Needing it would mean reconsidering the whole approach; and no Sidecar pin is free to control it now.
    - **Decide by measuring:**
      - the analog sampler on D5 during a main reset on an 800XL (the conflict's level shows how hard the RAM drives);
      - the analyzer's view of D5's timing margin with a trial resistor;
      - what drives the 800XL's data bus.
- **GPIO45 = D7 is the VDD_SPI strap.** Main modules seem to ship with the eFuse burned (2 of 2), and `flash efuse` covers the rest. Keep the 3.3 V burn in the bring-up steps; no board change unless a pin frees up.
- **GPIO46 = MPD is a strap.** ROM download mode needs the Atari off. Fine as long as main is only serial-flashed off the Atari (the user's rule). Note it on the silkscreen.

### The Sidecar holds RDY through main's reboots (the user, 2026-12-11)
- **A 3-pin jumper `RESET – IO3 – RDY`** on the Sidecar's RESET drive (IO3, `SC_RESET_DRV`; today R22, 0 Ω, to RESET):
  - **IO3–RDY (a stock XL):** the Sidecar holds the 6502 on RDY while main reboots (an OTA, a power-on): assert RDY, release main's EN, release RDY at main's `BOOT COMPLETE`. The 6502 then rides out main's D5-high window (GPIO43, "Boot-pin hazards"): held, it latches nothing until RDY rises. Its park (`BCS *` in page 1) is an instruction-boundary hold, the kind that survived ~2M 2 ms holds on .8 (`docs/DIAGNOSTICS.md`: only holds after stack writes, mid-instruction, lost A15).
  - **IO3–RESET (a machine with the RESET mod):** the real reset, as R22 gives today.
  - **No jumper:** a stock XE. **Never IO3–RDY on an unmodded XE:** its header pin 36 is ANTIC's buffered HALT output (silkscreen).
  - One jumper, one use: RESET and RDY are never tied together.
- **No diode** (the user, 2026-12-11): the firmware keeps IO3 open drain (pull low only), as it does main's RESET drive (R1); main and the Sidecar both drive RDY open drain, and we trust the firmware not to fight.
- **A protection resistor in series, replacing R22's 0 Ω** (decided, the user, 2026-12-11): **~220 Ω**. It protects against the drive being enabled on the wrong machine: IO3 pulling low against a stock machine's RESET (the 74LS14's totem-pole output) or a stock XE's pin 36 (ANTIC's HALT output) is then ~23 mA from 5 V, which neither side minds. It costs nothing in the low level: RDY's pull-up is kilohms (with 4.7 kΩ, ~0.3 V at the pin, well under 0.8 V); confirm against the XL's actual RDY pull-up.
- **Main's RESET drive** (GPIO19 = USB D−, through R1 to RESET) stays jumper-configured, now at main's USB breakout header (its D− pin jumpered to the `RESET_DRV` pin beside it; J3 goes). **R1 gets the same ~220 Ω**: its value is unset in the schematics (a bare `R`), and the same wrong-machine fight applies.
- **The assert's timing:** the Sidecar's assert is asynchronous to PHI2; the Sidecar sees PHI2 (IO4), so its firmware can time the assert as main does if the phase matters.

### RDY's pull-up: check it (2026-12-11)
- **Conflicting reports.** One line of research said RDY's only pull-up is ANTIC's weak internal depletion load, with Atari guidance of 3.3-4.7 kΩ on the PBI device (and 56 kΩ on the reset-delay node); no source found for either. The AtariAge Facebook post it led to (https://www.facebook.com/groups/atariage/posts/10164696802860255/, login only; the question itself is unreliable: AI-styled, with wrong pin numbers) has Brian Reifsnyder (the 1090XL remake's designer) checking the 800XL: "/IRQ and /RDY lines are held high by 3k ohm resistors. The /RESET line is held high by the U19."
- **Measure it:** Atari off, boards unplugged, an ohmmeter from PBI pin 36 (RDY) and pin 35 (IRQ) to pin 47/48's 5 V (on an 800XL without the 5 V mod: to the 5 V rail at a chip's VCC pin). ~3 kΩ settles it.
- **If 3 kΩ:** the release edge is decent: with ~50-100 pF of bus, RC is 150-300 ns and RDY crosses 2.0 V ~75-150 ns after main lets go, a noticeable part of a 560 ns cycle but no crawl. No pull-up of ours needed; the 220 Ω drives above still pull it to ~0.34 V. Our own boards add nothing: main drives RDY open drain (`pinOpenDrainIdle()`, no internal pull-up).
- **If it really is weak:** a pull-up on RDY, **to 3V3** (the ESP32 pins aren't 5 V tolerant; 3.3 V is well above the 6502's 2.0 V input high), ~3.3-4.7 kΩ. Keep a footprint either way (DNP), and measure the release edge on the analog sampler's READY channel.

### Supply monitoring
- **The Atari's 5 V on a Sidecar ADC pin:** decided; see "The Sidecar measures the Atari's 5 V" above (IO8, header pin 48). A usable ADC1 pin with the divider is all this spin needs (the user, 2026-12-11).

### Debug and analyzer access
- **Main's firmware trigger line (`MAIN_TRIG`, formerly FWTRIG) on GPIO20 (USB D+).** Main's last free pin, if GPIO19 (USB D−) stays the RESET option for a standalone main.
  - **Why main:** the Sidecar can raise a trigger too (`SC_TRIG`), but the message from main to the Sidecar adds high latency, as seen in the analyzer captures. A direct line from main marks the moment itself. A Sidecar trigger is still useful for the Sidecar's own events.
  - **Make it active low.** At every reset the ROM's USB PHY pulls D+ up (1.5 kΩ) until the app takes the pin, so the line idles high through a boot. A low pulse never fires falsely.
  - **Who drives it while hot:** a GPIO write from core 0 is a peripheral access that core 1's bus loop competes with (the hot-bus rules). Drive it cold (at the exit freeze, as LA_TRIGGER does now) or from core 1 through a dedicated-GPIO channel, which is CPU-local rather than on the peripheral bus. Rare writes from core 0 might be tolerable: measure.
  - It replaces LA_TRIGGER's extSel_ trick, which disturbs the bus it marks.
  - **Route it** to the bus header (see "The agreed direction") and to a Sidecar input.
  - **On today's boards:** GPIO20 is unconnected on the XL and header boards (the XL README). A bodge wire to U1's IO20 pad would give `MAIN_TRIG` now.
- **Test points** for PHI2, R/W, RDY, EXTSEL, REFRESH and the link's three lines, for the scope and the analog sampler. These are cheaper than another interposer.
- **Main's console:** the main USB breakout header (below) gives main its USB console and USB download mode, in place of J5's UART.

### USB breakout headers replace J7 and the ESP-Prog headers (the user, 2026-12-11)
- **Drop J7** (the Sidecar's GPIO breakout) **and J4/J5** (the ESP-Prog program headers). Nothing uses J7 today but its USB D−/D+ pins: wiring a cheap USB breakout card to them has been the easiest and preferred way to `--bringup` the version 3 boards. The ESP-Prog headers have gone unused.
- **In their place, one USB breakout header per module,** each a **single-row, 6-pin, 2.54 mm female header** whose order matches that breakout card, so the card plugs straight in:

| Pin | 1 | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|
| Signal | VBUS | GND | CC1 (NC) | D− (IO19) | D+ (IO20) | CC2 (NC) |

  - CC1 and CC2 are left unconnected: the card carries its own CC pull-downs.
  - **The Sidecar's:** IO19/IO20, which are used for nothing else.
  - **The main module's:** the same header, though we've never yet had to reach main directly on a version 3 board (the Sidecar's `flash main`/OTA covered it). Main's USB pins have board jobs: GPIO19 = the RESET option (`RESET_DRV` → R1; J3 today), GPIO20 = `MAIN_TRIG`. **Two pins beside the header carry those board nets**, one next to D− (`RESET_DRV`) and one next to D+ (`MAIN_TRIG`): a jumper from D− or D+ to its neighbour connects the board use. The card and the jumpers then use the same header pins, so they can't both be fitted: no separate select jumper (J3 goes), and no way to leave USB and a board use connected together.
- **Power from VBUS** (decided, the user, 2026-12-11): the Sidecar header's VBUS feeds `+5V` through its own Schottky, as J9's does (D3), so its card powers the board (J4/J5's VDD pin was the bench power path).
- **Main's header: no diode, left unpopulated** (the user, 2026-12-11). It's for offline diagnostics of a dead main module, which we've never needed. **Rule (silkscreen and README):** use it only with the board isolated (off the Atari) and with J9 and the Sidecar's card unplugged; its VBUS goes straight to `+5V`, so with any other source present it would back-feed that card's host. The Atari stays protected even then: the Sidecar header's diode blocks `+5V` from the tie.
- **J6 goes; the Atari's 5 V tie moves to the Sidecar's USB header** (the user, 2026-12-11), by the same trick as main's D−/D+ jumpers: a pin beside the header's VBUS carries the PBI 5 V (header pin 47, `VCC50_1`, J6's source today), and a jumper from VBUS to it powers the board from the Atari.
  - **Mutually exclusive by construction:** the card and the jumper use the same VBUS pin, so the board runs from the Atari or from the Sidecar's card, never both tied together.
  - **No back-feed anywhere:** the Atari's 5 V then reaches `+5V` through the Sidecar header's Schottky, so that one diode keeps both a USB host and an unpowered Atari from being fed by the board (J9 plugged in, or main's card, the Atari off: the diode blocks the Atari's side). With J6 as a plain tie, a USB card plugged in with the Atari off would have fed the Atari's whole 5 V rail.
  - **Routing rule:** each source has its own diode and its own pre-diode VBUS node. J9 keeps D3 and must not share the Sidecar header's VBUS ahead of the diodes: if it did, with the tie jumper fitted, a USB-C host would be joined straight to the Atari's 5 V.
  - **The cost:** the Atari's 5 V now drops ~0.3-0.4 V in the Schottky before the 3.3 V regulators (AP7361C: ~0.36 V dropout at 1 A), leaving ~1.2 V of headroom at a nominal 5 V. Check it at Wi-Fi peaks on a sagging supply (.5 and .7 sagged). Header pin 48's divider (the Sidecar's 5 V monitor) still reads the Atari's side, ahead of the diode.
  - Only the 600XL puts 5 V on the PBI pin; on the adapters both 47 and 48 are the Atari's 5 V.
- **J9 (the hdr board's Sidecar USB-C) stays,** beside the Sidecar's header (the user, 2026-12-11). Hand-built boards will skip it and use the breakout card; fabbed boards get it populated.

### The link
- Keep TX, RX and BCLK short and ground-guarded, away from the bus lines. RX next to R/W relocked at 312,500 on the carrier.
- **Series termination pads on all three link lines** (adopted, the user, 2026-12-11; more so with 1,250,000 (`LINK_FAST`) under consideration): an 0805 in series at each line's driver, close to its pin: main's GPIO48 (BCLK; main is the I2S master), main's GPIO0 (TX) and the Sidecar's IO46 (TX). Fit 0 Ω by default; 22-33 Ω if a sweep shows ringing or a marginal edge. The Sidecar's slave TX timing, as seen by main's RX, decided the clean rates so far (`docs/LINK_TIMING.md`). **They're in series: unpopulated, the link is open** (the bring-up checklist, below).

### Loading on the address lines
- The halted 6502 lost A15 (1→0) late in halts of ~0.5 ms or more (2026-12-07, .1/.8). Firmware now keeps halts short. On the hardware side, keep the load on the address lines low: count the taps (main, the Sidecar's taps, an analyzer) and avoid stubs.

### Carry-overs from the XL/XE boards
- GPIO19's RESET option stays a jumper, the firmware can't see it; it moves from J3 to main's USB breakout header (above).
- **Drop the RCA jack (J8) and its video ladder (R18-R21)** (the user, 2026-12-11): never used. Bring 4-bit video out on a small header instead (the user, 2026-12-11: nice 4-bit output still wanted), and prototype the ladder on a breakout card. It frees board room for the 2x30 (the hdr board is 80.6 mm wide, the 2x30 76.2 mm long), with J7, J4 and J5 gone too.
  - **New pins:** the ladder's old pins now have jobs: IO8 the 5 V ADC, IO18 `MAIN_TRIG`'s input, IO38 `SC_TRIG` (IO21 was the only one still free). Dropping J4 frees IO43/IO44 (UART0: on this board they go only to J4; the Sidecar's console is USB-Serial-JTAG), so the video header gets **IO21, IO43, IO44 and IO45**, dedicated: no jumpers, no sharing, nothing lost while video is in use. LCD_CAM reaches any pin through the GPIO matrix.
  - **Bit order: bit 3 (330 Ω, the heaviest) on IO21, bit 0 (2.7 kΩ, the lightest) on IO43.** IO43 is driven high by the ROM's UART0 through every reset of the Sidecar (as on main's D5), and on the lightest bit that shows as a faint gray during boot, harmlessly.
  - **IO45 is the VDD_SPI strap:** it must be low at reset unless the eFuse is burned. Its internal pull-down holds it low with nothing plugged in, and the ladder into the TV's 75 Ω pulls it low too. Fine either way; check it on the first board.
  - **The header:** IO21, IO43, IO44, IO45 and GND, single row, 2.54 mm.
  - **No free Sidecar GPIO is left after this** (IO3 is the RESET drive, R22; IO0/IO46 are straps with jobs; IO35-37 are the octal PSRAM's). Header pin 59 ("spare, Sidecar side") then goes to a pad, for a wire to whatever pin a future use frees up.
- AUDIO (pin 49) is driven by the Sidecar's IO47 through R7. Keep main's GPIO0 (link TX) away from it: on the version 1 board they shared a net and the link reached PBI audio.
- Check the Sidecar module's pins against `sidecar/main/` (link TX 46, RX 9, BCLK 10, main EN 11, serial-flash TX/RX 12/13, RESET drive 3, SD 1/2/39-42, LED 48, audio 47).

## Bring-up checklist (hand-soldered boards)

Boards hand-soldered a few parts at a time get tested as they grow. In order, with what each step needs before it can work:

1. **Power.** The Sidecar's USB breakout header and its Schottky, the Sidecar's regulator and its capacitors. Check `+5V` and the Sidecar's 3V3 with nothing else on (a card on the header powers the board; the Atari tie jumper off).
2. **The Sidecar module**, its EN RC and boot-strap resistors. Its USB console comes up on the breakout card: flash it (`boot.sh -sc` with the card as `SIDECAR_PORT`).
3. **Main's regulator, then the main module**, its EN RC and straps, and the Sidecar's lines to it: `MAIN_EN` and the serial-flash TX/RX. Then the Sidecar's `flash efuse` / `flash main yes` (`boot.sh -sc --bringup`), off the Atari.
4. **The link's series termination pads: populate all three** (BCLK, main TX, Sidecar TX; 0 Ω unless a value was chosen). **They're in series: empty pads leave the link open**, and main never answers (`MAIN_NO_BOOT_REPORT`, exit 8, or `-12`). Then a `-sc` run to a normal boot report.
5. **J1, the bus socket**, and the Atari tie jumper. A `BOARD_SELFTEST` run (`-DBOARD_SELFTEST=1`) before the first SDX boot.
6. **Optional, any time after 2:** the microSD slot and card detect, the LEDs, the 5 V divider to IO8 (with its 100 nF), the trigger lines, the video header, J9.

## 3. Changes wanted on the adapters

- **PBI adapter:** a straight pass-through, CAS/RAS/EXTDEC included. Nothing wanted yet beyond keying and seating (section 1).
- **ECI adapter:** nothing for HALT or RESET: they pass straight through, and the mods are on the Atari (section 1). Without the HALT→RDY mod, main must know it can't halt on an XE (the PORTB-write halts would do nothing useful): a configuration setting, not hardware.
- **A third adapter, the analyzer interposer.** The 2x25 header makes the logic analyzer a stackable interposer: socket in (from the adapter's header), pins out (into the board's socket), the analyzer's taps in between. One analyzer card then serves the XL and the XE, and the main board is unchanged. This is where the next analyzer adapter belongs. Its plan is in [`docs/LOGIC_ANALYZER.md`](../docs/LOGIC_ANALYZER.md):
  - PHI2, RW, RDY, EXTSEL, REFRESH and IRQ on both analyzer boards;
  - A0-A15 on one board's trigger channels, and data plus control on the other's;
  - `MAIN_TRIG` and `SC_TRIG`;
  - short stubs, with no buffers of our own: the analyzer boards' TXU0104 front ends already buffer every input;
  - an analog header for the classic-ESP32 sampler (`tools/ascope_esp32/`).
  - **Build it on one stackable header** (the user, 2026-12-10), not a female socket and a male header joined by traces: the stackable part mounted with its body on the interposer's bottom face takes the adapter's header, and its tails come up through the board into the main board's socket. Each signal then passes straight through one pin; the analyzer's tap is a short stub from that pin's pad. That saves the routing between two connectors, its trace capacitance, and board area, and it adds one connector pair, not two. Check that the tails, after the interposer's thickness, still reach the main board's socket's mating depth, and that nothing tall on the interposer's top face sits under the main board.
  - Note: an interposer adds another connector pair. Measure it with `BOARD_SELFTEST` and soak runs against the plain stack.

## The bring-up test fixture (the user, 2026-12-09)

The PCBWay XL boards worked almost out of the box, which was lucky: we weren't ready for serious hardware diagnostics. For the 2x30 boards, a test fixture that plays the Atari.

- **The board: a second production board, no fixture PCB** (the user, 2026-12-10). A main/Sidecar board already has every bus line main uses on its own main module's pins; with fixture firmware, its main plays the Atari against the board under test. This replaces the earlier plan, a bare DevKitC-1 carrier (2026-12-09): no new board, no pin budget to fit, and the fixture's Sidecar gives it a console, Wi-Fi and the link for its reports.
- **Joining the two boards** (the bus nets connect pin n to pin n):
  - **2x30 boards: stack them.** With a stackable J1 on the fixture board (above, "Mechanics to recheck"), its tails plug straight into the board under test's socket: no adapter.
  - **Two plain sockets** need a crossover, because two sockets facing each other are mirrored: turned to face each other, either the rows swap (pin 1 meets pin 2) or the order reverses (pin 1 meets pin 59). So a plain male-to-male pin strip doesn't work. A crossover adapter is a small PCB with a male header on each face (SMD, or offset), one via per net.
  - **Today's XL boards (the PBI card-edge socket):** a crossover paddle card with gold fingers at both ends. One board stands upside down to the other, so each net goes from a finger on the top face at one end to the same lateral position on the bottom face at the other end, through one via. That's 50 nets on a 1.6 mm card, plus the pull-ups (below).
- **The flow:**
  1. The new board runs `boot.sh -sc --bringup` and its own self-tests (`BOARD_SELFTEST`) first.
  2. Then the fixture drives the header like an Atari: a clock (PHI2), addresses, R/W and memory requests, and checks what the board under test serves: data, EXTSEL, READY (halts), IRQ, the triggers.
- **Firmware:** a separate, simple app for the fixture. Reuse what exists:
  - `FAKE_CLOCK` and `FAKE_SIO` already have core 0 playing the 6502's PBI side (a fake clock, R/W and A0; PBI requests, bank ops);
  - `tools/board_selftest_check.py` already judges pins by net.
- **Notes for when it's designed** (not now):
  - **The nets the boards share.** Both boards' main modules sit on the same nets, on the same GPIOs.
    - The fixture's main drives PHI2, REFRESH, A0-A15 and R/W, which are inputs on its own board in normal use.
    - Data is two-way. The fixture's firmware must keep its data pins off the bus whenever the board under test drives them. A bug fights two pads: no damage at that drive, but a wrong result.
    - The new signal pins (51, 53, 57, 59) are outputs on both boards: `MAIN_TRIG`, `SC_TRIG` and the spares. The fixture keeps them as inputs, so it reads the triggers of the board under test.
    - **Pull-ups the Atari provides** (MPD, READY, IRQ, EXTSEL: check each) are missing on the fixture. **A small pull-up board** supplies them (the user, 2026-12-10), so the production boards carry no jumpers or fitted-for-test parts.
      - It plugs into the free socket on the fixture board's back, on top of the two-board stack.
      - It has resistors only on the lines that need them.
      - If we make a PBI crossover card for today's XL boards, its pull-ups go on that card.
      - **The pull-up rail is the PBI's 5 V** (header pins 47/48), as on a real Atari (the user, 2026-12-11).
      - The fixture's internal pull-ups (~45 kΩ) can stand in for the slow phase.
  - **Power.** With the 5 V tie on the Sidecar's USB header (section 2; J6 is gone), each board takes power *from* header pin 47 through its Sidecar header's Schottky, and neither can feed pin 47: one board's USB card can't power the other through the stack. So the stack's 5 V comes in on pin 47, from a bench supply, with the tie jumper fitted on both boards. The pull-up board (below), on top of the stack, is a natural place for that input, as the Atari's 5 V would be. Four S3 modules' Wi-Fi peaks would exceed a USB port's budget anyway.
  - **Strap pins.** The board under test's main resets under the fixture: the ROM drives D5 (GPIO43) high at reset, which the fixture sees and can check. GPIO45 = D7 is harmless on both boards, since their flash-voltage eFuse is burned. Start the fixture first with every bus pin an input, then let the board under test boot (its Sidecar holds its main's EN).
  - **The board under test runs its production firmware,** OTA and link included (`boot.sh -sc --bringup`). The fixture tests the real thing, not a test build.
  - **Two test phases** (agreed with the user, 2026-12-09):
    1. **Slow and methodical:** one request at a time, every wire and every response checked. This is the real verification.
    2. **A quick functionality pass at 1.79 MHz:** clocks and requests at the real rate, with spot checks only. The fixture can't verify every response live at speed, but this shows that the board keeps up.
    - Full timing margins come after that, on a real Atari with the analyzer.

## 4. Open questions

- D5: is the move (GPIO35-42 data, MPD on GPIO43; firmware on `exp-gpio43-mpd` as board version 4) needed at all, or is "every park tolerates D5 high" enough for deployed use? **Must be settled before the next order** ("Where we are"). If it's adopted: test it on the rewired prototype first (section 2).

## How to add to this

Add items where they belong, with the date and the evidence (a stash run, a capture, a commit). When a spin is ordered, move its items into the board's README ("what this revision changed") and start the list again.
