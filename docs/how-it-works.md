# How it works, and what went wrong on the way

## What the car wants

| | |
|---|---|
| A hub | 0424:2512, two ports |
| Port 1: a PL2303 serial adapter (067B:2303) | The car's driver makes COM12 out of it. Behind it sits a chip with a certificate. The car reads it all, and does not check what is in it. [serial-adapter.md](serial-adapter.md) |
| Port 2: an iPod (05AC:1261) | USB audio, 44100 Hz, and the iPod Accessory Protocol over HID |

When the iPod appears the car tries to connect **once**: open COM12, read the certificate, greet the iPod, press play, ask for sound.
If anything fails it stays silent until the iPod is unplugged and plugged in again. [connection.md](connection.md), [usb-requirements.md](usb-requirements.md)

## One chip, three devices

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

The RP2040 has one USB controller, and it can be one device. The firmware uses it for the iPod, because audio needs an answer in every millisecond.
For the hub and the adapter it makes the USB signals itself, on the same two data wires, D+ and D-, `softwire.c`:

- **Listening.** A DMA channel copies `USBPHY_DIRECT`, the raw state of the lines, to a PIO at 48 MHz: this USB runs at 12 Mbit/s, so that is
  four samples for each bit. The PIO puts it on GP0 and GP1 (leave these two pins alone), where the receiver of [Pico-PIO-USB](https://github.com/sekigon-gonnoc/Pico-PIO-USB) decodes it.
- **Answering.** An interrupt on core 1 looks who is asked. Answers are lists of line states, prepared in advance; DMA plays them into the
  registers of the PHY, one state per bit. There is about a microsecond from the end of the question to the beginning of the answer.
- **Silence.** While the software talks, the controller is disconnected from the lines, as it would be behind a real hub.

Core 0 does Bluetooth, core 1 USB, decoding SBC, and resampling to the clock of the car.

## The order of things

```mermaid
sequenceDiagram
    participant P as Phone
    participant W as Pico W
    participant C as Blue&Me
    Note over W,C: Ignition on: an empty hub, the radio plays
    P->>W: music starts
    W->>C: adapter plugged in
    C->>W: loads its driver
    W->>C: iPod plugged in
    C->>W: opens it, wants the certificate
    W->>C: certificate
    C->>W: greets the iPod, play, send sound
    W->>C: sound, title, artist
    Note over W,C: Adapter unplugged, its work is done
    C->>W: buttons on the steering wheel
    W->>P: next, previous, pause
```

1. Power on: only the hub.
2. The phone plays, music or a navigation voice: the adapter is plugged in.
3. The car has loaded its driver: the iPod is plugged in.
4. The car opens COM12, reads the certificate, greets the iPod, asks for sound. The adapter is unplugged, it has done its work.
5. No success: unplug both, try again, up to 20 times quickly. Two ways of being asked (below) in turn.

## Lessons

Each of these cost hours, and none showed in the tests we had at that time.

**An OHCI host counts errors in total, not in a row.** The driver keeps one request pending on the adapter, and the car asked 90,000
times per second. We answered "nothing yet" (NAK), and after 0.1 to 0.8 seconds it never asked again. A NAK does not reset the error
count of a transfer (OpenHCI 1.0a, 4.3.1.3.6.1 and 4.3.1.3.7.1): three damaged answers among tens of thousands are enough, and this driver
does not clear the halt. xHCI, in any modern computer, forgives that, so at the desk everything was fine. Two cures, tried in turn:

- the endpoint calls itself an *interrupt* endpoint with an interval of 1 ms, so there are 1,000 questions per second instead of 90,000. The driver looks
  at the type of the first endpoint only;
- empty packets instead of NAKs. Each one is a success and resets the count. But a packet of any kind before COM12 exists makes the driver use a
  NULL pointer, so they begin only when the car turns to the other port of the hub, and with some delay.

**Two bit times.** This host leaves only that between "now data for you" and the data. The receiver has to be ready again within 30 cycles, which
takes assembly with everything in registers before the end of the first packet comes.

**Code that runs with interrupts off has to be in RAM.** A few lines were not, each cache miss cost a microsecond, and the car got no answer.
`firmware/test/locks.sh` now looks for such places in the finished program.

**The controller goes deaf** (erratum RP2040-E15) when it hears the soft hub's answers to a host that asks without pause. A device behind a real hub never
hears those. Hence the silence above.

**`SM_RESTART` right after a forced jump of a PIO state machine spoils the next packet.** On the chip only, in no simulator. `mov isr, null` in the program does
the same job without it.

**A reply that begins 0.2 µs later is no reply.** 654 cycles after the start of the question were fine, 690 were not.

**A lost confirmation has to be answered with the same packet again**, also if it was an empty one and there is something to say by now. Otherwise the host takes the
news for a repetition and drops it.

**A slider that does nothing looks broken.** The phone cannot be told that the volume is fixed. So its slider goes back to full.
