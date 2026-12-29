// The BOOTSEL button. It sits on the wire that selects the flash, so for a moment
// nothing may run from there: about 0.1 ms, iso.c has more than that in reserve.
#include "button.h"

#include "hardware/gpio.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "log.h"
#include "pico/flash.h"
#include "pico/stdlib.h"
#include "program.h"
#include "usb.h"

#define LONG_PRESS 3000 // ms

static void __no_inline_not_in_flash_func(read_button)(void *result) {
	const uint CS = 1;
	hw_write_masked(&ioqspi_hw->io[CS].ctrl, GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB, IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
	for (volatile int i = 0; i < 1000; ++i) {}
	*(bool *)result = !(sio_hw->gpio_hi_in & (1u << CS));
	hw_write_masked(&ioqspi_hw->io[CS].ctrl, GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB, IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
}

void button_work(void) {
	static uint32_t looked, since;
	static bool down, used;
	uint32_t t = to_ms_since_boot(get_absolute_time());
	if (t - looked < (usb_streaming() ? 250 : 100)) return;
	looked = t;
	bool pressed = false;
	// Bluetooth must not run on this core while the other one is stopped
	uint32_t irq = save_and_disable_interrupts();
	int result = flash_safe_execute(read_button, &pressed, 50);
	restore_interrupts(irq);
	if (result != PICO_OK) return;
	if (pressed && !down) since = t, used = false;
	if (pressed && !used && t - since >= LONG_PRESS) {
		used = true;
		log_line("button: disk with the logs");
		static usb_mode_t before;
		if (usb_mode() == MODE_DISK) usb_set_mode(before);
		else before = usb_mode(), usb_set_mode(MODE_DISK);
	}
	if (!pressed && down && !used) program_button();
	down = pressed;
}
