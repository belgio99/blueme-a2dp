#!/bin/sh
# Runs the interrupt of blueme.elf in a cycle by cycle model of the chip (PIO, DMA, a host) and counts how many
# packets are understood, for different pauses between one packet and the next.
# Arguments: wait states of the bus, glitches (cycles), error of the clock (ppm), rounds
cd "$(dirname "$0")"; mkdir -p snap; cp ../../build/pico_w/blueme.elf snap/ || exit 1
arm-none-eabi-nm -S snap/blueme.elf | awk 'NF==4&&$4~/^(address|new_address|control_in|control_out|bulk_in|bulk_out|setup|setup_here|handler|soft_encode|softwire_stats|ack|nak|stall|short_len|decoder_start|decoder_clean|soft_quick|next_is_empty|tx|crc_table|crc5_low|crc5_high)$/{s=$2; if(!($4 in m)||s>m[$4]){m[$4]=s;a[$4]=$1}} END{for(k in a)print k,a[k]}' > base.sym
[ sim -nt sim.c ] && [ sim -nt tests.h ] || cc -O2 -w -o sim sim.c || exit 1
./sim snap/blueme.elf "${1:-0}" "${2:-0}" "${3:-0}" "${4:-60}"
