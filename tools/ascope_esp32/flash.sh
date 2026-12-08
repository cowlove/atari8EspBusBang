#!/bin/bash
# Build the ascope_esp32 firmware (a classic ESP32) and, given a port, flash
# it: tools/ascope_esp32/flash.sh [/dev/serial/by-id/...]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/../export_build_env.sh" >/dev/null
idf.py -C "$here" -B "$here/build" build
if [ $# -ge 1 ]; then
    idf.py -C "$here" -B "$here/build" -p "$1" -b 115200 flash
fi
