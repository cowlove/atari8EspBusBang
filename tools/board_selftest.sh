#!/bin/bash
# A main board's bring-up self-test on the logic-analyzer fixture: the board
# OFF the Atari, plugged onto the PBI analyzer adapter's J2 edge
# (hardware/pbiLogicAnalyzerAdapter, both Gusman boards on it and chained),
# 5 V on J4 pin 2, the Sidecar's USB as SIDECAR_PORT.
#
#   tools/board_selftest.sh [-m 1|2] [boot.sh args, e.g. -DBOARD_VERSION=2]
#
# Arms the analyzers (tools/la_capture.py: 1 MHz, a complex trigger on the
# walk's marker), boots main through the Sidecar with -DBOARD_SELFTEST
# (main/boardSelftest.cpp: shorts, the Sidecar's shared nets, then the walk),
# and judges the capture (tools/board_selftest_check.py). -m 2: main skips its
# "pins held low: attached?" guard (if the analyzer's inputs pull low).
#
# BUSA_J3 / BUSA_J4 (the two analyzer boards' by-id ports) and SIDECAR_PORT
# come from tools/config. Run it from a checkout whose tools/config has no
# power plug (boot.sh refuses BOARD_SELFTEST on a machine that powers an
# Atari on: the test drives every bus pin).
#
# Exit 0: main's checks and the walk both pass.
set -uo pipefail
cd "$(dirname "$0")/.."
[[ -f tools/config ]] && . tools/config
mode=1
if [[ "${1:-}" == -m ]]; then mode="$2"; shift 2; fi
: "${BUSA_J3:?BUSA_J3, the J3 analyzer board by-id, in tools/config}"
: "${BUSA_J4:?BUSA_J4, the J4 analyzer board by-id, in tools/config}"
out=traces/selftest/st
mkdir -p traces/selftest
la_log="$(mktemp)"
python3 tools/la_capture.py --dev "${BUSA_J3}" --dev "${BUSA_J4}" --freq 1e6 --pre 200 --post 20000 \
	--trigger complex:0:16:0x5559 --names tools/la_names/pbi_adapter_j3_master.txt --out "${out}" > "${la_log}" 2>&1 &
la_pid=$!
trap 'kill ${la_pid} 2>/dev/null; rm -f "${la_log}"' EXIT
for _ in $(seq 1 100); do grep -q '^ARMED' "${la_log}" && break; sleep 0.2; done
if ! grep -q '^ARMED' "${la_log}"; then
	cat "${la_log}" >&2
	echo "board_selftest: the analyzers didn't arm" >&2
	exit 2
fi
echo "board_selftest: analyzers armed; booting main with -DBOARD_SELFTEST=${mode}"
./tools/boot.sh -sc -t 120 -DBOARD_SELFTEST="${mode}" "$@"
boot_status=$?
for _ in $(seq 1 100); do grep -q '^CAPTURED' "${la_log}" && break; sleep 0.2; done
cat "${la_log}"
main_log=stash/mainapp.output.latest
echo
echo "== main's checks:"
grep -a 'BOARD_SELFTEST' "${main_log}" | grep -av 'walk: [0-9]* cycles'
internal_ok=false
grep -aq 'BOARD_SELFTEST: PASS' "${main_log}" && internal_ok=true
echo
echo "== the walk at the connector:"
capture="$(grep -o 'CAPTURED [^ ]* [^:]*' "${la_log}" | awk '{print $3}' | tail -1)"
walk_ok=false
if [[ -n "${capture}" ]]; then
	python3 tools/board_selftest_check.py --freq 1e6 "${capture}" && walk_ok=true
else
	echo "no capture: the analyzers never triggered (no walk marker reached the connector)"
fi
echo
if $internal_ok && $walk_ok; then
	echo "board_selftest: PASS"
	exit 0
fi
echo "board_selftest: FAIL (main's checks $($internal_ok && echo passed || echo failed), the walk $($walk_ok && echo passed || echo failed); boot.sh exit ${boot_status})"
exit 1
