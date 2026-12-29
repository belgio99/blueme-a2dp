# In the car

| # | Do | Should happen |
|---|---|---|
| 1 | Ignition on, radio on FM, wait until Blue&Me has started. Connect the Pico | The radio stays. One short flash every 2 seconds |
| 2 | Check that the phone is connected to the Pico, then **play on the phone**. For 15 seconds leave the voice and phone buttons alone | After some seconds the car changes to the media player, the light is steady |
| 3 | Next, previous, pause, play on the steering wheel | The phone obeys |
| 4 | Change to FM, and back to the media player | The car pauses the phone, and continues by itself |
| 5 | A navigation voice with the music paused | Comes out of the loudspeakers |
| 6 | Ignition off, lock the car, wait some minutes, start again | The phone reconnects by itself, play works |

While you listen to FM the phone may play, but the car does not listen to it. That is true for navigation voices, too.

## Still silent?

| Light after play | Meaning |
|---|---|
| Always one flash | The Pico hears no music. Is the phone connected to it, and playing? |
| Changes between one and two | It is trying again. Leave the music on for 2 minutes |
| Always two | The car has stopped halfway. Read the log |
| Off | No power, or no program |

Then connect the Pico to a computer, without pressing anything, and run `tools/car.py logs` and `tools/car.py diagnose`. It tells how far the car got.
Do not unplug and connect it too often before that: only the last 7 starts are kept.

**If Blue&Me freezes:** unplug the Pico, ignition off, wait 3 minutes, start again.
