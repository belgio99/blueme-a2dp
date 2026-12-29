#!/bin/sh
# What softwire.c puts on the wire, read back by another decoder.
set -eu
cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
{ cat <<'C'
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#define DP (1u << 17)
#define DM (1u << 18)
#define N 8192
static uint32_t samples[N]; // 48 million per second, four for each bit
static uint32_t packet(uint32_t i, uint8_t *out, uint32_t *bytes) { // begins at a K, returns where it ends
	uint32_t last = DP, ones = 0, bits = 0, value = 0;
	*bytes = 0;
	uint32_t at = i + 1; // middle of the first bit
	while (at < N) {
		uint32_t s = samples[at] & (DP | DM);
		if (!s) break; // both low: the end
		bool one = s == last;
		// follow the clock of the other side
		if (!one) { if (at && (samples[at - 1] & (DP | DM)) == last) at++; else if (at > 1 && (samples[at - 2] & (DP | DM)) != last && (samples[at - 2] & (DP | DM))) at--; }
		last = s;
		if (ones == 6) { ones = 0; at += 4; continue; } // stuffed
		ones = one ? ones + 1 : 0;
		value = value >> 1 | (one ? 0x80 : 0);
		if (++bits == 8) { if (*bytes < 80) out[(*bytes)++] = value; bits = 0; value = 0; }
		at += 4;
	}
	return at;
}
C
echo '#undef N'
sed -n '/^#define TX_DP/,/^#define OE/p' ../src/softwire.c
sed -n '/^uint32_t soft_encode/,/^}/p' ../src/softwire.c
cat <<'C'
#define N 8192
int main(void) {
	int bad = 0; uint32_t longest = 0;
	for (int i = 0; i < 20000; i++) {
		uint8_t p[68] = {0x80, 0x4b}, q[80]; uint32_t w[700], n = i < 65 ? 4 + i : i % 7 == 0 ? 2 : 4 + rand() % 65, got;
		if (n == 2) p[1] = (uint8_t[]){0xd2, 0x5a, 0x1e}[i % 3]; else for (uint32_t k = 2; k < n; k++) p[k] = i % 3 ? rand() : 0xff;
		uint32_t len = soft_encode(w, p, n), at = 40; if (len > longest) longest = len;
		for (uint32_t k = 0; k < len; k++) { if (!(w[k] & PULLUP)) bad++; w[k] &= ~PULLUP; } // the pull-up stays on
		for (int k = 0; k < N; k++) samples[k] = DP;
		for (uint32_t k = 0; k < len; k++) { uint32_t on = w[k] & 3u << 8, s = on ? (w[k] & 1u << 10 ? DP : 0) | (w[k] & 1u << 11 ? DM : 0) : DP; if (on && ((w[k] & OE) != OE || (w[k] & ~(0xfu << 8 | 1u << 14)))) bad++; for (int j = 0; j < 4; j++) samples[at++] = s; }
		uint32_t b = 8; while (b < N && !(samples[b] == DM && samples[b - 1] == DP)) b++;
		packet(b, q, &got);
		if (b != 40 || got != n || memcmp(p, q, n) || w[len - 1] != 0) { if (bad++ < 3) printf("case %d: %u bytes, read %u\n", i, n, got); }
	}
	printf(bad ? "%d ERRORS\n" : "wave: all good, the longest %2$u bit times (room for 648)\n", bad, longest); return bad != 0 || longest > 648;
}
C
} > "$T/t.c"
cc -std=gnu11 -O1 -w -fsanitize=address,undefined -o "$T/t" "$T/t.c" && "$T/t"
