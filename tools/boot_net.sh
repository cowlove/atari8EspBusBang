# Sourced by tools/boot.sh for -net <host>: build main and the Sidecar app,
# and update and boot both through the Sidecar's web server, with no USB:
# for a test machine whose boards are only on the network.
#
#   1. Build main (the same -D args as boot.sh's) and the Sidecar app (its
#      SIDECAR_DEFINES), as -sc does.
#   2. Upload both images, gzipped, to the Sidecar (curl POST /files/put
#      into NET_UPDATE_DIR, default /sd/update with an SD card, else
#      /spiffs/update: main.bin.gz,
#      sidecar.bin.gz), each checked by the SHA-256 the Sidecar replies;
#      and the repo's boot configurations (spiffs/config/*.cfg) into its
#      /spiffs/config, each one that differs (a file of the same name is
#      replaced; other files stay), and this checkout's
#      spiffs/config/current if it has one (boot.sh -bc); then "config
#      reselect", so main boots the new ones.
#   3. Its console's "update" (POST /console/cmd): main by OTA, then the
#      Sidecar itself, which restarts and resets main; or, both already
#      current, a plain "reset" of main.
#   4. Follow the Sidecar's console (GET /console/out), main's output
#      included, to main's DONE (as -sc reads it over USB), through the
#      Sidecar's restart; power the Atari on at main's BOOT COMPLETE or the
#      Sidecar's BOOT_EXPECTED_COMPLETE (never during an update).
#
# Exit status: 3 if the update failed (UPDATE_FAILED, MAIN_UPDATE_FAILED) or
# main never ran this build's app, 4 if no DONE (the Sidecar unreachable,
# or the run's time out), 5 if main runs another app, 6 after main crashed
# (its core is left in the Sidecar's spiffs, and fetched over the web into
# the capture as <prefix>.core.gz), 7 if main went silent on the link, 8
# if main sent no boot report within MAIN_BOOT_TIMEOUT s (default 120) of
# the update, the reset or the Sidecar's restart (its EN reset not
# reaching main, or main stuck before its link), 10 if the Sidecar itself
# crashed (below), 2 on bad use; else 0.
#
# The Sidecar's own crash: its panic's Backtrace never reaches a network
# console, so the Sidecar says at every start why it started
# (sidecar/main/resetInfo.h: "SIDECAR_RESET reason=PANIC crash=1 core=..."),
# and GET /debug/reset says it again. A crash (crash=1, not yet acked) seen
# at this run's start (a crash since the last run) or in its console (a
# restart in the middle of it) ends the run: the Sidecar's core (GET
# /debug/coredump, unless none or stale) as <prefix>.sidecar.core.bin, the
# console it had before the crash (GET /console/prev) as
# <prefix>.sidecar.prev.log, "DONE <sec> -19 Sidecar crashed: <why>",
# crash_bundle.sh --net, exit 10. Then POST /debug/reset/ack: the crash is
# reported once (erase=1, the core erased, only when it was fetched whole:
# else it stays, and reads as stale from the Sidecar's next start on). The
# boot id is also kept in stash/sidecar_crash.reported: a failed ack doesn't
# report it again either.
#
# Expects from boot.sh: NET_HOST, IDF_ARGS, RUN_SEC, CAT_TIMEOUT.
# Not done here: main's own SPIFFS, bootloader and partition table, the
# Sidecar's bootloader and partition table and spiffs (OTA installs apps
# only: those need one USB flash, boot.sh -sc), and the eFuse check.

NET_URL="http://${NET_HOST}"

net_up=false
for _ in 1 2 3 4 5 6; do   # a minute: the Sidecar may be (re)starting, the network slow
	curl -sf -m 10 -o /dev/null "${NET_URL}/files/status" && { net_up=true; break; }
	sleep 2
done
if ! ${net_up}; then
	printf -- '-net: the Sidecar at %s does not answer (GET /files/status)\n' "${NET_URL}" >&2
	exit 4
fi
# The Sidecar's own crash: collect what there is, report it once, exit 10.
#   $1: when it was seen ("before this run", "during this run")
sidecar_crash_reported_file=stash/sidecar_crash.reported
sidecar_boot_id() {
	curl -sS -f -m 10 -D - -o /dev/null "${NET_URL}/console/out?since=0" 2>/dev/null | tr -d '\r' | sed -n 's/^X-Console-Boot: *//Ip'
}
sidecar_crash_collect() {
	local when="$1" line prefix="${RUN_CAPTURE_PREFIX:-}" core_ok=false why boot attempt
	line="$(curl -sS -f -m 10 "${NET_URL}/debug/reset" 2>/dev/null | tr -d '\r' | head -1)"
	[[ -n "${line}" ]] || line="$(grep -a '^SIDECAR_RESET ' "${net_log:-/dev/null}" 2>/dev/null | tail -1 | tr -d '\r')"
	boot="$(sidecar_boot_id)"
	printf -- '-net: the Sidecar crashed (%s): %s\n' "${when}" "${line}"
	[[ -n "${prefix}" ]] || prefix="stash/$(date +%Y%m%d.%H%M%S).sidecar_crash"
	mkdir -p "$(dirname "${prefix}")"
	# The console up to the crash (kept across the reset in the Sidecar's DRAM).
	if curl -sS -f -m 60 -o "${prefix}.sidecar.prev.log" "${NET_URL}/console/prev" 2>/dev/null; then
		printf -- '-net: the Sidecar'"'"'s console before the crash: %s (%d bytes); its last lines:\n' \
			"${prefix}.sidecar.prev.log" "$(wc -c < "${prefix}.sidecar.prev.log")"
		tail -n 40 "${prefix}.sidecar.prev.log" | sed 's/^/SIDECAR_PREV| /'
	else
		rm -f -- "${prefix}.sidecar.prev.log"
		printf -- '-net: no console kept from before the crash\n'
	fi
	# The core: only a fresh one (not none, bad or stale); a fetch is the
	# whole partition, checked by its app SHA note (a core's, not garbage).
	if [[ "${line}" =~ \ core=[0-9]+( |$) ]]; then
		for attempt in 1 2 3; do
			if curl -sS -f -m 120 -o "${prefix}.sidecar.core.bin" "${NET_URL}/debug/coredump" 2>/dev/null &&
				python3 -I ./tools/core_app_sha.py "${prefix}.sidecar.core.bin" > /dev/null; then
				core_ok=true
				break
			fi
			printf -- '-net: fetching the Sidecar'"'"'s core failed (attempt %d)\n' "${attempt}" >&2
			sleep 2
		done
		${core_ok} || { rm -f -- "${prefix}.sidecar.core.bin"; printf -- 'SIDECAR_CORE_FETCH_FAILED\n'; }
	else
		printf -- '-net: no fresh core to fetch (%s)\n' "$(grep -oE ' core=[^ ]+' <<< "${line}" | cut -c2-)"
	fi
	# Reported: acked on the Sidecar, and its boot id kept here.
	[[ -n "${boot}" ]] && printf '%s\n' "${boot}" > "${sidecar_crash_reported_file}"
	if ! curl -sS -f -m 30 -o /dev/null -X POST "${NET_URL}/debug/reset/ack?erase=$(${core_ok} && echo 1 || echo 0)" 2>/dev/null; then
		printf -- '-net: the crash'"'"'s ack failed (reported once all the same: boot id %s)\n' "${boot:-unknown}" >&2
	fi
	why="$(sed -nE 's/.* panic="([^"]*)".*/\1/p' <<< "${line}" | cut -c1-120)"
	[[ -n "${why}" ]] || why="$(sed -nE 's/.*reason=([^ ]+).*/reset reason \1/p' <<< "${line}")"
	printf 'DONE %-10s -19 Sidecar crashed (%s): %s\n' "${SECONDS}" "${when}" "${why:-unknown}"
	./tools/crash_bundle.sh --net "${prefix}" || true
	exit 10
}
# A crash not yet reported: crash=1 and acked=0, and not this boot id (a
# failed ack). An older Sidecar app (no /debug/reset) says nothing.
sidecar_crash_pending() {
	local line boot
	line="$(curl -sS -f -m 10 "${NET_URL}/debug/reset" 2>/dev/null | tr -d '\r' | head -1)"
	[[ "${line}" == SIDECAR_RESET\ * && "${line}" == *" crash=1 "* && "${line}" == *" acked=0"* ]] || return 1
	boot="$(sidecar_boot_id)"
	[[ -n "${boot}" && -f "${sidecar_crash_reported_file}" && "$(cat "${sidecar_crash_reported_file}")" == "${boot}" ]] && return 1
	return 0
}
if sidecar_crash_pending; then
	./tools/power_off.sh
	sidecar_crash_collect "before this run"
fi

# Where the images go: its SD card when it has one (/sd/update: spares the
# spiffs ~1.2 MB of writes a run, whose garbage collection slowed runs down
# soak after soak), else its spiffs (a bench pair may have no card).
# NET_UPDATE_DIR (env) overrides.
if [[ -z "${NET_UPDATE_DIR:-}" ]]; then
	# A card, and /sd/update writable: a probe file (a Sidecar build from
	# before 2026-11-25 can't make the directory; it then gets spiffs, once).
	if curl -sf -m 10 -o /dev/null "${NET_URL}/files/ls?p=/sd" &&
		printf probe | curl -sf -m 20 -o /dev/null --data-binary @- "${NET_URL}/files/put?p=/sd/update/.probe"; then
		curl -sf -m 10 -o /dev/null -X POST "${NET_URL}/files/rm?p=/sd/update/.probe" || true
		NET_UPDATE_DIR=/sd/update
	else
		NET_UPDATE_DIR=/spiffs/update
	fi
fi
printf -- '-net: images to %s on the Sidecar\n' "${NET_UPDATE_DIR}"

./tools/power_off.sh
./tools/updateGitH.sh

# 1. Both apps, as boot_sidecar.sh builds them.
./tools/clear_build_defines.sh build "${IDF_ARGS[@]}"
idf_build "${IDF_ARGS[@]}" --ccache build
# main's own spiffs image (spiffs/spiffs.bin: the carts, disks and config
# main reads), rebuilt when its sources changed, as plain boot.sh does; this
# mode doesn't flash it (main_xfer.py, or a plain boot.sh over USB).
./tools/flash_spiffs.sh -u --noflash
./tools/elf_archive.sh   # by SHA, for decoding a core of this build later
if grep -qE '^SIDECAR_LOOPBACK:[A-Z]+=(ON|1|TRUE|YES)$' build/CMakeCache.txt; then
	printf -- '-net: this main build has SIDECAR_LOOPBACK: its output would never reach the Sidecar.\n' >&2
	exit 2
fi
read -r -a SIDECAR_ARGS <<< "${SIDECAR_DEFINES:-}"
for arg in "${IDF_ARGS[@]}"; do
	[[ "${arg}" == -DI2SLINK_STATS_LOG=* || "${arg}" == -DI2SLINK_FRAMES_PER_SECOND=* || "${arg}" == -DI2SLINK_SLAVE_CLOCK_FPS=* ||
	   "${arg}" == -DI2SLINK_RX_BCLK_INVERT=* || "${arg}" == -D*_RX_BCLK_INVERT=* ||
	   "${arg}" == -DHW_TYPE=* || "${arg}" == -DBOARD_VERSION=* || "${arg}" == -DLINK_FAST=* ]] && SIDECAR_ARGS+=("${arg}")   # HW_TYPE: the slot (-p), for the mDNS name; BOARD_VERSION: the link's defaults
done
if [[ -f sidecar/build/CMakeCache.txt ]]; then
	for knob in SLOT_TUNE SLOT_FAST_US SLOT_TRACE ERASE_CORE I2SLINK_STATS_LOG I2SLINK_FRAMES_PER_SECOND I2SLINK_SLAVE_CLOCK_FPS I2SLINK_RX_BCLK_INVERT MAIN_RX_BCLK_INVERT SIDECAR_RX_BCLK_INVERT BOOT_TOKEN TEST_UNHEALTHY HW_TYPE BOARD_VERSION LINK_FAST SAMPLER_HIST; do
		# BOOT_TOKEN among boot.sh's own -D args is main's: the Sidecar's comes from SIDECAR_DEFINES only.
		given=" ${SIDECAR_DEFINES:-} ${IDF_ARGS[*]} "
		[[ "${knob}" == BOOT_TOKEN ]] && given=" ${SIDECAR_DEFINES:-} "
		if [[ "${given}" != *" -D${knob}="* ]] && grep -q "^${knob}:" sidecar/build/CMakeCache.txt; then
			cmake -U "${knob}" sidecar/build > /dev/null 2>&1
		fi
	done
fi
idf_build -C sidecar "${SIDECAR_ARGS[@]}" --ccache build
./tools/elf_archive.sh sidecar/build/sidecar.elf   # for a Sidecar core from this build, later

# This build's app tokens (the first 4 bytes of the ELF SHA-256 in the app
# description, offset 0xb0 of the image; little endian, as printed).
want_app="$(od -An -tx4 -j 176 -N4 build/atari8EspBusBang.bin | tr -d ' ')"
want_sidecar="$(od -An -tx4 -j 176 -N4 sidecar/build/sidecar.bin | tr -d ' ')"

# 2. Upload, checked by the Sidecar's SHA-256 of what it received.
net_tmp="$(mktemp -d)"
net_log="${net_tmp}/console.log"
power_pid=""
cleanup_net_boot() {
	if [[ -n "${power_pid}" ]]; then kill "${power_pid}" 2>/dev/null || true; fi
	rm -rf -- "${net_tmp}"
}
trap 'cleanup_net_boot; boot_power_off_at_exit' EXIT   # boot.sh's: the Atari off
gzip -n -c build/atari8EspBusBang.bin > "${net_tmp}/main.bin.gz"
gzip -n -c sidecar/build/sidecar.bin > "${net_tmp}/sidecar.bin.gz"
for f in main.bin.gz sidecar.bin.gz; do
	want_sha="$(sha256sum "${net_tmp}/${f}" | cut -c1-64)"
	# The old image first: the upload then needn't fit beside it (.part, then
	# renamed), and spiffs reclaims its pages sooner (a garbage collection in
	# the middle of an upload can stall it past the server's receive
	# timeouts). One retry: a 500 once in a 12-run soak (2026-11-25).
	uploaded=false
	for attempt in 1 2; do
		curl -sS -m 30 -o /dev/null -X POST "${NET_URL}/files/rm?p=${NET_UPDATE_DIR}/${f}" 2>/dev/null || true
		if reply="$(curl -sS --fail-with-body -m 300 --data-binary "@${net_tmp}/${f}" "${NET_URL}/files/put?p=${NET_UPDATE_DIR}/${f}" 2>&1)"; then
			uploaded=true
			break
		fi
		printf -- '-net: upload of %s failed (attempt %d): %s\n' "${f}" "${attempt}" "${reply}" >&2
	done
	${uploaded} || exit 4
	if [[ "${reply}" != *"\"sha256\":\"${want_sha}\""* ]]; then
		printf -- '-net: %s arrived damaged: sent sha256 %s, the Sidecar has %s\n' "${f}" "${want_sha}" "${reply}" >&2
		exit 4
	fi
	printf -- '-net: uploaded %s to %s (%s)\n' "${f}" "${NET_UPDATE_DIR}" "${reply}"
done

# The console from now on: everything after this offset.
since="$(curl -sS -f -m 10 -D - -o /dev/null "${NET_URL}/console/out" | tr -d '\r' | sed -n 's/^X-Console-Next: *//Ip')"
since="${since:-0}"
: > "${net_log}"

console_cmd() {
	curl -sS -f -m 10 --data-binary "$1" "${NET_URL}/console/cmd" > /dev/null
}

# The boot configurations: the repo's are the only source (no built-in
# profiles), so the Sidecar gets each one that differs.
cfg_sent=0
cfg_failed=0
# And the checkout's current (boot.sh -bc), uploaded as a file like the
# rest, so even a Sidecar app from before "config current" gets it.
cfg_files=(spiffs/config/*.cfg)
# And the console batch files (BOOT_BATCH=, "batch <name>").
shopt -s nullglob; cfg_files+=(spiffs/config/*.bat); shopt -u nullglob
[[ -f spiffs/config/current ]] && cfg_files+=(spiffs/config/current)
for cfg in "${cfg_files[@]}"; do
	name="$(basename "${cfg}")"
	want_sha="$(sha256sum "${cfg}" | cut -c1-64)"
	have="$(curl -sS -m 10 "${NET_URL}/files/hash?p=/spiffs/config/${name}" 2>/dev/null || true)"
	[[ "${have}" == *"\"sha256\": *\"${want_sha}\""* || "${have}" == *"\"sha256\":\"${want_sha}\""* ]] && continue
	if ! reply="$(curl -sS --fail-with-body -m 30 --data-binary "@${cfg}" "${NET_URL}/files/put?p=/spiffs/config/${name}" 2>&1)" ||
		[[ "${reply}" != *"\"sha256\":\"${want_sha}\""* ]]; then
		# Not fatal: a Sidecar app from before 2026-11-29 uploads to
		# <path>.part, past SPIFFS' 31-character path for the longer names;
		# the update below installs one that doesn't, and the next run sends them.
		printf -- '-net: config %s: upload failed (sent next run): %s\n' "${name}" "${reply}" >&2
		cfg_failed=$((cfg_failed + 1))
		continue
	fi
	cfg_sent=$((cfg_sent + 1))
done
printf -- '-net: boot configurations: %d of %d sent to /spiffs/config, %d failed\n' "${cfg_sent}" "${#cfg_files[@]}" "${cfg_failed}"
[[ -f spiffs/config/current ]] && printf -- '-net: boot config: %s (current)\n' "$(cat spiffs/config/current)"
console_cmd "config reselect" || { printf -- '-net: config reselect was refused\n' >&2; exit 4; }

# 3. The update (main, then the Sidecar).
printf -- '-net: main %s, Sidecar %s: "update %s"\n' "${want_app}" "${want_sidecar}" "${NET_UPDATE_DIR}"
console_cmd "update ${NET_UPDATE_DIR}" || { printf -- '-net: the update command was refused\n' >&2; exit 4; }

# 4. The power-on waiter, on the console as captured (see boot_sidecar.sh).
# main's boot report on the app it will run: the staged one ("current"), or,
# once the Sidecar restarted after an update, nothing staged (the update's
# image was served from where it was, and an older spiffs one removed).
main_app_ere='main app [0-9a-f]+( is the staged app: current|; no app staged)'
./tools/power_on_when_up.sh "${net_log}" 600 "${main_app_ere}" &
power_pid=$!

# Follow the console. A restarted Sidecar starts its offsets again from 0:
# a reply's next offset below ours means it did, so read it from its start.
deadline=$((SECONDS + ${RUN_SEC:-600} + 900))   # the updates, the run, a core fetch
reset_sent=false
done_at=0
status=4
# main's boot report ("Sidecar: main booted:") is due within this many
# seconds of each event that should reboot main: the update, the plain
# reset, the Sidecar's restart. The Sidecar's console never goes idle, so
# without it a main that never rebooted kept the run waiting for hours.
# boot_wait_from: when the wait began, -1 once a boot report came.
main_boot_timeout="${MAIN_BOOT_TIMEOUT:-120}"
boot_wait_from=${SECONDS}
headers="${net_tmp}/h"
console_boot=""   # the Sidecar's boot id (X-Console-Boot): a change is a restart
sidecar_crashed=false
while ((SECONDS < deadline)); do
	if ((boot_wait_from >= 0 && SECONDS - boot_wait_from >= main_boot_timeout)); then
		status=8
		break
	fi
	if ! curl -sS -m 10 -D "${headers}" -o "${net_tmp}/chunk" "${NET_URL}/console/out?since=${since}&wait=2000" 2>/dev/null; then
		sleep 1   # restarting, or the network: keep asking
		continue
	fi
	next="$(tr -d '\r' < "${headers}" | sed -n 's/^X-Console-Next: *//Ip')"
	[[ -n "${next}" ]] || { sleep 1; continue; }
	boot_id="$(tr -d '\r' < "${headers}" | sed -n 's/^X-Console-Boot: *//Ip')"
	if [[ -n "${boot_id}" && -n "${console_boot}" && "${boot_id}" != "${console_boot}" ]] || ((next < since)); then
		console_boot="${boot_id}"
		printf -- '-net: the Sidecar restarted; its console from the start\n'
		since=0
		boot_wait_from=${SECONDS}
		continue
	fi
	[[ -n "${boot_id}" ]] && console_boot="${boot_id}"
	since="${next}"
	if [[ -s "${net_tmp}/chunk" ]]; then
		cat "${net_tmp}/chunk"
		cat "${net_tmp}/chunk" >> "${net_log}"
		grep -aq '^Sidecar: main booted: ' "${net_tmp}/chunk" && boot_wait_from=-1
		# The Sidecar restarted from a crash (an update's restart is reason=SW).
		if grep -aqE '^SIDECAR_RESET .* crash=1 ' "${net_log}"; then
			sidecar_crashed=true
			break
		fi
	fi
	if grep -aqE '^UPDATE_FAILED|MAIN_UPDATE_FAILED' "${net_log}"; then
		status=3
		break
	fi
	# Nothing to update: no restart, no reset by the Sidecar; reset main for the run.
	if ! ${reset_sent} && grep -aq '^UPDATE_DONE: nothing to do' "${net_log}"; then
		console_cmd reset && reset_sent=true && boot_wait_from=${SECONDS}
	fi
	# main's DONE (or the Sidecar's, for main), then up to 10 s more for the
	# sampler's last report (see boot_sidecar.sh); a failure exit reads on to
	# the Sidecar's fetch of the core.
	if ((done_at == 0)) && grep -aqE '^(\[[0-9]{5}\] )?DONE ' "${net_log}"; then
		done_at=${SECONDS}
		# The Atari off at main's DONE, before any core fetch (boot.sh).
		kill "${power_pid}" 2>/dev/null || true
		boot_power_off_now
	fi
	if ((done_at)); then
		if grep -aE '^(\[[0-9]{5}\] )?DONE [0-9.]+ +-[0-9]' "${net_log}" | grep -aqv ' Sidecar: ' \
			&& ! grep -aq 'EXIT_COREDUMP: off' "${net_log}"; then   # -DEXIT_COREDUMP=0: no core to fetch
			grep -aqE '^DONE [0-9.]+ +-?[0-9]+ Sidecar:|COREFILE_FETCH_FAILED|COREFILE_CORRUPT|ERASE_CORE: erased' "${net_log}" && break
		elif grep -aq '^SAMPLER_PERIOD_END .* stop' "${net_log}" || ((SECONDS - done_at >= 10)); then
			break
		fi
	fi
done
kill "${power_pid}" 2>/dev/null || true
power_pid=""
boot_power_off_now   # main's run is over: the Atari off now (boot.sh)

${sidecar_crashed} && sidecar_crash_collect "during this run"

if ((status == 3)); then
	printf -- '-net: the update failed (above)\n' >&2
	exit 3
fi
if ((status == 8)); then
	printf -- '-net: MAIN_NO_BOOT_REPORT: main sent no boot report in %d s (its EN reset not reaching main?)\n' "${main_boot_timeout}" >&2
	exit 8
fi
if ! grep -aqE '^(\[[0-9]{5}\] )?DONE ' "${net_log}"; then
	printf -- '-net: no DONE on the Sidecar'"'"'s console\n' >&2
	exit 4
fi
# A crash: the core stays in the Sidecar's spiffs; fetch it into the capture.
core_line="$(grep -a '^COREFILE_AVAILABLE main ' "${net_log}" | tail -1)"
if [[ -n "${core_line}" ]]; then
	read -r _ _ core_path _ _ <<< "${core_line}"
	if [[ -n "${RUN_CAPTURE_PREFIX:-}" ]] && curl -sS -f -m 600 -o "${RUN_CAPTURE_PREFIX}.core.gz" "${NET_URL}/files/get?p=${core_path}"; then
		printf -- '-net: main crashed; its core: %s.core.gz (gunzip it; decode against build/atari8EspBusBang.elf)\n' "${RUN_CAPTURE_PREFIX}"
	else
		printf -- '-net: main crashed; its core is %s on the Sidecar (GET /files/get?p=%s)\n' "${core_path}" "${core_path}"
	fi
	exit 6
fi
if grep -aqE '^(COREFILE_FETCH_FAILED|COREFILE_CORRUPT)' "${net_log}"; then
	printf -- '-net: main crashed; its core could not be fetched\n' >&2
	exit 6
fi
got_app="$(grep -aoE "${main_app_ere}" "${net_log}" | tail -1 | sed -E 's/main app ([0-9a-f]+).*/\1/')"
if [[ -z "${got_app}" ]]; then
	printf -- '-net: main never ran the staged app\n' >&2
	exit 3
fi
if [[ "${got_app}" != "${want_app}" ]]; then
	printf -- '-net: main ran app %s, but this build is %s\n' "${got_app}" "${want_app}" >&2
	exit 5
fi
if grep -aqE '^DONE [0-9.]+ +-[0-9]+ Sidecar: main silent' "${net_log}"; then
	printf -- '-net: main went silent on the link (MAIN_LINK_SILENT above)\n' >&2
	exit 7
fi
printf 'boot.sh -net: main runs %s, the Sidecar %s\n' "${want_app}" "${want_sidecar}"
exit 0
