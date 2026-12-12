#!/usr/bin/env bash
# Build and flash the Sidecar's spiffs image (sidecar/partitions.csv: its
# own layout, not the host's). Mostly empty on purpose: room for the main
# board's core dump (core/main-<token>.core.gz, written by the Sidecar) and for
# staging, plus
#   *.atr[.gz], *.car[.gz], *.rom[.gz]  every disk and cartridge image in
#               spiffs/ (as main's spiffs image packs them, but for
#               stress.car, which goes as stress.car.gz): bare names in a
#               configuration find these before main's own copies; d1.atr.gz
#               and d2.atr.gz (spiffs/Makefile builds them) always
#   main/       the main board's firmware from MAIN_BUILD (default ./build):
#               bootloader.bin, partition-table.bin, ota_data_initial.bin
#               and app.bin.gz (the app, gzipped): the Firmware object
#               main fetches (OTA) when its app differs; all four for the
#               console's "flash main yes" (serial flashing, by hand, new boards)
#
# Usage: sidecar/flash_spiffs.sh [--noflash] [-p <serial-device>]
#   The port defaults to SIDECAR_PORT (tools/config). MAIN_BUILD picks the
#   main build to stage; for OTA it must use the exp-sidecar-ota layout.
set -euo pipefail

sidecar_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd -- "${sidecar_dir}/.." && pwd)"
cd -- "${repo_root}"
source ./tools/export_boot_env.sh

port=${SIDECAR_PORT:-}
no_flash=0
usage() {
	printf 'Usage: %s [--noflash] [-p <serial-device>]\n' "$0" >&2
}
while (($#)); do
	case "$1" in
		-p|--port)
			if (($# < 2)) || [[ -z "$2" ]]; then usage; exit 2; fi
			port="$2"
			shift 2
			;;
		--noflash) no_flash=1; shift ;;
		-h|--help) usage; exit 0 ;;
		*) printf 'Unknown argument: %s\n' "$1" >&2; usage; exit 2 ;;
	esac
done

source ./tools/export_build_env.sh
main_build="$(cd -- "${MAIN_BUILD:-./build}" && pwd)"
main_fw=(
	"${main_build}/bootloader/bootloader.bin"
	"${main_build}/partition_table/partition-table.bin"
	"${main_build}/ota_data_initial.bin"
	"${main_build}/atari8EspBusBang.bin"
)
for f in "${main_fw[@]}"; do
	if [[ ! -f "$f" ]]; then
		printf 'Missing main firmware %s (build main first, or set MAIN_BUILD)\n' "$f" >&2
		exit 1
	fi
done

make -C ./spiffs d1.atr.gz d2.atr.gz

export PARTITIONS_CSV="${sidecar_dir}/partitions.csv"
size="$(./tools/partinfo.sh spiffs size)"
offset="$(./tools/partinfo.sh spiffs offset)"
image="${sidecar_dir}/build/spiffs.bin"
mkdir -p -- "${sidecar_dir}/build"

stage="$(mktemp -d)"
trap 'rm -rf -- "${stage}"' EXIT
# Every disk and cartridge image in spiffs/ (case-insensitive suffixes).
# SPIFFS keeps a whole path ("/<name>") to 31 characters: longer names are
# left out, with a warning.
shopt -s nullglob nocaseglob
images=0
for f in ./spiffs/*.atr ./spiffs/*.atr.gz ./spiffs/*.car ./spiffs/*.car.gz ./spiffs/*.rom ./spiffs/*.rom.gz; do
	name="$(basename -- "${f}")"
	[[ "${name}" != stress.car ]] || continue   # as main's image: stress.car.gz instead
	if ((${#name} > 30)); then
		printf 'spiffs/%s: name too long for SPIFFS (31 characters with the /): not staged\n' "${name}" >&2
		continue
	fi
	cp -- "${f}" "${stage}/"
	images=$((images + 1))
done
shopt -u nullglob nocaseglob
printf '%d disk and cartridge images from spiffs/\n' "${images}"
# The boot configurations (spiffs/config/*.cfg: the repo's, the only
# source of them), which the Sidecar serves to main, and the checkout's
# current (boot.sh -bc), if any. Restaging replaces the whole spiffs: edited
# files and a current chosen since go (boot.sh -net copies the .cfg files
# over the network instead, keeping the rest).
mkdir -p -- "${stage}/config"
cp -- ./spiffs/config/*.cfg "${stage}/config/"
# And the console batch files (BOOT_BATCH=, "batch <name>").
shopt -s nullglob; for f in ./spiffs/config/*.bat; do cp -- "${f}" "${stage}/config/"; done; shopt -u nullglob
if [[ -f ./spiffs/config/current ]]; then cp -- ./spiffs/config/current "${stage}/config/"; fi
mkdir -p -- "${stage}/main"
cp -- "${main_fw[0]}" "${main_fw[1]}" "${main_fw[2]}" "${stage}/main/"
# The app gzipped, with the same options as spiffs/'s disk images (gzip -n,
# the default level): miniz's inflater had trouble with other gzip options
# before. main inflates it during OTA; the serial flasher inflates it too.
gzip -n -c -- "${main_fw[3]}" > "${stage}/main/app.bin.gz"
printf 'main firmware from %s -> main/\n' "${main_build}"

# The same SPIFFS format as the host's image (spiffs/Makefile): the Sidecar
# mounts it with matching settings (sidecar/sdkconfig.defaults).
python3 "${IDF_PATH}/components/spiffs/spiffsgen.py" "${size}" "${stage}" "${image}" \
	--block-size 4096 --page-size 256 --obj-name-len 32 --meta-len 4 \
	--no-magic --no-magic-len
python3 -I -c 'import sys; d = open(sys.argv[1], "rb").read(); B = 4096
free = sum(d[i:i + B] == b"\xff" * B for i in range(0, len(d), B))
print(f"{sys.argv[1]}: {free} of {len(d) // B} blocks free")' "${image}"

if ((no_flash)) || [[ -z "${port}" ]]; then
	printf 'Built %s; no serial device (SIDECAR_PORT or -p), so nothing was flashed.\n' "${image}"
	exit 0
fi
if [[ ! -c "${port}" ]]; then
	printf 'Serial device is not a character device: %s\n' "${port}" >&2
	exit 2
fi
esptool_version="$(esptool version | tail -n 1)"
if ((${esptool_version%%.*} >= 5)); then flash_cmd=(write-flash --no-progress); else flash_cmd=(write_flash); fi
# The Sidecar only: no Atari power cycling (tools/power_off.sh) needed.
esptool --chip auto --port "${port}" --baud 1152000 "${flash_cmd[@]}" "${offset}" "${image}"
