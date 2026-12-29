#!/bin/sh
# Everything that can be tested without a Pico and without a car. Takes seconds.
set -eu
cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
C="cc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined -fno-sanitize-recover=all"
$C bridge_test.c ../src/bridge.c -o "$T/a" & $C blueme_sim.c ../src/iap.c -o "$T/b" & $C '-D__not_in_flash_func(x)=x' '-D__no_inline_not_in_flash_func(x)=x' soft_test.c ../src/soft.c ../src/bridge.c -o "$T/c" & wait
"$T/a" > "$T/a.out" || { grep ERR "$T/a.out"; exit 1; }
"$T/b" > "$T/b.out" || { grep ERR "$T/b.out"; exit 1; }
"$T/c" > "$T/c.out" || { grep ERR "$T/c.out" | sort | uniq -c | head -20; exit 1; }
tail -1 "$T/c.out"
[ "${1:-}" = -v ] && cat "$T/a.out" "$T/b.out"
echo "adapter: $(grep -c ^ok "$T/a.out") checks, iPod: $(grep -c ^ok "$T/b.out") checks, all passed"
./wave_test.sh
