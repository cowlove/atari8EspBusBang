#!/bin/bash
# After a run: if its console output shows a crash, get the core dump,
# decode it, and bundle the run's stash files, the core(s) and both apps'
# builds (main's and the Sidecar's: ELF, map, images, config, PBI ROM
# symbols) into <prefix>.crash.tgz.
#
# Usage: crash_bundle.sh [--sidecar] <port> [run prefix]
#        crash_bundle.sh --net [run prefix]
#   <port>        main's serial port; with --sidecar, the Sidecar's (boot.sh
#                 -sc, where the console is the Sidecar's)
#   [run prefix]  the stash artifact prefix, e.g.
#                 stash/20261106.152938.6cfd91ab47a2-dirty.9f48196ea34f
#                 (boot.sh passes RUN_CAPTURE_PREFIX from run_capture.sh).
#                 Default: the most recent run in stash/.
#
# What it looks for in <prefix>.output:
#   ^Backtrace:            a panic on the console's own board: its core dump
#                          partition, read with esptool on <port>, decoded
#                          against that board's ELF (main's build/, or with
#                          --sidecar the Sidecar's sidecar/build/).
#   ^COREFILE_AVAILABLE    (--sidecar) the Sidecar fetched main's core dump
#                          into its spiffs: "COREFILE_AVAILABLE main <path>
#                          <bytes> <token>", gzipped (.gz). The spiffs
#                          partition is read with esptool on <port>, the
#                          file pulled out (tools/spiffs_extract.py),
#                          gunzipped and decoded against main's ELF.
#   ^DISK_SNAPSHOT D<n> <path> (--sidecar) the Sidecar wrote the disks as the
#                          Atari left them at a failed run (sidecarApp.cpp:
#                          its PSRAM copies of the mounted ATR images) into
#                          its spiffs: pulled out of the same dump as
#                          <prefix>.D<n>.atr.gz.
# With --net (boot_net.sh, no USB: the Sidecar crashed, its files already
# fetched over the web): <prefix>.sidecar.core.bin decoded against the
# Sidecar's ELF (stash/elf's, if the core is from another build) into
# <prefix>.sidecar.coredump_info, and the bundle written, whenever the
# console shows "DONE ... -19" or the core is there.
# With --sidecar, a dump of the Sidecar's spiffs (for either) is kept,
# gzipped, as <prefix>.sidecar.spiffs.bin.gz (left out of the .crash.tgz).
#
# Must run from the project root, with the IDF environment loaded, after the
# serial capture has released the port, and before anything else is flashed
# (the core is decoded against the current builds).
#
# Exit status: 0 no crash seen, or the bundle was written; 1 on error.
set -u

sidecar=false
net=false
if [[ "${1:-}" == --sidecar ]]; then
	sidecar=true
	shift
elif [[ "${1:-}" == --net ]]; then
	net=true
	shift
fi
if $net; then
	port=""
	prefix="${1:-}"
else
	port="${1:-}"
	prefix="${2:-}"
fi
if [[ -z "$port" ]] && ! $net; then
	printf 'Usage: %s [--sidecar] <port> [run prefix] | --net [run prefix]\n' "$0" >&2
	exit 1
fi
if [[ -z "$prefix" ]]; then
	# The newest run: every run writes a <prefix>.metadata.
	newest="$(ls -t stash/*.metadata 2>/dev/null | head -1)"
	prefix="${newest%.metadata}"
	if [[ -z "$prefix" ]]; then
		printf 'crash_bundle: no runs in stash/\n' >&2
		exit 1
	fi
fi
console="$prefix.output"
if [[ ! -f "$console" ]] && ! $net; then
	printf 'crash_bundle: no console output at %s\n' "$console" >&2
	exit 1
fi
backtrace=false
corefile=""
snapshots=""
netcrash=false
if $net; then
	{ [[ -f "$prefix.sidecar.core.bin" ]] || grep -aqE '^DONE [0-9.]+ +-19 ' "$console" 2>/dev/null; } && netcrash=true
	$netcrash || exit 0
elif grep -aq '^Backtrace:' "$console"; then
	backtrace=true
fi
if $sidecar; then
	corefile="$(grep -a '^COREFILE_AVAILABLE main ' "$console" | tail -1 | awk '{print $3}')"
	# "D1 /spiffs/crash/D1.atr" per line: the last write of each drive
	snapshots="$(grep -aoE '^DISK_SNAPSHOT D[0-9] /[^ ]+' "$console" | awk '{print $2, $3}' | sort -u -k1,1)"
fi
if ! $backtrace && ! $netcrash && [[ -z "$corefile" && -z "$snapshots" ]]; then
	exit 0
fi

# Make sure no serial capture still holds the port.
if [[ -n "$port" ]]; then
	pkill -f "^cat ${port}$" 2>/dev/null
	sleep 0.5
fi

status=0
# A board's own core dump partition: read it and decode it.
#   $1 the board's project dir (. or sidecar), $2 its partitions.csv,
#   $3 the core file to write, $4 the decoded info file
read_partition_core() {
	local project="$1" csv="$2" core="$3" info="$4" offset size
	offset="$(PARTITIONS_CSV="$csv" ./tools/partinfo.sh coredump offset)"
	size="$(PARTITIONS_CSV="$csv" ./tools/partinfo.sh coredump size)"
	if [[ -z "${offset:-}" || -z "${size:-}" ]]; then
		printf 'crash_bundle: no coredump partition in %s\n' "$csv" >&2
		status=1
		return
	fi
	if esptool --chip auto --port "$port" --baud 1152000 read-flash --no-progress "$offset" "$size" "$core"; then
		decode_core "$project" "$core" "$info"
	else
		printf 'crash_bundle: reading the core dump from %s failed\n' "$port" >&2
		status=1
	fi
}
# Decode a core against a project's ELF: $1 project dir, $2 core, $3 info file.
# Main's core is checked against the ELF first: a core can come from an
# older build than build/'s (a core 1 fault never reboots main, so the next
# run's boot finds it, after a rebuild). Then the matching ELF comes from
# stash/elf (tools/elf_archive.sh, every main build), and is bundled.
decode_core() {
	local project="$1" core="$2" info="$3" elf core_sha elf_sha old kept
	elf="$project/build/$( [[ "$project" == . ]] && echo atari8EspBusBang || echo sidecar ).elf"
	# Both apps' ELFs are archived by SHA (elf_archive.sh): the Sidecar's
	# since 2026-12-15 (boot_net.sh).
	if [[ -f "$elf" ]] && core_sha="$(python3 -I ./tools/core_app_sha.py "$core")"; then
		elf_sha="$(sha256sum "$elf" | cut -d' ' -f1)"
		if [[ "$elf_sha" != "$core_sha"* ]]; then
			old="$(ls -1t stash/elf/"$core_sha"*.elf.gz 2>/dev/null | head -1)"
			if [[ -z "$old" ]]; then
				printf 'CORE_ELF_MISMATCH: the core is from app %s, %s is %.9s, and stash/elf has no %s: not decoded\n' \
					"$core_sha" "$elf" "$elf_sha" "$core_sha" | tee "$info" >&2
				return
			fi
			local kept="$prefix.elf.gz"
			[[ "$project" == . ]] || kept="$prefix.$project.elf.gz"
			printf 'CORE_ELF_MISMATCH: the core is from app %s, %s is %.9s: decoding against %s (bundled as %s)\n' \
				"$core_sha" "$elf" "$elf_sha" "$old" "$kept" | tee "$info" >&2
			cp -f -- "$old" "$kept"
			gunzip -c -- "$old" > "$prefix.elf.tmp"
			python -m esp_coredump --chip esp32s3 info_corefile --core "$core" --core-format auto \
				"$prefix.elf.tmp" >> "$info" 2>&1 ||
				printf 'crash_bundle: esp_coredump failed; see %s\n' "$info" >&2
			rm -f -- "$prefix.elf.tmp"
			cat "$info"
			return
		fi
	fi
	if [[ -f "$elf" ]]; then
		idf.py -C "$project" coredump-info --core "$core" > "$info" 2>&1 ||
			printf 'crash_bundle: coredump-info failed; see %s\n' "$info" >&2
		cat "$info"
	else
		printf 'crash_bundle: no %s to decode against\n' "$elf" >&2
	fi
}

if $netcrash; then
	if [[ -f "$prefix.sidecar.core.bin" ]]; then
		printf '\ncrash_bundle: the Sidecar crashed (-net); decoding its core %s\n' "$prefix.sidecar.core.bin"
		decode_core sidecar "$prefix.sidecar.core.bin" "$prefix.sidecar.coredump_info"
	else
		printf '\ncrash_bundle: the Sidecar crashed (-net), no core fetched: bundling the rest\n'
	fi
fi
if $backtrace; then
	if $sidecar; then
		printf '\ncrash_bundle: "Backtrace:" in %s: the Sidecar crashed; collecting its core dump\n' "$console"
		read_partition_core sidecar sidecar/partitions.csv "$prefix.sidecar.core.bin" "$prefix.sidecar.coredump_info"
	else
		printf '\ncrash_bundle: "Backtrace:" in %s; collecting the core dump\n' "$console"
		read_partition_core . partitions.csv "$prefix.core.bin" "$prefix.coredump_info"
	fi
fi
# The Sidecar's spiffs (main's core, the disk snapshots), read once.
fs="$prefix.sidecar.spiffs.bin"
fs_read=false
read_sidecar_spiffs() {
	$fs_read && return 0
	local offset size
	offset="$(PARTITIONS_CSV=sidecar/partitions.csv ./tools/partinfo.sh spiffs offset)"
	size="$(PARTITIONS_CSV=sidecar/partitions.csv ./tools/partinfo.sh spiffs size)"
	esptool --chip auto --port "$port" --baud 1152000 read-flash --no-progress "$offset" "$size" "$fs" &&
		fs_read=true
}
if [[ -n "$corefile" ]]; then
	# The Sidecar's path (/spiffs/core/main.core) is the file's name inside
	# its spiffs (/core/main.core).
	name="${corefile#/spiffs}"
	printf '\ncrash_bundle: COREFILE_AVAILABLE in %s: main crashed; pulling %s out of the Sidecar'"'"'s spiffs\n' \
		"$console" "$name"
	# The Sidecar stores it gzipped (core/main-<token>.core.gz): kept as is
	# in the bundle, and gunzipped for coredump-info.
	stored="$prefix.core.bin"
	[[ "$name" == *.gz ]] && stored="$prefix.core.bin.gz"
	if read_sidecar_spiffs &&
		python3 -I ./tools/spiffs_extract.py "$fs" "$name" "$stored" &&
		{ [[ "$stored" != *.gz ]] || gunzip -c -- "$stored" > "$prefix.core.bin"; }; then
		decode_core . "$prefix.core.bin" "$prefix.coredump_info"
	else
		printf 'crash_bundle: getting %s from the Sidecar on %s failed\n' "$name" "$port" >&2
		status=1
	fi
fi
if [[ -n "$snapshots" ]]; then
	printf '\ncrash_bundle: DISK_SNAPSHOT in %s: pulling the disks out of the Sidecar'"'"'s spiffs\n' "$console"
	while read -r drive path; do
		name="${path#/spiffs}"
		if read_sidecar_spiffs && python3 -I ./tools/spiffs_extract.py "$fs" "$name" "$prefix.$drive.atr" &&
			gzip -nf -- "$prefix.$drive.atr"; then
			printf 'crash_bundle: %s as the Atari left it: %s\n' "$drive" "$prefix.$drive.atr.gz"
		else
			printf 'crash_bundle: getting %s (%s) from the Sidecar on %s failed\n' "$drive" "$name" "$port" >&2
			status=1
		fi
	done <<< "$snapshots"
fi
if $fs_read; then
	gzip -nf -- "$fs" && printf 'crash_bundle: the Sidecar'"'"'s spiffs: %s\n' "$fs.gz"
fi
bundle="$prefix.crash.tgz"

# Everything for this run: the stash files (console, diff, metadata, core,
# decoded info), plus the build that produced it, kept at their project paths.
dir="$(dirname "$prefix")"
base="$(basename "$prefix")"
files=()
while IFS= read -r -d '' file; do
	files+=("$(basename "$file")")
done < <(find "$dir" -maxdepth 1 -name "$base*" ! -name "$base.crash.tgz" ! -name "$base.sidecar.spiffs.bin*" -print0)
build_candidates=(
	# main
	build/atari8EspBusBang.elf              # app symbols: decode the core, gdb
	build/atari8EspBusBang.map              # app link map: who owns an address
	build/atari8EspBusBang.bin              # the app image as flashed
	build/bootloader/bootloader.elf         # bootloader symbols (early-boot faults)
	build/bootloader/bootloader.map
	build/partition_table/partition-table.bin
	build/flasher_args.json                 # flash offsets and options used
	build/project_description.json          # IDF version, target, components
	build/config/sdkconfig.json             # the resolved configuration
	sdkconfig
	partitions.csv
	main/pbirom.elf                         # 6502 PBI ROM symbols (PBIROM_*)
	main/pbirom.h
	main/gitVersion.h
	# the Sidecar app, whichever board crashed
	sidecar/build/sidecar.elf
	sidecar/build/sidecar.map
	sidecar/build/sidecar.bin
	sidecar/build/bootloader/bootloader.elf
	sidecar/build/partition_table/partition-table.bin
	sidecar/build/flasher_args.json
	sidecar/build/project_description.json
	sidecar/build/config/sdkconfig.json
	sidecar/sdkconfig
	sidecar/partitions.csv
)
build_files=()
for file in "${build_candidates[@]}"; do
	[[ -f "$file" ]] && build_files+=("$file")
done
build_args=()
((${#build_files[@]})) && build_args=(-C "$PWD" "${build_files[@]}")
if tar -czf "$bundle" -C "$dir" "${files[@]}" "${build_args[@]}"; then
	printf 'crash_bundle: wrote %s\n' "$bundle"
else
	printf 'crash_bundle: writing %s failed\n' "$bundle" >&2
	status=1
fi
exit "$status"
