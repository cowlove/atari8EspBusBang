#!/bin/bash
#
set -e

: ${RUN_SEC:=300}
# BUS_CYCLE=1 (see the Makefile): the board supplies the cartridge and the
# extended memory, so atari800 gets neither, and the default boot config
# is one that has them. Otherwise CART picks atari800's cartridge, e.g.
#   CART=../../spiffs/.build/stress.car BOOT_CONFIG=BANKTEST ./run.sh
# BOOT_CONFIG=<NAME> (the environment, read at run time by csim's Sidecar):
# this run's configuration. BOOT_CONFIG= (empty) ./run.sh: the Sidecar's own
# choice, webfs/spiffs/config/current (what the CONFIG and QUICK PICK pages set).
# DEBUG=1 ./run.sh --gdb: atari800 built -O0 -g3, its state visible in gdb.
: ${BUS_CYCLE:=0}
if [[ $BUS_CYCLE == 1 ]]; then
	: ${BOOT_CONFIG=SDX_CSIM_BUS}
else
	: ${BOOT_CONFIG=SDX_CSIM}
fi

export RUN_SEC
export VIDEO
export BOOT_CONFIG
export BUS_CYCLE

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
make -C "$SCRIPT_DIR" 
cd "$SCRIPT_DIR"
./make_d1.sh
ATARI800="$SCRIPT_DIR/build-atari/atari800-csim"
UNDER_GDB=0
while [[ ${1-} == --gdb ]]; do
	case "$1" in
		--gdb) UNDER_GDB=1 ;;
	esac
	shift
done

# The OS: the real XL OS (rev 2) when REV02.ROM is in this directory (not in
# git: copy it from your ROMs), unless the arguments name one (-xlxe_rom) or
# CSIM_OS=altirra asks for atari800's built-in AltirraOS (the only choice
# without the file).
OS_ARGS=()
if [[ ${CSIM_OS-} != altirra && -f "$SCRIPT_DIR/REV02.ROM" && " $* " != *" -xlxe_rom "* ]]; then
	OS_ARGS=(-xlxe_rom "$SCRIPT_DIR/REV02.ROM")
fi

if [[ $BUS_CYCLE == 1 ]]; then
	ATARI_ARGS=("$ATARI800" -xl -nopatchall "${OS_ARGS[@]}" -turbo "$@")
else
	ATARI_ARGS=("$ATARI800" -xl -nopatchall "${OS_ARGS[@]}" "${CART:-./SDX451_maxflash1.car}" -turbo -rambo "$@")
fi
if (( UNDER_GDB )); then
	ATARI_ARGS=(gdb --args "${ATARI_ARGS[@]}")
fi
echo "${ATARI_ARGS[@]}"
exec time "${ATARI_ARGS[@]}"
