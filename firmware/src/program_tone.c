// For the emulator, which has no radio: a tone instead of a phone.
#include "bt.h"
#include "hardware/clocks.h"
#include "log.h"
#include "program.h"

void program_clock(void) { set_sys_clock_khz(192000, true); } // a multiple of 48, for softwire.c
void program_start(void) { bt_start(); }
void program_work(void) {}
void program_button(void) { log_line("======== MARK (button) ========"); }
