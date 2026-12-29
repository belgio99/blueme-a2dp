// Bluetooth: the phone. Runs on core 0.
#pragma once
#include <stdbool.h>

const char *bt_load_name(void);  // after cyw43_arch_init
const char *bt_name(void);
void bt_rename(const char *name); // any core, takes effect at the next start
void bt_start(void);
bool bt_pairing(void);        // a new phone would be let in now
bool bt_wants_ipod(void);     // any core: there is a phone, or was a moment ago. Without one the car shall stay with its radio
void bt_allow_pairing(void); // for a minute, called when somebody presses the button
