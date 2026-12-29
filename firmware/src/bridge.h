// The adapter Fiat sold for the first Blue&Me: a serial port, and behind it a chip
// that holds a certificate. The car reads it before it says a word to the iPod.
// It never looks at the content, the iPod would. That is us, so anything will do.
// See ../../docs/serial-adapter.md. Knows nothing about the hardware.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void bridge_reset(void); // port opened, or the car is gone
void bridge_input(const uint8_t *p, size_t n, uint32_t now_ms); // bytes from the car
unsigned bridge_answers(void); // since the port was opened
bool bridge_complete(void);    // the car has read all of the certificate

// To be provided. One call is one answer and has to stay in one piece. The car
// closes the port for good if it gets a single byte it did not ask for.
void bridge_output(const uint8_t *p, size_t n);
void bridge_log(const char *what, const uint8_t *p, size_t n);
