# blueme-a2dp
**Bluetooth music for the first Blue&Me, with a Raspberry Pi Pico W and a USB cable.**

The first Blue&Me can do calls over Bluetooth, but not music. If the radio has no AUX either, you're stuck with USB sticks, and this has annoyed me for years. The only live audio it accepts comes from an iPod, through an official Fiat adapter that nobody sells anymore.

So now it has one. Sort of: it's a Pico W that pretends to be the iPod, the adapter, and the USB hub between them.

```mermaid
flowchart LR
    phone["Phone"] == "Bluetooth" ==> ipod
    subgraph pico["What the car sees: all simulated by one Pico W"]
        direction LR
        ipod["iPod"] === hub["USB hub"]
        adapter["Fiat adapter"] --- hub
    end
    hub == "USB" ==> car["Blue&Me"]
```

The music sounds great, titles show up on the display, the buttons on the steering wheel work, and your navigation app talks through the car speakers. The phone reconnects by itself when you start the car. There is nothing to solder and nothing to modify: to get rid of it, unplug it.

## Will it work in my car?
**If your Blue&Me already plays music over Bluetooth**, you have the second generation and you don't need this.

**If it only does calls**, probably yes. Blue&Me was in Fiat, Alfa Romeo, Lancia and Abarth cars, and the adapter was the same for all of them. But so far it has been tested on one car only: a Grande Punto with software 5.6 and a Delphi radio, with an iPhone. If you try another car, or an Android phone, open an issue and tell me how it went, even if it went badly.

This talks to the car in a way nobody planned, so you're doing it at your own risk. If Blue&Me ever freezes, unplug the Pico, switch everything off, and give it 3 minutes. It hasn't happened to me.

## Installing it
You need a **Pico W** (the plain Pico has no Bluetooth) and a micro-USB cable that carries data, not one of those for charging only.

1. Download `blueme.uf2` from the [latest release](https://github.com/belgio99/blueme-a2dp/releases/latest).
2. Hold the BOOTSEL button while you connect the Pico to the computer, and copy the file to the `RPI-RP2` disk that shows up.
3. Press BOOTSEL once, quickly. You have a minute to pair the phone with **Blue&Me Music**. Leave the car's own Bluetooth paired too, that one is for calls.
4. In the car, wait until Blue&Me has started, plug in the Pico, and **press play on the phone**. The car switches to the media player by itself after a few seconds.

Until you press play, the car says there is no media. That's on purpose, otherwise it would leave the radio at every start, even when your phone is not there.

| Light | |
|---|---|
| One flash every 2 seconds | Waiting for music |
| Two flashes | The car has noticed something |
| Very fast | They are talking |
| Steady | Done, it's playing |
| Slow on and off | Waiting for a phone to pair |

If it keeps going from one flash to two and back, it's trying again: leave the music on for a couple of minutes. Still nothing? [docs/in-the-car.md](docs/in-the-car.md).

**Good to know**
- The volume slider on the phone jumps back to the top. The car controls the volume, as with a real iPod.
- To change the Bluetooth name, hold BOOTSEL for 3 seconds and edit `CONFIG.TXT` on the disk that shows up.

## Building it yourself
Only if you want to change something. You need `cmake`, `ninja`, `arm-none-eabi-gcc` (I used 15.2) and the [pico-sdk](https://github.com/raspberrypi/pico-sdk) 2.3.1 with its submodules.

```bash
export PICO_SDK_PATH=/path/to/pico-sdk
./build.sh
```

You'll find your `blueme.uf2` in `uf2/`.

## How is this possible?
The car wants two USB devices at once, so the original adapter had a hub inside. The Pico has a single USB controller, which can be a single device.

```mermaid
flowchart TB
    subgraph soft["Hub and Fiat adapter: USB signals made by hand"]
        direction LR
        copy["<b>DMA</b><br/>samples<br/>D+ and D-<br/>at 48 MHz"] --> pio["<b>PIO</b><br/>finds the<br/>packets,<br/>decodes<br/>the bits"] --> irq["<b>CPU: Core 1</b><br/>(interrupt)<br/>who is asked?<br/>what to say?"] --> play["<b>DMA</b><br/>sends the<br/>answer at<br/>12 Mbit/s"]
    end
    subgraph hard["iPod: USB signals made by the chip"]
        direction LR
        bt["<b>CPU: Core 0</b><br/>Bluetooth"] --> dec["<b>CPU: Core 1</b><br/>decodes the<br/>music, follows<br/>the car's clock"] --> ctrl["<b>USB</b><br/>controller"]
    end
    soft <--> wires(["USB cable:<br/>D+ and D-"])
    hard <--> wires
```

All three are fake, of course. But the iPod can at least use the USB controller of the chip. The hub and the adapter have to do without: the firmware reads and writes the same two data wires, D+ and D-, by itself, bit by bit, and has about a millionth of a second to answer. It took a few trips to the car to get right. The whole story, with all the things that went wrong, is in [docs/how-it-works.md](docs/how-it-works.md).

| Folder | |
|---|---|
| `firmware` | The program, and the tests that run without a Pico |
| `emulator` | A fake Pico plugged into a fake car. If you change something, run `./run.sh` there first (5 minutes, needs node) |
| `tools` | `car.py`: a Mac plays the car, with the real Pico. It also reads the logs |
| `docs` | How it works, and what the car expects |

The Pico keeps the logs of its last 7 starts, and `./tools/car.py logs` copies them. If you attach them to an issue, clean them up first: they contain song titles, and the name and address of your phone.

## Thanks to
- [**bt-ipod**](https://github.com/frog7227/bt-ipod) by frog7227, which already made a Pico W look like an iPod to other cars. This started from there.
- [**Pico-PIO-USB**](https://github.com/sekigon-gonnoc/Pico-PIO-USB) by sekigon-gonnoc, for the part that reads the USB signals.
- [**Life is a hack**](http://life-is-a-hack.blogspot.com/2010/04/analyzing-fiat-blue-iphone-adapter.html), who opened the original adapter in 2010 and wrote down what was inside.

MIT license, details in [THIRD_PARTY.md](THIRD_PARTY.md). Not affiliated with Fiat, Microsoft or Apple.
