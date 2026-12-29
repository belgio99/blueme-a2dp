#include "bridge.h"

#include <string.h>

#define CERTIFICATE 128 // bytes: one piece for the car, not a multiple of 500
#define SIGNATURE 128
#define PIECE 128
#define GAP 200 // ms of silence end an incomplete request

static uint8_t in[4 + 255 + 2];
static size_t have;
static uint32_t last_at;
static bool is_signed, complete;
static unsigned answers;

static uint8_t checksum(const uint8_t *p, size_t n) {
	uint8_t sum = 0;
	while (n--) sum += *p++;
	return 0xff - sum;
}

static void send(const uint8_t *body, size_t n) {
	uint8_t b[4 + PIECE + 2];
	b[0] = 0xaa;
	memcpy(b + 1, body, n);
	b[1 + n] = checksum(body, n);
	bridge_log("chip >", b, n + 2);
	answers++;
	bridge_output(b, n + 2);
}

static void written(bool ok) { send((uint8_t[]){0x81, !ok}, 2); }
static void refused(void) { send((uint8_t[]){0x82, 1, 0}, 3); }
static void value(const uint8_t *data, size_t n, size_t wanted) {
	uint8_t b[3 + PIECE] = {0x82, 0, (uint8_t)n};
	if (n != wanted || n > PIECE) { refused(); return; } // the car insists on what it asked for
	memcpy(b + 3, data, n);
	send(b, 3 + n);
}

static void read_register(uint8_t reg, uint8_t len) {
	uint8_t data[PIECE];
	for (int i = 0; i < PIECE; i++) data[i] = (uint8_t)i;
	switch (reg) {
	case 0x02: value((uint8_t[]){2}, 1, len); return;             // version
	case 0x03: value((uint8_t[]){0}, 1, len); return;
	case 0x04: value((uint8_t[]){0, 0, 2, 0}, 4, len); return;    // identity
	case 0x10: value((uint8_t[]){is_signed ? 0x10 : 0}, 1, len); return;
	case 0x11: value((uint8_t[]){0, SIGNATURE}, 2, len); return;
	case 0x12: value(data, SIGNATURE, len); return;
	case 0x30: value((uint8_t[]){CERTIFICATE >> 8, CERTIFICATE & 0xff}, 2, len); return;
	}
	if (reg >= 0x31 && reg <= 0x3f) {
		size_t offset = (size_t)(reg - 0x31) * PIECE;
		if (len && len <= PIECE && offset + len <= CERTIFICATE) {
			value(data, len, len);
			if (offset + len == CERTIFICATE) complete = true;
			return;
		}
	}
	refused();
}

static void write_register(uint8_t reg, const uint8_t *data, uint8_t len) {
	if (reg == 0x10) is_signed = len && data[0] & 1;
	written(reg == 0x10 || reg == 0x20 || reg == 0x21);
}

// Size of the request that begins in in[], 0 if that cannot be told yet.
static size_t request_size(void) {
	if (have < 2) return 0;
	switch (in[1]) {
	case 0: return 4;
	case 1: return have < 5 ? 0 : 5u + in[4] + 1;
	case 2: return 6;
	}
	return 1; // not a request, look for the next start
}

static void drop(size_t n) {
	have -= n;
	memmove(in, in + n, have);
}

void bridge_input(const uint8_t *p, size_t n, uint32_t now) {
	if (have && now - last_at > GAP) {
		bridge_log("chip: incomplete", in, have);
		have = 0;
	}
	last_at = now;
	for (; n; p++, n--) {
		if (!have && *p != 0x55) { bridge_log("chip: out of place", p, 1); continue; }
		in[have++] = *p;
		for (size_t size; have && (size = request_size()) && have >= size;) {
			if (size > 1) {
				bridge_log("chip <", in, size);
				if (checksum(in + 1, size - 2) != in[size - 1]) bridge_log("chip: wrong checksum", in + size - 1, 1); // better no answer than a wrong one
				else if (in[1] == 0) send((uint8_t[]){0x80, 0}, 2);
				else if (in[1] == 1) write_register(in[3], in + 5, in[4]);
				else read_register(in[3], in[4]);
			}
			drop(size);
			while (have && in[0] != 0x55) drop(1);
		}
	}
}

void bridge_reset(void) { have = 0; answers = 0; is_signed = complete = false; }
unsigned bridge_answers(void) { return answers; }
bool bridge_complete(void) { return complete; }
