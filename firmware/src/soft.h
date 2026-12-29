// Two devices in software on the bus of the chip's own USB port: a hub, and on its
// first connector the adapter. The iPod, done by the hardware, is on the second. That
// way one Pico is everything the car wants to see.
//   soft.c      what the devices say. Knows nothing about the hardware.
//   softwire.c  the signals.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef __not_in_flash_func
#include "pico.h"
#endif

#define ADAPTER_PORT 1
#define IPOD_PORT 2
#define SOFT_WAVE 648 // bit times of the longest packet, stuffed bits included

// ---- called for what happens on the bus, from the interrupt: short, and in RAM
typedef enum { SOFT_NONE, SOFT_NAK, SOFT_STALL, SOFT_DATA } soft_answer_t;
soft_answer_t soft_in(uint8_t address, uint8_t ep, const uint32_t **wave, uint32_t *len);
void soft_acked(void); // the packet of the last soft_in has arrived
// The answer to the question that comes all the time, "adapter, any data?", is ready before it is
// asked: found out in soft_in() it left 0.2 us too late for the Mac. The interrupt compares the
// question with token and plays wave, or says no if len is 0, and then tells how it went.
typedef struct {
	uint32_t token; // address, endpoint and CRC5, as on the bus
	const uint32_t *wave;
	uint32_t len;
	uint32_t polls; // how often it was asked
} soft_quick_t;
extern volatile soft_quick_t soft_quick;
void soft_quick_acked(void);
void soft_quick_lost(void); // no confirmation

soft_answer_t soft_out(uint8_t address, uint8_t ep, bool setup); // SOFT_DATA: we take it
void soft_received(uint8_t pid, const uint8_t *data, uint32_t n);
void soft_bus_reset(void);

// ---- everything else, never at the same time as itself
void soft_work(uint32_t now_ms); // after each of the above, and every ms
void soft_plug(int port, bool in);
bool soft_plugged(int port);
// Before the adapter is plugged in: how it shall be asked for data. once_per_ms: its endpoint says it is
// an interrupt endpoint, so the car asks 1000 times per second and a NAK does no harm. Otherwise bulk,
// like the original: 90000 times per second, and empty packets instead of NAKs as soon as possible.
// com12_ms: so long after the last request of its driver at the earliest.
void soft_adapter_kind(bool once_per_ms, uint32_t com12_ms);
bool soft_enabled(int port); // the car has switched it on

// ---- to be provided
uint32_t soft_encode(uint32_t *wave, const uint8_t *packet, uint32_t n); // SYNC to CRC
void soft_wake(void);         // have soft_work called soon, from the interrupt
uint32_t soft_adapter_polls(void); // how often the car has asked it for data
bool soft_adapter_known(void); // the car has got as far as to configure it
void soft_lock(void);         // keep the interrupt out for a moment
void soft_unlock(void);
int usb_debug(uint16_t index, uint8_t *answer, uint32_t max); // usb.c: access for the developer
void soft_native_reset(void); // the iPod shall listen to address 0 now
void soft_native_park(void);  // and now to none
