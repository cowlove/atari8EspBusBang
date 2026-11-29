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
# 2026-11-28: with HOT_CACHE_TRAP (main/hotCacheTrap.h) on every machine for
# a while: both caches suspended while core 0 is hot, so any flash or PSRAM
# access from hot core 0 code panics at once with its PC.
SOAK="-DRESET_AFTER=60 -DRESET_REPEAT=1 -DHOT_CACHE_TRAP=1"
LOOP="-DSLED_LOOP=10 -DSLED_LOOP_RESTART=30 -DSLED_RESTART_SYS=1"   # a system reset, not IDF's CPU reset
case "${HW_TYPE}" in
# -DBOOT_CONFIG=SDX_AUTO on every machine again (2026-11-26): without it
# (the configuration chosen at boot, else SysConfig::kFallback) the soak's
# reboots crashed on most machines; back to a known configuration while
# RESET_AFTER is soaked.
"1") tools/boot.sh     -p -t 20000 -DBOOT_CONFIG=\"SDX_AUTO\" ${SOAK} ;;
"2") tools/boot.sh     -p -t 20000 -DBOOT_CONFIG=\"SDX_AUTO\" ${SOAK} ;; #800XL
"3") tools/boot.sh -sc -p -t 20000 -DBOOT_CONFIG=\"SDX_AUTO\" -DBOARD_VERSION=2 ${SOAK} ;;   # board v2; 800XL
# .4 (main board version 2, R/W on GPIO15), 2026-11-29: core 1 stalled
# through cold sections wedged after D1's first-use open about one boot in
# eight (6f3fbb4..f91d47e), running never (0 in ~230); with 208d07a/263cc08's
# instrumentation the stalled wedges stopped (0 in ~64), so each arm was a
# different image. Now one image, the variant chosen per soak boot
# (-DCOLD_AB=1, pbi.cpp coldAbMode: boot mod 8, bit 0 core 1 running, bit 1
# no cold instrumentation, bit 2 paced bus-switch copies; COLD_AB: in the
# boot log; -DCOLD_AB=2: the stalled variants only, since core 1 running
# never wedged: 0 in ~94, 2026-11-29; =3: stalled, the sampler marks,
# post-release wait and paced copies each on or off). A -3 prints STACKWAIT:
# with the whole write ring and the write head at the cold section's edges.
"4") tools/boot.sh -sc -p -t 20000 -DBOOT_CONFIG=\"SDX_AUTO\" -DBOARD_VERSION=2 ${SOAK} -DCOLD_AB=3 ;;
"5") tools/boot.sh     -p -t 20000 -DBOOT_CONFIG=\"SDX_AUTO\" ${SOAK} ;;
"6") tools/boot.sh -sc -p -t 20000 -DBOOT_CONFIG=\"SDX_AUTO\" ${SOAK} ;;
esac
