# Sourced by tools/boot.sh for -sc: build main, and update and boot it
# through the Sidecar instead of over main's own USB port.
#
#   1. Build main (idf.py build, the same -D args; nothing flashed on PORT).
#   2. Build the Sidecar app and flash it on SIDECAR_PORT (tools/config).
#   3. Stage main's images in the Sidecar's spiffs (sidecar/flash_spiffs.sh,
#      MAIN_BUILD=./build) and flash that, last, so the Sidecar boots with
#      both. Staging a new app.bin.gz is the deliberate act that updates main.
#   4. The Sidecar's start reboots main (it holds main's EN from its start
#      and releases it once ready): main sends its boot report (BootStatus). The Sidecar compares main's app
#      (the ELF SHA-256 token, appVersion) with the staged app.bin.gz's; if they
#      differ it has main install the staged app by OTA over the link
#      (FetchFirmware), and main restarts into it and reports again. Never the
#      serial flasher: that's a manual step, for new boards, with the Atari
#      disconnected (the console's "flash"). Same source, same image (no
#      build time in the app description), so an unchanged main is left
#      alone; -DBOOT_TOKEN=<n> forces a new image.
#   5. With power control (MQTT_HOST/TAS or HA_ENTITY), the Atari is off until the
#      Sidecar says main runs the staged app ("current"), then on, as boot.sh
#      does after a flash.
# -qq: none of 1-3 (nothing built or flashed): the Sidecar is reset over its
# USB, then 4-6 as usual (main reset through it, its output captured).
#   6. cat_until on the Sidecar's console: main's LOG() output reaches it
#      over the link (SerialOut), so main is built with -DSIDECAR=ON
#      (boot.sh adds it) and without SIDECAR_LOOPBACK (refused): otherwise
#      main's DONE would never show up there.
#
# SIDECAR_DEFINES (env): -D args for the Sidecar app's build, from its
# CMake list (sidecar/main/CMakeLists.txt: SLOT_TUNE, SLOT_FAST_US,
# SLOT_TRACE, I2SLINK_STATS_LOG: boot.sh's own -DI2SLINK_STATS_LOG=1 is
# passed on too); one not given is
# cleared from its cache, so none carries over to the next run.
#
# Exit status: 6 after a crash (main's, fetched by the Sidecar, or the
# Sidecar's own: tools/crash_bundle.sh --sidecar bundles it), 3 if main
# never ran the staged app ("current" never seen, or MAIN_UPDATE_FAILED), 4
# if no DONE, 5 if the app main ran isn't this build's (by token), 7 if
# main went silent on the link (the Sidecar's MAIN_LINK_SILENT: no command
# for the boot profile's ioTimeoutSec, and no core dump after a reset), 8
# if main never sent a boot report (no "Sidecar: main booted:" within
# MAIN_BOOT_TIMEOUT s, default 120: the Sidecar's EN reset didn't reach
# main, or main is stuck before its link), else cat_until's.
#
# --bringup / --bringup-erase (BRINGUP, from boot.sh): a new board's
# one-time setup before 4: tools/sidecar_bringup.py is the console's reader
# while it sends [flash erase yes,] flash efuse [, flash efuse yes if not
# yet burned], flash main yes (main off the Atari); it then execs cat, and
# the run goes on as any -sc (main boots the staged app). Exit 9 if a step
# failed (BRINGUP_FAILED).
#
# Not done in this mode: flashing main's own SPIFFS image (built only), its
# bootloader and partition table (OTA installs the app only), and the eFuse check.
#
# Expects from boot.sh: IDF_ARGS, QUICK, QUICK_RESET, RUN_SEC, CAT_TIMEOUT.

# Ubuntu's Rust tee (uutils 0.12) panics now and then on a busy machine
# (tee.rs:188), which ends the capture and the run with it: GNU's, if there.
if command -v gnutee > /dev/null; then tee() { gnutee "$@"; }; fi
if [[ -z "${SIDECAR_PORT:-}" ]]; then
	printf -- '-sc: SIDECAR_PORT is unset. Set it in tools/config.\n' >&2
	exit 2
fi
if [[ ! -c "${SIDECAR_PORT}" ]]; then
	printf -- '-sc: SIDECAR_PORT is not a character device: %s\n' "${SIDECAR_PORT}" >&2
	exit 2
fi

./tools/power_off.sh

# Reset the Sidecar into its app: esptool's watchdog reset, not its hard
# reset. On the DevKitC carrier's N16R8 (2026-11-21; the jumper-wired pair
# too, 2026-11-20) a USB-JTAG hard reset after esptool has been talking to the
# chip comes back up in the ROM loader every time, and the run times out with
# a silent console; the watchdog reset boots the app.
sidecar_reset() {
	esptool --chip esp32s3 -p "${SIDECAR_PORT}" --before default-reset --after watchdog-reset read-mac > /dev/null
	# The reset re-enumerates its USB device: wait for the port to come back.
	sleep 0.5
	for _ in $(seq 1 100); do [[ -c "${SIDECAR_PORT}" ]] && break; sleep 0.1; done
	# Raw, no echo, at once: with the tty's default echo on, the Sidecar's
	# boot log comes back into its console input until the capture loop
	# below sets this.
	stty -F "${SIDECAR_PORT}" -echo raw
}

if $QUICK_RESET; then
	# -qq: nothing built or flashed. Reset the Sidecar (its USB-JTAG reset:
	# esptool's run), which then reboots main as it starts: both boards boot
	# afresh, so the link starts from new initial conditions (soaks).
	if [[ ! -f build/atari8EspBusBang.bin ]]; then
		printf -- '-sc -qq: no main build to compare against (build/atari8EspBusBang.bin); run -sc first.\n' >&2
		exit 2
	fi
	sidecar_reset
else
./tools/updateGitH.sh

# 1. main. Not rm -rf build: an earlier run's -D settings are cleared
# instead (cache variables persist), and the build stays incremental.
./tools/clear_build_defines.sh build "${IDF_ARGS[@]}"
idf_build "${IDF_ARGS[@]}" --ccache build
# main's own spiffs image (spiffs/spiffs.bin: the carts, disks and config
# main reads), rebuilt when its sources changed, as plain boot.sh does; this
# mode doesn't flash it (main_xfer.py, or a plain boot.sh over USB).
./tools/flash_spiffs.sh -u --noflash
./tools/elf_archive.sh   # by SHA, for decoding a core of this build later (crash_bundle.sh)
# boot.sh passed -DSIDECAR=ON; SIDECAR_LOOPBACK on top would keep LOG()
# off the link.
if grep -qE '^SIDECAR_LOOPBACK:[A-Z]+=(ON|1|TRUE|YES)$' build/CMakeCache.txt; then
	printf -- '-sc: this main build has SIDECAR_LOOPBACK: its output, DONE included, would never reach the Sidecar'"'"'s console.\n' >&2
	exit 2
fi

# 2. The Sidecar app (its own build dir and sdkconfig; main's -D args don't
# apply; SIDECAR_DEFINES does). Which configuration boots is no build's
# business: config/current in the spiffs staged below (boot.sh -bc).
read -r -a SIDECAR_ARGS <<< "${SIDECAR_DEFINES:-}"
# -DI2SLINK_STATS_LOG=<n> (the Sidecar's 20 s link stats), -DI2SLINK_FRAMES_PER_SECOND=<n>
# and the RX edges -D{I2SLINK,MAIN,SIDECAR}_RX_BCLK_INVERT=<0/1> among boot.sh's own -D args:
# passed on to the Sidecar's build as well.
for arg in "${IDF_ARGS[@]}"; do
	[[ "${arg}" == -DI2SLINK_STATS_LOG=* || "${arg}" == -DI2SLINK_FRAMES_PER_SECOND=* || "${arg}" == -DI2SLINK_SLAVE_CLOCK_FPS=* ||
	   "${arg}" == -DI2SLINK_RX_BCLK_INVERT=* || "${arg}" == -D*_RX_BCLK_INVERT=* ||
	   "${arg}" == -DHW_TYPE=* || "${arg}" == -DBOARD_VERSION=* || "${arg}" == -DLINK_FAST=* ]] && SIDECAR_ARGS+=("${arg}")   # HW_TYPE: the slot (-p), for the mDNS name; BOARD_VERSION: the link's defaults
done
if [[ -f sidecar/build/CMakeCache.txt ]]; then
	for knob in SLOT_TUNE SLOT_FAST_US SLOT_TRACE ERASE_CORE I2SLINK_STATS_LOG I2SLINK_FRAMES_PER_SECOND I2SLINK_SLAVE_CLOCK_FPS I2SLINK_RX_BCLK_INVERT MAIN_RX_BCLK_INVERT SIDECAR_RX_BCLK_INVERT BOOT_TOKEN TEST_UNHEALTHY HW_TYPE BOARD_VERSION LINK_FAST SAMPLER_HIST; do
		# Only a knob in the cache: an unconditional -U reconfigured every run.
		# BOOT_TOKEN among boot.sh's own -D args is main's: the Sidecar's comes from SIDECAR_DEFINES only.
		given=" ${SIDECAR_DEFINES:-} ${IDF_ARGS[*]} "
		[[ "${knob}" == BOOT_TOKEN ]] && given=" ${SIDECAR_DEFINES:-} "
		if [[ "${given}" != *" -D${knob}="* ]] && grep -q "^${knob}:" sidecar/build/CMakeCache.txt; then
			cmake -U "${knob}" sidecar/build > /dev/null 2>&1
		fi
	done
fi
idf_build -C sidecar "${SIDECAR_ARGS[@]}" --ccache build
./tools/elf_archive.sh sidecar/build/sidecar.elf   # for a Sidecar core from this build, later (crash_bundle.sh)
esptool_flash_build sidecar/build flash_args "${SIDECAR_PORT}"

# 3. Its spiffs, with main's images staged in main/.
MAIN_BUILD=./build ./sidecar/flash_spiffs.sh -p "${SIDECAR_PORT}"
sidecar_reset   # flash_spiffs's hard reset can leave it in the ROM loader
fi

# This build's app token: what main reports as appVersion once it runs it
# (the first 4 bytes of the ELF SHA-256 in the app description, offset
# 0xb0 in the image; little endian, as the Sidecar prints it).
want_app="$(od -An -tx4 -j 176 -N4 build/atari8EspBusBang.bin | tr -d ' ')"

# 4-6. The Sidecar's console: reset main once it's up, power on once main
# runs the staged app and is up (its "BOOT COMPLETE" after "is the staged app:
# current": a boot that ends in an OTA doesn't count), stop at main's DONE
# (or a failure).
sc_log="$(mktemp)"
helper_pid=""
power_pid=""
cleanup_sidecar_boot() {
	# "|| true": boot.sh runs with -e, and a failed kill (the helper long
	# gone) would make the exit trap replace the script's status with 1.
	if [[ -n "${helper_pid}" ]]; then kill "${helper_pid}" 2>/dev/null || true; fi
	if [[ -n "${power_pid}" ]]; then kill "${power_pid}" 2>/dev/null || true; fi
	if [[ -n "${watch_pid:-}" ]]; then kill "${watch_pid}" 2>/dev/null || true; fi
	rm -f -- "${sc_log}"
}
trap 'cleanup_sidecar_boot; boot_power_off_at_exit' EXIT   # boot.sh's: the Atari off

# main boots with the Sidecar: its app holds main's EN low from its start
# and releases it once ready ("Sidecar: ready; main released from reset"),
# so the Sidecar's reset above (a flash, or -qq's) reboots main in sequence.
printf 'boot.sh -sc: main boots with the Sidecar (app %s staged)\n' "${want_app}"
# The power-on waiter: main's BOOT COMPLETE, or the Sidecar's
# BOOT_EXPECTED_COMPLETE (5 s after a normal boot report), after the boot
# report that finds the staged app current: never during an OTA or a core
# fetch, never blind; 2 minutes at most from now; killed on any exit.
# -qq after a boot.sh -net update can find nothing staged in spiffs (the
# update removes an older image there): main's app is then what it runs.
main_app_ere='main app [0-9a-f]+( is the staged app: current|; no app staged)'
./tools/power_on_when_up.sh "${sc_log}" 120 "${main_app_ere}" &
power_pid=$!

# cat_until's idle timeout (CAT_TIMEOUT, 180 s) ends a run whose console
# goes quiet; -t's run time (plus 600 s) bounds the whole wait.
# After main's DONE, read on (-a/-w: the same reader, so nothing printed
# meanwhile is lost) to the Sidecar sampler's last report: main stops the
# sampler just before its exit report (SampleControl), and the Sidecar
# prints that period's histograms, ending "SAMPLER_PERIOD_END ... stop". At
# most 10 s (a paused or quiet sampler prints none); not at all if it came
# before DONE.
overall=()
if [[ -n "$RUN_SEC" ]]; then
	overall=(timeout $((RUN_SEC + 600)))   # a full core dump fetch can take minutes
fi
# The Sidecar's per-second lines keep cat_until's idle timeout from
# firing when main never boots at all, so its boot report has its own
# deadline (-r/-R): without it a run waited out RUN_SEC (hours).
main_boot_timeout="${MAIN_BOOT_TIMEOUT:-120}"
bringup_cmd=()
if [[ -n "${BRINGUP:-}" ]]; then
	# The bring-up's serial flashes come before main's first boot report.
	main_boot_timeout="${MAIN_BOOT_TIMEOUT:-900}"
	bringup_cmd=(./tools/sidecar_bringup.py)
	[[ "${BRINGUP}" == erase ]] && bringup_cmd+=(--erase)
	bringup_cmd+=("${SIDECAR_PORT}")
fi
# A second idle check, on the log's growth instead of bash's read timer
# (2026-12-15): on .6 the Sidecar's console went silent for 5.5 hours and
# cat_until's 180 s idle timeout never fired (cause unknown); the run
# ended only at the overall limit, with no DONE. Silent CAT_TIMEOUT + 60 s:
# a DONE -20 and the reader stopped (the port's cat killed: EOF ends the
# pipeline).
capture_watch() {
	local last=-1 still=0 size
	while sleep 10; do
		size="$(stat -c %s "${sc_log}" 2>/dev/null)" || return 0
		if [[ "${size}" != "${last}" ]]; then
			last="${size}"
			still=0
			continue
		fi
		still=$((still + 10))
		if ((still >= CAT_TIMEOUT + 60)); then
			printf 'DONE %-10s -20 Capture timeout: the Sidecar'"'"'s console silent for %d s (the log watcher: the reader never timed out)\n' \
				"$((SECONDS - capture_start))" "${still}"
			pkill -f "^cat ${SIDECAR_PORT}\$" 2>/dev/null || true
			return 0
		fi
	done
}
capture_start=${SECONDS}
capture_watch &
watch_pid=$!
cat_status=0
( if ((${#bringup_cmd[@]})); then timeout 10 stty -F "${SIDECAR_PORT}" -echo raw && "${bringup_cmd[@]}" || exit; fi
while sleep .1; do if [[ -c "${SIDECAR_PORT}" ]]; then timeout 10 stty -F "${SIDECAR_PORT}" -echo raw || exit; cat "${SIDECAR_PORT}" || exit; fi; done) \
	| tee -a "${sc_log}" \
	| "${overall[@]}" ./tools/cat_until.sh -t "${CAT_TIMEOUT}" -d -20 \
		-a '^SAMPLER_PERIOD_END .* stop' -w 10 \
		-r '^Sidecar: main booted: ' -R "${main_boot_timeout}" \
		"^(\[[0-9]{5}\] )?(DONE)|(Rebooting)|MAIN_UPDATE_FAILED|^BRINGUP_FAILED" \
		"${SIDECAR_PORT}" || cat_status=$?
kill "${watch_pid}" 2>/dev/null || true
watch_pid=""
# The overall limit (timeout's 124, as cat_until's idle timeout, which
# prints its own DONE): a DONE line here, so the run counts as a failure.
if ((cat_status == 124 && ${#overall[@]} && SECONDS - capture_start >= RUN_SEC + 600 - 5)); then
	printf 'DONE %-10s -20 Capture timeout: the run'"'"'s overall limit (%d s) without a DONE\n' \
		"$((SECONDS - capture_start))" "$((RUN_SEC + 600))"
fi
# The Sidecar's own crash (its panic's Backtrace:, then Rebooting, which ends
# the reader: no DONE from anyone): a DONE line here, so the run counts as a
# failure in the tallies. Its core is in its coredump partition (bundled below).
if grep -aqE '^Backtrace:' "${sc_log}"; then
	why="$(grep -aE -m1 '^(Guru Meditation Error|abort\(\) was called|Sidecar service loop watchdog)' "${sc_log}" | tr -d '\r' | cut -c1-120)"
	printf 'DONE %-10s -18 Sidecar crashed: %s\n' "$((SECONDS - capture_start))" "${why:-a panic (Backtrace: on its console)}"
fi
# main's run is over: the Atari off now, not after the core fetch (boot.sh).
if [[ -n "${power_pid}" ]]; then kill "${power_pid}" 2>/dev/null || true; fi
power_pid=""
boot_power_off_now

if grep -aq '^BRINGUP_FAILED' "${sc_log}"; then
	printf -- '-sc --bringup: %s\n' "$(grep -a '^BRINGUP_FAILED' "${sc_log}" | head -1)" >&2
	exit 9
fi
if ((cat_status == 125)); then
	printf -- '-sc: MAIN_NO_BOOT_REPORT: main sent no boot report in %d s after the Sidecar'"'"'s reset (its EN reset not reaching main?)\n' "${main_boot_timeout}" >&2
	exit 8
fi

# A failure exit (main's DONE <sec> -<n> ...) panics main after its report,
# for a core dump (main.cpp, EXIT_COREDUMP); main reboots, and the Sidecar
# fetches the core at its boot report: read on to its "DONE <sec> -11
# Sidecar: main crashed", so the crash check below bundles it. (The
# Sidecar's own DONE lines say "Sidecar:"; main's never do.)
if grep -aE '^(\[[0-9]{5}\] )?DONE [0-9.]+ +-[0-9]' "${sc_log}" | grep -aqv ' Sidecar: ' \
	&& ! grep -aq 'EXIT_COREDUMP: off' "${sc_log}"; then   # -DEXIT_COREDUMP=0: no core to fetch
	(while sleep .1; do if [[ -c "${SIDECAR_PORT}" ]]; then timeout 10 stty -F "${SIDECAR_PORT}" -echo raw || exit; cat "${SIDECAR_PORT}" || exit; fi; done) \
		| tee -a "${sc_log}" \
		| timeout 900 ./tools/cat_until.sh -t 600 "^DONE [0-9.]+ +-?[0-9]+ Sidecar:|COREFILE_FETCH_FAILED|COREFILE_CORRUPT|Backtrace:|ERASE_CORE: erased" \
			"${SIDECAR_PORT}" || true
fi

# A crash: main's (the Sidecar fetched its core into its spiffs:
# COREFILE_AVAILABLE, then its DONE) or the Sidecar's own (Backtrace:).
# Bundle it as boot.sh does for main on its own console, then fail.
if grep -aqE '^(COREFILE_AVAILABLE|COREFILE_FETCH_FAILED|COREFILE_CORRUPT|Backtrace:)' "${sc_log}"; then
	./tools/crash_bundle.sh --sidecar "${SIDECAR_PORT}" "${RUN_CAPTURE_PREFIX:-}" || true
	printf -- '-sc: a crash (see above)\n' >&2
	exit 6
fi
# Another failure (main silent: -12, -13...) with the disks written out by the
# Sidecar (DISK_SNAPSHOT): pull them out of its spiffs the same way.
if grep -aqE '^DISK_SNAPSHOT D[0-9] /' "${sc_log}"; then
	./tools/crash_bundle.sh --sidecar "${SIDECAR_PORT}" "${RUN_CAPTURE_PREFIX:-}" || true
fi
if ! grep -aqE "${main_app_ere}" "${sc_log}"; then
	printf -- '-sc: main never ran the staged app (see the Sidecar'"'"'s "main app" lines above)\n' >&2
	exit 3
fi
got_app="$(grep -aoE "${main_app_ere}" "${sc_log}" | tail -1 | sed -E 's/main app ([0-9a-f]+).*/\1/')"
if [[ "${got_app}" != "${want_app}" ]]; then
	printf -- '-sc: main ran app %s, but this build is %s\n' "${got_app}" "${want_app}" >&2
	exit 5
fi
updated="$(grep -ac 'updating main by OTA' "${sc_log}" || true)"
printf 'boot.sh -sc: main runs this build (app %s; %s)\n' "${want_app}" \
	"$( ((updated)) && echo "installed by OTA" || echo "already current, not reflashed")"
if ! grep -aqE '^(\[[0-9]{5}\] )?DONE' "${sc_log}"; then
	printf -- '-sc: no DONE on the Sidecar'"'"'s console (cat_until status %d)\n' "${cat_status}" >&2
	exit "$(( cat_status ? cat_status : 4 ))"
fi
if grep -aqE '^DONE [0-9.]+ +-[0-9]+ Sidecar: main silent' "${sc_log}"; then
	printf -- '-sc: main went silent on the link (MAIN_LINK_SILENT above): hung, or lost the link\n' >&2
	exit 7
fi
exit 0
