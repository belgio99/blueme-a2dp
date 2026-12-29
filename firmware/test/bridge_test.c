// Plays the car's side with the examples of docs/serial-adapter.md.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/bridge.h"

static uint8_t out[4096]; static size_t out_n; static int calls, bad;
void bridge_output(const uint8_t *p, size_t n) { memcpy(out + out_n, p, n); out_n += n; calls++; }
void bridge_log(const char *w, const uint8_t *p, size_t n) { (void)w, (void)p, (void)n; }

static size_t hex(const char *s, uint8_t *b) { size_t n = 0; for (; *s; ) { if (*s == ' ') { s++; continue; } b[n++] = strtoul((char[]){s[0], s[1], 0}, NULL, 16); s += 2; } return n; }
static uint32_t t = 1000;
static void check(const char *name, const char *ask, const char *want, int split) {
	uint8_t a[600], w[600]; size_t an = hex(ask, a), wn = hex(want, w);
	out_n = calls = 0;
	if (split) for (size_t i = 0; i < an; i++) bridge_input(a + i, 1, t++); else bridge_input(a, an, t++);
	bool ok = out_n == wn && !memcmp(out, w, wn) && calls == (wn ? 1 : 0);
	printf("%s %s%s\n", ok ? "ok  " : "ERR ", name, split ? " (byte per byte)" : "");
	if (!ok) { bad++; for (size_t i = 0; i < out_n; i++) printf("%02X ", out[i]); puts(""); }
}

int main(void) {
	for (int split = 0; split < 2; split++) {
		bridge_reset();
		check("reg 04", "55 02 22 04 04 D3", "AA 82 00 04 00 00 02 00 77", split);
		check("reg 02", "55 02 22 02 01 D8", "AA 82 00 01 02 7A", split);
		check("reg 03", "55 02 22 03 01 D7", "AA 82 00 01 00 7C", split);
		check("reg 30", "55 02 22 30 02 A9", "AA 82 00 02 00 80 FB", split);
		if (bridge_complete()) bad++, puts("ERR  complete too early");
		// certificate: 133 bytes in one call
		uint8_t a[6]; hex("55 02 22 31 80 2A", a); out_n = calls = 0; bridge_input(a, 6, t++);
		uint8_t sum = 0; for (size_t i = 1; i + 1 < out_n; i++) sum += out[i];
		bool ok = out_n == 133 && calls == 1 && !memcmp(out, "\xaa\x82\x00\x80", 4) && out[132] == (uint8_t)(0xff - sum) && bridge_complete();
		printf("%s certificate, 133 bytes\n", ok ? "ok  " : "ERR "); bad += !ok;
		check("beyond the end", "55 02 22 32 80 29", "AA 82 01 00 7C", split);
		check("challenge, length", "55 01 23 20 02 00 14 A5", "AA 81 00 7E", split);
		check("challenge", "55 01 23 21 14 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10 11 12 13 E8", "AA 81 00 7E", split);
		check("status before", "55 02 22 10 01 CA", "AA 82 00 01 00 7C", split);
		check("signature", "55 01 23 10 01 01 C9", "AA 81 00 7E", split);
		check("status after", "55 02 22 10 01 CA", "AA 82 00 01 10 6C", split);
		check("length of the signature", "55 02 22 11 02 C8", "AA 82 00 02 00 80 FB", split);
		check("wrong checksum: silence", "55 02 22 04 04 D4", "", split);
		check("noise before", "00 FF 13 55 02 22 02 01 D8", "AA 82 00 01 02 7A", split);
		check("half a request", "55 02 22", "", split);
		t += 500;
		check("after a pause", "55 02 22 02 01 D8", "AA 82 00 01 02 7A", split);
	}
	// anything at all must not crash, and never answer more than asked
	srand(1);
	for (int i = 0; i < 200000; i++) { uint8_t r[64]; size_t n = rand() % 64; for (size_t k = 0; k < n; k++) r[k] = rand() % 4 ? rand() : 0x55; out_n = calls = 0; bridge_input(r, n, t += rand() % 300); if (out_n > 4000) return 1; }
	printf(bad ? "%d ERRORI\n" : "all good\n", bad);
	return bad != 0;
}
