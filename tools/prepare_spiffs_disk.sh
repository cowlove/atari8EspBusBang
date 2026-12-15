#!/usr/bin/env bash
set -euo pipefail

disk_name=${1:?Usage: prepare_spiffs_disk.sh d1|d2|llvm_d1}
disk_gz="${disk_name}.atr.gz"
disk_raw="${disk_name}.atr"
hello_exe=.build/hello.exe
cmphalt_exe=.build/cmphalt.EXE
corrupt_exe=.build/corrupt.EXE

if ! command -v atr >/dev/null 2>&1; then
	printf 'Required command not found: atr. Install the Atari disk tools and add atr to PATH.\n' >&2
	exit 1
fi
if [[ ! -s "${hello_exe}" ]]; then
	printf 'Missing DOS test executable: %s (build it with make -C spiffs .build/hello.exe).\n' "${hello_exe}" >&2
	exit 1
fi
if [[ "${disk_name}" == d1 && ! -s "${corrupt_exe}" ]]; then
	printf 'Missing file corrupter: %s (build it with make -C spiffs .build/corrupt.EXE).\n' "${corrupt_exe}" >&2
	exit 1
fi
if [[ "${disk_name}" == d1 && ! -s "${cmphalt_exe}" ]]; then
	printf 'Missing DOS file comparator: %s (build it with make -C spiffs .build/cmphalt.EXE).\n' "${cmphalt_exe}" >&2
	exit 1
fi

stage_dir="$(mktemp -d)"
trap 'rm -rf "${stage_dir}"' EXIT
disk_image="${stage_dir}/${disk_raw}"

put_file() {
	local source_file=$1
	local atari_name=$2
	local text_file=$3
	while atr "${disk_image}" ls -1 | grep -Fxi -- "${atari_name}" >/dev/null; do
		atr "${disk_image}" rm "${atari_name}"
	done
	if [[ "${text_file}" == true ]]; then
		atr "${disk_image}" put -l "${source_file}" "${atari_name}"
	else
		atr "${disk_image}" put "${source_file}" "${atari_name}"
	fi
}

if [[ -f "${disk_gz}" ]]; then
	gzip -dc -- "${disk_gz}" > "${disk_image}"
elif [[ -f "${disk_raw}" ]]; then
	cp -- "${disk_raw}" "${disk_image}"
else
	atr "${disk_image}" mkfs dos2.0d
fi

case "${disk_name}" in
	d1)
		for script in x2.cmd x.cmd x256.cmd x192.cmd; do
			put_file "${script}" "${script}" true
		done
		# What X.BAT reads from D1: (TYPE D1:CONFIG.SYS, COPY D1:A,
		# CMPHALT D1:A), from the SDX toolkit disk d1 replaced. A is
		# binary: tools/cmphalt_pattern.py's pattern (the Makefile builds it).
		put_file config.sys config.sys true
		put_file .build/a a false
		# x.bat's tools: on D1, which x.bat only reads (D2 is single density
		# on the pool: its room is for A, B and D).
		put_file "${cmphalt_exe}" cmphalt.exe false
		put_file "${corrupt_exe}" corrupt.exe false
		;;
	d2)
		# The tools are on D1 since 2026-12-14 (the 22 KB cmphalt left the
		# pool's 92 KB D2 no room for D2:D): gone from images built before.
		for old in cmphalt.exe corrupt.exe; do
			while atr "${disk_image}" ls -1 | grep -Fxi -- "${old}" >/dev/null; do
				atr "${disk_image}" rm "${old}"
			done
		done
		if [[ -n "${XBAT_CORRUPT:-}" ]]; then
			# The deliberate failure (spiffs/Makefile's XBAT_CORRUPT): the
			# commented-out CORRUPT.EXE line for that drive switched on (1 or
			# D2: D2:B; D8: the RAMDISK's D8:B).
			cdrv=${XBAT_CORRUPT}; [[ $cdrv == 1 ]] && cdrv=D2
			sed "s/^;\(D1:CORRUPT\.EXE ${cdrv}:\)/\1/" x.bat > "${stage_dir}/x.bat"
			grep -q "^D1:CORRUPT\.EXE ${cdrv}:" "${stage_dir}/x.bat" ||
				{ printf 'XBAT_CORRUPT=%s: no ;D1:CORRUPT.EXE %s: line in x.bat\n' "$XBAT_CORRUPT" "$cdrv" >&2; exit 1; }
			put_file "${stage_dir}/x.bat" x.bat true
		else
			put_file x.bat x.bat true
		fi
		put_file "${hello_exe}" hello.exe false
		;;
	llvm_d1)
		put_file "${hello_exe}" autorun.sys false
		;;
	*)
		printf 'Unsupported SPIFFS disk image: %s\n' "${disk_name}" >&2
		exit 2
		;;
esac

gzip -n -c "${disk_image}" > "${stage_dir}/${disk_gz}"
if ! cmp -s -- "${stage_dir}/${disk_gz}" "${disk_gz}"; then
	mv -- "${stage_dir}/${disk_gz}" "${disk_gz}"
else
	touch -- "${disk_gz}"
fi
