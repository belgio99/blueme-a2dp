// A computer, packet by packet, for soft.c: it finds the hub, switches on what is
// plugged in, and does with the adapter what the car does. Some answers get lost.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/bridge.h"
#include "../src/soft.h"

static int bad, native_resets, parked = 1, loud, lossy;
static uint32_t ms = 1;
static void check(bool ok, const char *what) { if (!ok) bad++; if (!ok || loud) printf("%s %s\n", ok ? "ok  " : "ERR ", what); }
uint32_t soft_encode(uint32_t *w, const uint8_t *p, uint32_t n) { memcpy(w, p, n); return n; }
void soft_wake(void) {} void soft_lock(void) {} void soft_unlock(void) {}
void soft_native_reset(void) { native_resets++; parked = 0; } void soft_native_park(void) { parked = 1; }
int usb_debug(uint16_t index, uint8_t *answer, uint32_t max) { (void)index; memset(answer, 0x55, max); return max; }
void log_line(const char *f, ...) { if (!loud) return; va_list a; va_start(a, f); printf("       "); vprintf(f, a); puts(""); va_end(a); }
void bridge_log(const char *w, const uint8_t *p, size_t n) { (void)p; if (loud) printf("       %s %zu bytes\n", w, n); }

static uint16_t crc(const uint8_t *p, int n) { uint16_t c = 0xffff; while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = c & 1 ? c >> 1 ^ 0xa001 : c >> 1; } return ~c; }
static bool lost(void) { return lossy && rand() % 4 == 0; }
static uint8_t toggles[128][32]; // [address][ep, +16 for IN]

enum { NAK = -1, STALL = -2, NOBODY = -3 };
static int in(int a, int ep, uint8_t *to) { // one transaction
	const uint32_t *w; uint32_t len;
	uint32_t v = a | ep << 7, c5 = 0x1f; for (int i = 0; i < 11; i++) c5 = (c5 ^ v >> i) & 1 ? c5 >> 1 ^ 0x14 : c5 >> 1;
	bool quick = (v | (c5 ^ 0x1f) << 11) == soft_quick.token; // as in softwire.c
	soft_answer_t r;
	if (quick) r = soft_quick.len ? SOFT_DATA : SOFT_NAK, w = soft_quick.wave, len = soft_quick.len; else r = soft_in(a, ep, &w, &len);
	if (quick && r != SOFT_DATA) soft_quick.polls++;
	if (r != SOFT_DATA) return r == SOFT_NAK ? NAK : r == SOFT_STALL ? STALL : NOBODY;
	uint8_t p[80]; if (len > 68) { check(false, "packet too long"); return NOBODY; } memcpy(p, w, len);
	if (lost()) { if (quick) soft_quick_lost(); return NAK; } // did not arrive here: no ACK, we ask again
	int n = len - 4; uint16_t c = crc(p + 2, n);
	check(p[0] == 0x80 && p[2 + n] == (c & 0xff) && p[3 + n] == c >> 8, "CRC");
	int want = toggles[a][16 + ep] ? 0x4b : 0xc3;
	bool again = p[1] != want;
	if (lost()) { if (quick) soft_quick_lost(); if (!again) { /* we have it, but the ACK gets lost: it comes again */ memcpy(to, p + 2, n); toggles[a][16 + ep] ^= 1; return n; } return NAK; }
	if (quick) soft_quick_acked(); else soft_acked();
	if (again) return NAK;
	toggles[a][16 + ep] ^= 1; memcpy(to, p + 2, n);
	return n;
}
static int out(int a, int ep, const uint8_t *p, int n, bool setup) {
	for (int tries = 0; tries < 2000; tries++) {
		soft_answer_t r = soft_out(a, ep, setup);
		if (r == SOFT_NONE) return NOBODY;
		if (r == SOFT_STALL) return STALL;
		if (r == SOFT_NAK) { soft_work(ms); continue; }
		uint8_t pid = setup ? 0xc3 : toggles[a][ep] ? 0x4b : 0xc3;
		if (lost()) continue; // did not get there
		soft_received(pid, p, n);
		if (lost()) { if (rand() % 2) soft_work(ms); continue; } // its ACK did not get here
		if (!setup) toggles[a][ep] ^= 1;
		return n;
	}
	return NAK;
}
static int in_wait(int a, int ep, uint8_t *to, int polls) { int n = NAK; while (polls-- && (n = in(a, ep, to)) == NAK) { soft_work(ms); if (rand() % 3 == 0) ms++; } soft_work(ms); return n; }

static int control(int a, const char *hexs, uint8_t *data) { // returns the bytes received
	uint8_t s[8], b[64]; for (int i = 0; i < 8; i++) { unsigned v; sscanf(hexs + 3 * i, "%2x", &v); s[i] = v; }
	int want = s[6] | s[7] << 8, got = 0;
	int r = out(a, 0, s, 8, true); if (r < 0) return r;
	toggles[a][0] = toggles[a][16] = 1;
	if (rand() % 2) soft_work(ms);
	if (s[0] & 0x80) {
		while (got < want) { r = in_wait(a, 0, b, 500); if (r < 0) return r; memcpy(data + got, b, r); got += r; if (r < 64) break; }
		r = out(a, 0, NULL, 0, false); soft_work(ms); if (r < 0) return r;
		return got;
	}
	for (int at = 0; at < want; at += 64) { r = out(a, 0, data + at, want - at < 64 ? want - at : 64, false); if (r < 0) return r; }
	r = in_wait(a, 0, b, 500); return r;
}
static uint8_t d[600];
#define C(a, s) control(a, s, d)

static int status(int port) { char s[40]; snprintf(s, sizeof s, "a3 00 00 00 %02x 00 04 00", port); check(C(1, s) == 4, "stato della porta"); return d[0] | d[1] << 8 | (d[2] | d[3] << 8) << 16; }
static void feature(bool set, int f, int port) { char s[40]; snprintf(s, sizeof s, "23 %02x %02x 00 %02x 00 00 00", set ? 3 : 1, f, port); check(C(1, s) == 0, "comando alla porta"); }
static int news(void) { uint8_t b[64]; for (int i = 0; i < 300; i++) { int n = in(1, 1, b); soft_work(++ms); if (n == 1) return b[0]; } return 0; }
static void port_reset(int port) {
	feature(true, 4, port); int s = 0;
	for (int i = 0; i < 400 && !((s = status(port)) >> 16 & 0x10); i++) ms++;
	check((s & 0x13) == 0x03, "port on after the reset"); feature(false, 20, port); check(!(status(port) >> 16 & 0x10), "reset confirmed");
}

static int chip(const uint8_t *ask, int n, uint8_t *to) { // a request on the serial port
	int got = 0, r; uint8_t b[64]; if ((r = out(2, 2, ask, n, false)) < 0) return r; soft_work(ms);
	int want = 5 + ask[4];
	while (got < want) { r = in_wait(2, 3, b, 500); if (r < 0) return r; if (!got) check(r >= 4, "the beginning of the answer is whole"); memcpy(to + got, b, r); got += r; }
	return got;
}

static void adapter(void) {
	check(control(0, "80 06 00 01 00 00 08 00", d) == 8 && d[7] == 64, "adapter: first 8 bytes");
	check(C(0, "00 05 02 00 00 00 00 00") == 0, "adapter: address 2");
	if (!lossy) check(C(0, "80 06 00 01 00 00 12 00") == NOBODY, "nobody at address 0 any more"); // a real one would not even try
	check(C(2, "80 06 00 01 00 00 12 00") == 18 && !memcmp(d + 8, "\x7b\x06\x03\x23", 4), "adapter: 067B:2303");
	check(C(2, "80 06 00 02 00 00 09 00") == 9 && d[2] == 39, "adapter: configuration, beginning");
	check(C(2, "80 06 00 02 00 00 ff 00") == 39 && d[20] == 0x81 && d[27] == 0x02 && d[34] == 0x83, "adapter: configuration, three endpoints");
	check(C(2, "00 09 01 00 00 00 00 00") == 0, "adapter: active"); toggles[2][2] = toggles[2][16 + 3] = 0;
	const char *v[] = {"40 01 04 04 00 00 00 00", "c0 01 83 83 00 00 01 00", "40 01 04 04 01 00 00 00", "c0 01 83 83 00 00 01 00", "40 01 00 00 01 00 00 00", "40 01 01 00 00 00 00 00", "40 01 02 00 44 00 00 00", "c0 01 80 00 00 00 01 00", "40 01 00 00 00 00 00 00"};
	for (int i = 0; i < 9; i++) check(C(2, v[i]) == (v[i][0] == 'c'), v[i]);
	uint8_t b[600]; for (int i = 0; i < 50; i++) { check(in(2, 1, b) == NAK && in(2, 3, b) == NAK, "quiet while the port is closed"); soft_work(ms); }
	check(C(2, "21 22 01 00 00 00 00 00") == 0 && C(2, "21 22 03 00 00 00 00 00") == 0, "port open");
	memcpy(d, "\x00\xc2\x01\x00\x00\x00\x08", 7); check(control(2, "21 20 00 00 00 00 07 00", d) == 0, "115200 baud"); check(C(2, "21 22 01 00 00 00 00 00") == 0, "DTR");
	check(chip((const uint8_t *)"\x55\x02\x22\x04\x04\xd3", 6, b) == 9 && !memcmp(b, "\xaa\x82\x00\x04\x00\x00\x02\x00\x77", 9), "identity");
	check(chip((const uint8_t *)"\x55\x02\x22\x02\x01\xd8", 6, b) == 6 && b[4] == 2, "version");
	check(chip((const uint8_t *)"\x55\x02\x22\x03\x01\xd7", 6, b) == 6, "version, second part");
	check(chip((const uint8_t *)"\x55\x02\x22\x30\x02\xa9", 6, b) == 7 && b[5] == 0x80, "length");
	int n = chip((const uint8_t *)"\x55\x02\x22\x31\x80\x2a", 6, b); uint8_t sum = 0; for (int i = 1; i < 132; i++) sum += b[i];
	check(n == 133 && b[132] == (uint8_t)(0xff - sum) && b[4 + 127] == 127, "certificate of 128 bytes in three packets"); check(bridge_complete(), "certificate complete");
}

static void session(bool replug) {
	memset(toggles, 0, sizeof toggles);
	soft_bus_reset(); soft_work(++ms); check(parked, "the iPod waits");
	soft_plug(ADAPTER_PORT, true); soft_plug(IPOD_PORT, false);
	check(C(0, "80 06 00 01 00 00 08 00") == 8 && d[4] == 9, "hub: first 8 bytes");
	check(C(0, "00 05 01 00 00 00 00 00") == 0, "hub: address 1");
	check(C(1, "80 06 00 01 00 00 12 00") == 18, "hub: description");
	check(C(1, "80 06 00 02 00 00 ff 00") == 25, "hub: configuration");
	check(C(1, "80 06 00 03 00 00 ff 00") == STALL, "hub: no strings");
	check(C(1, "80 00 00 00 00 00 02 00") == 2 && d[0] == 1, "hub: self powered, still answers after a refusal");
	check(C(1, "00 09 01 00 00 00 00 00") == 0, "hub: active"); toggles[1][17] = 0;
	check(C(1, "a0 06 00 29 00 00 47 00") == 9 && d[2] == 2, "hub: two ports");
	check(C(1, "a0 00 00 00 00 00 04 00") == 4, "hub: status");
	feature(true, 8, 1); feature(true, 8, 2);
	check(news() == 2, "news on port 1"); check(status(1) == 0x10101, "adapter connected"); feature(false, 16, 1); check(status(1) == 0x101, "news seen");
	check((status(2) & 0xffff) == 0x100, "port 2 still empty");
	port_reset(1); adapter();
	soft_plug(IPOD_PORT, true); while (news() != 4) if (++ms > 100000000) break;
	check(status(2) == 0x10101, "iPod connected"); feature(false, 16, 2);
	int before = native_resets; port_reset(2); check(native_resets == before + 1 && !parked, "the real iPod answers at address 0");
	uint8_t b[600]; check(chip((const uint8_t *)"\x55\x02\x22\x04\x04\xd3", 6, b) == 9, "adapter still alive with the iPod on");
	if (!replug) return;
	soft_plug(ADAPTER_PORT, false); check(in(2, 3, b) == NOBODY, "adapter unplugged: silence"); news(); check(status(1) == 0x10100, "the car notices"); feature(false, 16, 1); check(!parked, "the iPod stays");
	soft_plug(ADAPTER_PORT, true); news(); check(status(1) == 0x10101, "plugged in again"); feature(false, 16, 1); port_reset(1); adapter();
	feature(false, 1, 2); check(parked, "port of the iPod switched off by the car");
}

int main(int c, char **v) {
	loud = c > 1 && !strcmp(v[1], "-v"); session(true); loud = 0;
	for (int i = 0; i < 400; i++) { srand(i); lossy = i % 4 != 0; ms += 1000; session(i % 3 == 0); if (bad > 20) break; }
	// nonsense from the bus
	for (int i = 0; i < 300000; i++) { int a = rand() % 4, e = rand() % 5; uint8_t b[64]; if (rand() % 2) { if (soft_out(a, e, rand() % 5 == 0) == SOFT_DATA) { for (int k = 0; k < 64; k++) b[k] = rand(); if (rand() % 2) b[0] = (uint8_t[]){0x80, 0, 0x23, 0xa3, 0x40}[rand() % 5], b[1] = rand() % 12, b[3] = rand() % 4; soft_received(rand() % 2 ? 0xc3 : 0x4b, b, rand() % 3 ? 8 : rand() % 65); } } else in(a, e, b); if (rand() % 3) soft_work(ms += rand() % 3); if (rand() % 5000 == 0) soft_bus_reset(); if (rand() % 900 == 0) soft_plug(1 + rand() % 2, rand() % 2); }
	int before = bad; lossy = 0; ms += 1000; session(true); check(bad == before, "after all this it still works");
	printf(bad ? "%d ERRORI\n" : "soft hub: all good, 402 complete connections\n", bad); return bad != 0;
}
