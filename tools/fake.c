// To try the tools without a Pico: iap.c and bridge.c inside the computer.
#include <stdarg.h>
#include <string.h>
#include "../firmware/src/iap.h"
#include "../firmware/src/bridge.h"
static uint8_t q[256][300]; static int n[256], w, r;
static uint8_t s[4096]; static int sn;
static uint32_t t;
uint32_t iap_now(void) { return t += 3; }
void iap_log(const char *f, ...) { (void)f; }
void iap_action(action_t a) { (void)a; }
void iap_out(const uint8_t *p, size_t len) { n[w % 256] = iap_wrap(q[w % 256], p, len); w++; }
void bridge_output(const uint8_t *p, size_t len) { memcpy(s + sn, p, len); sn += len; }
void bridge_log(const char *a, const uint8_t *p, size_t len) { (void)a, (void)p, (void)len; }
void fake_begin(void) { static player_state_t st = {.connected = true, .status = PLAYER_PLAYING, .title = "Test 1", .artist = "Blue&Me", .album = "Pico W", .duration = 240000}; iap_init("Pico", "123"); iap_set_state(&st); w = r = 0; bridge_reset(); }
void fake_iap(const uint8_t *p, int len) { iap_frame(p, len); }
int fake_iap_read(uint8_t *out) { if (r == w) return 0; int k = n[r % 256]; memcpy(out, q[r++ % 256], k); return k; }
int fake_serial(const uint8_t *p, int len, uint8_t *out) { sn = 0; bridge_input(p, len, t += 5); memcpy(out, s, sn); return sn; }
