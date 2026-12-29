// Hears and speaks full speed USB on the chip's own port, next to its USB controller
// and without a wire: one DMA channel copies the state of the two lines from a register
// of the port to two pins (nothing may be connected to GP0 and GP1), where the receiver
// of Pico-PIO-USB reads them. Another one plays prepared packets into that register.
#pragma GCC optimize("O3")
#include "softwire.h"

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/usb.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include "soft.h"
#include "usb_rx.pio.h"

#define PIN 0 // D+, D- is the next one
#define PIO pio0
enum { WIRE, RX, EDGE }; // state machines
#define SAMPLES 48 // MHz

#define END (1u << IRQ_RX_EOP) // flags of the receiver
#define START (1u << IRQ_RX_START)
#define FLAGS (END | START | 1u << IRQ_RX_BS_ERR | 1u << DECODER_TRIGGER)

// USBPHY_DIRECT: the transmitter is ours for as long as the same bits, in their order, are
// set in the override register. Always with the fast edges of full speed.
#define TX_DP (1u << 10 | 1u << 14)
#define PULLUP (1u << 1) // stays on all the time
#define TX_DM (1u << 11 | 1u << 14)
#define OE (3u << 8 | 1u << 14)
#define OVERRIDE (0x8000u | 0x7fu << 5 | 1u << 2)

volatile softwire_stats_t softwire_stats;
static int wire_a, wire_b, tx;
static uint32_t wake_mask;
static uint32_t ack[24], nak[24], stall[24];
static uint32_t decoder_start, decoder_clean; // instructions: jumps to its beginning, and to two more in front of it
static uint32_t short_len; // of these three, the same for all
static uint16_t crc_table[256];
static uint8_t crc5_low[64], crc5_high[32];

static uint8_t slow_crc5(uint32_t data) {
	uint32_t c = 0x1f;
	for (int i = 0; i < 11; i++, data >>= 1) c = (c ^ data) & 1 ? c >> 1 ^ 0x14 : c >> 1;
	return c ^ 0x1f;
}

// ---- packets as a list of line states, one for each bit time

uint32_t soft_encode(uint32_t *w, const uint8_t *p, uint32_t n) {
	const uint32_t j = OE | TX_DP, k = OE | TX_DM;
	uint32_t s = j, ones = 0, at = 0; // the bus is idle, that is the same as j
	for (uint32_t i = 0; i < n * 8; i++) {
		if (p[i / 8] >> i % 8 & 1) ones++;
		else s ^= j ^ k, ones = 0;
		w[at++] = s;
		if (ones == 6) s ^= j ^ k, w[at++] = s, ones = 0;
	}
	w[at++] = OE, w[at++] = OE, w[at++] = j, w[at++] = 0;
	for (uint32_t i = 0; i < at; i++) w[i] |= PULLUP;
	return at;
}

// ---- interrupt: everything from here on is in RAM and in a hurry

#define inline_always static inline __attribute__((always_inline))
inline_always bool any(void) { return !(PIO->fstat & 1u << (PIO_FSTAT_RXEMPTY_LSB + RX)); }
inline_always uint8_t take(void) { return PIO->rxf[RX] >> 24; }

// After a packet the receiver waits until we say so. The next one may come after two
// bit times, 32 cycles: this has to be quick, and in this order.
inline_always void rearm(void) {
	PIO->irq = FLAGS;                  // first of all, the edge detector goes on
	PIO->sm[RX].instr = decoder_start; // jump there
	PIO->sm[RX].instr = 0xe020;        // set x, 0
	hw_set_alias(PIO)->ctrl = 1u << (PIO_CTRL_SM_RESTART_LSB + RX);
	while (any()) (void)PIO->rxf[RX]; // the first byte of the next one takes longer than this
}

// Loops that do not look at the clock, that takes too long. About 10 cycles a turn.
#define PATIENCE 100 // 5 us
inline_always bool wait_end(void) {
	uint32_t n = PATIENCE;
	while (!(PIO->irq & END)) if (!--n) return false;
	return true;
}

// The end of a token, then ready again, for when every cycle counts: cars leave only 2 bit times
// between "now data for you" and the data. All values are in registers before the end comes, the
// first store follows at once. Without, with Bluetooth on, two of three packets from the car were
// lost. No SM_RESTART here: too soon after a jump it seems to swallow the instruction that is being
// executed, and then the next packet comes out wrong. (Seen on the real chip only. In rearm() the
// decoder is waiting already when it comes.) The decoder empties itself instead. That is enough
// after a token, whose 4 bytes have been taken: the FIFO is empty.
#define LOOK "ldr %[t], [%[pio], #0x30]\n lsls %[t], %[t], %[end]\n bmi 2f\n nop\n"
inline_always void pass_end(uint32_t turns) { // 8 looks each, about 50 cycles
	uint32_t t;
	__asm volatile(
		".syntax unified\n"
		"1:\n" LOOK LOOK LOOK LOOK LOOK LOOK LOOK LOOK
		"subs %[turns], #1\n bne 1b\n b 3f\n"
		"2:\n"
		"str %[flags], [%[pio], #0x30]\n" // the edge detector goes on
		"str %[jump], [%[instr]]\n"       // the decoder begins again
		"3:\n"
		".syntax divided\n"
		: [t] "=&l" (t), [turns] "+&l" (turns)
		: [pio] "l" (PIO), [end] "I" (31 - IRQ_RX_EOP), [flags] "l" (FLAGS), [jump] "l" (decoder_clean), [instr] "l" (&PIO->sm[RX].instr)
		: "cc", "memory");
	if (!turns) rearm();
}

inline_always bool wait_start(uint32_t n) { // the other side has 18 bit times: 30 turns, and some for the way through the chip
	while (--n) if (PIO->irq & START) return true;
	return false;
}

inline_always bool sending(void) { return dma_hw->ch[tx].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS; }
// Behind a real hub a device hears the computer only, never the answers of the others. The
// controller of this chip counts on it: with Bluetooth on it went deaf within 40 ms of the
// adapter being asked all the time, until its next reset (RP2040-E15). So while we talk it gets
// connected to GPIO15 instead of the bus, and that says: silence. Something like it is done in
// rp2040_usb_device_enumeration.c of the SDK.
#define MUX_BUS (USB_USB_MUXING_TO_PHY_BITS | USB_USB_MUXING_SOFTCON_BITS)
#define MUX_SILENCE (USB_USB_MUXING_TO_DIGITAL_PAD_BITS | USB_USB_MUXING_SOFTCON_BITS)
static void silence_init(void) {
	const uint dp = 15;
	gpio_set_pulls(dp, true, true);
	gpio_set_oeover(dp, GPIO_OVERRIDE_LOW);
	hw_write_masked(&io_bank0_hw->io[dp].ctrl, 8u << IO_BANK0_GPIO15_CTRL_FUNCSEL_LSB, IO_BANK0_GPIO15_CTRL_FUNCSEL_BITS);
	gpio_set_inover(dp, GPIO_OVERRIDE_HIGH);
}

inline_always void play(const uint32_t *wave, uint32_t len) {
	hw_set_alias(usb_hw)->phy_direct_override = OVERRIDE;
	usb_hw->muxing = MUX_SILENCE;
	dma_hw->ch[tx].read_addr = (uintptr_t)wave;
	dma_hw->ch[tx].al1_transfer_count_trig = len;
	// The answer may follow at once, 2 bit times after the lines were low: be ready again
	// before we are done, when only the last bit is left, which is like silence. The end of
	// packet flag does not tell, it may still be that of the question.
	// The counter needs a moment to start. Until then it is still 0 from the last time, and to
	// take that for the end means to hear our own answer as a packet of the car, again and again.
	uint32_t left, n = 20;
	while ((left = dma_hw->ch[tx].transfer_count) > 1 || (!left && --n)) {}
	usb_hw->muxing = MUX_BUS;
	rearm();
	while (sending()) {}
	hw_clear_alias(usb_hw)->phy_direct_override = OVERRIDE;
}

inline_always uint32_t crc5(uint32_t v) { return crc5_low[v & 63] ^ crc5_high[v >> 6 & 31]; } // of 11 bits

static uint8_t b[4], data[68];

// More bytes of the same packet, up to max of them are kept. Returns how many there were.
inline_always uint32_t receive(uint8_t *to, uint32_t max, uint32_t *crc) {
	uint32_t n = 0, c = 0xffff, patience = PATIENCE;
	for (;;) {
		if (any()) {
			uint8_t x = take();
			if (n >= 2 && crc) c = c >> 8 ^ crc_table[(c ^ x) & 0xff];
			if (n < max) to[n] = x;
			n++;
			patience = PATIENCE;
		} else if ((PIO->irq & END && !any()) || !--patience) break;
	}
	if (crc) *crc = c;
	return n;
}

// What came last, and when, for the log: if the car stops asking, this tells what happened before.
volatile uint32_t softwire_last[32], softwire_last_n;
inline_always void note(uint32_t kind) { softwire_last[softwire_last_n++ % 32] = timer_hw->timerawl << 3 | kind; }

static void __no_inline_not_in_flash_func(handler)(void) {
	uint32_t flags = PIO->irq;
	if (!(flags & START)) { // the end of something without a beginning: go on at once, the car does not wait
		if (flags & END) rearm(), softwire_stats.stuck++, note(5);
		return;
	}
	if (flags & END) { // too late for this one, an answer would hit somebody else's packet
		softwire_stats.slow++;
		rearm();
		note(4);
		return;
	}
	uint32_t n = 0, patience = PATIENCE;
	while (n < 4) {
		if (any()) b[n++] = take(), patience = PATIENCE;
		else if (PIO->irq & END) { if (!any()) break; }
		else if (!--patience) break;
	}
	uint8_t pid = b[1];
	bool token = n == 4 && b[0] == 0x80;
	uint32_t v = b[2] | b[3] << 8;
	if (token && (pid == 0xe1 || pid == 0x2d)) { // OUT, SETUP: the data is on its way already
		pass_end(20);
		softwire_stats.packets++;
		if (crc5(v) != v >> 11) return;
		soft_answer_t answer = soft_out(v & 0x7f, v >> 7 & 0xf, pid == 0x2d);
		if (answer == SOFT_NONE) return; // the data comes here again, as a packet for nobody
		softwire_stats.tokens++;
		if (!wait_start(PATIENCE)) { softwire_stats.lost++; return; }
		uint32_t c;
		n = receive(data, sizeof data, &c);
		if (n < 4 || n > sizeof data || c != 0xb001 || (data[1] != 0xc3 && data[1] != 0x4b)) { // no answer: it will come again
			rearm();
			softwire_stats.bad++;
			softwire_stats.bad_was = n << 24 | data[0] << 16 | data[1] << 8 | data[2];
			return;
		}
		play(answer == SOFT_DATA ? ack : answer == SOFT_NAK ? nak : stall, short_len);
		if (answer == SOFT_DATA) soft_received(data[1], data + 2, n - 4);
		return;
	}
	if (token && pid == 0x69) { // IN
		uint32_t len = short_len;
		const uint32_t *wave = nak;
		soft_answer_t answer;
		bool quick = v == soft_quick.token;
		if (quick) {
			answer = SOFT_NAK;
			if (soft_quick.len) wave = soft_quick.wave, len = soft_quick.len, answer = SOFT_DATA;
		} else {
			answer = crc5(v) == v >> 11 ? soft_in(v & 0x7f, v >> 7 & 0xf, &wave, &len) : SOFT_NONE;
			if (answer == SOFT_NONE) { pass_end(20); softwire_stats.packets++; return; }
		}
		if (!wait_end()) { rearm(); note(6); return; } // no end: whatever it was, it is too late for an answer
		if (answer == SOFT_STALL) wave = stall;
		play(wave, len);
		softwire_stats.packets++;
		softwire_stats.tokens++;
		if (answer != SOFT_DATA) { softwire_stats.naks++; if (quick) soft_quick.polls++; note(quick ? 1 : 2); return; }
		softwire_stats.answers++;
		if (wait_start(45)) { // not longer: the next question would be taken for a bad confirmation
			n = receive(b, 2, NULL);
			rearm();
			if (n == 2 && b[0] == 0x80 && b[1] == 0xd2) {
				softwire_stats.acks++;
				if (quick) soft_quick_acked(); else soft_acked();
				return;
			}
			softwire_stats.lost_was = n << 24 | b[0] << 16 | b[1] << 8 | (len & 0xff); // heard something else
		} else softwire_stats.lost_was = 0xff000000 | len; // heard nothing
		softwire_stats.lost++;
		if (quick) soft_quick_lost();
		return;
	}
	// Not for us: let it pass. Without hurry, unless the next may follow at once: to look at the flag
	// all the time takes the way to the PIO from the DMA, and then the copy of the lines gets holes.
	if (token && (pid & 3) == 1) pass_end(20); // really a token, not the beginning of data
	else {
		for (n = 20000; !(PIO->irq & END) && --n;) {}
		rearm();
	}
	softwire_stats.packets++;
	note(3);
}

void __not_in_flash_func(soft_wake)(void) { *(io_rw_32 *)(PPB_BASE + M0PLUS_NVIC_ISPR_OFFSET) = wake_mask; }
// The other one, too: flashsafe.c would stop this core in here, with our interrupt off, for
// as long as the flash takes, and the car gives up the adapter after three questions.
// And that of the USB controller: it is slow, and could come in the middle and keep ours waiting.
static uint32_t before_lock;
void __not_in_flash_func(soft_lock)(void) { uint32_t was = save_and_disable_interrupts(); before_lock = was; }
void __not_in_flash_func(soft_unlock)(void) { restore_interrupts(before_lock); }

// ----

static void wire_channel(int channel, int next, uint dreq) {
	dma_channel_config c = dma_channel_get_default_config(channel);
	channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
	channel_config_set_read_increment(&c, false);
	channel_config_set_write_increment(&c, false);
	channel_config_set_dreq(&c, dreq);
	channel_config_set_high_priority(&c, true);
	channel_config_set_chain_to(&c, next);
	dma_channel_configure(channel, &c, &PIO->txf[WIRE], &usb_hw->phy_direct, 0xffffffff, false);
}

void softwire_init(void) {
	uint32_t mhz = clock_get_hz(clk_sys) / 1000000;
	pio_sm_claim(PIO, WIRE), pio_sm_claim(PIO, RX), pio_sm_claim(PIO, EDGE);

	static const uint16_t code[] = {0x6071, 0x6002}; // out null, 17 / out pins, 2: bits 17 and 18 are the lines
	static const pio_program_t wire = {.instructions = code, .length = 2, .origin = -1};
	uint o = pio_add_program(PIO, &wire);
	// The decoder, with "set x, 0" and "mov isr, null" in front of it, for pass_end
	uint16_t decoder[2 + 10] = {0xe020, 0xa0c3};
	_Static_assert(sizeof usb_nrzi_decoder_program_instructions == 20, "not the decoder it was made for");
	for (int i = 0; i < 10; i++) {
		uint16_t v = usb_nrzi_decoder_program_instructions[i];
		decoder[2 + i] = v >> 13 ? v : v + 2; // a jump
	}
	const pio_program_t with_start = {.instructions = decoder, .length = 12, .origin = -1};
	uint rx = pio_add_program(PIO, &with_start), edge = pio_add_program(PIO, &usb_edge_detector_program);

	usb_rx_fs_program_init(PIO, RX, rx + 2, PIN, PIN + 1, -1);
	eop_detect_fs_program_init(PIO, EDGE, edge, PIN, PIN + 1, true, -1);
	pio_gpio_init(PIO, PIN), pio_gpio_init(PIO, PIN + 1);
	gpio_set_inover(PIN, GPIO_OVERRIDE_INVERT), gpio_set_inover(PIN + 1, GPIO_OVERRIDE_INVERT); // init has just undone it
	pio_sm_config c = pio_get_default_sm_config();
	sm_config_set_wrap(&c, o, o + 1);
	sm_config_set_out_pins(&c, PIN, 2);
	sm_config_set_out_shift(&c, true, true, 19);
	sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
	pio_sm_set_pins_with_mask(PIO, WIRE, 1u << PIN, 3u << PIN); // idle
	pio_sm_init(PIO, WIRE, o, &c);
	pio_sm_set_consecutive_pindirs(PIO, WIRE, PIN, 2, true);
	pio_sm_set_enabled(PIO, WIRE, true);
	decoder_start = pio_encode_jmp(rx + 2), decoder_clean = pio_encode_jmp(rx);
	pio_sm_set_clkdiv_int_frac(PIO, RX, 1, 0);
	pio_sm_exec(PIO, RX, pio_encode_set(pio_x, 0));
	pio_sm_set_enabled(PIO, RX, true);

	int fast = dma_claim_unused_timer(true), slow = dma_claim_unused_timer(true);
	dma_timer_set_fraction(fast, 1, mhz / SAMPLES);
	dma_timer_set_fraction(slow, 1, mhz / 12);
	wire_a = dma_claim_unused_channel(true), wire_b = dma_claim_unused_channel(true), tx = dma_claim_unused_channel(true);
	wire_channel(wire_a, wire_b, dma_get_timer_dreq(fast)); // one after the other, 89 seconds each
	wire_channel(wire_b, wire_a, dma_get_timer_dreq(fast));
	dma_channel_config t = dma_channel_get_default_config(tx);
	channel_config_set_transfer_data_size(&t, DMA_SIZE_32);
	channel_config_set_dreq(&t, dma_get_timer_dreq(slow));
	channel_config_set_high_priority(&t, true);
	channel_config_set_read_increment(&t, true);
	channel_config_set_write_increment(&t, false);
	dma_channel_configure(tx, &t, &usb_hw->phy_direct, NULL, 0, false);

	soft_encode(ack, (const uint8_t[]){0x80, 0xd2}, 2);
	soft_encode(nak, (const uint8_t[]){0x80, 0x5a}, 2);
	short_len = soft_encode(stall, (const uint8_t[]){0x80, 0x1e}, 2);
	for (int i = 0; i < 64; i++) crc5_low[i] = slow_crc5(i);
	for (int i = 0; i < 32; i++) crc5_high[i] = slow_crc5(i << 6) ^ slow_crc5(0);
	for (int i = 0; i < 256; i++) {
		uint16_t v = i;
		for (int k = 0; k < 8; k++) v = v & 1 ? v >> 1 ^ 0xa001 : v >> 1;
		crc_table[i] = v;
	}
}

void softwire_start(uint8_t soft_irq) {
	wake_mask = 1u << soft_irq;
	hw_set_bits(&bus_ctrl_hw->priority, BUSCTRL_BUS_PRIORITY_DMA_R_BITS | BUSCTRL_BUS_PRIORITY_DMA_W_BITS);
	usb_hw->phy_direct = PULLUP;
	silence_init();
	if (!dma_channel_is_busy(wire_a) && !dma_channel_is_busy(wire_b)) dma_channel_start(wire_a);
	busy_wait_us_32(2);
	rearm();
	pio_set_irqn_source_enabled(PIO, 0, (enum pio_interrupt_source)(pis_interrupt0 + IRQ_RX_START), true);
	pio_set_irqn_source_enabled(PIO, 0, (enum pio_interrupt_source)(pis_interrupt0 + IRQ_RX_EOP), true);
	irq_set_exclusive_handler(PIO0_IRQ_0, handler);
	irq_set_priority(PIO0_IRQ_0, PICO_HIGHEST_IRQ_PRIORITY);
	irq_set_enabled(PIO0_IRQ_0, true);
}

void softwire_stop(void) {
	irq_set_enabled(PIO0_IRQ_0, false);
}

// Every ms: a receiver that waits for us while no interrupt is due would wait forever.
void __no_inline_not_in_flash_func(softwire_check)(void) {
	static bool before;
	uint32_t flags = PIO->irq;
	bool stuck = flags & END && !(flags & START);
	if (stuck && before) {
		soft_lock();
		flags = PIO->irq;
		if (flags & END && !(flags & START)) rearm();
		soft_unlock();
		stuck = false;
	}
	before = stuck;
}
