// The real thing: music from the phone.
#include "bt.h"
#include "hardware/clocks.h"
#include "log.h"
#include "pico/cyw43_arch.h"
#include "program.h"

void program_clock(void) { set_sys_clock_khz(192000, true); } // a multiple of 48, for softwire.c
void program_start(void) {
	cyw43_thread_enter();
	bt_load_name();
	bt_start();
	cyw43_thread_exit();
}
void program_work(void) {}
void program_button(void) { bt_allow_pairing(); }
