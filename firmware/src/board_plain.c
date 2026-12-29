// A Pico without radio. On a Pico W the light stays off, everything else works.
#include "hardware/gpio.h"
#include "program.h"

void board_init_light(void) { gpio_init(25); gpio_set_dir(25, GPIO_OUT); }
void board_light(bool on) { gpio_put(25, on); }
