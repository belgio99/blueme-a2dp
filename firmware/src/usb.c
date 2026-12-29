#include "usb.h"

#include <string.h>

#include "audio.h"
#include "bridge.h"
#include "bt.h"
#include "iso.h"
#include "device/usbd_pvt.h"
#include "hardware/irq.h"
#include "hardware/watchdog.h"
#include "hardware/sync.h"
#include "hardware/structs/usb.h"
#include "log.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "tusb.h"
#include "serial.h"

// Descriptors of the iPod as in ../ipod-gadget/gadget/ipod.h, at full speed. What the
// car makes of them: ../../docs/usb-requirements.md

#define EP_AUDIO 0x81 // iso.c
#define EP_HID 0x82

#define DEVICE(version, vendor, product, release, serial_index, power) { \
	.bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = version, \
	.bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .idVendor = vendor, .idProduct = product, .bcdDevice = release, \
	.iManufacturer = 1, .iProduct = 2, .iSerialNumber = serial_index, .bNumConfigurations = 1 }
static const tusb_desc_device_t apple = DEVICE(0x0200, 0x05ac, 0x1261, 0x0001, 3, 0);
static const tusb_desc_device_t disk = DEVICE(0x0200, 0x2e8a, 0x000a, 0x0100, 3, 0);

#define LE16(v) (v) & 0xff, (v) >> 8
#define HZ(v) (v) & 0xff, (v) >> 8 & 0xff, (v) >> 16

#define EP_MSC_IN 0x83
#define EP_MSC_OUT 0x03
static const uint8_t disk_config[] = { // with the logs, for a PC
	9, 2, LE16(32), 1, 1, 0, 0x80, 50,
	9, 4, 0, 0, 2, 8, 6, 0x50, 0,
	7, 5, EP_MSC_IN, 2, LE16(64), 0,
	7, 5, EP_MSC_OUT, 2, LE16(64), 0,
};

static const uint8_t hid_report[] = {
	0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01, 0x75, 0x08, 0x26, 0x80, 0x00, 0x15, 0x00, 0x09, 0x01, 0x85, 0x01, 0x95, 0x0c,
	0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x02, 0x95, 0x0e, 0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x03, 0x95, 0x14, 0x82, 0x02,
	0x01, 0x09, 0x01, 0x85, 0x04, 0x95, 0x3f, 0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x05, 0x95, 0x08, 0x92, 0x02, 0x01, 0x09,
	0x01, 0x85, 0x06, 0x95, 0x0a, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85, 0x07, 0x95, 0x0e, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85,
	0x08, 0x95, 0x14, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85, 0x09, 0x95, 0x3f, 0x92, 0x02, 0x01, 0xc0,
};

// The three interfaces of the iPod, the first of them with number n.
#define HID_DESC 9, 0x21, 0x01, 0x01, 0, 1, 0x22, LE16(sizeof hid_report)
#define IPOD(n) \
	9, 4, n, 0, 0, 1, 1, 0, 0,                    /* audio control */ \
	9, 0x24, 1, LE16(0x0100), LE16(30), 1, n + 1, \
	12, 0x24, 2, 1, LE16(0x0201), 2, 2, LE16(3), 0, 0, \
	9, 0x24, 3, 2, LE16(0x0101), 1, 1, 0, \
	9, 4, n + 1, 0, 0, 1, 2, 0, 0,                /* audio stream, off */ \
	9, 4, n + 1, 1, 1, 1, 2, 0, 0,                /* and on */ \
	7, 0x24, 1, 2, 1, LE16(1), \
	35, 0x24, 2, 1, 2, 2, 16, 9, HZ(8000), HZ(11025), HZ(12000), HZ(16000), HZ(22050), HZ(24000), HZ(32000), HZ(44100), HZ(48000), \
	9, 5, EP_AUDIO, 1, LE16(192), 1, 0, 0, \
	7, 0x25, 1, 1, 0, LE16(0), \
	9, 4, n + 2, 0, 1, 3, 0, 0, 0,                /* HID, that is iAP */ \
	HID_DESC, \
	7, 5, EP_HID, 3, LE16(64), 1

// One configuration only: with more of them the car would look for a disk first.
static const uint8_t ipod_config[] = {
	9, 2, LE16(149), 3, 1, 0, 0xc0, 50,
	IPOD(0),
};
_Static_assert(sizeof ipod_config == 149 && sizeof disk_config == 32 && sizeof hid_report == 96, "descriptor");

static const struct {
	const char *name;
	const tusb_desc_device_t *device;
	const uint8_t *config;
	bool ipod;
	const char *maker, *product;
} modes[] = {
	[MODE_IPOD] = {"iPod", &apple, ipod_config, true, "Apple Inc.", "iPod"},
	[MODE_DISK] = {"disk with the logs", &disk, disk_config, false, "Pico", "Blue&Me log"},
};
static volatile usb_mode_t mode, wanted;
usb_mode_t usb_mode(void) { return mode; }
void usb_set_mode(usb_mode_t m) { wanted = m; }

static const char *serial_number;

static volatile bool seen;
bool usb_seen(void) { return seen; }
uint8_t const *tud_descriptor_device_cb(void) {
	seen = true;
	return (const uint8_t *)modes[mode].device;
}
uint8_t const *tud_descriptor_configuration_cb(uint8_t index) { return index ? NULL : modes[mode].config; }
uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t lang) {
	static uint16_t s[33];
	(void)lang;
	const char *const strings[] = {NULL, modes[mode].maker, modes[mode].product, serial_number};
	if (index >= sizeof strings / sizeof *strings) return NULL;
	uint8_t n = 0;
	if (index == 0) s[++n] = 0x0409;
	else for (const char *p = strings[index]; *p && n < 32; p++) s[++n] = (uint8_t)*p;
	s[0] = TUSB_DESC_STRING << 8 | (2 * n + 2);
	return s;
}

// ---- reports: one writer and one reader each, on different cores

typedef struct { uint8_t len, data[64]; } report_t;
#define QUEUE 64
typedef struct { report_t r[QUEUE]; volatile uint32_t w, rd; } queue_t_;
static queue_t_ from_car, to_car;

static bool put(queue_t_ *q, const uint8_t *data, uint8_t len) {
	uint32_t w = q->w;
	if (w - q->rd >= QUEUE) return false;
	memcpy(q->r[w % QUEUE].data, data, len);
	q->r[w % QUEUE].len = len;
	__dmb();
	q->w = w + 1;
	return true;
}

// Reports of ours, and those of the car: payload after ID and link control byte.
static const uint8_t in_sizes[] = {11, 13, 19, 62}, out_sizes[] = {7, 9, 13, 19, 62}; // IDs from 1 and 5

void usb_send(const uint8_t *f, size_t len) {
	for (size_t done = 0; done < len;) {
		size_t left = len - done, id = 0;
		while (id < 3 && in_sizes[id] < left) id++;
		size_t n = MIN(left, in_sizes[id]);
		uint8_t r[64] = {id + 1, (done ? 1 : 0) | (n < left ? 2 : 0)}; // continues, more to follow
		memcpy(r + 2, f + done, n);
		done += n;
		absolute_time_t limit = make_timeout_time_ms(20);
		while (!put(&to_car, r, in_sizes[id] + 2))
			if (!usb_active() || time_reached(limit)) return;
	}
}

size_t usb_receive(uint8_t *out, size_t max) {
	static uint8_t buf[2100];
	static size_t n;
	while (from_car.rd != from_car.w) {
		__dmb();
		report_t *r = &from_car.r[from_car.rd % QUEUE];
		uint8_t id = r->data[0], link = r->data[1];
		size_t size = r->len > 2 && id >= 5 && id <= 9 ? MIN(out_sizes[id - 5], r->len - 2) : 0;
		if (!(link & 1)) n = 0;
		if (n + size <= sizeof buf) memcpy(buf + n, r->data + 2, size), n += size;
		__dmb();
		from_car.rd++;
		if (!(link & 2)) {
			size_t len = MIN(n, max);
			memcpy(out, buf, len);
			n = 0;
			return len;
		}
	}
	return 0;
}

// ---- driver of the three iPod interfaces

static volatile uint32_t sessions;
static volatile bool active;
static uint8_t alt;
static uint8_t __aligned(4) hid_buf[64], control_buf[256];

uint32_t usb_sessions(void) { return sessions; }
bool usb_active(void) { return active; }
bool usb_streaming(void) {
	uint32_t at = iso_at; // first this, then the time
	return iso_running && time_us_32() - at < 50000;
}
uint32_t usb_audio_at(void) { return iso_at; }

static void ipod_reset(uint8_t rhport) {
	(void)rhport;
	if (active) {
		active = false;
		sessions++;
		log_line("usb: the car is gone");
	}
	alt = 0;
	iso_stop();
	audio_streaming(false);
	to_car.rd = to_car.w;
}
static void ipod_init(void) {}

static uint16_t ipod_open(uint8_t rhport, tusb_desc_interface_t const *itf, uint16_t max) {
	(void)max;
	switch (itf->bInterfaceClass) {
	case TUSB_CLASS_AUDIO:
		if (itf->bInterfaceSubClass == 1) return 9 + 30;
		usbd_edpt_iso_alloc(rhport, EP_AUDIO, 64); // it belongs to iso.c, but TinyUSB has to know it
		return 9 + 9 + 7 + 35 + 9 + 7;
	case TUSB_CLASS_HID:
		usbd_edpt_open(rhport, (tusb_desc_endpoint_t const *)((uint8_t const *)itf + 9 + 9));
		active = true;
		sessions++;
		log_line("usb: the car selected the iPod");
		return 9 + 9 + 7;
	}
	return 0;
}

static bool ipod_control(uint8_t rhport, uint8_t stage, tusb_control_request_t const *q) {
	if (stage == CONTROL_STAGE_DATA && q->bmRequestType == 0x21 && q->bRequest == 9) { // SET_REPORT: from the car
		if (!put(&from_car, control_buf, MIN(q->wLength, 64))) log_line("usb: lost a report");
		return true;
	}
	if (stage != CONTROL_STAGE_SETUP) return true;

	if (q->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD) {
		uint8_t itf = modes[mode].ipod ? q->wIndex & 0xff : 0xff; // 0 to 2, of the iPod
		switch (q->bRequest) {
		case TUSB_REQ_SET_INTERFACE: {
			if (itf == 1) {
				bool on = q->wValue == 1;
				if (on) {
					audio_streaming(true);
					iso_start();
				} else {
					iso_stop();
					audio_streaming(false);
				}
				alt = on;
				log_line("usb: the car %s", on ? "wants sound" : "wants no sound");
			}
			return tud_control_status(rhport, q);
		}
		case TUSB_REQ_GET_INTERFACE:
			control_buf[0] = itf == 1 ? alt : 0;
			return tud_control_xfer(rhport, q, control_buf, 1);
		case TUSB_REQ_GET_DESCRIPTOR:
			if (itf == 2 && q->wValue >> 8 == 0x22) log_line("usb: the car reads the description of the iPod");
			if (itf == 2 && q->wValue >> 8 == 0x22) return tud_control_xfer(rhport, q, (void *)(uintptr_t)hid_report, sizeof hid_report);
			if (itf == 2 && q->wValue >> 8 == 0x21) return tud_control_xfer(rhport, q, (void *)(uintptr_t)&ipod_config[149 - 16], 9);
		}
		return false;
	}
	if (!modes[mode].ipod || q->wLength > sizeof control_buf) return false;
	if (q->bmRequestType == 0x21 || q->bmRequestType == 0xa1) { // HID
		switch (q->bRequest) {
		case 0x09: return tud_control_xfer(rhport, q, control_buf, q->wLength);
		case 0x0a: return tud_control_status(rhport, q);
		case 0x01:
			memset(control_buf, 0, q->wLength);
			return tud_control_xfer(rhport, q, control_buf, q->wLength);
		}
	}
	if (q->bmRequestType == 0x22) log_line("usb: the car sets the sample rate");
	if (q->bmRequestType == 0x22) return tud_control_xfer(rhport, q, control_buf, q->wLength); // sampling rate, there is only one
	if (q->bmRequestType == 0xa2) {
		static const uint8_t rate[] = {HZ(44100)};
		memset(control_buf, 0, q->wLength);
		memcpy(control_buf, rate, MIN(q->wLength, 3));
		return tud_control_xfer(rhport, q, control_buf, q->wLength);
	}
	return false;
}

static bool ipod_xfer(uint8_t rhport, uint8_t ep, xfer_result_t result, uint32_t n) { (void)rhport, (void)ep, (void)result, (void)n; return true; }

static const usbd_class_driver_t driver = {
	.name = "iPod", .init = ipod_init, .reset = ipod_reset, .open = ipod_open,
	.control_xfer_cb = ipod_control, .xfer_cb = ipod_xfer,
};
usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count) { *count = 1; return &driver; }

// ---- what Apple devices do beyond the standard, and access for the developer

#define DEBUG_REQUEST 0xb7 // 1 bootloader, 2 restart, 3 log, 4 sound, 5 stay plugged in
static volatile bool stay_wanted;
#define DEBUG_MAGIC 0x6970
#ifdef IPOD_AT_ONCE
#define NO_DISK 1 // at the computer: loaded without the disk, which macOS complains about each time
#else
#define NO_DISK 0
#endif
#if !IPOD_ONLY
// The same through the adapter, which is there also when the iPod is not. Size of the answer, or -1.
static volatile bool parked;
static volatile uint32_t asked_at;
int usb_debug(uint16_t index, uint8_t *answer, uint32_t max) {
	static uint32_t pos;
	asked_at = to_ms_since_boot(get_absolute_time());
	if (index == 1) reset_usb_boot(0, NO_DISK);
	if (index == 2) watchdog_reboot(0, 0, 0);
	if (index == 5) stay_wanted = true;
	if (index >= 16 && index < 16 + 7) { // the logs of earlier starts, piece by piece
		static uint32_t at[7];
		uint32_t age = index - 16, len = 0;
		const uint8_t *old = log_slot(age, &len);
		uint32_t n = old && at[age] < len ? MIN(max, len - at[age]) : 0;
		if (n) memcpy(answer, old + at[age], n);
		at[age] += n;
		return n;
	}
	if (index == 7) { extern volatile bool usb_replug_test; usb_replug_test = true; return 0; }
	if (index == 6) { // the state of the controller, for when the iPod does not answer
		uint32_t v[] = {usb_hw->dev_addr_ctrl, usb_hw->main_ctrl, usb_hw->sie_ctrl, usb_hw->sie_status, usb_hw->intr, usb_hw->inte, usb_hw->ints,
			usb_hw->buf_status, usb_hw->ep_stall_arm, usb_hw->abort, usb_hw->abort_done, usb_hw->phy_direct, usb_hw->phy_direct_override, usb_hw->muxing, usb_hw->pwr,
			usb_dpram->ep_buf_ctrl[0].in, usb_dpram->ep_buf_ctrl[0].out, usb_dpram->ep_buf_ctrl[1].in, usb_dpram->ep_buf_ctrl[2].in,
			*(io_rw_32 *)(PPB_BASE + M0PLUS_NVIC_ISER_OFFSET), *(io_rw_32 *)(PPB_BASE + M0PLUS_NVIC_ISPR_OFFSET), parked, mode, active, usb_hw->sof_rd,
			((uint32_t *)usb_dpram->setup_packet)[0], ((uint32_t *)usb_dpram->setup_packet)[1]};
		memcpy(answer, v, sizeof v);
		return sizeof v;
	}
	if (index != 3) return index == 5 ? 0 : -1;
	if (log_end() - pos > 12000) pos = log_end() - 12000;
	uint32_t n = log_read(pos, answer, max);
	pos += n;
	return n;
}
#endif
bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *q) {
	if (q->bRequest == DEBUG_REQUEST && q->wValue == DEBUG_MAGIC) {
		if (q->bmRequestType == 0x40 && stage == CONTROL_STAGE_ACK) {
			if (q->wIndex == 1) reset_usb_boot(0, NO_DISK);
			if (q->wIndex == 2) watchdog_reboot(0, 0, 0);
			if (q->wIndex == 5) stay_wanted = true;
		}
		if (stage != CONTROL_STAGE_SETUP) return true;
		if (q->bmRequestType == 0x40) return tud_control_status(rhport, q);
		static uint32_t pos;
		if (q->wIndex == 3) { // next piece of the log
			if (log_end() - pos > 12000) pos = log_end() - 12000;
			uint32_t n = log_read(pos, control_buf, MIN(q->wLength, sizeof control_buf));
			pos += n;
			return tud_control_xfer(rhport, q, control_buf, n);
		}
		if (q->wIndex == 4) return tud_control_xfer(rhport, q, (void *)(uintptr_t)&audio_stats, MIN(q->wLength, sizeof audio_stats));
		return false;
	}
	if (stage != CONTROL_STAGE_SETUP) return true;
	log_line("usb: request %02x %02x value %04x index %04x", q->bmRequestType, q->bRequest, q->wValue, q->wIndex);
	// "You may draw so much current" is the only one an iPod classic accepts
	if (q->bmRequestType == 0x40 && q->bRequest == 0x40 && q->wLength == 0) return tud_control_status(rhport, q);
	return false;
}

void tud_umount_cb(void) { ipod_reset(0); }
// After a pause the car goes on where it was, or starts all over with a reset.
void tud_suspend_cb(bool wakeup) { (void)wakeup; log_line("usb: the car suspends the bus"); }

// ---- TinyUSB runs in an interrupt of low priority, so that decoding does not
// delay the next packet of sound. It has to be ready within 1 ms.

static uint8_t soft_irq;
#if !IPOD_ONLY
#include "soft.h"
#include "softwire.h"
static void soft_plugs(uint32_t t), report(uint32_t t);
// The controller sometimes stops hearing the bus, while softwire.c still does. That is
// RP2040-E15: some computers and hubs damage a packet at the end of a frame, and only a restart helps.
static void native_check(uint32_t t) {
	static uint32_t frame, heard, at, packets;
	static bool ever;
	if (usb_hw->sof_rd != frame) {
		ever = true;
		if (heard) log_line("usb: the controller hears again, after %lu ms", t - heard), heard = 0;
		frame = usb_hw->sof_rd, at = t, packets = softwire_stats.packets;
		return;
	}
	if (t - at < 5 || softwire_stats.packets - packets < 5) return; // the car sleeps
	if (!heard) {
		heard = at ? at : 1;
		log_line("usb: the controller is deaf for %lu ms: sie %08lx ints %lx phy %05lx/%lx address %lx", t - at, usb_hw->sie_status, usb_hw->intr, usb_hw->phy_direct, usb_hw->phy_direct_override, usb_hw->dev_addr_ctrl);
	}
	if (ever && t - heard > 1500) watchdog_reboot(0, 0, 0); // the log is saved by now
}
#endif
static void soft_handler(void) {
#if !IPOD_ONLY
	uint32_t t = to_ms_since_boot(get_absolute_time());
	if (mode == MODE_IPOD) native_check(t);
#ifdef IPOD_AT_ONCE // at the computer: whoever gets lost there comes back by himself
	if ((int32_t)(t - asked_at) > 40000) reset_usb_boot(0, NO_DISK);
#endif
	if (mode == MODE_IPOD) soft_work(t), soft_plugs(t), softwire_check(), report(t);
#endif
	tud_task();
	if (active && to_car.rd != to_car.w && usbd_edpt_ready(0, EP_HID)) {
		__dmb();
		report_t *r = &to_car.r[to_car.rd % QUEUE];
		uint8_t len = r->len;
		memcpy(hid_buf, r->data, len);
		to_car.rd++;
		usbd_edpt_xfer(0, EP_HID, hid_buf, len);
	}
}
static void usb_happened(void) { irq_set_pending(soft_irq); }

static bool attached;
static uint32_t attach_at; // ms
static volatile bool stay; // somebody at a computer wants no surprises

#if !IPOD_ONLY
static bool bus_alive(uint32_t t) { // there is a new frame every ms, unless the car sleeps
	static uint32_t frame, at;
	if (usb_hw->sof_rd != frame) frame = usb_hw->sof_rd, at = t;
	return t - at < 100;
}

// One Pico is both: the hub and the adapter are in soft.c, and the iPod here waits
// at an address nobody uses until the hub hands it to the car.
#include "device/dcd.h"
#include "soft.h"
#include "softwire.h"
#define PARKING 127
static volatile bool parked, begin_again;

void soft_native_park(void) {
	if (parked) return;
	parked = true;
	usb_hw->dev_addr_ctrl = PARKING;
	ipod_reset(0);
}
void soft_native_reset(void) { // as if the bus had been reset, but only for us
	irq_set_enabled(USBCTRL_IRQ, false);
	dcd_edpt_close_all(0); // gives the USB memory back, too
	parked = false;
	usb_hw->dev_addr_ctrl = 0;
	irq_set_enabled(USBCTRL_IRQ, true);
	dcd_event_bus_reset(0, TUSB_SPEED_FULL, false);
}

// Around TinyUSB's own handler, which listens to address 0 after a reset.
static void __not_in_flash_func(before_tinyusb)(void) {
	if (mode == MODE_IPOD && usb_hw->ints & USB_INTS_BUS_RESET_BITS) {
		parked = true;
		soft_bus_reset();
		begin_again = true;
	}
}
static void __not_in_flash_func(after_tinyusb)(void) { if (parked) usb_hw->dev_addr_ctrl = PARKING; }

// How the software does on the wire: every 5 seconds in the first two minutes, then rarely.
static void report(uint32_t t) {
	static uint32_t at, tokens;
	if (t - at < (t < 120000 ? 5000 : 60000) || softwire_stats.tokens == tokens) return;
	at = t, tokens = softwire_stats.tokens;
	softwire_stats_t s = *(const softwire_stats_t *)&softwire_stats;
	log_line("wire: %lu packets, %lu for us, %lu answers with data, %lu confirmed, %lu not, %lu damaged (last %08lx), %lu too late, %lu stuck, last not confirmed %08lx",
		s.packets, s.tokens, s.answers, s.acks, s.lost, s.bad, s.bad_was, s.slow, s.stuck, s.lost_was);
}

// The car tries to connect once, at the moment the iPod appears, and never again. The
// adapter has to be ready by then. So: first the adapter, then the iPod, and if there is
// no sound the iPod comes out and in again. See ../../docs/connection.md.
volatile bool usb_replug_test;
static volatile bool replug; // see attach
// The last questions before the car stopped asking: how many us before the very last one, and what
// a: for the adapter, h: hub or other, s: not for us, L: too late, X: stuck
static void last_words(void) {
	static char l[170];
	uint32_t all[32], n = softwire_last_n, last = 0;
	for (int i = 0; i < 32; i++) all[i] = softwire_last[(n + i) % 32];
	for (int i = 0; i < 32; i++) if ((all[i] & 7) == 1) last = all[i];
	int k = 0;
	for (int i = 8; i < 32 && k < 150; i++) k += snprintf(l + k, sizeof l - k, "%ld%c ", (long)((int32_t)(all[i] - last) >> 3), "?ahsLXE?"[all[i] & 7]);
	log_line("last questions: %s", l);
}

#define ADAPTER_STAYS 0 // ms after the sound has started. While it is there the car asks it all the time
static void soft_plugs(uint32_t t) {
	static enum { ADAPTER_FIRST, IPOD_IN, PLAYING, REST } stage;
	static uint32_t since, enabled_at, heard_at;
	static unsigned tries;
	static uint32_t polls, polled_at;
	static bool polled;
	if (mode != MODE_IPOD) return;
	bool sound = usb_streaming();
	if (begin_again) begin_again = false, stage = ADAPTER_FIRST, since = enabled_at = t, tries = 0;
	if (!bus_alive(t)) { polled_at = t; since = heard_at = enabled_at = t; return; } // the car sleeps
	if (sound) heard_at = t;
	bool wants = bt_wants_ipod();
	if (!wants && (stage == IPOD_IN || stage == PLAYING)) {
		log_line("phone gone: unplugging the iPod");
		soft_plug(IPOD_PORT, false), soft_plug(ADAPTER_PORT, false);
		stage = REST, since = t, tries = 0;
	}
	// The car asks the adapter for data from the beginning. If it stops, some answer got lost three
	// times, and it never asks again: for its driver the adapter has to come new.
	uint32_t p = soft_adapter_polls();
	if (!soft_plugged(ADAPTER_PORT)) polls = p, polled = false; // a new one, a new count
	if (p != polls) polls = p, polled_at = t, polled = !serial_port();
	static uint32_t told;
	if (polled && t - polled_at >= 2 && told != polls) told = polls, last_words();
	if ((stage == ADAPTER_FIRST || stage == IPOD_IN) && polled && !serial_port() && t - polled_at > 700) {
		tries++;
		log_line("serial: the car stopped asking, unplugging everything, next try (%u)", tries);
		polled = false;
		soft_plug(IPOD_PORT, false), soft_plug(ADAPTER_PORT, false);
		stage = REST, since = t;
	}
	switch (stage) {
	case ADAPTER_FIRST:
		// Only when it is needed: the car asks it so often that it does not survive for long
		if (!wants) { soft_plug(ADAPTER_PORT, false), since = enabled_at = t; break; }
		if (!soft_plugged(ADAPTER_PORT)) {
			// Two ways, in turn, until one works
#ifdef IPOD_AT_ONCE
			bool once_per_ms = tries % 2; // at the computer: its driver wants bulk
#else
			bool once_per_ms = !(tries % 2);
#endif
			// Too early crashes the car, too late and it has given up. A try costs 3 s: careful first.
			uint32_t wait = tries < 2 ? 150 : tries < 4 ? 100 : tries < 6 ? 60 : 40;
			if (once_per_ms) log_line("serial: try %u, one question per ms", tries + 1);
			else log_line("serial: try %u, as many questions as it likes, empty packets after %lu ms", tries + 1, wait);
			soft_adapter_kind(once_per_ms, wait);
			enabled_at = since = t;
		}
		soft_plug(ADAPTER_PORT, true);
		if (!soft_enabled(ADAPTER_PORT)) enabled_at = t;
		// The car, or a computer, may give up on the hub at the very beginning. Then only the cable helps.
		static unsigned replugs;
		if (soft_adapter_known()) replugs = 0;
		else if (t - since > 15000 && replugs < 10 && !replug) {
			replugs++;
			log_line("hub: not recognised, detaching, next try (%u)", replugs);
			replug = true, since = t;
		}
		// As soon as its driver is there: the car takes care of the iPod when it is done with it
		if (wants && ((soft_enabled(ADAPTER_PORT) && serial_driver()) || t - enabled_at > 10000 || t - since > 20000)) {
			soft_plug(IPOD_PORT, true);
			stage = IPOD_IN, since = t;
		}
		break;
	case IPOD_IN:
		if (sound) stage = PLAYING, since = t, tries = 0;
		// It asked the adapter and did not get to the end of it: nothing more will come of this try
		else if ((t - since > 15000 || (t - since > 6000 && serial_port() && !bridge_complete())) && !stay) {
			tries++;
			log_line("no sound: unplugging iPod and adapter, next try (%u)", tries);
			soft_plug(IPOD_PORT, false), soft_plug(ADAPTER_PORT, false); // for the car both may be dead
			stage = REST, since = t;
		}
		break;
	case PLAYING:
		if (alt && (int32_t)(t - since) >= ADAPTER_STAYS) soft_plug(ADAPTER_PORT, false);
		if (t - heard_at > 5000 && !stay) { // the car has given up, and does not say so
			log_line("sound lost: starting again");
			soft_plug(IPOD_PORT, false), soft_plug(ADAPTER_PORT, false);
			stage = REST, since = t;
		}
		break;
	case REST:
		if (t - since > (tries < 20 ? 2000 : 45000)) stage = ADAPTER_FIRST, since = enabled_at = t;
		break;
	}
}
#endif

void usb_init(const char *serial) {
	serial_number = serial;
	mode = wanted = MODE_IPOD;
	soft_irq = user_irq_claim_unused(true);
#if !IPOD_ONLY
	parked = true;
#endif
	irq_set_exclusive_handler(soft_irq, soft_handler);
	irq_set_priority(soft_irq, PICO_LOWEST_IRQ_PRIORITY);
	tud_init(0);
	tud_disconnect(); // not yet
	iso_init();
	irq_add_shared_handler(USBCTRL_IRQ, usb_happened, PICO_SHARED_IRQ_HANDLER_LOWEST_ORDER_PRIORITY);
#if !IPOD_ONLY
	irq_add_shared_handler(USBCTRL_IRQ, before_tinyusb, PICO_SHARED_IRQ_HANDLER_HIGHEST_ORDER_PRIORITY);
	irq_add_shared_handler(USBCTRL_IRQ, after_tinyusb, PICO_SHARED_IRQ_HANDLER_LOWEST_ORDER_PRIORITY + 1);
	softwire_start(soft_irq);
#endif
	irq_set_enabled(soft_irq, true);
	attach_at = to_ms_since_boot(get_absolute_time()) + (IPOD_ONLY ? 5000 : 200);
}

static void attach(void) {
	uint32_t t = to_ms_since_boot(get_absolute_time());
	if (stay_wanted && !stay) stay = true, log_line("usb: staying connected, this is a test");
#if !IPOD_ONLY
	if (usb_replug_test) usb_replug_test = false, replug = true;
	if (replug && mode == MODE_IPOD) {
		irq_set_enabled(soft_irq, false);
		tud_disconnect();
		ipod_reset(0);
		attached = replug = false;
		attach_at = t + 2000;
		irq_set_enabled(soft_irq, true);
	}
#endif
	if (mode != wanted) {
		irq_set_enabled(soft_irq, false);
		tud_disconnect();
		ipod_reset(0);
		mode = wanted;
#if !IPOD_ONLY
		if (mode == MODE_IPOD) softwire_start(soft_irq), parked = true;
		else softwire_stop(), parked = false;
#endif
		attached = false;
		attach_at = t + 1000; // long enough for the car to notice
		irq_set_enabled(soft_irq, true);
	}
	if (!attached && (int32_t)(t - attach_at) >= 0) {
		attached = true;
		log_line("usb: attaching as %s", modes[mode].name);
		tud_connect();
	}
}

void usb_work(void) {
	attach();
	if (to_car.rd != to_car.w) irq_set_pending(soft_irq);
#if !IPOD_ONLY
	static uint32_t ticked;
	if (time_us_32() - ticked > 1000) ticked = time_us_32(), irq_set_pending(soft_irq);
#endif
}
