#!/bin/bash
# Build the ascope firmware (tools/ascope/build/ascope.uf2) and, the first
# time, picotool. Needs tools/install_pico_toolchain.sh (root, once) and the
# SDK under ~/opt: pico-sdk and picotool at tag 2.2.0, cloned here if missing.
# Flash: hold BOOTSEL while plugging the board in, then
#   picotool load -x tools/ascope/build/ascope.uf2
# (later, with ascope running: picotool load -f -x ..., which reboots it).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
opt=${OPT:-$HOME/opt}
export PICO_SDK_PATH=${PICO_SDK_PATH:-$opt/pico-sdk}
if [ ! -d "$PICO_SDK_PATH" ]; then
    git clone -q --depth 1 -b 2.2.0 https://github.com/raspberrypi/pico-sdk.git "$PICO_SDK_PATH"
    git -C "$PICO_SDK_PATH" submodule update -q --init --depth 1 lib/tinyusb
fi
if ! command -v picotool >/dev/null && [ ! -x "$opt/picotool-install/bin/picotool" ]; then
    [ -d "$opt/picotool" ] || git clone -q --depth 1 -b 2.2.0 https://github.com/raspberrypi/picotool.git "$opt/picotool"
    cmake -S "$opt/picotool" -B "$opt/picotool/build" -G Ninja -DCMAKE_INSTALL_PREFIX="$opt/picotool-install" \
        -DPICO_SDK_PATH="$PICO_SDK_PATH" >/dev/null
    cmake --build "$opt/picotool/build" >/dev/null
    cmake --install "$opt/picotool/build" >/dev/null
    echo "picotool: $opt/picotool-install/bin/picotool"
fi
# The SDK finds the installed picotool through picotool_DIR.
export picotool_DIR=$opt/picotool-install/lib/cmake/picotool
cmake -S "$here" -B "$here/build" -G Ninja -DPICO_SDK_PATH="$PICO_SDK_PATH" >/dev/null
cmake --build "$here/build"
ls -l "$here/build/ascope.uf2"
