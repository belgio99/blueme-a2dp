// Plays the Blue&Me side of the handshake, as docs/serial-adapter.md sections 3
// and 4 have it, and is as easily offended.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/iap.h"

static uint32_t now = 1000000; static int errors, quiet;
static uint8_t q[64][300]; static size_t qn[64]; static unsigned w, rd;
uint32_t iap_now(void) { return now; }
void iap_log(const char *f, ...) { (void)f; }
void iap_action(action_t a) { if (!quiet) printf("      action: %s\n", action_name(a)); }
static void fail(const char *m) { printf("ERR   %s\n", m); errors++; }
void iap_out(const uint8_t *p, size_t n) { // what the pump of the car does with the bytes
	uint8_t b[400]; size_t m = iap_wrap(b, p, n); uint8_t sum = 0;
	if (b[0] != 0x55 || !b[1]) { fail("long form: the car would close everything"); return; }
	for (size_t i = 1; i < m; i++) sum += b[i];
	if (sum || b[1] + 3u != m) fail("wrong packet");
	memcpy(q[w % 64], b + 2, b[1]); qn[w++ % 64] = b[1];
	if (!quiet) { printf("  iPod > "); for (size_t i = 0; i < m && i < 20; i++) printf("%02X ", b[i]); puts(m > 20 ? "..." : ""); }
}
static void car(const uint8_t *p, size_t n) {
	uint8_t b[600]; size_t m = iap_wrap(b, p, n);
	if (!quiet) { printf("  car  > "); for (size_t i = 0; i < m && i < 20; i++) printf("%02X ", b[i]); puts(""); }
	iap_frame(b, m);
}
#define CAR(...) car((uint8_t[]){__VA_ARGS__}, sizeof (uint8_t[]){__VA_ARGS__})

static bool handshake(void) {
	bool a = false, b = false, asked = false; rd = w;
	CAR(0, 0x13, 0, 0, 4, 0x11, 0, 0, 0, 2, 0, 0, 2, 0);
	while (rd != w) {
		uint8_t *m = q[rd % 64]; size_t n = qn[rd++ % 64]; now += 5;
		if (m[0] == 0 && m[1] == 2) { if (m[3] == 5 && !m[2]) return true; }
		else if (m[0] == 0 && m[1] == 0x14) fail("asks for the certificate, not needed");
		else if (m[0] == 0 && m[1] == 0x19) { if (m[2]) return false; a = true; }
		else if (m[0] == 10 && m[1] == 2) { CAR(10, 3, 0, 0, 0x1f, 0x40, 0, 0, 0x7d, 0, 0, 0, 0xac, 0x44, 0, 0, 0xbb, 0x80); b = true; }
		else if (m[0] == 10 && m[1] == 4) { if (n != 14 || memcmp(m + 2, "\0\0\xac\x44", 4)) fail("sample rate"); CAR(10, 0, 0, 4); }
		else if (m[0] == 0 && m[1] == 0x10) { if (n != 5) fail("version"); if (m[2] == 0) CAR(0, 0x0f, 4); else if (m[2] == 4) CAR(0, 0x0f, 10); else return true; }
		else fail("unexpected message");
		if (a && b && !asked) { asked = true; CAR(0, 0x0f, 0); }
	}
	return false;
}
static uint8_t *first(uint8_t lingo, uint16_t cmd, const char *what) { // the first answer has to be it
	static uint8_t none[300];
	if (rd == w) { fail(what); return none; }
	uint8_t *m = q[rd % 64]; rd = w;
	unsigned c = lingo == 4 ? m[1] << 8 | m[2] : m[1];
	if (m[0] != lingo || c != cmd) fail(what); else printf("ok    %s\n", what);
	return m;
}

int main(void) {
	iap_init("Pico", "123");
	for (int round = 0; round < 2; round++) { // it reads everything again at each connection
		iap_reset();
		printf(handshake() ? "ok    handshake\n" : "ERR   handshake\n");
		rd = w; CAR(0, 5); uint8_t *m = first(0, 2, "ACK di 05"); if (m[2] || m[3] != 5) fail("stato di 05");
		rd = w; CAR(0, 0x0f, 4); m = first(0, 0x10, "version of lingo 4"); if (m[3] != 1 || m[4] < 13) fail("too old");
	}
	// How the player of the car starts (docs/connection.md, 4.1), and gives up
	// for good unless it reads "playing" within its four attempts
	for (int phone = 0; phone < 3; phone++) { // none, one that pauses, one that plays
		static const char *const who[] = {"no phone", "phone paused", "phone playing"};
		player_state_t p = {.connected = phone > 0, .status = phone == 2 ? PLAYER_PLAYING : PLAYER_PAUSED};
		quiet = 1; iap_reset(); iap_set_state(&p); handshake(); rd = w; CAR(0, 5);
		int state = 0;
		for (int i = 0; i < 4 && state != 1; i++) {
			rd = w; CAR(4, 0, 0x29, 0x0a); if (rd == w || q[rd % 64][3]) fail("play refused");
			now += 20; rd = w; CAR(4, 0, 0x1c); if (rd == w) { fail("no status"); break; }
			uint8_t *m = q[rd % 64]; state = m[qn[rd % 64] - 1]; now += 250;
		}
		quiet = 0; char what[60]; snprintf(what, sizeof what, "the car starts: %s", who[phone]);
		if (state == 1) printf("ok    %s\n", what); else fail(what);
		rd = w; CAR(4, 0, 0x29, 0x0b); rd = w; CAR(4, 0, 0x1c); if (q[rd % 64][qn[rd % 64] - 1] != 2) fail("pause from the car"); else printf("ok    pause from the car\n");
		unsigned number[3];
		for (int i = 0; i < 3; i++) { snprintf(p.title, sizeof p.title, "Track %d", i); p.connected = true; iap_set_state(&p); rd = w; CAR(4, 0, 0x1e); number[i] = q[rd % 64][6]; }
		if (number[0] == number[1] || number[1] == number[2] || !number[0] || number[0] > 2) fail("the track number changes with the track"); else printf("ok    the track number changes with the track\n");
	}
	static const char *const titles[][2] = { // UTF-8 from the phone, Latin-1 for the car
		{"Perché è così", "Perch\xe9 \xe8 cos\xec"}, {"“Città” – L’amore…", "\"Citt\xe0\" - L'amore..."}, {"🎵 Party 🎉🎉 time 🔥", "Party time"},
		{"Dvořák, Łódź, Şımarık", "Dvor\xe1k, L\xf3" "dz, Simarik"}, {"Beyoncé – Déjà Vu", "Beyonc\xe9 - D\xe9j\xe0 Vu"}, {"ß ñ Ç Ø", "\xdf \xf1 \xc7 \xd8"},
		{"東京", "?"}, {"🎵", "?"}, {"AC/DC", "AC/DC"}, {"mezza \xc3", "mezza"}, {"\xf0\x9f", "?"}};
	for (size_t i = 0; i < sizeof titles / sizeof *titles; i++) {
		player_state_t p = {.connected = true}; strcpy(p.title, titles[i][0]); quiet = 1; iap_set_state(&p); rd = w; CAR(4, 0, 0x20, 0, 0, 0, 1); quiet = 0;
		uint8_t *m = q[rd % 64]; char what[80]; snprintf(what, sizeof what, "title: %s", i < 9 ? titles[i][0] : "damaged");
		if (qn[rd % 64] == 4 + strlen(titles[i][1]) && !strcmp((char *)m + 3, titles[i][1])) printf("ok    %s\n", what); else { fail(what); printf("      %s\n", m + 3); }
	}
	int broken = 0; srand(7);
	for (int i = 0; i < 300000; i++) { // whatever a phone may send: only printable letters, never too long, never empty
		player_state_t p = {.connected = true}; int n = 1 + rand() % 249; for (int k = 0; k < n; k++) p.title[k] = 1 + rand() % 255;
		if (i % 3 == 0) for (int k = 0; k + 3 < n; k += 4) memcpy(p.title + k, "\xf0\x9f\x8e\xb5", 4);
		quiet = 1; iap_set_state(&p); rd = w; CAR(4, 0, 0x20, 0, 0, 0, 1); quiet = 0;
		uint8_t *m = q[rd % 64]; size_t len = qn[rd % 64]; bool good = len >= 5 && len <= 3 + 231 && m[len - 1] == 0;
		for (size_t k = 3; good && k + 1 < len; k++) good = (m[k] >= ' ' && m[k] < 0x7f) || m[k] > 0xa0;
		if (!good) broken++;
	}
	if (broken) fail("random texts"); else printf("ok    300000 random texts: always valid letters\n");
	iap_reset();
	player_state_t s = {.connected = true, .status = PLAYER_PLAYING, .duration = 240000};
	memset(s.title, 'T', 250); memset(s.artist, 'A', 250); memset(s.album, 'L', 250); // the longest there are
	iap_set_state(&s); quiet = 0;
	// all 23 commands of the library, with plausible parameters
	static const struct { uint8_t cmd, len, answer; } c[] = {{0x0c, 7, 0x0d}, {0x14, 0, 0x15}, {0x16, 0, 1}, {0x17, 5, 1}, {0x18, 1, 0x19}, {0x1a, 9, 0x1b},
		{0x1c, 0, 0x1d}, {0x1e, 0, 0x1f}, {0x20, 4, 0x21}, {0x22, 4, 0x23}, {0x24, 4, 0x25}, {0x28, 4, 1}, {0x29, 1, 1}, {0x2c, 0, 0x2d}, {0x2e, 1, 1},
		{0x2f, 0, 0x30}, {0x31, 1, 1}, {0x32, 9, 1}, {0x33, 0, 0x34}, {0x35, 0, 0x36}, {0x37, 4, 1}, {0x38, 6, 1}, {0x39, 0, 0x3a}};
	for (size_t i = 0; i < sizeof c / sizeof *c; i++) {
		uint8_t p[16] = {4, 0, c[i].cmd}; char what[32];
		if (c[i].cmd == 0x18 || c[i].cmd == 0x1a || c[i].cmd == 0x17 || c[i].cmd == 0x38) p[3] = 1;
		if (c[i].cmd == 0x1a) p[11] = 1;
		if (c[i].cmd == 0x29) p[3] = 0x0a;
		if (c[i].cmd == 0x0c) p[3] = 5;
		snprintf(what, sizeof what, "04/%02X -> 04/%02X", c[i].cmd, c[i].answer);
		rd = w; car(p, 3 + c[i].len); first(4, c[i].answer, what);
	}
	quiet = 1; srand(1); // nonsense must not produce anything that offends the car
	for (int i = 0; i < 300000; i++) { uint8_t p[40]; size_t n = 2 + rand() % 38; for (size_t k = 0; k < n; k++) p[k] = rand(); p[0] = (uint8_t[]){0, 2, 3, 4, 10}[rand() % 5]; if (p[0] == 4) p[1] = 0, p[2] %= 0x40; car(p, n); now += rand() % 100; if (i % 7 == 0) iap_tick(); }
	printf(errors ? "%d ERRORI\n" : "all good\n", errors);
	return errors != 0;
}
