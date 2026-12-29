#!/bin/sh
# Runs the firmware of ../build/pico in an emulated RP2040, with a USB host that behaves like the car.
#   ./run.sh            all scenarios, a summary at the end; details in results/
#   ./run.sh B H        only these
#   DIR=other ./run.sh H    other files than those of ../build/pico
# The whole thing: U everything on the lines, bit by bit, with resets  V first arrival ignored, then sound given up
# N no adapter and no iPod without a phone  P long start, disk and back
# Q reserve while the adapter is asked (not in the usual round: 12 minutes)
# The iPod alone: B tone  C resets  E disk with logs  F sound off and on  G slow flash  H worst moment for the two
# USB handlers  S suspend  W restart after a crash
#   SEED, BETWEEN (bits between two transactions), COM12 (ms the car needs for its port), PAGE (ms for a flash page)
# Also: delays.mjs, what keeps the interrupt of softwire.c waiting
set -u
cd "$(dirname "$0")"
[ -d node_modules/rp2040js ] || npm install --cache ./.npm-cache
if [ -z "${DIR:-}" ]; then
	DIR=firmware; mkdir -p $DIR
	for p in emu-blueme emu-phone emu-ipod; do cp -p ../build/pico/$p.uf2 ../build/pico/$p.elf $DIR/ || exit 1; done
fi
mkdir -p results; rm -f results/*.txt
S="${*:-U V N G B C E F H S W P}"
for s in $S; do echo $s; done | xargs -P "${JOBS:-4}" -I{} sh -c "node scenarios.mjs {} --dir=$DIR > results/{}.txt 2>&1"
E=0
for s in $S; do grep -hE '^(FAILED|[A-Z]: )' results/$s.txt || { echo "$s: no result"; E=1; }; grep -q '^FAILED' results/$s.txt && E=1; done
ls -l $DIR/*.uf2 | awk '{print $6, $7, $8, $9}'
exit $E
