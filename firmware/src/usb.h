// What the car sees on the USB port. Runs on core 1.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The controller of the chip is the iPod, or a disk with the logs for a computer. The hub and the
// adapter around the iPod are in soft.c. IPOD_ONLY leaves them out: for the emulator, which then has the
// iPod alone on its bus and can look at it more closely.
#ifndef IPOD_ONLY
#define IPOD_ONLY 0
#endif
typedef enum { MODE_IPOD, MODE_DISK } usb_mode_t;

void usb_init(const char *serial); // core 1
void usb_work(void);                 // core 1, main loop
void usb_set_mode(usb_mode_t mode);  // any core: unplug, change, plug in again
usb_mode_t usb_mode(void);

// core 0
void usb_send(const uint8_t *frame, size_t len);     // to the car
size_t usb_receive(uint8_t *frame, size_t max);      // from the car, 0 if there is nothing
uint32_t usb_sessions(void); // changes when a car appears or disappears
bool usb_active(void);       // the iPod configuration is selected
bool usb_streaming(void);    // the car has asked for sound, and fetches it
bool usb_seen(void);         // somebody has asked who we are
uint32_t usb_audio_at(void); // time in us when a packet of sound was last handed over
