#pragma once
#include <stdbool.h>
#include <stdint.h>
void softwire_init(void);   // core 0, before the radio looks for a PIO
void softwire_start(uint8_t soft_irq); // core 1: listen, wake this interrupt for soft_work
void softwire_stop(void);
void softwire_check(void);  // every ms
typedef struct { uint32_t packets, tokens, answers, naks, acks, lost, bad, slow, bad_was, lost_was, stuck; } softwire_stats_t;
extern volatile softwire_stats_t softwire_stats;
extern volatile uint32_t softwire_last[32], softwire_last_n; // us << 3 | what it was
