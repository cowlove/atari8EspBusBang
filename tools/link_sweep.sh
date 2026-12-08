#!/bin/bash
# The i2slink's wire rate x RX edge, swept on a bench pair (FAKE_CLOCK, no
# Atari; board version 2: BOARD_VERSION=1 to change). Each point: main
# flashed over USB first (a Sidecar at another rate can't OTA it), then a
# -sc run of the same build (nothing to OTA): LINK_TEST's bulk fetches and
# Nop round trips at boot, then FAKE_SIO_SEQ's sequential reads of D1 on
# the Sidecar (BENCH_LINK: D1 from its spiffs) with no gap, and the
# Sidecar's 20 s link stats (its relocks: locks=).
#   tools/link_sweep.sh ["<rate>:<inv> ..."]   (<inv>: both ends' RX edge, 1 falling)
#   tools/link_sweep.sh ["<rate>:<main inv>:<sidecar inv> ..."]   (each end's)
# <rate> may be <rate>/<slave rate>: the slave channels' sampling clock set
# from that rate (-DI2SLINK_SLAVE_CLOCK_FPS: 256 x it; 8 x BCLK at the link's
# own rate), e.g. 468750/234375 (4 x) or 937500/468750 (4 x).
# MAIN_VIA_SIDECAR=1 (a board without main's USB: the bare-module XL board):
# main is flashed by the Sidecar's serial flasher instead, in the -sc run
# itself (boot.sh -sc --bringup).
# Summary: stash/link_sweep.summary (tools/link_sweep_table.py makes the
# table); stop after the current point: touch stash/link_sweep.STOP.
cd "$(dirname "$0")/.." || exit 1
. tools/export_build_env.sh > /dev/null 2>&1
POINTS=${1:-"200000:0 200000:1 250000:0 250000:1 300000:0 300000:1 312500:0 312500:1 375000:0 375000:1 468750:0 468750:1"}
RUN=${RUN:-75}
SUM=stash/link_sweep.summary
rm -f stash/link_sweep.STOP
for p in $POINTS; do
	IFS=: read -r r i s <<< "$p"
	SLAVE=()
	[[ "$r" == */* ]] && SLAVE=(-DI2SLINK_SLAVE_CLOCK_FPS=${r#*/})
	if [[ -n "$s" ]]; then
		EDGES=(-DMAIN_RX_BCLK_INVERT=$i -DSIDECAR_RX_BCLK_INVERT=$s); i="$i/$s"
	else
		EDGES=(-DI2SLINK_RX_BCLK_INVERT=$i)
	fi
	[[ -e stash/link_sweep.STOP ]] && break
	ARGS=(-DSIDECAR=ON -DBOARD_VERSION=${BOARD_VERSION:-2} -DFAKE_CLOCK=1 -DFAKE_SIO=1 -DFAKE_SIO_SEQ=1
	      -DFAKE_SIO_GAP_MS=0 -DLINK_TEST=3 -DI2SLINK_STATS_LOG=1
	      -DI2SLINK_FRAMES_PER_SECOND=${r%/*} "${SLAVE[@]}" "${EDGES[@]}" -bc BENCH_LINK)
	if [[ -n "${MAIN_VIA_SIDECAR:-}" ]]; then
		echo "=== $(date +%T) point $r inv $i: -sc --bringup run (main flashed by the Sidecar)"
		tools/boot.sh -sc --bringup "${ARGS[@]}" -t "$RUN" > stash/link_sweep.sc.log 2>&1
	else
		echo "=== $(date +%T) point $r inv $i: USB flash of main"
		tools/boot.sh -q "${ARGS[@]}" -t 10 > stash/link_sweep.usb.log 2>&1
		echo "    usb exit $?"
		echo "=== $(date +%T) point $r inv $i: -sc run"
		tools/boot.sh -sc "${ARGS[@]}" -t "$RUN" > stash/link_sweep.sc.log 2>&1
	fi
	rc=$?
	out=$(ls -t stash/*.mainapp.output | head -1)
	{
		echo "== $r inv $i (sc exit $rc) $out"
		grep -a "Sidecar fetch\|round trip Nop:\|round trip SIO status:\|FAKE_SIO SEQ\|FAKE_SIO: [0-9]* requests\|FAKE_SIO PASS\|FAKE_SIO FAIL\|DONE\|sidecar: 20s:" "$out" | cut -c1-260
	} >> "$SUM"
	grep -a "DONE" "$out" | tail -1
done
echo "=== sweep done $(date +%T)"
