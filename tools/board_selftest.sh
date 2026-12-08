#!/bin/bash
# A main board's bring-up self-test on the logic-analyzer fixture: the board
# OFF the Atari, plugged onto the PBI analyzer adapter's J2 edge
# (hardware/pbiLogicAnalyzerAdapter, both Gusman boards on it and chained),
# 5 V on J4 pin 2, the Sidecar's USB as SIDECAR_PORT.
#
#   tools/board_selftest.sh [-m 1|2] [boot.sh args, e.g. -DBOARD_VERSION=2]
#
# Arms the analyzers (tools/la_capture.py: 1 MHz, a complex trigger on the
# slow walk's marker; once that's captured, 100 MHz on the fast walk's),
# boots main through the Sidecar with -DBOARD_SELFTEST (main/boardSelftest.cpp:
# shorts, the Sidecar's shared nets, then the walks, slow and fast in turn for
# 30 s), and judges both captures (tools/board_selftest_check.py, --fast). -m 2: main skips its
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
mkdir -p traces/selftest
la_log="$(mktemp)"
names=tools/la_names/pbi_adapter_j3_master.txt
{
	python3 tools/la_capture.py --dev "${BUSA_J3}" --dev "${BUSA_J4}" --freq 1e6 --pre 200 --post 20000 \
		--trigger complex:0:16:0x5559 --names "${names}" --out traces/selftest/st
	python3 tools/la_capture.py --dev "${BUSA_J3}" --dev "${BUSA_J4}" --freq 100e6 --pre 1000 --post 40000 \
		--trigger complex:0:16:0xAAA6 --names "${names}" --out traces/selftest/stf
} > "${la_log}" 2>&1 &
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
for _ in $(seq 1 150); do (($(grep -c '^CAPTURED' "${la_log}") >= 2)) && break; sleep 0.2; done
cat "${la_log}"
main_log=stash/mainapp.output.latest
echo
echo "== main's checks:"
grep -a 'BOARD_SELFTEST' "${main_log}" | grep -av 'walk: [0-9]* cycles'
internal_ok=false
grep -aq 'BOARD_SELFTEST: PASS' "${main_log}" && internal_ok=true
echo
echo "== the walk at the connector:"
slow="$(grep -o 'CAPTURED [^ ]* [^:]*' "${la_log}" | awk '{print $3}' | grep '/st\.' | tail -1)"
fast="$(grep -o 'CAPTURED [^ ]* [^:]*' "${la_log}" | awk '{print $3}' | grep '/stf\.' | tail -1)"
slow_ok=false
fast_ok=false
if [[ -n "${slow}" ]]; then
	python3 tools/board_selftest_check.py --freq 1e6 "${slow}" && slow_ok=true
else
	echo "no slow capture: the analyzers never triggered (no walk marker reached the connector)"
fi
echo
echo "== the fast walk at the connector:"
if [[ -n "${fast}" ]]; then
	python3 tools/board_selftest_check.py --fast --freq 100e6 "${fast}" && fast_ok=true
else
	echo "no fast capture"
fi
walk_ok=false
$slow_ok && $fast_ok && walk_ok=true
echo
if $internal_ok && $walk_ok; then
	echo "board_selftest: PASS"
	exit 0
fi
echo "board_selftest: FAIL (main's checks $($internal_ok && echo passed || echo failed), the slow walk $($slow_ok && echo passed || echo failed), the fast walk $($fast_ok && echo passed || echo failed); boot.sh exit ${boot_status})"
exit 1
