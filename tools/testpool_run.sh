#!/bin/bash
cd `dirname $0`
cd ..

HW_TYPE=`pwd | sed -E 's/[^.]*//' | tr -d .`
# 2026-11-27: every machine runs the sled's unit test, with main restarting
# (a system reset) under the 6502 parked in native RAM between cycles (30 a
# run), to compare how the parked 6502 survives the restart: on the 800XLs
# (.1/.2) it leaves the park loop on every restart. SOAK is the safe-reboot
# soak .3-.6 ran before (hours of it since the sled went hot);
# -DSLED_LOOP=10 alone: no restarts.
# 2026-11-27, later: every machine runs SOAK, a safe reboot a minute, to
# test the D5-proof stack wait (BCS *) on the 800XLs (.2/.3).
# 2026-11-29: HOT_CACHE_TRAP (main/hotCacheTrap.h) on every machine: both
# caches suspended while core 0 is hot, so any flash or PSRAM access from hot
# core 0 code panics at once with its PC.
# 2026-11-29, later: no more safe-reboot soak (RESET_AFTER): plain 20000 s
# runs; SOAK keeps HOT_CACHE_TRAP.
# SCREEN_TEXT_LOG: the ATARI: screen-text lines (off by default since 2026-12-10).
SOAK="-DHOT_CACHE_TRAP=1 -DSCREEN_TEXT_LOG=1"
# 2026-12-06: HALT_STRESS (stack-page writes halt too, ~25x the halt
# releases) on .8 (fails after halting PORTB writes) and .1 (an 800XL
# without a Sidecar, v1 board: the comparison). .8 and .1 (analyzers on both, 2026-12-06) also LA_TRIGGER: a failure
# exit marks the bus for the logic analyzer on its PBI adapter (AGENTS.md).
HSTRESS="-DHALT_STRESS=1"
# 2026-12-07: HALT_STRESS off; instead HALT_HOLD_US (main.cpp): every 64th
# halt (the PORTB/$D1FF ones) held 2 ms, watching for the held address to
# change (.8's failures: A15 1->0 late in a ~1 ms halt). .1 the comparison.
# 40,757 holds on .8 in 1 h: no flip, but SDX's PORTB writes run at ~$0C9x
# (no A15 to lose). So HALT_STRESS again (stack writes from ROM/cart code
# halt at A15=1 addresses) and hold only those (HALT_HOLD_A15, the default).
# Evening: the detector watches all of A0-A15 now; hold SDX's PORTB halts
# at $0C9x (A11/A10/A7 set: the old post-PORTB-write failures?), every 64th.
HOLD="-DHALT_HOLD_US=2000 -DHALT_HOLD_EVERY=64 -DHALT_HOLD_A15=0"
# 2026-12-11: the A15 flips came only with HALT_STRESS (holds after stack
# writes: mid-instruction), ~1 per 40 s run (2026-12-07). Reproduce them, with
# playfield DMA off on a random half of the boots (HALT_HOLD_DMA_OFF=2): do
# ANTIC's DMA cycles during the hold take part? Short runs: a flip ends one.
DMAOFF="-DHALT_STRESS=1 -DHALT_HOLD_US=2000 -DHALT_HOLD_EVERY=256 -DHALT_HOLD_DMA_OFF=2"
# Result (.8, 49 runs): flips with playfield DMA off too (11 in 1,293 holds,
# 0.85%, vs 21 in 1,845, 1.14%; the held address's share of the hold's reads
# 99% vs 70%: DMA really off). Playfield DMA isn't the cause; refresh remains.
# 2026-12-11: the flip test on .3 (600XL) under the analog sampler (A15,
# tools/ascope_esp32, looping on the analyzers' chain trigger) and the
# analyzers (LA_TRIGGER): 0 flips in 133k holds. .1 (800XL): 38 in 1,144.
# So the sampler and both analyzers moved to .1 (capture loops in screens
# la.1 / ascope.1); .3 stays on FLIP as the 600XL control, no analyzers.
# 2026-12-16: the sampler's board is off .1 (removed by the user): no sampler now.
FLIP="-DHALT_STRESS=1 -DHALT_HOLD_US=2000 -DHALT_HOLD_EVERY=256 -DEXIT_COREDUMP=0"   # no cores: these fail on purpose (2026-12-11)
# 2026-12-11: the flipped holds weren't all mid-instruction: $C031/$C97A
# follow a PHA (the hold at the next opcode fetch). What every flip had in
# common: the cycle before the held read had A15=0 (a stack write) and the
# held read A15=1; a PORTB hold's write ($D301) already has A15=1 (0 flips
# in ~213,000 2 ms holds). LONG: PORTB halts only (no HALT_STRESS), held
# 10 ms, every 256th at an A15=1 address, with the A15 pad's internal
# pull-up (~45k to 3.3 V) on or off at random each boot (A15_PULLUP=2):
# do PORTB holds lose A15 if held long enough, on the 800XL .1 and the
# 600XL .3, and does a pull-up change it?
# LEADIN: the A15 lead-in suite (TODO.md; spiffs/stress.c -DSTRESS_LEADIN=1,
# boot configuration LEADIN, main.cpp leadinHold()): ten lead-ins into a held
# read at $90xx, each shot held 12 ms, mirrored at $10xx so a flip doesn't crash.
# (v5: also the OS ROM, main's cartridge and PBI ROM, the held byte, ANTIC's
# DMA off on a random half of boots; LEADIN or LEADIN64 at random per boot:
# RAM the Atari's own or main's.)
LEADIN="-DHALT_STRESS=1 -DHALT_LEADIN=1 -DEXIT_COREDUMP=0"   # suite v10 soak on .1 .2 .3 .4 .8 from 2026-12-11 20:49 UTC (.4 from 21:20): leadin_ab_table.py / la_drift_summary.py --since 20261211.204900
LONG="-DHALT_HOLD_US=2000 -DHALT_HOLD_EVERY=256 -DEXIT_COREDUMP=0"
# 2 ms holds since 2026-12-12 ~23:59 UTC (the user: evictions hold ~1.2 ms at
# most; 10 ms before: A15 drifted 3-10 ms in on the 800XLs, never under 2).
# LIGHT (2026-12-12, the user): the light byte, the suite's most promising
# knob, in real stretched holds: every XL runs LONG on SDX_AUTO with
# -DHALT_LIGHT=2 (main serves $00 at the held address, the real byte 50 us
# before the release; on or off at random per boot, "HALT_HOLD: LIGHT n this
# boot"): ended-flipped holds and crashes per arm. (The 130XEs have no halt.)
LIGHT="${LONG} -DHALT_LIGHT=2"
# 2026-12-13 (the user): the 2 ms LIGHT soak was clean (0 flips in 7,285
# holds, light on or off, 50 runs). HALT_DEDIC is now the build default.
# The XLs go back to a plain soak, on SDX_XL (one SRAM bank of RAMBO256's:
# PSRAM evictions at most bank selects), no stretched holds, with the light
# byte in the real swaps (EVICT_LIGHT, main.cpp; on by default) on every
# boot (the user, 2026-12-13: no A/B).
XLSOAK="-bc SDX_XL ${SOAK} -DBOARD_VERSION=2"
# The 600XLs (.3 .4): SDX_600XL (main serves all 64K base RAM: SDX_XL's 2K
# left them without $4000-$BFFF, -17 BRK ~5 s into every boot, 2026-12-13);
# the same RAMBO256 with one SRAM bank.
XL600SOAK="-bc SDX_600XL ${SOAK} -DBOARD_VERSION=2"
# 2026-12-13, later (the user): the 800XLs on SDX_600XL too (64K base RAM
# from main: SRAM starved, more swaps), every XL the same.
XLSOAK="${XL600SOAK}"
# 2026-12-11 (the user): do all 600XLs never flip and all 800XLs always?
# FLIP on .2 (800XL) and .4 (600XL), LONG on .1 (800XL) and .3 (600XL); later
# swap, so each machine runs both. (The 130XEs can't be held: ECI HALT isn't RDY.)
LOOP="-DSLED_LOOP=10 -DSLED_LOOP_RESTART=30 -DSLED_RESTART_SYS=1"   # a system reset, not IDF's CPU reset
# A one-shot run (2026-12-12): stash/testpool_oneshot holds one boot.sh
# command line (e.g. tools/quickpick_rotation_hw.sh's); this pass runs it in
# place of the slot's line below, and deletes it first: the next pass is the
# slot's own again.
if [ -f stash/testpool_oneshot ]; then
    ONESHOT=$(cat stash/testpool_oneshot)
    rm -f stash/testpool_oneshot
    echo "testpool_run: one-shot: ${ONESHOT}"
    eval "${ONESHOT}"
    exit $?
fi
BARE="-DBOARD_VERSION=3 -DLINK_FAST=1 -DFAKE_CLOCK=1 -DFAKE_SIO=1"
# .1's alignment A/B (exp-align-all, 2026-12-22): runs alternate between
# exp-align-probe's failing timing (CORE1_ALIGN 0/0: P1 11, P5 69, failed
# every ~4 x.bat loops) and the fix's (1/1: P1 12, P5 71, as master), by the
# parity of the slot's run count, an hour each. 1/-1 (P5 alone at 69) next.
ALIGN_RUNS=$(ls stash/*.mainapp.output 2>/dev/null | wc -l)
# WR_RESAMPLE in both arms (from 2026-12-22 ~20:40): each PORTB write's data
# read twice more after P5; a difference is logged (WR_RESAMPLE: lines).
# From 2026-12-23 ~01:30: x.bat at 0/0 on both turns, CMPHALT_TRIGGER on,
# core 1's loop byte-identical to the failures' (no WR_RESAMPLE), only its
# position moved by the parity (CORE1_LOOP_ALIGN/OFS): $20 mod 64, where
# all three failures had it ($403838A0 twice, $40383AA0), or $38 mod 64
# (the clean 23:00 build's). Before (12-22 23:15-12-23 01:10): x.bat and
# the storms by turns, the storms clean (variant B too), x.bat at the
# 19:29 layout failed again at 32 loops ($7FDC, FC/00).
# Results: $20 clean twice (60 loops each), $38 failed twice (52 and 36
# loops), both times A11 read low after $0087 ($77CC for $7FCC, $77BC for
# $7FBC); the logic analyzer shows the 6502 driving $7FBC: core 1's
# address read is wrong, not the 6502's pointer byte. From 2026-12-23
# ~05:10: the loop at $38 on both turns, x.bat and the read storm (its
# fill now page-dependent: a wrong high address bit reads another byte,
# which the old lo ^ $5A fill couldn't show) by turns.
# Results to 12-23 18:00: x.bat failed every run from 10:00 (12 of 12,
# 3-18 min in), always A11 low on the read after $0087; the storms (A and
# B) clean between them. From 12-23 ~18:45: both turns -DADDR_RESAMPLE=1
# (every read's address lines read again in the read tail, a difference
# logged: ADDR_RESAMPLE lines), and the storm with variant C (cmphalt's
# loop itself: PC lines, "C n e" on the PR line). The re-read's literals
# and a spill move the function 16 bytes on: OFS 40 keeps cycleTop through
# the read path's push at the failing build's offsets mod 64 (checked
# against 9a4681eb's elf); the write path sits 16 bytes later.
# Results to 12-24 16:00: every x.bat run failed (A11 late at the ESP, the
# re-read high in the same cycle), the storm's variant C 8-86 errors a run
# (rising through 12-24 on unchanged code), A and B none.
# From 12-24 ~16:30 (the user): the storm only, on .1 and on .2/.3/.4 (the
# other XLs with v2 timing: .2 the PCBWay XL board on an 800XL, .3/.4 the
# carrier on 600XLs), all at 0/0 with the re-read, and the storm with
# variant C's kin interleaved (N: no first-buffer read; 3: the first
# buffer at $71E2, A11 low; L: B with the pointer's low byte $80; the PV
# line): what in cmphalt's loop makes A11 late, and on which machines.
ALIGN_AB="-DCORE1_ALIGN_HEAD_NOPS=0 -DCORE1_ALIGN_WR_NOPS=0 -DADDR_RESAMPLE=1"
LOOP_POS="-DCORE1_LOOP_ALIGN=64 -DCORE1_LOOP_OFS=40"
PV_STORM="-t 1800 -bc PORTB_STRESS -DHOT_CACHE_TRAP=1 -DBOARD_VERSION=2 ${LOOP_POS} ${ALIGN_AB}"
# 12-25: .2-.4 ran PV_STORM at 0/0 ~14.5 h with 0 errors; .1 failed every run
# (C 13-82, N 700-3000, 3 1200-3800, L 30-280 a run, falling overnight). Now
# .1 runs the same storm at 1/1 (P1 at cycle 12, the default): N's rate is the margin.
ALIGN_11="-DCORE1_ALIGN_HEAD_NOPS=1 -DCORE1_ALIGN_WR_NOPS=1 -DADDR_RESAMPLE=1"
PV_STORM_11="-t 1800 -bc PORTB_STRESS -DHOT_CACHE_TRAP=1 -DBOARD_VERSION=2 ${LOOP_POS} ${ALIGN_11}"
# 12-25 10:06-10:36 at 1/1: 0 errors, 0 resample diffs in 2.6M reads a variant (0/0
# would give N ~600). Back to 0/0 for the analyzer-card-off test (card pulled ~10:40).
# 12-25 11:10-14:20 (card off, board swapped 14:00): every 0/0 run -2 at ~127 s. Try 1/1.
# 12-25 ~14:30: the user swapped the 800XLs of .1 and .2 (boards stay in their slots):
# both slots run the 0/0 storm: do the A11 errors (and .1's -2s) follow the Atari?
SLOT1_WORK="${PV_STORM}"
case "${HW_TYPE}" in
# -DBOOT_CONFIG=SDX_AUTO on every machine again (2026-11-26): without it
# (the configuration chosen at boot, else SysConfig::kFallback) the soak's
# reboots crashed on most machines; back to a known configuration while
# RESET_AFTER is soaked.
# 2026-11-29: configurations are files (spiffs/config/*.cfg), no built-in
# profiles; images by bare name (the Sidecar's, else main's): one SDX_AUTO
# for every machine.
# 2026-11-29, later: no -DBOOT_CONFIG: -bc SDX_AUTO writes config/current
# (main's spiffs; the Sidecar's with -net), so every run boots SDX_AUTO
# again whatever the CONFIG or QUICK PICK pages chose since.
"1") tools/boot.sh -sc  -p ${SLOT1_WORK} -DLA_TRIGGER=1 ;; #800XL (.2's since 2026-12-25 ~14:30); the variant storm at 0/0 (PV_STORM) since 2026-12-25 ~14:35, as .2; before: at 1/1 (PV_STORM_11) 14:22-14:35; before: at 0/0 (PV_STORM), analyzer card off, since 2026-12-25 ~10:40; before: at 1/1 (PV_STORM_11) since 2026-12-25 ~10:06; before: at 0/0 (PV_STORM) since 2026-12-24 ~16:30; before: 0/0 on x.bat and the storms by turns (SLOT1_WORK, above) since 2026-12-22 ~23:15; before: exp-align-all A/B (ALIGN_AB, above) on x.bat with cmphalt's CMPHALT_TRIGGER (the bus rings frozen at the mismatch, listed whole) since 2026-12-22 ~21:56; before: the PORTB and read storms (-t 1800 -bc PORTB_STRESS ${SOAK} -DBOARD_VERSION=2, 21:10-21:56: 0/0 clean, 16M switches, 14M reads); x.bat from 19:29: 0/0 failed twice (8 and 20 loops, $7FDC/$7FB4); before: SDX_XL soak, HALT_DEDIC default, since 2026-12-13; before: LIGHT (-t 1200 -bc SDX_AUTO ${LIGHT} + a HALT_DEDIC coin); LIGHT since 2026-12-12 ~19:40 UTC (before: the lead-in suite v10/v11); analyzers + A15 sampler here since 2026-12-11; HALT_DEDIC A/B per boot since 18:30 UTC 2026-12-11 (forced on 18:07-18:30) 2026-12-11 (17:50 try: halt_ routed to the wrong matrix signal, RDY held low, -6); the lead-in suite with each hold's start marked for the analyzer (RDY edge vs flips) since 17:07 UTC 2026-12-11; before: LONG, the 10k A15 pull-up from 16:21:20 to the run of 17:05:48 UTC (the pull-up may still be fitted)
"2") tools/boot.sh -sc  -p ${PV_STORM_11} ;;   # .1's 800XL since 2026-12-25 ~14:30: the variant storm at 1/1 since ~14:50 (at 0/0 14:32-14:47: 3 of 3 -2 IO timeout at ~129 s, as in slot .1 since 11:10: the fault followed this Atari); before: -t 20000 ${XLSOAK} (on master; the variant storm 2026-12-24 16:42 to 12-25 08:10, 0 errors) SDX_XL soak since 2026-12-13; before: -t 600 -bc SDX_AUTO ${LIGHT}; LIGHT since 2026-12-12 ~19:40 UTC (before: the lead-in suite); sidecar_pcb_xl (PCBWay, REV 6d0de9f6, 2026-12-07); 800XL; the lead-in suite since 2026-12-11 (FLIP before)
"3") tools/boot.sh -sc  -p -t 20000 ${XL600SOAK} ;;   # (on master; the variant storm 2026-12-24 16:42 to 12-25 08:10, 0 errors) SDX_XL soak since 2026-12-13 (before: LIGHT + a HALT_DEDIC coin); board v2; 600XL; LIGHT since 2026-12-12 ~19:40 UTC (before: the lead-in suite sweep as .1 (config x DMA x HALT_DEDIC, no analyzer) since 2026-12-11 ~18:50 UTC; before: LONG with the A15_PULLUP coin flip (FLIP before that: 0 flips in 133k holds)
"4") tools/boot.sh -sc  -p -t 20000 ${XL600SOAK} ;;   # (on master; the variant storm 2026-12-24 16:42 to 12-25 08:10, 0 errors) SDX_XL soak since 2026-12-13 (before: LIGHT + a HALT_DEDIC coin); board v2; 600XL; LIGHT since 2026-12-12 ~19:40 UTC (before: the lead-in suite sweep as .3 (config x DMA x HALT_DEDIC, no analyzer) since 2026-12-11 21:20 UTC; before: drawn-out holds 50 ms / 200 ms / 1 s (1 s: A9 drifted at ~30 ms)
"5") tools/boot.sh      -p -t 20000 -bc SDX_AUTO ${SOAK} ;;   # 130XE
"6") tools/boot.sh -sc  -p -t 20000 -bc SDX_AUTO -DBOARD_VERSION=2 ${SOAK} ;;   # board v1 + Sidecar; 130XE; SDX_AUTO (x.bat/cmphalt) again since 2026-12-17: 3 of the pool's 4 genuine compare failures were .6's (2026-12-03/05); before: the quick-pick stress soak from 2026-12-12 (QUICKPICK_XE: the Sidecar's quickpick_xe.bat, warm restarts through 5 configurations and 3 quick picks, looping; the picks' images in this checkout's spiffs/, untracked, from ~/atari-testdisks); before: SDX_AUTO
"7") tools/boot.sh      -p -t 20000 -bc SDX_AUTO ${SOAK} ;;   # 130XE (new 2026-11-30)
"8") tools/boot.sh -sc  -p -t 20000 ${XLSOAK} -DLA_TRIGGER=1 ;;   # SDX_XL soak since 2026-12-13 (before: -t 1200 -bc SDX_AUTO ${LIGHT}); board v2 + Sidecar; 800XL (repaired 2026-12-03); LIGHT since 2026-12-12 ~19:40 UTC (before: the suite with 1 s holds, -DHALT_LEADIN_US=1000000 -DHALT_LEADIN_LA_MARK_US=3000); analyzers: the lead-in suite with 1 s holds, each marked hold captured whole at ~90 kHz (screen la.8), for other address bits decaying, since 2026-12-11 ~20:00 UTC; before: plain soak
# .9-.11: PCBWay sidecar_pcb_xl boards on the bench, no Atari (2026-12-14;
# before: the link alone at 1,250,000 frames/s, ~50 h each, 0 CRC errors).
# Still at that rate (LINK_FAST): a main can't change its link rate by OTA, so
# the default (468,750) takes a by-hand "-sc --bringup" (serial flash) first.
# What the Ataris' soaks hardly reach:
"9") tools/boot.sh -sc  -p -t 7200 -bc BENCH_DATA ${BARE} ;;   # data: verified writes and reads, bank switches, PSRAM evictions (no HOT_CACHE_TRAP: FAKE_SIO keeps its native RAM in PSRAM and trips it)
"10") tools/bench_recovery.sh ${BARE} ;;   # main crashed on purpose, then a healthy run: stash/bench_recovery.summary
"11") tools/boot.sh -sc  -p -t 3460 -bc BENCH_LOCK ${BARE} ;;   # the link's lock broken ~20 times a second under that traffic (bench_lock.bat; -t: in its quiet gap)
esac
