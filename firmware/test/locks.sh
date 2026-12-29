#!/bin/sh
# While soft_lock() keeps the interrupt of softwire.c out, nothing may run from flash: it takes too
# long, and the car gives up. This looks for calls of soft_lock in the finished program that come
# from there. Argument: the .elf
arm-none-eabi-objdump -d --no-show-raw-insn "$1" | awk '
	/^[0-9a-f]+ <.*>:$/ { at = $1; name = $2 }
	/bl?\t.*soft_(lock|unlock)(_veneer)?>|b\.n\t.*soft_(lock|unlock)>/ && at ~ /^1/ && name !~ /veneer/ { print "in flash: " name; bad = 1 }
	END { print bad ? "locked stretches: ERROR" : "locked stretches: all good, never from flash"; exit bad }'
