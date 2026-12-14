#!/bin/bash -e
# Ubuntu's Rust tee (uutils 0.12) panics now and then on a busy machine
# (tee.rs:188), which ends the capture and the run with it: GNU's, if there.
if command -v gnutee > /dev/null; then tee() { gnutee "$@"; }; fi
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd)"
RUN_CAPTURE_TOOL="${RUN_CAPTURE_TOOL:-$SCRIPT_DIR/run_capture.sh}"
if [[ "${RUN_CAPTURE_ACTIVE:-0}" != 1 ]]; then
	if [[ ! -x "$RUN_CAPTURE_TOOL" ]]; then
		printf 'Run capture tool is not executable: %s\n' "$RUN_CAPTURE_TOOL" >&2
		exit 2
	fi
	exec "$RUN_CAPTURE_TOOL" --repo "$PROJECT_ROOT" --output-dir "$PROJECT_ROOT/stash" \
		--label mainapp -- "$SCRIPT_DIR/boot.sh" "$@"
fi
cd "$PROJECT_ROOT"
. ./tools/export_build_env.sh
. ./tools/export_boot_env.sh

# The Atari off on any exit (an ended run, a failure, a usage error, a
# signal): once boot.sh is done main has exited or is no longer watched, so
# nothing is left serving the bus. Every EXIT trap in boot.sh and the
# scripts it sources (boot_sidecar.sh, boot_net.sh) ends with this call;
# the script's exit status stays as it was. No power control (neither
# MQTT_HOST/TAS nor HA_ENTITY set): nothing done.
boot_power_off_at_exit() {
	if [[ "${BOOT_POWERED_OFF:-}" == 1 ]]; then
		# boot_power_off_now()'s: let it finish (the plug's confirmation).
		if [[ -n "${BOOT_POWER_OFF_PID:-}" ]]; then wait "${BOOT_POWER_OFF_PID}" 2>/dev/null || true; fi
		return 0
	fi
	"${PROJECT_ROOT}/tools/power_off.sh" || true
}
trap boot_power_off_at_exit EXIT
# The Atari off as soon as main's run is over (its reader ended: DONE, a
# timeout, a lost console), before what follows it: a failure exit's core
# dump, the crash bundle, a Sidecar's core fetch. Main isn't serving the bus
# well then, and a 6502 left running against it may hurt the Atari (bus
# conflicts driving its DRAM). The caller first kills its power-on waiter,
# so nothing turns it back on. In the background: the plug's confirmation
# takes seconds, and the caller must read on at once (main's panic output
# right after a failure DONE is lost if nobody reads its port, "Rebooting"
# included: boot.sh then waited out its read-on, 2026-12-02). The exit
# trap waits for it.
boot_power_off_now() {
	if [[ "${BOOT_POWERED_OFF:-}" == 1 ]]; then return 0; fi
	"${PROJECT_ROOT}/tools/power_off.sh" &
	BOOT_POWER_OFF_PID=$!
	BOOT_POWERED_OFF=1
}

# Write a build's images as idf.py flash would (the build's own argument
# file: flash_args, everything; flash_app_args, the app), with write-flash's
# --no-progress: the progress meters blew up the captures (and esptool's -s
# hid everything else too). Also for boot_sidecar.sh.
# esptool_flash_build <build dir> <args file> <port>
esptool_flash_build() {
	(cd "$1" && esptool --chip auto --port "$3" --baud 1152000 --before default-reset --after hard-reset \
		write-flash --no-progress "@$2")
}
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

PORT="${PORT:-${ESPPORT:-}}"
QUICK=false
QUICK_RESET=false
TESTPOOL=false
NOFLASH=false
SIDECAR_BOOT=false
# -net's host when none follows it: NET_HOST from tools/config (or the
# environment), else SIDECAR_HOST.
NET_HOST_DEFAULT="${NET_HOST:-${SIDECAR_HOST:-}}"
NET_HOST=""
ERASE_CORE=false
BRINGUP=""
RUN_SEC=""
CAT_TIMEOUT=180
IDF_ARGS=()
while (($#)); do
	case "$1" in
		-qq) QUICK_RESET=true ;;
		-q) QUICK=true ;;
		-p) TESTPOOL=true ;;
		-t)
			if (($# < 2)) || [[ ! "$2" =~ ^[1-9][0-9]*$ ]]; then
				printf 'Usage: %s [-q|-qq] [-p] [-sc [--erase-core] [--bringup|--bringup-erase] | -net [<sidecar host>]] [-bc <config>] [-t run_seconds] [--noflash] [idf.py args...]\n' "$0" >&2
				exit 2
			fi
			RUN_SEC="$2"
			shift
			;;
		--noflash) NOFLASH=true ;;
		# -bc <NAME> / --boot-config <NAME>: the configuration to boot
		# (spiffs/config/<NAME>.cfg), from this run on: written to this
		# checkout's spiffs/config/current (untracked), which each mode
		# delivers: main's spiffs image packs it (plain boot.sh), -sc stages
		# it in the Sidecar's spiffs, -net uploads it with the .cfg files.
		# Without -bc the checkout's current stays as it is.
		-bc|--boot-config)
			if (($# < 2)) || [[ ! "$2" =~ ^[A-Za-z0-9_-][A-Za-z0-9_.-]*$ ]]; then
				printf -- '%s needs a configuration name (spiffs/config/<NAME>.cfg)\n' "$1" >&2
				exit 2
			fi
			BOOT_CONFIG_NAME="$2"
			shift
			;;
		-DBOOT_CONFIG=* | -DBOOT_CONFIG)
			printf -- '-DBOOT_CONFIG is gone (2026-11-29): use -bc <NAME>\n' >&2
			exit 2
			;;
		-sc) SIDECAR_BOOT=true ;;
		# -net [<host>]: update and boot both apps through the Sidecar's web
		# server, no USB (tools/boot_net.sh). No host (the next argument
		# missing or an option): NET_HOST from tools/config.
		-net)
			if (($# >= 2)) && [[ "$2" != -* ]]; then
				NET_HOST="$2"
				shift
			elif [[ -n "${NET_HOST_DEFAULT}" ]]; then
				NET_HOST="${NET_HOST_DEFAULT}"
			else
				printf -- '-net needs the Sidecar'"'"'s host name or address (or NET_HOST in tools/config)\n' >&2
				exit 2
			fi
			;;
		# The Sidecar built with -DERASE_CORE=1: main's core dumps are erased,
		# not fetched (bringing up a board; a core that can't be fetched).
		--erase-core) ERASE_CORE=true ;;
		# A new board's one-time setup through the Sidecar's console, after
		# -sc's flash (tools/sidecar_bringup.py): main's flash-voltage eFuse
		# (burned only if missing) and main's first serial flash, main off
		# the Atari. --bringup-erase: erase main's flash first (a used
		# module as from the factory, for testing this).
		--bringup) BRINGUP=bringup ;;
		--bringup-erase) BRINGUP=erase ;;
		# The string defines: -DHW_TYPE=TESTPOOL1 gets the C string literal's
		# quotes added, so no '-DHW_TYPE="TESTPOOL1"' or
		# -DHW_TYPE=\"TESTPOOL1\" (both still work). Same for CART_IMAGE.
		-DHW_TYPE=?* | -DCART_IMAGE=?*)
			name="${1%%=*}"
			value="${1#*=}"
			[[ "${value}" == \"*\" ]] || value="\"${value}\""
			IDF_ARGS+=("${name}=${value}")
			;;
		*) IDF_ARGS+=("$1") ;;
	esac
	shift
done

if [[ -n "$RUN_SEC" ]]; then
	IDF_ARGS+=("-DRUN_SEC=${RUN_SEC}")
fi
if [[ -n "${BOOT_CONFIG_NAME:-}" ]]; then
	if [[ ! -f "spiffs/config/${BOOT_CONFIG_NAME}.cfg" ]]; then
		printf -- '-bc: no spiffs/config/%s.cfg\n' "${BOOT_CONFIG_NAME}" >&2
		exit 2
	fi
	# Rewritten only when it changes: main's spiffs image is rebuilt (and
	# flashed) when a file in spiffs/config/ is newer.
	if [[ "$(cat spiffs/config/current 2>/dev/null)" != "${BOOT_CONFIG_NAME}" ]]; then
		printf '%s\n' "${BOOT_CONFIG_NAME}" > spiffs/config/current
	fi
fi
if [[ -f spiffs/config/current ]]; then
	printf 'boot config: %s (spiffs/config/current)\n' "$(cat spiffs/config/current)"
fi
# -sc: main talks to the Sidecar (CMake option SIDECAR, top-level
# CMakeLists.txt). Any other run builds without it (clear_build_defines.sh),
# unless -DSIDECAR=ON or -DSIDECAR_LOOPBACK=ON is given.
if $SIDECAR_BOOT || [[ -n "${NET_HOST}" ]]; then
	IDF_ARGS+=("-DSIDECAR=ON")
fi

# Never boot a bench-only build on a machine whose Atari this script powers
# on (MQTT_HOST and TAS, or HA_ENTITY, set in tools/config). FAKE_CLOCK drives the 6502's
# clock, R/W and A0 from LEDC outputs, and FAKE_SIO's bank ops rewrite the
# address/data pulls and reroute R/W from core 0 (main/fakeSio.cpp): with a
# real Atari on the bus that fights its drivers and wrecks core 1's timing.
# Checks the -D args (as -DNAME=value or -D NAME=value), and for -qq, which
# boots whatever is in flash, the cached build's settings.
bench_only_define() {
	local name="$1" value
	value="${name#*=}"
	name="${name%%=*}"
	[[ "$name" == FAKE_CLOCK || "$name" == FAKE_SIO || "$name" == BOARD_SELFTEST ]] || return 1
	case "${value^^}" in
		""|0|OFF|FALSE|NO|N) return 1 ;;
	esac
	return 0
}
if [[ -n "${MQTT_HOST:-}" && -n "${TAS:-}" ]] || [[ -n "${HA_ENTITY:-}" ]]; then
	bench_only=()
	for ((i = 0; i < ${#IDF_ARGS[@]}; i++)); do
		arg="${IDF_ARGS[i]}"
		if [[ "$arg" == -D ]] && ((i + 1 < ${#IDF_ARGS[@]})); then
			arg="${IDF_ARGS[i + 1]}"
		elif [[ "$arg" == -D?* ]]; then
			arg="${arg#-D}"
		else
			continue
		fi
		if bench_only_define "$arg"; then
			bench_only+=("$arg")
		fi
	done
	if $QUICK_RESET && [[ -f build/CMakeCache.txt ]]; then
		while IFS= read -r line; do
			if bench_only_define "${line%%:*}=${line#*=}"; then
				bench_only+=("${line} (cached build)")
			fi
		done < <(grep -E '^(FAKE_CLOCK|FAKE_SIO|BOARD_SELFTEST):' build/CMakeCache.txt || true)
	fi
	if ((${#bench_only[@]})); then
		printf 'Refusing to boot: %s is a bench-only build (no Atari attached), but this machine powers on an Atari (MQTT_HOST=%s TAS=%s HA_ENTITY=%s in tools/config).\n' \
			"${bench_only[*]}" "${MQTT_HOST:-}" "${TAS:-}" "${HA_ENTITY:-}" >&2
		exit 2
	fi
fi

if $TESTPOOL; then
	# -p is for running test-pool hardware arrays; their numeric directory suffix becomes the TESTPOOL ID.
	HW_TYPE_SUFFIX="${PWD##*.}"
	if [[ ! "${PWD}" == *.* || ! "${HW_TYPE_SUFFIX}" =~ ^[0-9]+$ ]]; then
		printf 'Cannot determine test-pool HW_TYPE from working directory: %s (expected a numeric dot-suffix).\n' "${PWD}" >&2
		exit 2
	fi
	IDF_ARGS+=("-DHW_TYPE=\"TESTPOOL${HW_TYPE_SUFFIX}\"")
fi

# idf.py with its output in this run's .build_log (next to the .output, from
# run_capture.sh's RUN_CAPTURE_PREFIX) instead of the console capture: one
# line in the capture, and on a failure the build log's last 60 lines (the
# compiler error or the post-build check). Without run_capture, as before.
# Also used by boot_sidecar.sh and boot_net.sh (sourced).
idf_build() {
	[[ -n "${RUN_CAPTURE_PREFIX:-}" ]] || { idf.py "$@"; return; }
	local log="$RUN_CAPTURE_PREFIX.build_log" t0=$SECONDS rc=0
	printf '=== %s idf.py %s\n' "$(date +%T)" "$*" >> "$log"
	idf.py "$@" >> "$log" 2>&1 || rc=$?
	if ((rc)); then
		echo "BUILD FAILED (rc $rc): idf.py $*; the last lines of ${log##*/}:"
		tail -n 60 "$log"
	else
		echo "build: idf.py $* ok, $((SECONDS - t0)) s (output in ${log##*/})"
	fi
	return $rc
}

#IDF_ARGS+=("-DPROFILE_MODE=OFF" "-DFAKE_CLOCK=OFF")

if $NOFLASH; then
	./tools/flash_spiffs.sh -u --noflash
	./tools/clear_build_defines.sh build "${IDF_ARGS[@]}"
	idf_build "${IDF_ARGS[@]}" -b 1152000 --ccache app
	exit 0
fi

if $ERASE_CORE; then
	if ! $SIDECAR_BOOT || $QUICK_RESET; then
		printf -- '--erase-core needs -sc, and a Sidecar build (not -qq)\n' >&2
		exit 2
	fi
	export SIDECAR_DEFINES="${SIDECAR_DEFINES:+${SIDECAR_DEFINES} }-DERASE_CORE=1"
fi

if [[ -n "${BRINGUP}" ]] && { ! $SIDECAR_BOOT || $QUICK_RESET || $QUICK; }; then
	printf -- '--bringup needs -sc (not -q or -qq): the Sidecar is flashed first, with main'"'"'s images staged\n' >&2
	exit 2
fi

if [[ -n "${NET_HOST}" ]]; then
	if $SIDECAR_BOOT || $QUICK || $QUICK_RESET || $ERASE_CORE; then
		printf -- '-net takes none of -sc, -q, -qq, --erase-core\n' >&2
		exit 2
	fi
	. ./tools/boot_net.sh   # -net: update and boot both through the Sidecar's web server; exits
fi
if $SIDECAR_BOOT; then
	. ./tools/boot_sidecar.sh   # -sc: flash and boot main through the Sidecar; exits
fi

if [[ -z "${PORT}" ]]; then
	printf 'PORT is unset. Set it in tools/config or export PORT=/dev/ttyACM0 before running this script.\n' >&2
	exit 2
fi
if [[ ! -c "${PORT}" ]]; then
	printf 'PORT is not a character device: %s\n' "${PORT}" >&2
	exit 2
fi

if ! $QUICK_RESET; then
	FLASH_SPIFFS_AFTER=no-reset ./tools/flash_spiffs.sh -u -p "${PORT}"   # the app's flash resets
	# Not rm -rf build: an earlier run's -D settings are cleared instead
	# (cache variables persist), and the build stays incremental.
	./tools/clear_build_defines.sh build "${IDF_ARGS[@]}"
	./tools/updateGitH.sh
fi

./tools/power_off.sh
# One-time eFuses (flash voltage forced to 3.3 V, so GPIO45 = D7 can't pick
# it at reset): burned here if missing, with the Atari off. Never fails.
./tools/efuse_check.sh -p "${PORT}"
# The reset-only mode boots the app already in flash; normal flashing builds
# with idf.py, then writes with esptool (esptool_flash_build: no progress
# meters in the capture).

if $QUICK_RESET; then
	esptool --chip auto --port "${PORT}" run
elif $QUICK; then
	idf_build "${IDF_ARGS[@]}" --ccache app
	esptool_flash_build build flash_app_args "${PORT}"
else
	idf_build "${IDF_ARGS[@]}" --ccache build
	esptool_flash_build build flash_args "${PORT}"
fi
$QUICK_RESET || ./tools/elf_archive.sh   # by SHA, for decoding a core of this build later (crash_bundle.sh)
# Power on the Atari once main's app is up (its "BOOT COMPLETE" line), or
# blindly after 10 s without it (power_on_when_up.sh: a lost console then
# shows as a run with no boot lines). The waiter is killed on any exit, so
# it can't power on an Atari after the run is over.
boot_log="$(mktemp)"
power_pid=""
cleanup_boot() {
	if [[ -n "${power_pid}" ]]; then kill "${power_pid}" 2>/dev/null || true; fi
	rm -f -- "${boot_log}"
}
trap 'cleanup_boot; boot_power_off_at_exit' EXIT
./tools/power_on_when_up.sh -b "${boot_log}" 10 &
power_pid=$!
# The serial loop must exit by itself once cat_until is done: it kills the
# cat (SIGTERM, status 143), or the cat dies of SIGPIPE (141); -e does not
# apply to the left side of the || below. So a cat killed by any signal
# ends the loop; one that ended with an error (the port gone: main
# restarted, e.g. -DRESET_AFTER's reboot, its USB console re-enumerating)
# waits for the port to come back and reads on.
cat_status=0
(while sleep .1; do if [[ -c "${PORT}" ]]; then stty -F "${PORT}" -echo raw 2>/dev/null || continue; cat "${PORT}"; (( $? > 128 )) && exit; fi; done) \
	| tee -a "${boot_log}" \
	| ./tools/cat_until.sh -t "${CAT_TIMEOUT}" -d -20 "^(\[[0-9]{5}\] )?(DONE)|(Rebooting)" "${PORT}" || cat_status=$?
if [[ -n "${power_pid}" ]]; then kill "${power_pid}" 2>/dev/null || true; fi
power_pid=""
boot_power_off_now

# A failure exit (DONE <sec> -<n> ...) panics main after its report, for a
# core dump (main.cpp, EXIT_COREDUMP): read on to the panic's "Rebooting"
# (writing a full core takes a while), so crash_bundle.sh sees the Backtrace.
run_out="${RUN_CAPTURE_PREFIX:-}.output"
# Not after cat_until's own DONE (-20, the console quiet): no panic follows.
if [[ -n "${RUN_CAPTURE_PREFIX:-}" && -f "${run_out}" ]] && ((cat_status != 124)) \
	&& grep -aqE '^(\[[0-9]{5}\] )?DONE [0-9.]+ +-[0-9]' "${run_out}" \
	&& ! grep -aq 'EXIT_COREDUMP: off' "${run_out}"; then   # -DEXIT_COREDUMP=0: no panic to wait for
	(while sleep .1; do if [[ -c "${PORT}" ]]; then stty -F "${PORT}" -echo raw || exit; cat "${PORT}" || exit; fi; done) \
		| timeout 300 ./tools/cat_until.sh -t 180 "Rebooting" "${PORT}" || true
fi

# A crash in the console output: pull and decode the core dump and bundle
# the run's stash files with it (<prefix>.crash.tgz).
./tools/crash_bundle.sh "${PORT}" "${RUN_CAPTURE_PREFIX:-}" || true
exit "${cat_status}"
