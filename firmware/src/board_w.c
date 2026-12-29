// Pico W: the light is connected to the radio chip.
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"
#include "program.h"

void board_init_light(void) { if (cyw43_arch_init()) panic("no radio"); }
void board_light(bool on) { cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on); }
