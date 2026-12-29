// For the tests in the emulator: instead of a phone there is a song that does not exist and a
// tone, left and right in turn. Takes the place of bt.c and audio.c.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "bt.h"
#include "iap.h"
#include "log.h"
#include "pico/stdlib.h"

void main_tick(void);

volatile audio_stats_t audio_stats;

// ---- sound: 441 Hz is exactly 100 samples

#define PERIOD 100
#define LEVEL 5000 // of 32767, this comes out of loudspeakers
#define RAMP 441   // 10 ms, against clicks
static int16_t sine[PERIOD];
static volatile bool playing = true;
static volatile uint32_t last_packet;
static volatile uint8_t starting;

void audio_init(void) {
	for (int i = 0; i < PERIOD; i++) sine[i] = lroundf(sinf(2 * 3.14159265f * i / PERIOD) * LEVEL);
}
void audio_push(const uint8_t *frames, uint32_t len, uint32_t count) { (void)frames, (void)len, (void)count; }
void audio_flush(void) {}
bool audio_work(void) { return false; }
void audio_streaming(bool on) { (void)on; starting = 3; last_packet = time_us_32(); }

// Each second: 0.7 s of tone on one side, then silence, then the other side.
uint32_t __not_in_flash_func(audio_packet)(uint8_t *dst) {
	static uint32_t at, cycle;
	static int32_t gain; // 0 to RAMP
	uint32_t n = 44, *d = (uint32_t *)dst;
	if (++cycle == 10) cycle = 0, n = 45;
	for (uint32_t i = 0; i < n; i++) {
		uint32_t t = at % 44100;
		bool on = playing && t < 30870, right = at >= 44100;
		if (on && gain < RAMP) gain++;
		if (!on && gain > 0) gain--;
		int32_t v = sine[at % PERIOD] * gain / RAMP;
		d[i] = right ? (uint32_t)v << 16 : (uint16_t)v;
		if (++at == 88200) at = 0;
	}
	uint32_t now = time_us_32(), waited = now - last_packet;
	last_packet = now;
	if (starting) starting--;
	else if (waited > 1500) {
		audio_stats.late++, audio_stats.last_late = waited, audio_stats.late_at = now;
		if (waited > audio_stats.latest) audio_stats.latest = waited;
	}
	audio_stats.packets++;
	return n * 4;
}

// ---- the song

static player_state_t state;
static int track = 1;
static uint32_t ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void publish(bool from_start) {
	uint32_t t = ms();
	if (state.status == PLAYER_PLAYING) state.position += t - state.position_at;
	state.position_at = t;
	if (from_start) state.position = 0;
	state.status = playing ? PLAYER_PLAYING : PLAYER_PAUSED;
	// Which letters can the car show, and how many of them? There is not much room.
	static const char *const titles[] = {"Test", "àèéìòù", "ÀÈÉÌÒÙ", "çñöüß", "1234567890123456789012345678901234567890"};
	const char *title = titles[(track - 1) % 5];
	if (title[0] == '1') snprintf(state.title, sizeof state.title, "%s", title);
	else snprintf(state.title, sizeof state.title, "%d %s", track, title);
	iap_set_state(&state);
}

// The buttons of the car end up here.
void iap_action(action_t a) {
	log_line("BUTTON: %s", action_name(a));
	switch (a) {
	case ACT_PLAY: playing = true; break;
	case ACT_PAUSE: case ACT_STOP: playing = false; break;
	case ACT_NEXT: track++; publish(true); return;
	case ACT_PREVIOUS: if (track > 1) track--; publish(true); return;
	default: return;
	}
	publish(false);
}

const char *bt_name(void) { return "Pico"; }
const char *bt_load_name(void) { return bt_name(); }
void bt_rename(const char *name) { (void)name; }
void bt_allow_pairing(void) {}
bool bt_pairing(void) { return false; }
#ifdef FAKE_PHONE // for the emulator: comes after 6 s, goes after 14 s, is back after 20 s
bool bt_wants_ipod(void) { uint32_t t = ms(); return (t >= 6000 && t < 14000) || t >= 20000; }
#else
bool bt_wants_ipod(void) { return true; }
#endif

static bool tick(repeating_timer_t *t) { (void)t; main_tick(); return true; }

void bt_start(void) {
	static repeating_timer_t timer;
	state.connected = true;
	strcpy(state.device, "Test");
	strcpy(state.artist, "Blue&Me");
	strcpy(state.album, "Pico W");
	strcpy(state.genre, "Test");
	state.duration = 240000;
	publish(true);
	add_repeating_timer_ms(-5, tick, NULL, &timer);
	log_line("test: no Bluetooth, tone of 441 Hz left and right");
}
