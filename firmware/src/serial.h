// The adapter as the car's driver sees it, a Prolific PL2303: soft.c. See ../../docs/usb-requirements.md, section 3.
#pragma once
#include <stdbool.h>
#include <stdint.h>

void serial_gone(void);
uint32_t serial_last(void); // ms, when its driver last prepared the adapter
bool serial_driver(void);   // the car has loaded its driver
bool serial_port(void);     // and opened the port
