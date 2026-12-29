#include "iso.h"

#include "audio.h"
#include "hardware/irq.h"
#include "hardware/structs/usb.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include "tusb.h"
#include "portable/raspberrypi/rp2040/rp2040_usb.h"

// The end of the USB memory, TinyUSB takes its share from the beginning.
#define OFFSET 0xe00
#define SIZE 256
#define SIZE_CODE (1u << 27) // distance of the buffers: 256 bytes
#define EP1_IN (1u << 2)     // in BUFF_STATUS

volatile bool iso_running;
volatile uint32_t iso_at, iso_empty;
static uint8_t next; // the buffer that will be free first

static volatile uint16_t *half(uint8_t b) { return (volatile uint16_t *)&usb_dpram->ep_buf_ctrl[1].in + b; }

static void __not_in_flash_func(fill)(uint8_t b, uint16_t extra) {
	static uint32_t __aligned(4) packet[48];
	uint32_t n = audio_packet((uint8_t *)packet);
	volatile uint32_t *to = (volatile uint32_t *)((uint8_t *)usb_dpram + OFFSET + b * SIZE);
	for (uint32_t i = 0; i < (n + 3) / 4; i++) to[i] = packet[i];
	uint16_t v = USB_BUF_CTRL_FULL | n | extra; // isochronous is always DATA0
	if (b) v |= SIZE_CODE >> 16;
	*half(b) = v;
	__dmb();
	busy_wait_at_least_cycles(24); // the USB side has a slower clock: AVAIL has to come after the rest
	*half(b) = v | USB_BUF_CTRL_AVAIL;
	iso_at = time_us_32();
}

static void __not_in_flash_func(refill)(void) {
	if (!iso_running) return;
	if (!((*half(0) | *half(1)) & USB_BUF_CTRL_AVAIL)) iso_empty++;
	for (int i = 0; i < 2 && !(*half(next) & USB_BUF_CTRL_AVAIL); i++) {
		fill(next, 0);
		next ^= 1;
	}
}

static void __not_in_flash_func(handler)(void) {
	// TinyUSB must not get to see it, it would panic. The bit comes back at once if both
	// buffers are done, and late if a packet was on its way when we stopped.
	while (usb_hw->buf_status & EP1_IN) {
		hw_clear_alias(usb_hw)->buf_status = EP1_IN;
		refill();
	}
}

// A packet may also end after that loop and before TinyUSB looks, which would then
// panic: "Can't continue xfer on inactive ep". Needs -Wl,--wrap=hw_endpoint_xfer_continue
volatile uint32_t iso_caught; // for the test only
bool __real_hw_endpoint_xfer_continue(struct hw_endpoint *ep);
bool __not_in_flash_func(__wrap_hw_endpoint_xfer_continue)(struct hw_endpoint *ep) {
	if (ep->active) return __real_hw_endpoint_xfer_continue(ep);
	iso_caught++;
	refill();
	return false;
}

// After a bus reset TinyUSB's interrupt has emptied its endpoints, while its task still
// handles what happened before: a new transfer now would panic, "ep was already available".
// Needs -Wl,--wrap=dcd_edpt_xfer
bool __real_dcd_edpt_xfer(uint8_t rhport, uint8_t ep, uint8_t *data, uint16_t n);
bool __wrap_dcd_edpt_xfer(uint8_t rhport, uint8_t ep, uint8_t *data, uint16_t n) {
	bool on = irq_is_enabled(USBCTRL_IRQ);
	irq_set_enabled(USBCTRL_IRQ, false); // no reset in between, but softwire.c goes on
	unsigned i = (ep & 15) - 1;
	bool open = !(ep & 15) || (ep & 0x80 ? usb_dpram->ep_ctrl[i].in : usb_dpram->ep_ctrl[i].out) & EP_CTRL_ENABLE_BITS;
	bool ok = open && __real_dcd_edpt_xfer(rhport, ep, data, n);
	irq_set_enabled(USBCTRL_IRQ, on);
	return ok;
}

void iso_stop(void) {
	irq_set_enabled(USBCTRL_IRQ, false); // not all of them: softwire.c cannot wait
	iso_running = false;
	usb_dpram->ep_ctrl[0].in = 0;
	usb_dpram->ep_buf_ctrl[1].in = 0;
	hw_clear_alias(usb_hw)->buf_status = EP1_IN;
	irq_set_enabled(USBCTRL_IRQ, true);
}

void iso_start(void) {
	iso_stop();
	irq_set_enabled(USBCTRL_IRQ, false); // not all of them: softwire.c cannot wait
	next = 0;
	fill(0, USB_BUF_CTRL_SEL); // begin with buffer 0
	fill(1, 0);
	usb_dpram->ep_ctrl[0].in = EP_CTRL_ENABLE_BITS | EP_CTRL_DOUBLE_BUFFERED_BITS | EP_CTRL_INTERRUPT_PER_BUFFER |
		(uint32_t)TUSB_XFER_ISOCHRONOUS << EP_CTRL_BUFFER_TYPE_LSB | OFFSET;
	iso_running = true;
	irq_set_enabled(USBCTRL_IRQ, true);
}

// Handlers of the same rank run in reverse order, so this one comes before TinyUSB's.
void iso_init(void) { irq_add_shared_handler(USBCTRL_IRQ, handler, PICO_SHARED_IRQ_HANDLER_HIGHEST_ORDER_PRIORITY); }
