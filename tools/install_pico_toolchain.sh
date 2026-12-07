#!/bin/bash
# The root half of the Pico (RP2350) toolchain on a24, for tools/ascope/
# (the analog "scope" firmware on a spare Gusman analyzer board). Run once:
#   sudo tools/install_pico_toolchain.sh
# It installs the ARM cross compiler and picotool's build dependencies from
# apt (picolibc: this Ubuntu has no newlib for ARM; the SDK builds with
# PICO_CLIB=picolibc), and a udev rule so picotool reaches RP2040/RP2350 boards (BOOTSEL and
# the running firmware's reset interface) without root. The pico-sdk and
# picotool themselves are cloned and built under ~/opt as the user (no root):
# tools/ascope/build.sh.
set -euo pipefail
if [ "$(id -u)" != 0 ]; then
    echo "run with sudo: sudo $0" >&2
    exit 1
fi
apt-get update
apt-get install -y gcc-arm-none-eabi picolibc-arm-none-eabi libstdc++-arm-none-eabi \
    build-essential cmake ninja-build git pkg-config libusb-1.0-0-dev python3
cat > /etc/udev/rules.d/99-picotool.rules <<'EOF'
# Raspberry Pi RP2040/RP2350: BOOTSEL (picotool) and running firmware
SUBSYSTEM=="usb", ATTRS{idVendor}=="2e8a", MODE="0666"
EOF
udevadm control --reload-rules
udevadm trigger
arm-none-eabi-gcc --version | head -1
echo "done: now (as yourself) tools/ascope/build.sh"
