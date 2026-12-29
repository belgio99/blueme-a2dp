# Work of others

| Part | From | License |
|---|---|---|
| `firmware/`, the base of it: iPod protocol, Bluetooth, audio, USB, log | [bt-ipod](https://github.com/frog7227/bt-ipod), its program for the Pico W, version 0.1.1 | MIT, (c) 2026 the ipod-bt authors, see `LICENSE` |
| `firmware/src/usb_rx.pio.h` and the way packets are received | [Pico-PIO-USB](https://github.com/sekigon-gonnoc/Pico-PIO-USB) | MIT, (c) 2021 sekigon-gonnoc, see `firmware/src/LICENSE.pico-pio-usb` |
| `emulator/rom/bootrom-b2.bin` | [pico-bootrom-rp2040](https://github.com/raspberrypi/pico-bootrom-rp2040), as it is in every RP2040 of this version | BSD 3-clause, (c) 2020 Raspberry Pi (Trading) Ltd., below |

Not in here, but part of the built program:

| Part | License |
|---|---|
| [pico-sdk](https://github.com/raspberrypi/pico-sdk) | BSD 3-clause |
| [TinyUSB](https://github.com/hathach/tinyusb) | MIT |
| [BTstack](https://github.com/bluekitchen/btstack) with the SBC decoder of Bluedroid | Free on the Pico W under `pico-sdk/src/rp2_common/pico_btstack/LICENSE.RP` |
| [cyw43-driver](https://github.com/georgerobotics/cyw43-driver) | Free on the Pico W under its `LICENSE.RP` |

The emulator is built on [rp2040js](https://github.com/wokwi/rp2040js) (MIT), which npm installs.

## BSD 3-clause, for the boot ROM

Copyright (c) 2020 Raspberry Pi (Trading) Ltd.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following
conditions are met:

1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
   disclaimer in the documentation and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING,
BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
