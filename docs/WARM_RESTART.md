# Warm restart of main (design, step 1)

Status (2026-12-12): working in csim behind `-DWARM_RESTART=1` (off by
default; not yet on hardware). `csim/a800/quickpick_rotation.sh` (Boot now
through 11 configurations, the old BANKTEST -> CONAN failure among them)
passes: 3 rounds, 33 boots, 32 warm restarts, 0 resets of main, no CIM;
then 13 boots with AUTO memory first and again mid-list (memProbeReapply()
exercised), each boot's cartridge and D1 checked against its .cfg from
main's own lines. With the knob off, core0Loop(), handlePbiRequestHot(),
enableBus()/disableBus() and the bmon drains are instruction-for-instruction
those of 64548c7b (the pool's build).
Today's coarse csim reboot fails the same rotation at its second boot.

### What it does now

- `safeRebootParked()`: sets the Sidecar's `WarmRestart` system flag (the
  Sidecar cancels its reset and clears the flag) and `warmRestartPending`;
  `handlePbiRequestHot()` leaves the 6502 in the stack wait; `core0Loop()`
  returns (its loop conditions check the flag beside `exitFlag`).
- `threadFunc()` loops: `warmRestart()` detaches, stalls core 1, fetches the
  configuration (`chooseBootConfig()`: the Config object on request, no boot
  report, no link restart), re-applies the halt line, `bootAtariTeardown()`,
  `bootAtariSetup()` (ends on the transparent map, the new tables saved),
  resets per-boot state, releases core 1; `core0Loop()`'s sled catches the
  parked 6502 as at a boot.
- `bootAtariTeardown()`: every drive unmounted (the Sidecar's too), the
  cartridge closed, `mmuInit()`'s base-RAM pieces freed, `extMem.release()`,
  `atariRam` freed, `mmuResetBusState()` (the PBI ROM, the `$D000-$D7FF`
  shadows, `cartBankLatch`, `savedCartBank`, now in mmu.cpp).
- AUTO memory: the probe's results stay (machine constants), so PBI_INIT
  skips the probe; `bootAtariSetup()` re-applies AUTO memory from them
  (`memProbeReapply()`, after `mmuInit()`).
- The run's clock stays monotonic (`elapsedSec`: RUN_SEC, DONE, and the
  function statics that remember times on it, e.g. the `io:` line's
  `lastPrint`: resetting it silenced main for a boot's length). Boot-relative
  checks count from `bootStartSec`/`ioCountAtBoot` (the boot keys at 15 s,
  the 1 s statistics reset, `INTERRUPT_START_SEC`), 0 at a cold boot.
- Pending interrupts cleared (`deferredInterrupt`, `sysMonitorRequested`;
  `clearInterrupt()` the line and `interruptRequested`): `core0Loop()`'s last
  pass raised one with the device still selected, deferred, and it fired
  into the new 6502's OS init with PDIMSK cleared: an IRQ storm.
- csim emulates core 1's cold stall (`csim_core1_stall()`): stalled, no loop
  body runs and atari800's memory answers, as on the hardware (the rebuild
  rewrites the live tables under a stalled core 1).

### Still to do

- Hardware: the pool's soak of quick picks (TODO.md); the hot-path checks
  passed in the build (`-DWARM_RESTART=1` compiles clean).
- Fields a warm restart can't change (the halt line, environment fields):
  fall back to the reset when they differ (the `BootConfig` table).
- The rest of the audit's per-boot state (wedge, BRK trap, halt statistics,
  the sled's records): reset in the warm path or kept as run totals; CIO
  files (`cioFiles`) aren't closed yet.
- Heap: csim's heap figures are fake; watch both heaps across restarts on
  the hardware.
- Found on .1 (2026-12-12, `tools/quickpick_rotation_hw.sh`): (1) setup's
  `atariRam[$BFFC]` write went 48 KB past AUTO memory's 2K atariRam (every
  SDX_AUTO boot; fixed); (2) `baseMemPages[]` kept a freed atariRam's pages
  across a teardown, so a 64K configuration followed by a 2K one (HELLO_CART
  -> SDX_XL) mapped the RAM under the OS ROM into freed heap and SDX wrote
  into the next cartridge's block (fixed in `mmuResetBusState()`; the
  invariant `mmuCheckBaseMemPages()` after every setup aborts on a stale
  page, and catches it in csim); (3) the Sidecar's SetFlags retries can
  deliver Reboot twice: main discards what's pending after its rebuild; the
  proper fix is an idempotent request on the Sidecar (a sequence number).
  Open: main's LOG lines went missing on the Sidecar's console from a warm
  restart into SDX_XL on (the Sidecar's own lines kept coming).
- Hardware status (.1, 800XL, 2026-12-12, `tools/quickpick_rotation_hw.sh 1 -p 40`): SDX_AUTO,
  BANKTEST, BASIC, SDX_AUTO, HELLO_CART, SDX_XL, STRESS, TBASIC, STRESS_MC, BASIC all pass (9
  warm restarts, and resets into and out of STRESS_MC: core 1's loop variant, a MegaCart128's
  data-byte bank select, is fixed when core 1 starts, so a configuration needing the other one
  falls back to a reset of main). Not in the list: HELLO (its 10 s WATCHDOG_SEC, never fed, ends
  every run of it) and DOSX (no I/O and no screen on a cold boot too: `-2 IO timeout`).
  The rotations (`quickpick_stress.bat`, `quickpick_rotation_hw.sh`'s list) now leave STRESS_MC
  out too (2026-12-12, the user: test only what a warm restart boots): its fallback reset goes
  through the sled, which wedged once at `$0629` in its stub after that reset (.1); the sled is
  to go with the GPIO43 board spin or a working reset line, so it isn't being chased.
  Open: main's LOG route to the Sidecar can still close under HELLO_CART's screen-text flood
  (a warm restart re-opens it; lines in between are lost).
- Hardware risks csim can't show:
  - `atariRam` is really freed, null, then allocated and zeroed again on
    the hardware, interrupts on in between (csim reuses atari800's memory):
    the class of gap that crashed 05728d31. Check nothing cold touches it
    between teardown and setup (an ISR, the link's handlers).
  - The Sidecar: if `mainSafeReboot()` arms `rebootDeadlineUs` after
    `rebootPoll()` has already taken `WarmRestart` (the web or quick pick
    may run on another task than the poll), the Sidecar resets main 5 s
    into its new boot. Order or lock the two. The goal (the user, 2026-12-11):
main resets and reinitializes with a new boot configuration (QUICK PICK, Boot
now) without a chip reset: no ROM boot, no D5-high window, no link relock.
The overall plan is in `TODO.md` ("Warm restart of main"); this file is step 1:
the setup and teardown sequences, and the audit of per-boot state.

## Shape

- **One-time init by default** (the user, 2026-12-12): anything that doesn't
  depend on the boot configuration moves out of the repeatable path, into
  setup()'s one-time init, before `bootAtariSetup()`. The repeatable functions
  hold only what a configuration changes. Machine constants are one-time: the
  halt line (`config.haltAvailable`: whether this machine's RDY works) and the
  native-RAM probe's results; so are allocations whose size never changes
  (the sled's L1Blocks).
- **Each class or module that owns per-boot state gets a `teardown()`** (or
  uses an existing one: `ExtBankPool::release()`, `AtariCart::close()`,
  `Sio::unmount()`). Its data stays its own: no consolidation into one struct.
- **The repeatable allocations come first** (2026-12-12): `bootAtariSetup()`
  runs before setup()'s one-time *allocations* (sysMonitor, CIO, struct logs,
  the telnet and screenshot buffers), as its allocations did before they
  were gathered. `atariRam` can be 64 KB of internal RAM in one piece (no
  AUTO memory, LEADIN64) while the internal heap's largest free block after
  boot is ~31 KB (.1), so a small allocation ahead of it could break a boot;
  and a teardown then returns exactly the holes the next setup refills.
  One-time steps that allocate nothing (pins, routing) may stay ahead. The
  sled's blocks are allocated on first use inside `sledPrepare()`.
- **Two global sequence functions**, the only places that call them, in a fixed
  order with nothing in between (so no small allocation sneaks between the
  big ones, and the warm restart and a cold boot can't drift apart):
  - `bootAtariSetup()`: setup()'s Atari half, moved out of setup() unchanged
    in order. setup() calls it once; the warm restart calls it after
    `bootAtariTeardown()`.
  - `bootAtariTeardown()`: the reverse order.
- **Loose per-boot globals** (counters, detector state, flags) get a reset
  function next to their data (`wedgeResetForBoot()`, `haltStatsResetForBoot()`,
  ...), called from the sequence functions. Some may become small classes.

## The sequences

```
bootAtariSetup():                       bootAtariTeardown():  (reverse)
  chooseBootConfig()                      mountsTeardown()       sio.unmount(0..7), the Sidecar's side
  baseRamInit()          atariRam (size: cioFiles->teardown()   close every IOCB
                         the config)
  extMem.init(...)                        atariCart.close()
  (psram buffer: once, not here)          mmuTeardown()          tables; base-RAM pieces; bank L1Blocks
  openCartImage(config.cartImage)         extMem.release()       + premap, counts
  pbiROM[DISABLE_BASIC] = ...             baseRamTeardown()      atariRam
  mmuInit()                               sled records reset     (not its L1Blocks: one-time)
                                          per-boot resets        (the audit, below)
  mountDiskSpecs(config.diskSpec)
  enableBus()
  sledPrepare()
```

One-time init (setup(), before the first `bootAtariSetup()`): the halt line
(`pinReleaseMask`'s halt bit, `dummyL1Block`'s halt ctrl), the sled's
L1Blocks, and everything once-per-chip: pins, dedic routing, spiffs, USB, the
link (`sidecarHost.begin()`), the psram buffer, sysMonitor, the telnet and
screenshot streams, `startCpu1()`. Today some of those are interleaved with
the Atari half (e.g. `extMem.init()` before the psram buffer, the pin setup
between `openCartImage()` and `mmuInit()`); step 1 checks each reorder for a
dependency before moving it.

## The warm restart around them (step 3, for context)

From `safeRebootParked()`: the 6502 is in the stack wait in its own page 1,
the bus detached, core 0 cold, core 1 stalled (RUNSTALL) on the transparent
map. Then:

1. `bootAtariTeardown()`.
2. `bootAtariSetup()` builds the new map into `mmuState`.
3. Save it and put the transparent map back (a `disableBus()` that saves the
   *new* tables; today's `disableBus()` would save whatever is in
   `mmuState`). Check the tables (`mmuCheckCtrlWords()`) before core 1 runs.
4. Release core 1; `sledRun()` cold-starts the parked 6502 as at a boot.

## The audit: per-boot state

From a scan of `main/` for non-const file-scope and function-static variables
(233 candidates, heuristic: multi-line declarations can be missed; re-run
before step 1 lands). Per-chip and constant ones are left out of this table.

### Hazards found (would break or leak on a second `bootAtariSetup()`)

| Where | What | Why it matters | Fix |
|---|---|---|---|
| `main.cpp` setup() | `setupComplete` returns early | the warm path can't call setup() | the sequence functions (above) |
| `main.cpp` `disableBus()` | `static firstrun`: `dummyL1Block`'s halt ctrl set once if `config.haltAvailable` | correct once the halt line is machine-constant | move to one-time init (no `firstrun`); `HALT_LINE` becomes a field a warm restart can't change (a real reset if it differs) |
| `main.cpp` `sledPrepare()` | `sledLow`, `sledAll`, `sledEmptyLow` malloc'd every call | leaks 3 L1Blocks per restart | allocate once in one-time init; `sledPrepare()` only fills them |
| `main.cpp` setup() | `atariRam` heap_caps_aligned_alloc | leak | `baseRamInit()`/`baseRamTeardown()` |
| `main.cpp` setup() | `cioFiles = new CioDispatcher()`, `structLogsInit()`, `sysMonitor = new` | rerunning leaks; open IOCBs survive | `cioFiles` teardown (close); the other two stay once-per-chip |
| `mmu.cpp` `mmuBuildBankBlocks()` | `static built[]` freed only at the next build | fine as is, but `mmuTeardown()` should free them (no stale pointers into freed banks) | free in `mmuTeardown()` |
| `pbi.cpp` | `memProbeTopKb`, `memProbeNativeBanks`, `haltLineDetected`, `memProbeSaved` | machine constants: they stay; AUTO memory sizes the new map from them | keep; open: let PBI_INIT's probe rerun on the new map (same answers) or skip it after the first boot |
| `main.cpp`/`core1.cpp`/`mmu.cpp` | the MMU's bus state: `cartBankLatch`, `savedCartBank`, the `d000Write`/`d000Read` shadows (PORTB, `$D1FF`, `$D500`) | `enableBus()` restores `savedCartBank` (the old cartridge's bank); old PORTB/bank state on the new map | all reset together with the rest of the MMU state, in `mmuInit()` (the user, 2026-12-12; it fills only `$D600-$D7FF` today); `savedCartBank` moves beside the shadows so `mmuInit()` can reach it |

### Per-boot counters and detectors (reset, or the new boot's report and watchdogs inherit them)

| Module | Variables | Reset in |
|---|---|---|
| run clock, watchdogs | `elapsedSec`, `lastIoSec`, `secondsWithoutWD`, `consecutiveBusIdle`, `lastScreenShot`, `resumeTimeouts`, `writesRefreshLow`, `refreshLowWarned` | `runStateResetForBoot()` |
| exit | `exitReason`, `exitFlag`, `exitHotFormat`, `exitHotArg`, `core1Frozen` and its heads, `freeze*` | the same |
| PBI | `rebootRequested`, `requestLeaveHalted`, `enableBusInTicks`, `lastPbiReq`, `deferredInterrupt`, `interruptRequested`, `diskRotatePending` | `pbiResetForBoot()` |
| bmon (`bmon.cpp`) | tails, laps, maxima, hwm, depth histograms, last-drain stamps, `mmuChangeBmonMax*` | `bmonResetForBoot()` (heads: core 1's, zeroed on the re-attach) |
| wedge detector | `wedgeHist`, `wedgeN`, `wedgeCand`, `wedgeVotes`, `wedgeSkipTo`, `wedgeFired`, `wedge*` records | `wedgeResetForBoot()` |
| BRK trap | `brkArm`, `brkPending`, `brkSince0205`, `brkAt`, `wedgeBrk` | the same |
| halt statistics | `haltLat*`, `haltObs*`, `haltLong*`, `haltDrop*`, `haltRunOn*`, `haltHold*`, `leadin*` | `haltStatsResetForBoot()` |
| sled | `sledLoop*`, `sledCap*`, `sledSnap*`, `sledGo*`, `sledResult`, `sledParkUs`, `sledRestart*` | `sledTeardown()` |
| screen | `screenScrape.cpp`'s `previous`/`havePrevious` (function statics) | a reset hook, or harmless (it diffs against the old screen once) |

### Deliberately not reset

- RTC_NOINIT records (`busProbeRestart`, `resetAfterRtc`, `sledRestartRtc`,
  `probeAborts`): they describe chip resets; a warm restart isn't one.
- `RESET_AFTER`'s and the `TEST_*` knobs' arming: test knobs; decide per knob
  when one is run across warm restarts.
- Link, Sidecar host, Wi-Fi, LED, USB, profiling, the boot-pin report.

## Testing step 1

- csim `BUS_CYCLE=1`: its in-process main reboot (`csim_app_reboot()`) runs
  setup() again over leftover state, which is the warm restart's rebuild
  without the teardown. Route it through `bootAtariTeardown()` +
  `bootAtariSetup()`; the Boot now sweep through 11 configurations (died
  BANKTEST → CONAN, TODO.md) is the regression test, many times over.
- Heap: log both heaps' free and largest block at each restart; a sweep of
  dozens of restarts must show them flat.
- Hardware: a cold boot must be unchanged (the same `BOOT_TIME`, the same
  pool results) before any warm restart exists.
