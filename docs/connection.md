# When the car connects to the iPod, and what happens if it fails

Static analysis of Blue&Me 5.6. The order of things and the rules of section 0 have since been confirmed by logs from a car, the rest has not been contradicted.

- **P** = proven by code at the given place. **I** = inferred.
- `MP n+x` = Mplayer.exe, method number n, IL offset x. `LIB` = IpodLib.dll, `ISO` = isochplay.dll, `AUD` = IPODAUDIO.dll, `IPH` = IPODHID.dll (base 0x10000000, the leading 0x1000 is dropped).

## 0. Rules that matter

| # | Rule | Status |
|---|---|---|
| 1 | **One iPod arrival (0x2430) = one call of IpodConnect.** At once, in the user interface thread. No delay, no retry, no timer | P MP 138+284..2d8, 140+1b0, 425 |
| 2 | COM12 must therefore exist **before** the iPod's HID interface is loaded. If it does not, that arrival is wasted | P LIB 0b3c8 |
| 3 | After a failure only a new 0x2430 helps: unplug and replug the iPod side. Choosing Media Player does nothing | P, section 3 |
| 4 | After connecting, the car orders "play" and must read **status 1 (playing)** within about 1 s. Otherwise it treats the iPod as removed, for good | P MP 426+3c..c5, 252+53, 138+305 |
| 5 | One lost sound packet = "iPod lost". The car then goes silent and **does not** tell us: no SET_INTERFACE 0 | P AUD 27a4..27e4, 283c; LIB 108e8 |
| 6 | The adapter may leave once alternate 1 is selected | P LIB 0b438, 10680 |

## 1. Who receives the messages

| Message | Sent by | Mplayer does | Place |
|---|---|---|---|
| 0x2430 found | IPH 14f4, broadcast, after IPD1 is active | Marks "iPod mode", calls OnIpodInserted synchronously | P MP 116+279, 138+284 |
| 0x2430 again | Mplayer to itself at start, if IPD1 is already there | Same | P MP 116+352..36f |
| 0x2431 lost | IPH 1568 (unplugged), AUD 27dc (sound error) | If in iPod mode: remembers the song, leaves iPod mode, clears display and audio focus, IpodDisconnect. Else nothing | P MP 138+336..3a4 |

OnIpodInserted (P MP 140):

| Step | Condition | Result |
|---|---|---|
| 1 | Key is off (`carOn` false) | Does not connect. Sets a flag; the connection is made at the next key-on |
| 2 | WAPI_IpodConnect: already connected? Skip. Else IpodConnect, once | |
| 3 | IpodIsConnect false | Gives up |
| 4 | Voice system busy | Connected, but nothing is played yet |
| 5 | WAPI_IsEmpty | Empty = gives up |
| 6 | HandleIpodMedia: starts to play | Not playing = gives up |

"Gives up" = the same cleanup as for a removed device: media state 0, timers stopped (P MP 138+305..32e, 145).

## 2. Other moments when it tries

| Moment | Tries? | Status |
|---|---|---|
| Start of the media player, iPod already plugged in | **Yes**, once | P MP 116+352 |
| Key-on, iPod arrived while the key was off | **Yes**. The flag is never cleared on the iPod path, so also at every later key-on | P MP 153+b0..cf; only reset is 141+5dd |
| Key-on, iPod arrived with key on and failed | No | P MP 153+b5 |
| Media source button, menu, voice command, PLAY key | No. They only look at the media state | P MP 171+8, 126+219; only caller of IpodConnect is 425, only caller of that is 140 |
| Polling | No. The 1 s and 200 ms timers only read track and position | P MP 152, 161 |

The car processes key-on for the player with a delay of about 2 s (comment in the registry update, I).

## 3. After a failure

| Failed at | State left behind | New try with |
|---|---|---|
| IpodConnect | iPod mode on, not connected, ports closed | New 0x2430 |
| Empty, or not playing | Still **connected**, media state 0 = "no media" | 0x2431 **and** 0x2430, that is a real unplug |
| Sound error | Disconnected | New 0x2430 |

Keep the iPod out for at least 3 s: a late 0x2431 from the sound driver (up to 300 ms of queued packets) must not arrive after the new 0x2430 (I).

## 4. After success

### 4.1 Order of requests

| # | Car asks | iAP | Needs |
|---|---|---|---|
| 1 | Play status, up to 3 times, 250 ms apart | 04/1C | 1 or 2. Only 0 leads to a track count, and only 0 tracks mean "empty" |
| 2 | Serial number, track index, title, artist, album, genre | 00/0B, 04/1E, 20, 22, 24, 0C | Any. Compared with the last iPod, no effect on success |
| 3 | **Play** | 04/29 0A | ACK status 0 |
| 4 | Play status, up to 3 more times; each time it is not 1: play again, wait 250 ms | 04/1C, 04/29 0A | **1** |
| 5 | Only if still not 1: count playlists, select, play track 0, status | 04/18, 16, 38, 17, 28, 1C | **1**, or it gives up |
| 6 | Repeat, shuffle. If repeat is off it sets "all" | 04/2F, 2C, 31 | ACK |
| 7 | Title and so on again. Waits up to 750 ms for status 1, otherwise blank | 04/1C, 1E, 20.. | **1** |
| 8 | From then on every 1 s: index, position. While the song is shown also every 200 ms: position | 04/1E, 1C | |

Places: IsEmpty MP 417; same iPod 249; play 426; repeat and shuffle 416, 414; metadata 398; timers 152, 161.

### 4.2 Questions

| Question | Answer | Status |
|---|---|---|
| Does it play by itself? | Yes, whatever the autoplay setting | P MP 252 |
| Exception | Radio of the "new" type (RadioNav, RadioXOver) **and** iPod found within 5.5 s after key-on: only if the media player was the last source. Otherwise at the PLAY key or after the voice system | P MP 170+18, 252+ce..127 |
| Indexing? | None for iPods | P MP 140+1a3, 426+f |
| Do counts matter? | Playlists: 1 is subtracted (entry 0 is the iPod itself), so report at least 1. Tracks: at least 1 | P LIB 10fc0, MP 417 |
| Who uses GetNumberOfPlaylist? | Only next/previous group (up/down keys), as the limit of a loop | P MP 209+f1, +386 |
| IpodValidateUpDownTree | Copies memory. No traffic | P LIB 1036c |
| IpodGetMediaFileCount | 04/18 for the category being browsed, minus 2 for playlists | P LIB 118c8 |
| IpodSongPlay | Optional 18/38/18/17, then 04/28 | P LIB 109a0 |

### 4.3 Reply rules (P, LIB 07898..09760)

Every request waits 1 s for the first message. Expected replies: 16, 17, 28, 29, 2E, 31, 38: ACK 04/01 with that command, status 0. 18: 19. 1C: 1D. 1E: 1F. 20/22/24: 21/23/25. 2C: 2D. 2F: 30. 00/0B: 00/0C. The library never asks for notifications (04/26), so we must not send any.

## 5. Key-off, calls, other sources, adapter gone

| Event | Car does | Status |
|---|---|---|
| Key-off | Pause (04/29 0B) if playing, releases the sound. Stays connected | P MP 151; that 0x2406 is key-off: I |
| USB loses power or is reset | Both devices vanish: 0x2431. They return as new: 0x2430 | I |
| Phone call, old radio | Pause; afterwards waits 1 s and sends play | P MP 109 |
| Phone call or other source, new radio | Pause; PLAY key code sends play | P MP 126+a6, +352; 106 |
| While paused | Sound packets go on, only IpodDisconnect stops them | P LIB, callers of 13644 |
| **Adapter unplugs after the handshake** | Nothing. USBSER sends no message, Mplayer watches no COM port; ohci2 only clears its cable flag | P imports, MP 116+1c2..2a6 |

## 6. Switches and display

| Topic | Finding | Status |
|---|---|---|
| Setting for iPod support | None in Mplayer. Registry keys it reads: `EnableAAC`, `FileIndexMaxLen`, `MaxChangeReIndexTrigger` (sticks only), `IgnoreAudioState`, `SkipAudioStateCall` (written by itself) | P |
| Registry update | No iPod flag in the readable part. The driver key for vendor 05AC is the real switch | P for that part |
| Vehicle, language | The radio type changes 4.2 only | P |
| "iPod found", "connected", "disconnected" | Debug output, **never on the display** | P text; output channel I |
| Success | Title and artist. On the old radio for about 14 s after each start | P MP 161+df |
| Any failure | The player clears its own text. Asking it to play gives "no media" (resource `NoMedia`, wording unknown) | P MP 145+84..1de, 171+18 |

So the display tells success from failure, but **not where it failed**. Only the log of the Pico does.

| Method | Name |
|---|---|
| 116 | OnStartingUp (name from its messages) |
| 126 | RadioKeyHndl |
| 138 | MessageHandler (name from its messages) |
| 140 | OnIpodInserted |
| 145 | OnStorageRemoved (from its messages) |
| 151, 153 | OnPowerOff (inferred), OnPowerFull (from its messages) |
| 152, 161 | Track check every second, display timer every 200 ms |
| 170, 171 | OnUSBPenFound, OnPlayAnything |
| 249, 252 | CheckIpodSelection, HandleIpodMedia |
| 398, 401 | WAPI_GetMetaData, WAPI_MediaResume |
| 417, 425, 426 | WAPI_IsEmpty, WAPI_IpodConnect, WAPI_BuildPlayList |
