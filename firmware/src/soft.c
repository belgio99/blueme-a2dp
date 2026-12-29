#include "soft.h"

#include <string.h>

#include "bridge.h"
#include "log.h"
#include "serial.h"

#define NOBODY 0xff
enum { HUB, ADAPTER, DEVICES };
enum { DATA0 = 0xc3, DATA1 = 0x4b };

typedef struct {
	uint32_t wave[SOFT_WAVE];
	volatile uint32_t len; // 0: nothing to say
	uint8_t toggle;
	volatile bool stalled, sent;
} in_t;
typedef struct {
	uint8_t data[64];
	volatile uint8_t n;
	volatile bool full, stalled;
	uint8_t toggle;
} out_t;

static volatile uint8_t address[DEVICES] = {NOBODY, NOBODY}, new_address[DEVICES] = {NOBODY, NOBODY};
static in_t control_in[DEVICES], notify, bulk_in; // hub 0x81, adapter 0x83
static out_t control_out[DEVICES], bulk_out;      // adapter 0x02
static volatile bool setup_here[DEVICES], was_reset;
static uint8_t setup[DEVICES][8];

// ---- interrupt side

static in_t *current_in;
static out_t *current_out;
static int current;
static bool current_setup;

static void quick_address(void);
static inline __attribute__((always_inline)) int who(uint8_t a) {
	if (a == address[HUB]) return HUB;
	if (a == address[ADAPTER]) return ADAPTER;
	// The car's last word at the old address may have been lost. If it uses the new
	// one, it has heard ours.
	for (int d = 0; d < DEVICES; d++) if (a == new_address[d]) {
		address[d] = a, new_address[d] = NOBODY;
		quick_address();
		return d;
	}
	return -1;
}

// "Nothing yet" the usual way, a NAK, makes the car ask again at once, thousands of times per second.
// An empty packet is as true, and it has to go all the way through the driver before the next
// question: that leaves us the time to prepare the answer. And it is a success, a NAK is not: the
// car adds up all errors since the last success, and at the third it never asks again. With 90000
// questions per second that came after 0.1 to 0.8 s.
// The driver does not mind (USBSER.dll 0x103534), but only once COM12 exists: before, anything but
// a NAK crashes the car. It creates COM12 while it attaches the adapter (0x105eb0) and turns to the
// other connector of the hub after that. So when it does, and a little later than the last we heard
// of the attaching, it is time for empty packets. (That it does one after the other is how Windows
// CE works. The part of ohci2.dll that would prove it for this car is missing in the update.)
static uint32_t empty[2][48], empty_len[2];
static volatile bool port_is_open; // or at least there
static bool turned_away;
static uint32_t com12_ready = 150; // ms after the last request of its driver
// An empty packet whose confirmation we have not heard. The car may have got it, so the same one has
// to go again: with data in its place the car would take the data for a repetition and drop it.
static volatile bool unsure;
static bool next_is_empty;
volatile soft_quick_t soft_quick = {.token = 0xffffffff};

static void make_empty(void) {
	for (int i = 0; i < 2; i++) empty_len[i] = soft_encode(empty[i], (const uint8_t[]){0x80, i ? DATA1 : DATA0, 0, 0}, 4);
}

// From the interrupt, or with it locked out: after everything that changes the next answer.
static void __no_inline_not_in_flash_func(quick_set)(void) {
	int t = bulk_in.toggle & 1;
	next_is_empty = unsure || !bulk_in.len;
	if (!next_is_empty) soft_quick.wave = bulk_in.wave, soft_quick.len = bulk_in.len;
	else soft_quick.wave = empty[t], soft_quick.len = port_is_open || unsure ? empty_len[t] : 0;
}
static void __no_inline_not_in_flash_func(quick_address)(void) {
	uint32_t v = address[ADAPTER] | 3 << 7, c = 0x1f;
	for (uint32_t i = 0, d = v; i < 11; i++, d >>= 1) c = (c ^ d) & 1 ? c >> 1 ^ 0x14 : c >> 1;
	soft_quick.token = address[ADAPTER] == NOBODY ? 0xffffffff : v | (c ^ 0x1f) << 11;
}
void __not_in_flash_func(soft_quick_acked)(void) {
	bulk_in.toggle ^= 1;
	if (next_is_empty) unsure = false; // and nothing to do for anybody
	else bulk_in.len = 0, bulk_in.sent = true, soft_wake();
	quick_set();
	soft_quick.polls++;
}
void __not_in_flash_func(soft_quick_lost)(void) {
	if (next_is_empty) unsure = true;
	soft_quick.polls++;
}

soft_answer_t __not_in_flash_func(soft_in)(uint8_t a, uint8_t ep, const uint32_t **wave, uint32_t *len) {
	int d = who(a);
	if (d < 0) return SOFT_NONE;
	in_t *e = !ep ? &control_in[d] : d == HUB && ep == 1 ? &notify : NULL;
	if (!e) return d == ADAPTER && (ep == 1 || ep == 3) ? SOFT_NAK : SOFT_NONE; // the car crashes if the interrupt endpoint of the adapter talks
	if (e->stalled) return SOFT_STALL;
	if (!e->len) return SOFT_NAK;
	current = d, current_in = e;
	*wave = e->wave, *len = e->len;
	return SOFT_DATA;
}

void __not_in_flash_func(soft_acked)(void) {
	current_in->len = 0;
	current_in->toggle ^= 1;
	current_in->sent = true;
	if (current_in == &control_in[current] && new_address[current] != NOBODY) {
		address[current] = new_address[current];
		new_address[current] = NOBODY;
		quick_address();
	}
	soft_wake();
}

soft_answer_t __not_in_flash_func(soft_out)(uint8_t a, uint8_t ep, bool is_setup) {
	int d = who(a);
	if (d < 0) return SOFT_NONE;
	out_t *e = !ep ? &control_out[d] : d == ADAPTER && ep == 2 ? &bulk_out : NULL;
	if (!e || (is_setup && ep)) return SOFT_NONE;
	current = d, current_out = e, current_setup = is_setup;
	if (is_setup) return SOFT_DATA;
	return e->stalled ? SOFT_STALL : e->full ? SOFT_NAK : SOFT_DATA;
}

void __not_in_flash_func(soft_received)(uint8_t pid, const uint8_t *data, uint32_t n) {
	out_t *e = current_out;
	if (current_setup) {
		if (n != 8) return;
		for (int i = 0; i < 8; i++) setup[current][i] = data[i];
		control_in[current].len = 0, control_in[current].toggle = 1;
		control_in[current].stalled = control_in[current].sent = false;
		e->full = e->stalled = false, e->toggle = 1;
		new_address[current] = NOBODY;
		setup_here[current] = true;
	} else {
		if (n > sizeof e->data || pid != (e->toggle ? DATA1 : DATA0)) return; // once more the same: our answer was lost
		for (uint32_t i = 0; i < n; i++) e->data[i] = data[i];
		e->n = n;
		e->toggle ^= 1;
		e->full = true;
	}
	soft_wake();
}

void __not_in_flash_func(soft_bus_reset)(void) {
	address[HUB] = 0;
	address[ADAPTER] = new_address[HUB] = new_address[ADAPTER] = NOBODY;
	quick_address();
	setup_here[HUB] = setup_here[ADAPTER] = false;
	was_reset = true;
	soft_wake();
}

// ---- packets

static uint16_t crc16(const uint8_t *p, uint32_t n) {
	uint16_t c = 0xffff;
	while (n--) {
		c ^= *p++;
		for (int i = 0; i < 8; i++) c = c & 1 ? c >> 1 ^ 0xa001 : c >> 1;
	}
	return ~c;
}

// These keep the interrupt out, so all of it is in RAM: from flash each 8 bytes of code may
// take 0.3 us, more when the other core reads there, too, and after 2.5 us a question of the car
// stays without an answer. After three in a row it never asks again. (That is how it stayed mute.)
// So: soft_lock and soft_unlock only in functions like these. locks.sh looks for others.
static void __no_inline_not_in_flash_func(clear)(in_t *in, out_t *out) {
	soft_lock();
	if (in) in->len = 0, in->toggle = 0, in->stalled = in->sent = false;
	if (in == &bulk_in) unsure = false, quick_set();
	if (out) out->full = out->stalled = false, out->toggle = 0;
	soft_unlock();
}
static void __no_inline_not_in_flash_func(take_setup)(int d, uint8_t *to) {
	soft_lock();
	for (int i = 0; i < 8; i++) to[i] = setup[d][i];
	setup_here[d] = false;
	soft_unlock();
}

static bool __no_inline_not_in_flash_func(put)(in_t *e, uint8_t toggle, uint32_t len, volatile bool *outdated) {
	soft_lock();
	bool good = outdated || (e->toggle ^ (e == &bulk_in && unsure)) == toggle; // no empty packet went out in the meantime
	if (good && (!outdated || !*outdated)) e->len = len;
	if (e == &bulk_in) quick_set();
	soft_unlock();
	return good;
}
static void __no_inline_not_in_flash_func(take_back)(in_t *e, volatile bool *unless) {
	soft_lock();
	if (!unless || !*unless) e->len = 0;
	soft_unlock();
}
static void __no_inline_not_in_flash_func(stall)(int d) {
	soft_lock();
	if (!setup_here[d]) control_in[d].stalled = control_out[d].stalled = true;
	soft_unlock();
}
static void __no_inline_not_in_flash_func(adapter_nobody)(void) {
	soft_lock();
	address[ADAPTER] = new_address[ADAPTER] = NOBODY;
	setup_here[ADAPTER] = bulk_out.full = false; // what it was told and has not looked at yet
	quick_address();
	soft_unlock();
}

// Up to 64 bytes. For a control endpoint only as long as no new request has come.
static void say(in_t *e, const uint8_t *data, uint32_t n, volatile bool *outdated) {
	uint8_t toggle;
	uint32_t len;
	do {
		toggle = e->toggle ^ (e == &bulk_in && unsure);
		uint8_t p[2 + 64 + 2] = {0x80, toggle ? DATA1 : DATA0};
		if (n) memcpy(p + 2, data, n);
		uint16_t c = crc16(p + 2, n);
		p[2 + n] = c, p[3 + n] = c >> 8;
		len = soft_encode(e->wave, p, n + 4);
	} while (!put(e, toggle, len, outdated));
}

// ---- control transfers

typedef struct {
	enum { IDLE, SENDING, RECEIVING, FINISHING } stage;
	uint8_t request[8], buffer[256];
	uint32_t at, n, asked;
} control_t;
static control_t control[DEVICES];

static int hub_request(const uint8_t *r, uint8_t *answer);
static int adapter_request(const uint8_t *r, uint8_t *answer);
static void adapter_data(const uint8_t *r, const uint8_t *data, uint32_t n);

static const uint8_t device_descriptor[DEVICES][18] = {
	{18, 1, 0x10, 0x01, 9, 0, 0, 64, 0x24, 0x04, 0x12, 0x25, 0xa0, 0x0b, 0, 0, 0, 1}, // SMSC USB2512, two ports: that is what the original has
	{18, 1, 0x10, 0x01, 0, 0, 0, 64, 0x7b, 0x06, 0x03, 0x23, 0x00, 0x03, 0, 0, 0, 1}, // PL2303
};
static const uint8_t hub_config[] = {9, 2, 25, 0, 1, 1, 0, 0xc0, 50, 9, 4, 0, 0, 1, 9, 0, 0, 0, 7, 5, 0x81, 3, 1, 0, 0xff};
static uint8_t adapter_config[] = {9, 2, 39, 0, 1, 1, 0, 0xc0, 50, 9, 4, 0, 0, 3, 0xff, 0, 0, 0,
	7, 5, 0x81, 3, 10, 0, 1, 7, 5, 0x02, 2, 64, 0, 0, 7, 5, 0x83, 2, 64, 0, 0};
static uint8_t configuration[DEVICES];
static bool once_per_ms;
void soft_adapter_kind(bool once, uint32_t ms) {
	once_per_ms = once, com12_ready = ms;
	adapter_config[sizeof adapter_config - 4] = once ? 3 : 2; // the type of 0x83. USBSER.dll looks at that of 0x81 only
	adapter_config[sizeof adapter_config - 1] = once ? 1 : 0; // ms
}

uint32_t soft_adapter_polls(void) { return soft_quick.polls; }
bool soft_adapter_known(void) { return configuration[ADAPTER] != 0; }

static int give(uint8_t *to, const void *from, int n) { memcpy(to, from, n); return n; }

// Size of the answer, or -1 to refuse.
static int request(int d, const uint8_t *r, uint8_t *answer) {
	if ((r[0] & 0x60) != 0) return d == HUB ? hub_request(r, answer) : adapter_request(r, answer);
	in_t *e = r[4] == 0x81 && d == HUB ? &notify : r[4] == 0x83 && d == ADAPTER ? &bulk_in : NULL;
	switch (r[1]) {
	case 0: // GET_STATUS
		answer[0] = (r[0] & 0x1f) == 0, answer[1] = 0; // of the device: has its own power
		if ((r[0] & 0x1f) == 2) answer[0] = e ? e->stalled : 0;
		return 2;
	case 1: // CLEAR_FEATURE
		if ((r[0] & 0x1f) == 2 && e) clear(e, NULL);
		if ((r[0] & 0x1f) == 2 && d == ADAPTER && r[4] == 0x02) clear(NULL, &bulk_out);
		return 0;
	case 3: return 0;
	case 5: new_address[d] = r[2] & 0x7f; return 0; // once the car has seen that we agree
	case 6:
		if (r[3] == 1) return give(answer, device_descriptor[d], 18);
		if (r[3] == 2 && !r[2]) return d == HUB ? give(answer, hub_config, sizeof hub_config) : give(answer, adapter_config, sizeof adapter_config);
		return -1;
	case 8: answer[0] = configuration[d]; return 1;
	case 9:
		configuration[d] = r[2];
		if (d == HUB) clear(&notify, NULL); else clear(&bulk_in, &bulk_out);
		log_line("hub: %s configured", d == HUB ? "hub" : "adapter");
		return 0;
	case 10: answer[0] = 0; return 1;
	case 11: return 0;
	}
	return -1;
}

static void refuse(int d) {
	log_line("hub: refused %02x %02x %02x%02x to the %s", control[d].request[0], control[d].request[1], control[d].request[3], control[d].request[2], d == HUB ? "hub" : "adapter");
	stall(d);
	control[d].stage = IDLE;
}

static void continue_sending(int d) {
	control_t *c = &control[d];
	uint32_t n = c->n - c->at < 64 ? c->n - c->at : 64;
	say(&control_in[d], c->buffer + c->at, n, &setup_here[d]);
	c->at += n;
}

static void control_work(int d) {
	control_t *c = &control[d];
	in_t *in = &control_in[d];
	out_t *out = &control_out[d];
	if (setup_here[d]) {
		take_setup(d, c->request);
		c->asked = c->request[6] | c->request[7] << 8;
		c->at = c->n = 0;
		if (c->asked && !(c->request[0] & 0x80)) { c->stage = RECEIVING; return; }
		int n = request(d, c->request, c->buffer);
		if (n < 0) { refuse(d); return; }
		c->n = (uint32_t)n < c->asked ? (uint32_t)n : c->asked;
		c->stage = c->asked ? SENDING : FINISHING; // without data: an empty packet is the answer
		continue_sending(d);
		return;
	}
	if (in->sent) {
		in->sent = false;
		if (c->stage == SENDING && !in->len) {
			// a full last packet is followed by an empty one if the car expects more
			if (c->at < c->n || (c->n && c->at == c->n && !(c->n % 64) && c->n < c->asked)) {
				if (c->at == c->n) c->asked = c->n;
				continue_sending(d);
			}
		}
	}
	if (out->full) {
		uint32_t n = out->n;
		if (c->stage == RECEIVING) {
			uint32_t room = sizeof c->buffer - c->at;
			memcpy(c->buffer + c->at, out->data, n < room ? n : room);
			c->at += n < room ? n : room;
			if (c->at >= c->asked || n < 64) {
				if (d == ADAPTER) adapter_data(c->request, c->buffer, c->at);
				c->stage = FINISHING;
				c->n = c->at = 0;
				say(in, NULL, 0, &setup_here[d]);
			}
		} else if (c->stage == SENDING) { // the car has enough
			take_back(in, &setup_here[d]);
			c->stage = IDLE;
		}
		out->full = false;
	}
}

// ---- the hub

enum { CONNECTION = 1 << 0, ENABLE = 1 << 1, RESET = 1 << 4, POWER = 1 << 8 };
static struct { bool in; uint16_t status, change; uint32_t reset_until; bool resetting; } ports[2];
static uint32_t now;

static void port_off(int i) { // nobody there to talk to
	ports[i].status &= ~(ENABLE | RESET);
	ports[i].resetting = false;
	if (i + 1 == IPOD_PORT) soft_native_park();
	else {
		adapter_nobody();
		control[ADAPTER].stage = IDLE;
		configuration[ADAPTER] = 0;
		serial_gone();
	}
}

void soft_plug(int port, bool in) {
	int i = port - 1;
	if (ports[i].in == in) return;
	ports[i].in = in;
	log_line("hub: %s %s", port == IPOD_PORT ? "iPod" : "adapter", in ? "plugged in" : "unplugged");
	if (!in) port_off(i);
	if (!(ports[i].status & POWER)) return;
	if (in) ports[i].status |= CONNECTION; else ports[i].status &= ~CONNECTION;
	ports[i].change |= CONNECTION;
}
bool soft_plugged(int port) { return ports[port - 1].in; }
bool soft_enabled(int port) { return ports[port - 1].status & ENABLE; }

static int hub_request(const uint8_t *r, uint8_t *answer) {
	if (r[1] == 0xb7 && r[2] == 0x70 && r[3] == 0x69) return usb_debug(r[4] | r[5] << 8, answer, 192); // not from a car
	static const uint8_t descriptor[] = {9, 0x29, 2, 0x09, 0x00, 50, 1, 0x00, 0xff};
	if ((r[0] & 0x60) != 0x20) return -1;
	int i = r[4] - 1, feature = r[2];
	bool port = (r[0] & 0x1f) == 3;
	if (port && (i < 0 || i > 1)) return -1;
	if (port && i + 1 == IPOD_PORT && ports[i].in && serial_driver() && !once_per_ms) turned_away = true;
	switch (r[1]) {
	case 0: // GET_STATUS
		memset(answer, 0, 4);
		if (port) answer[0] = ports[i].status, answer[1] = ports[i].status >> 8, answer[2] = ports[i].change, answer[3] = ports[i].change >> 8;
		return 4;
	case 6: return give(answer, descriptor, sizeof descriptor);
	case 3: // SET_FEATURE
		if (!port) return 0;
		if (feature == 8 && !(ports[i].status & POWER)) {
			ports[i].status = POWER;
			if (ports[i].in) ports[i].status |= CONNECTION, ports[i].change |= CONNECTION;
		}
		if (feature == 4 && ports[i].status & CONNECTION) {
			port_off(i);
			ports[i].status |= RESET;
			ports[i].resetting = true;
			ports[i].reset_until = now + 15;
			log_line("hub: the car enables %s", i + 1 == IPOD_PORT ? "the iPod" : "the adapter");
		}
		return 0;
	case 1: // CLEAR_FEATURE
		if (!port) return 0;
		if (feature == 1) port_off(i);
		if (feature == 8) port_off(i), ports[i].status = 0;
		if (feature >= 16 && feature <= 20) ports[i].change &= ~(1 << (feature - 16));
		return 0;
	}
	return -1;
}

static void hub_work(void) {
	uint8_t news = 0;
	for (int i = 0; i < 2; i++) {
		if (ports[i].resetting && (int32_t)(now - ports[i].reset_until) >= 0) {
			ports[i].resetting = false;
			ports[i].status = (ports[i].status & ~RESET) | ENABLE;
			ports[i].change |= RESET;
			if (i + 1 == IPOD_PORT) soft_native_reset();
			else {
				clear(&control_in[ADAPTER], &control_out[ADAPTER]);
				clear(&bulk_in, &bulk_out);
				setup_here[ADAPTER] = false;
				control[ADAPTER].stage = IDLE;
				configuration[ADAPTER] = 0;
				address[ADAPTER] = 0; // last: from now on it may be spoken to
				quick_address();
			}
		}
		if (ports[i].change) news |= 2 << i;
	}
	if (news && configuration[HUB] && !notify.len) say(&notify, &news, 1, NULL);
	if (!news && notify.len) take_back(&notify, NULL); // seen in the meantime
}

// ---- the adapter: what serial.c does with TinyUSB for a Pico of its own

static bool driver, port;
static uint32_t last_vendor;
static uint8_t reply[140];
static uint32_t reply_n, reply_at;
static uint8_t waiting[4][140];
static uint32_t waiting_n[4], w, r;

bool serial_driver(void) { return driver; }
bool serial_port(void) { return port; }
uint32_t serial_last(void) { return last_vendor; }

static void __no_inline_not_in_flash_func(open_port)(bool is) {
	soft_lock();
	port_is_open = is;
	quick_set();
	soft_unlock();
}

void serial_gone(void) {
	if (driver) log_line("serial: the car is gone");
	driver = port = turned_away = false;
	open_port(false);
	reply_n = reply_at = w = r = 0;
	bridge_reset();
}

static void reply_work(void) {
	static bool on_its_way;
	if (on_its_way && !bulk_in.len) on_its_way = false, log_line("serial: reply delivered");
	if (bulk_in.len || !port) return;
	if (reply_at == reply_n) {
		if (w == r) return;
		reply_n = waiting_n[r % 4], reply_at = 0;
		memcpy(reply, waiting[r++ % 4], reply_n);
	}
	uint32_t n = reply_n - reply_at < 64 ? reply_n - reply_at : 64;
	say(&bulk_in, reply + reply_at, n, NULL);
	on_its_way = true;
	reply_at += n;
}

void bridge_output(const uint8_t *p, size_t n) {
	if (w - r >= 4 || n > sizeof waiting[0]) { log_line("serial: reply lost"); return; }
	memcpy(waiting[w % 4], p, n);
	waiting_n[w++ % 4] = n;
}

static int adapter_request(const uint8_t *q, uint8_t *answer) {
	if (q[1] == 0xb7 && q[2] == 0x70 && q[3] == 0x69) return usb_debug(q[4] | q[5] << 8, answer, 192); // not from a car
	if ((q[0] & 0x60) == 0x40) { // the driver waits for each without a time limit: never refuse one
		if (!driver) log_line("serial: DRIVER LOADED");
		driver = true;
		last_vendor = now;
		log_line("serial: vendor %02x %02x %02x%02x %02x%02x", q[0], q[1], q[3], q[2], q[5], q[4]);
		memset(answer, 0, 64);
		return 64;
	}
	log_line("serial: request %02x %02x %02x%02x", q[0], q[1], q[3], q[2]);
	if (q[1] == 0x22 && !port) { // DTR, RTS: this is how an open looks like
		port = true;
		if (!once_per_ms) open_port(true);
		reply_n = reply_at = w = r = 0;
		bridge_reset();
		log_line("serial: PORT OPEN");
	}
	return give(answer, "\x00\xc2\x01\x00\x00\x00\x08", 7); // 115200 8N1, in case it asks
}

static void adapter_data(const uint8_t *q, const uint8_t *data, uint32_t n) {
	if (q[1] == 0x20 && n >= 4) log_line("serial: %lu baud", (unsigned long)(data[0] | data[1] << 8 | data[2] << 16 | (uint32_t)data[3] << 24));
}

// ----

void soft_work(uint32_t t) {
	now = t;
	if (!empty_len[1]) make_empty();
	if (was_reset) {
		was_reset = false;
		clear(&control_in[HUB], &control_out[HUB]), clear(&notify, NULL);
		control[HUB].stage = IDLE;
		configuration[HUB] = 0;
		for (int i = 0; i < 2; i++) port_off(i), ports[i].status = ports[i].change = 0;
		ports[IPOD_PORT - 1].in = false; // the adapter first
		log_line("hub: reset by the car");
	}
	control_work(HUB);
	control_work(ADAPTER);
	if (bulk_out.full) {
		uint8_t data[64], n = bulk_out.n;
		memcpy(data, bulk_out.data, n);
		bulk_out.full = false;
		bridge_input(data, n, t);
	}
	hub_work();
	if (turned_away && !port_is_open && now - last_vendor >= com12_ready) {
		open_port(true);
		log_line("serial: COM12 exists, empty packets from now on");
	}
	reply_work();
}
