// While the flash is written, nothing may run from it. The SDK stops the other core
// altogether for that. Here the interrupt of softwire.c goes on: it is in RAM, and the
// car does not wait.
#include "hardware/irq.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "pico/flash.h"
#include "pico/stdlib.h"

static volatile bool wanted, waiting, ready;
static uint32_t irq;

static void __no_inline_not_in_flash_func(wait_here)(void) { // core 1
	while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS) (void)sio_hw->fifo_rd;
	sio_hw->fifo_st = 0xff;
	if (!wanted) return;
	waiting = true;
	__dmb();
	while (wanted) {}
	waiting = false;
}

static bool init(bool on) {
	if (!on || !get_core_num()) return false;
	irq_set_exclusive_handler(SIO_IRQ_PROC1, wait_here);
	irq_set_priority(SIO_IRQ_PROC1, 0x40); // before everything but softwire.c
	irq_set_enabled(SIO_IRQ_PROC1, true);
	ready = true;
	return true;
}

static int enter(uint32_t ms) {
	if (get_core_num() || !ready) return PICO_ERROR_NOT_PERMITTED;
	wanted = true;
	__dmb();
	sio_hw->fifo_wr = 1;
	__sev();
	uint32_t t = time_us_32();
	while (!waiting) if (time_us_32() - t > ms * 1000) { wanted = false; return PICO_ERROR_TIMEOUT; }
	irq = save_and_disable_interrupts();
	return PICO_OK;
}

static int leave(uint32_t ms) {
	wanted = false;
	restore_interrupts(irq);
	uint32_t t = time_us_32();
	while (waiting) if (time_us_32() - t > ms * 1000) return PICO_ERROR_TIMEOUT;
	return PICO_OK;
}

flash_safety_helper_t *get_flash_safety_helper(void) {
	static flash_safety_helper_t helper = {init, enter, leave};
	return &helper;
}
