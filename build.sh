#!/bin/sh
# Builds everything into build/ and copies what goes on a Pico to uf2/. Needs cmake, ninja, the ARM compiler
# (arm-none-eabi-gcc, tried with 15.2) in the PATH, and the pico-sdk (2.3.1, with submodules) in PICO_SDK_PATH.
set -eu
cd "$(dirname "$0")"; [ -f env.local.sh ] && . ./env.local.sh
: "${PICO_SDK_PATH:?is not set, it has to point at a pico-sdk with its submodules}"
one() { cmake -G Ninja -S firmware -B build/$1 -DPICO_BOARD=$1 -DPICO_SDK_PATH="$PICO_SDK_PATH" ${PICOTOOL_DIR:+-Dpicotool_DIR="$PICOTOOL_DIR"} > build/$1.log 2>&1 && ninja -C build/$1 >> build/$1.log 2>&1; }
mkdir -p build uf2
one pico_w & A=$!; one pico & B=$!
E=0; wait $A || E=1; wait $B || E=1
grep -hE 'warning:|error:|FAILED' build/pico_w.log build/pico.log | grep -v pico-sdk/ | sort -u || true
[ $E = 0 ] || { echo "BUILD FAILED, see build/*.log"; exit 1; }
cp build/pico_w/*.uf2 uf2/
firmware/test/locks.sh build/pico_w/blueme.elf
ls -l uf2
