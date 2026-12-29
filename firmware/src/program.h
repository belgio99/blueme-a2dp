// What differs between the programs, see CMakeLists.txt.
#pragma once
#include <stdbool.h>
#include <stdint.h>

void program_clock(void);              // the very first thing
void program_start(void);              // core 0, once, USB runs already
void program_work(void);               // core 0, every few ms
void program_button(void);             // pressed briefly

void board_init_light(void);
void board_light(bool on);
