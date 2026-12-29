// Endpoint 1 IN, isochronous: sound. Blue&Me gives up for good when a single frame
// goes unanswered, so this has two buffers in hardware and an interrupt of its own,
// in front of TinyUSB.
#pragma once
#include <stdbool.h>
#include <stdint.h>

void iso_init(void);  // after tud_init, on the same core
void iso_start(void);
void iso_stop(void);
extern volatile bool iso_running;
extern volatile uint32_t iso_at;    // us, last packet handed over
extern volatile uint32_t iso_empty; // both buffers were empty: too late
