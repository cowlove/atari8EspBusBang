# The logic analyzer: lessons and the next PBI adapter

Dr. Gusman's LogicAnalyzer: two Pico 2 boards (the V2 firmware, 24 channels each) on the PBI adapter card `hardware/pbiLogicAnalyzerAdapter`.
- **Day-to-day use** (capture commands, triggers, decoding): `docs/DIAGNOSTICS.md`, "The logic analyzer".
- **This file:** what we learned from the first adapter (2026-12-06 on), and the plan for a second one.

## The current adapter (as wired: from its netlist, 2026-12-09)

**Connectors:**
- **J1:** the 50-pin socket that goes onto the Atari's PBI edge.
- **J2:** card-edge fingers that main's board plugs onto (the pass-through).
- **J3, J4:** one analyzer board each, through the V2 board's 2x16 input header.
- **J5:** TRIG and the spare inputs H1-H3.

| Board | Channels 0-15 (the only ones a trigger can use) | Channels 16-23 |
|---|---|---|
| J3 | D0, REFRESH, EXTSEL, PHI2, A14, A12, A10, A8, A6, A4, A2, A0, A1, A3, A5, A7 | A9, A11, A13, A15, RW (READ), RDY (READY), EXTDEC, D1 |
| J4 | NC, NC, NC, H7, H5, H3, H1, CAS, IRQ, D6, D4, D2, D3, D5, D7, MPD | RAS, H2, H4, H6, NC, NC, NC, NC |

What isn't captured:
- **Not captured:** RESET (pin 34), AUDIO (49), and PBI pins 33/37/39 (NC/reserved in the PBI spec). RESET and AUDIO pass through to main's board, but no analyzer channel sees them.
- **CAS/RAS** are captured from the Atari's side (J1) but not passed through to main's board: J2's pins 41/44 aren't connected. That's harmless, since main ignores them. Captures show RAS toggling once per PHI2 transition and CAS with memory activity.
- **Unused:** seven of J4's inputs.
- **TRIG** (J5) is an output: a diode from the boards' chain line, high when the master triggers.

Channel name files are in `tools/la_names/`, derived from both netlists. The V2 header interleaves its inputs (pin 9 = DIN12 ... pin 31 = DIN1, pin 32 = DIN24), which is why the address lines aren't in order.

## Lessons from the first adapter

1. **The full address isn't on any board's channels 0-15, so no address trigger works.**
   - A board's trigger patterns only see its channels 0-15: up to 16 bits for a complex trigger, 5 for a fast one.
   - J3's channels 0-15 lack A9, A11, A13 and A15, so a `$0206` pattern also fired on `$A006`, which is SDX's `STA $D501` operand, constantly.
   - The workaround was firmware-made: `-DLA_TRIGGER=1` holds extSel_ low for ~2 scanlines at a failure exit, making a combination never seen otherwise: REFRESH, EXTSEL low and PHI2 high together (`fast:1:3:4`).
   - The next board should allow a full-address trigger and a firmware trigger line.
2. **The two boards share no signal, so aligning them needs a trick.**
   - PHI2, RW and the address are all on J3, and nothing is on both boards.
   - `la_decode.py --check-skew` matches D0-D1 (J3) edges against D2-D7 (J4) edges: aligned is 0/-1 samples. This works only when the data bus is busy.
   - J4 alone can't be decoded: data without PHI2, RW or an address.
   - The next board replicates the timing and control lines on both boards.
3. **Chaining has rules.**
   - The master must use a pattern trigger. The others are armed first with an edge trigger on channel 24, the chain input.
   - Global channel n = board n // 24, channel n % 24, in `--dev` order.
   - The adapter joins both boards' trigger pins (net TRIG), so either board can be the master in software. There are name files for both orders (`_j3_master`, `_j4_master`).
4. **Use a long pre-trigger.** The vendor's driver caps the pre-trigger at a tenth of the buffer, but the firmware only checks that pre plus post fit. `tools/la_capture.py`, a Python port of the protocol (v6.0.0.1, with multi-board support, which `TerminalCapture` lacks), uses most of the buffer: 786 us at 100 MHz with 48 channels. We need it: the BRK trap's trigger comes 150-300 us after the event.
5. **Whether the card perturbs the bus is unproven.**
   - **What was seen:** .1 hit `-17` BRKs within 10 s on its first two boots with the card fitted, after being clean for hours under HALT_STRESS (2026-12-06). .8, failing every 15-60 min, ran 37+ minutes clean after its card went in. .7 died at early boot with cards fitted (2026-11-30), but its 5 V supply was failing too.
   - **The confound:** on 2026-12-08 the PBI card-edge seating was found loose. Fitting or removing the card reseats the edge, which explains the pattern as well as the card's loading does.
   - **The analyzer's own inputs are buffered:** the project's level shifter uses TXU0104 translators, which are fixed-direction with high-impedance Schmitt inputs and no pull-ups. So the card's effect on the bus is its stubs: the traces and connectors between the bus and those buffers.
   - Before blaming code for an unexplained early-boot death, check the seating and ask whether a card was just fitted or removed.
6. **Label the boards physically.** .1's `BUSA_J3`/`BUSA_J4` entries in `tools/config` were swapped once (fixed 2026-12-06). Identify boards by serial number, not by which port appeared first.
7. **It found real things:**
   - The halted 6502's address output losing A15 (1→0) late in halts of ~0.5-1+ ms, and correct again after the release. Two captures on .8, 2026-12-07; this led to `HALT_HOLD_US` and the halt-latency work.
   - RDY held low through an entire 7.86 ms capture, a hold the firmware's first latency bound missed.
8. **The adapter is also a test fixture.** `-DBOARD_SELFTEST` (via `tools/board_selftest.sh`) uses it to judge a new main board's pins at the connector: a slow walk at 1 MHz for opens and shorts, and a fast walk at 100 MHz for edge timing and crosstalk.
9. **An analog companion is ready but barely tried** (its board, on .1 from 2026-12-11, was removed 2026-12-16: none on a24 now). `tools/ascope_esp32/` (2026-12-07) is a classic ESP32 as an analog scope: ADC1 through I2S DMA at up to 2 MS/s, round-robin over up to 6 channels, triggered by the analyzers' chain (GPIO16). It has run once on a24's board, with a software trigger and nothing wired. The Pico 2 version (`tools/ascope/`: 3 channels, 500 kS/s) is set aside in its favour. Analog levels (A15's during a halt, RDY's edges, AUDIO) are what the digital capture can't show.

## The next adapter: goals

1. **Capture every PBI signal that can be useful.** Add RESET, keep RAS/CAS (the PBI provides them for expansion DRAM; main ignores them, but they mark each cycle's memory timing). (PBI pins 33/37/39 are NC/reserved: nothing to capture.) Keep spare H inputs for signals from main's or the Sidecar's board.
2. **Each board can be decoded on its own.** Both boards get PHI2, RW, RDY, EXTSEL, REFRESH and IRQ. Each capture is then self-describing (address or data per cycle, with its phase), and alignment is checked directly on PHI2's edges.
3. **Useful triggers on both boards.** A full 16-bit address trigger on one board; a data-byte plus control trigger on the other; a fast trigger on a firmware-driven line.
4. **Short stubs.** The analyzer boards already buffer their inputs. What we control is the trace length from each bus line to them (below).

## Proposed channel map (a starting point, not final)

**Board A (the address board):**

| Channels | Signals |
|---|---|
| 0-15 | A0-A15, in order (complex trigger on any full address) |
| 16-23 | PHI2, RW, RDY, EXTSEL, REFRESH, IRQ, MAIN_TRIG, EXTDEC |

**Board B (the data board):**

| Channels | Signals |
|---|---|
| 0-4 | PHI2, RW, EXTSEL, RDY, MAIN_TRIG (fast-trigger group) |
| 5-12 | D0-D7 |
| 13-15 | REFRESH, MPD, H1 |
| 16-23 | IRQ, RAS, CAS, SC_TRIG, RESET, AUDIO (digital: activity only), H2-H3 |

- **Board B's trigger options:**
  - a complex trigger on channels 0-12 (a data byte plus RW/PHI2/EXTSEL/RDY, e.g. "write of `$xx` while PHI2 is high");
  - a fast trigger on MAIN_TRIG alone or with the phase (low trigger latency).
- **MAIN_TRIG** is main's own trigger line, active low, on GPIO20 (USB D+), its last free pin. **SC_TRIG** is the Sidecar's, for its own events (a trigger relayed from main through the Sidecar lags by the link's message latency). Both reach the interposer through the bus header; neither touches the Atari's bus (`hardware/NEXT_SPIN.md`, "The agreed direction").
  - MAIN_TRIG replaces LA_TRIGGER's extSel_ trick, which disturbs the bus it marks.
  - MAIN_TRIG also goes to the analog sampler, which can trigger on it.
- **The trade-off:** a combined address-plus-data trigger is impossible with 16 trigger bits on each board. An address trigger matches reads and writes alike. An exact "write to `$D301`" event comes from the firmware's MAIN_TRIG instead.
- **Board count:** this map uses 48 channels. A third chained board (up to 5 are supported) would add room for more main- or Sidecar-side signals.

## Signal integrity and mechanics

- **No buffers or series resistors of our own.** The analyzer boards' front ends are already buffers: TXU0104 level translators with high-impedance Schmitt inputs, referenced to 5 V. We couldn't place our own parts any closer to the bus than those are, so ours would only add parts and delay. (Their exact revision on our V2 boards is unconfirmed; check the board's schematic.)
- **Keep the stubs short.** What remains is the length from each bus line to the analyzer board's input. Put the analyzer connectors right beside the pass-through, with taps branching off the through-trace rather than via detours, and keep the analyzer boards plugged directly onto the card (no ribbon cables).
- **Ground.** Interleave ground pins on the analyzer connectors, and keep a solid ground plane under the pass-through, as on the PBI.
- **Pass-through.** Keep the J1→J2 pass-through short and direct.
- **Record card changes.** Make fitting or removing the card a deliberate, recorded event (an entry in `docs/testpool.md`), and check the seating each time (lesson 5).
- **An analog header for the classic-ESP32 sampler:** four analog lines first (A15, RDY, the 5 V rail, D5), with positions for two more (RESET; MPD or D7), raw: the dividers (and a small capacitor at each ADC pin; no followers) are on the sampler's own carrier board, since the sampler is disconnected most of the time; plus MAIN_TRIG, the chain trigger and SC_TRIG. Channels and circuit: `hardware/NEXT_SPIN.md`, "The analyzer interposer".
- **The two analyzer boards inline, end to end** (2026-12-11), their 3-pin chain connectors meeting directly; spacing from the user's caliper measurements (pending): `hardware/NEXT_SPIN.md`.
- **Fit the analyzers' boards by keyed connectors with the board label silk-screened** (lesson 6).

## Open questions

- Is the ECI on the 130XE worth a version of this card? (Answered: PBI pins 33/37/39 are NC/reserved in the PBI spec; nothing to capture.)
- Should the next card pass RAS/CAS through to main's board? Nothing on main uses them today; passing them through costs nothing and keeps the option open.
- Has `la_capture.py` been run on the hardware in chained mode? (It was tested against an emulator of the firmware; captures since then may have used the vendor's GUI.)
