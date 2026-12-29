// ipod-bt for the Raspberry Pi Pico W: a Bluetooth receiver that a car takes
// for an iPod.  Core 0: Bluetooth and the iPod protocol. Core 1: USB and sound.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "bt.h"
#include "config.h"
#include "hardware/clocks.h"
#include "hardware/exception.h"
#include "hardware/watchdog.h"
#include "iap.h"
#include "log.h"
#include "pico/bootrom.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "usb.h"
#include "bridge.h"
#include "button.h"
#include "program.h"
#include "serial.h"
#if !IPOD_ONLY
#include "softwire.h"
#endif

#if IPOD_ONLY // no adapter
bool serial_driver(void) { return false; }
void bridge_output(const uint8_t *p, size_t n) { (void)p, (void)n; }
#endif

static char serial[17];
static volatile uint32_t core1_alive;
static uint32_t core1_stack[2048];

// ---- for iap.c

uint32_t iap_now(void) { return to_ms_since_boot(get_absolute_time()); }

void iap_log(const char *format, ...) {
	char b[80];
	va_list ap;
	va_start(ap, format);
	vsnprintf(b, sizeof b, format, ap);
	va_end(ap);
	log_line("%s", b);
}

// The details of a song are a dozen answers each time. The first ones tell enough.
static uint32_t details;

// The car asks for position and number of the song (1c, 1e) six times a second, for as long as it
// plays. That would fill the log in two minutes, and what goes wrong later would not be in it.
static uint32_t polls;
static bool poll(const uint8_t *p, size_t n) {
	if (n < 3 || p[0] != 4 || p[1] || p[2] < 0x1c || p[2] > 0x1f) return false;
	if (polls < 40 && ++polls == 40) log_line("iap: from here on questions about the position are not logged");
	return polls >= 40;
}

void iap_out(const uint8_t *p, size_t n) {
	static uint8_t frame[330];
	if (!usb_active()) return;
	// not the position, it is sent twice per second
	bool dull = (n > 3 && p[0] == 4 && p[2] == 0x27 && p[3] == 4) || (p[0] == 3 && p[1] == 9 && p[2] == 0);
	if (n > 2 && p[0] == 4 && p[2] == 0x43 && ++details > 60) dull = true;
	if (poll(p, n)) dull = true;
	if (!dull) log_packet(">", p, n);
	usb_send(frame, iap_wrap(frame, p, n));
}

// Called by Bluetooth's timer every 5 ms.
void main_tick(void) {
	static uint32_t session, alive, ticks;
	static uint8_t frame[2100];
	if (usb_sessions() != session) {
		session = usb_sessions();
		iap_reset();
		details = polls = 0;
	}
	for (size_t n; (n = usb_receive(frame, sizeof frame));) {
		if (n < 3 || !poll(frame + 2, n - 2)) log_packet("<", frame, n); // 55 and the length come first
		iap_frame(frame, n);
	}
	if (++ticks % 10 == 0 && usb_active()) iap_tick();
	static uint32_t late;
	if (late != audio_stats.late) {
		late = audio_stats.late;
		log_line("usb: packet of sound after %lu us, %ld us after a write", audio_stats.last_late, (int32_t)(audio_stats.late_at - audio_stats.write_at));
	}
	if (core1_alive != alive) {
		alive = core1_alive;
		watchdog_update();
	}
}

// ---- when something goes wrong: note it, start again. After three times in a
// row wait for a new program.

#define CRASH 0x43525348
static void __attribute__((noreturn)) crash(uint32_t where) {
	watchdog_hw->scratch[1] = watchdog_hw->scratch[0] == CRASH ? watchdog_hw->scratch[1] + 1 : 1;
	watchdog_hw->scratch[0] = CRASH;
	watchdog_hw->scratch[2] = where;
	watchdog_hw->scratch[3] = get_core_num();
	watchdog_reboot(0, 0, 0);
	for (;;) tight_loop_contents();
}
// The SDK and TinyUSB come here when something is impossible. After the restart the log says what.
void __attribute__((noreturn)) app_panic(const char *format, ...) {
	va_list ap;
	va_start(ap, format);
	if (format && format[0] == '%' && format[1] == 's') format = va_arg(ap, const char *);
	va_end(ap);
	watchdog_hw->scratch[5] = (uint32_t)format;
	crash((uint32_t)__builtin_return_address(0));
}
static void __attribute__((naked)) hard_fault(void) {
	__asm volatile("mrs r0, msp\nldr r0, [r0, #24]\nldr r1, =crash_at\nbx r1\n");
}
void __attribute__((used)) crash_at(uint32_t pc) { watchdog_hw->scratch[5] = 0; crash(pc); }

// The light tells how far it got: off and on slowly: no car. Two blinks: the car has
// seen us. Fast: they talk. Steady: sound, or for the adapter: certificate read.
static void light(void) {
	static bool lit;
	static uint32_t at;
	uint32_t t = iap_now();
	if (t - at < 50) return;
	at = t;
	bool on;
	if (bt_pairing()) on = t / 500 & 1; // half a second each: a new phone may come
	else if (usb_streaming() || bridge_complete()) on = true;
	else if (iap_engaged() || bridge_answers()) on = t / 100 & 1;
	else if (usb_active() || serial_driver()) on = t % 1500 < 100 || (t % 1500 > 250 && t % 1500 < 350);
	else on = t % 2000 < 100;
	if (on != lit) board_light(lit = on);
}

static void core1(void) {
	flash_safe_execute_core_init();
	audio_init();
	usb_init(serial);
	for (;;) {
		core1_alive++;
		usb_work();
		audio_work();
	}
}

int main(void) {
	program_clock();
	bool watchdog = watchdog_caused_reboot();
	uint32_t crashed = watchdog_hw->scratch[0] == CRASH ? watchdog_hw->scratch[1] : 0;
	if (crashed >= 3) {
		watchdog_hw->scratch[0] = 0;
		reset_usb_boot(0, 0);
	}
	exception_set_exclusive_handler(HARDFAULT_EXCEPTION, hard_fault);
	log_init();
	bool hung = watchdog_hw->reason & WATCHDOG_REASON_TIMER_BITS; // nobody fed it, that is no crash
	if (crashed && !hung) log_line("crashed at %08lx on core %lu", watchdog_hw->scratch[2], watchdog_hw->scratch[3]);
	else if (watchdog) log_line("restarted by the watchdog");
	uint32_t why = watchdog_hw->scratch[5];
	if (crashed && !hung && why >= XIP_BASE && why < XIP_BASE + 0x180000) log_line("panic: %.80s", (const char *)why);
	watchdog_hw->scratch[5] = 0;
	log_line("clock %lu MHz", (unsigned long)clock_get_hz(clk_sys) / 1000000);

	pico_unique_board_id_t id;
	pico_get_unique_board_id(&id);
	snprintf(serial, sizeof serial, "000A2700%02X%02X%02X%02X", id.id[4], id.id[5], id.id[6], id.id[7]);
	iap_init(bt_name(), serial);

#if !IPOD_ONLY
	softwire_init(); // takes its PIO before the radio does
#endif
	// USB first: the car should not have to wait for Bluetooth
	multicore_launch_core1_with_stack(core1, core1_stack, sizeof core1_stack);
	watchdog_enable(8000, true);
	board_init_light();
	watchdog_update();
	program_start();

	uint32_t start = iap_now();
	for (;;) {
		sleep_ms(2);
		button_work();
		light();
		program_work();
		if (crashed && iap_now() - start > 60000) crashed = 0, watchdog_hw->scratch[0] = 0;
		log_save();
	}
}
