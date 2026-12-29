# USB requirements of the car (Blue&Me 5.6)

Static analysis. What the firmware depends on has since been confirmed by logs from a car: the two devices, the hub, the drivers, the order of the requests.

- **P** = proven by the code or data at the given address. **I** = inferred.
- `SER` = USBSER.dll (base 0x100000). `AUD` = IPODAUDIO.dll, `ISO` = isochplay.dll, `HID` = USBHID.dll, `IPH` = IPODHID.dll, `LIB` = IpodLib.dll (all base 0x10000000; the leading 0x1000 is dropped).
- `OHCI+x` = ohci2.dll delta, changed code page stored at file offset 0xb64, offset x in that page. `REG+x` = registry delta, output offset x of its first page.
- Requests are written `bmRequestType bRequest wValue wIndex wLength`, in hex.

## 0. Verdict

**One composite device cannot work with the registry we can see.** The car needs COM12, IPD1 and AIP1 at the same time (see `serial-adapter.md`, 2.2), and two of them are tied to different vendor IDs.

| Function | Registry key that loads its driver | IDs needed | Status |
|---|---|---|---|
| Serial, COM12 | `Drivers\USB\LoadClients\1659_8963\0_0_0\255_0_0\CEUSB_Driver` | **067B:2303**, device class 0/0/0 | P REG+0x750 |
| iAP, IPD1 | `Drivers\HID\LoadClients\1452\Default\Default\Ipod` | **vendor 05AC**, any interface number and usage | P REG+0x160, lookup HID 268c, 29ac |
| HID class | `Drivers\USB\LoadClients\Default\Default\3\Hid_Class` | any | P file 0x2ebc |
| Audio, AIP1 | `Drivers\USB\LoadClients\Default\Default\1\Audio_Class` | any; if vendor is 05AC, product must be 12xx | P REG+0x30e, AUD 1550-157c |

How sure this is:

- The registry delta is a list of "copy from old file" and "insert" operations. The keys above were rebuilt from it: every length fits, and all pieces that reuse the same old bytes agree (999 bytes checked, 0 conflicts).
- `USBSER`, `CEUSB_Driver`, `IPODHID` appear only in these keys and in their `ClientDrivers` / `Drivers\USBSER` counterparts. They are stored as inserted text, so the old file most likely had no other copy (I).
- SER contains code that would register 255/0/0 for **any** vendor (P 105b98, 105cac). Nothing we have calls it: neither LIB nor the readable part of Mplayer.exe contains the name (I). IPODHID.dll has no such function at all (P, exports).

**The original accessory was two devices.** The host driver was changed for it:

| What ohci2.dll does | Address |
|---|---|
| 067B:2303 attaches: logs "DENSION cable attached!" and sets a global flag | P OHCI+c58..c8c |
| 067B:2303 detaches: clears the flag | P file 0x17d4 page, +a24..a6c |
| 05AC:12xx attaches **with more than 1 configuration**, flag set: picks the configuration that has both an audio and a HID interface | P OHCI+9f0..bcc |
| Same, flag not set: picks the configuration with a mass storage interface | P OHCI+be8..c40 |
| Any device with 1 configuration: uses it, flag ignored | P OHCI+a0c, c90..ca4 |
| External hubs are supported | device class 9 branch P OHCI+e70..e90; working hub I |

## 2. Descriptors

All were run through a script that repeats the drivers' own checks.

### 2.1 iPod device, native USB of the Pico (layouts 1 and 2)

Same content as configuration 2 of `usb.c`, but as the only configuration, value 1. Interfaces: 0 audio control, 1 audio streaming, 2 HID.

```
Device (18)
12 01 00 02 00 00 00 40 AC 05 61 12 01 00 01 02
03 01
Configuration (149)
09 02 95 00 03 01 00 C0 32 09 04 00 00 00 01 01
00 00 09 24 01 00 01 1E 00 01 01 0C 24 02 01 01
02 02 02 03 00 00 00 09 24 03 02 01 01 01 01 00
09 04 01 00 00 01 02 00 00 09 04 01 01 01 01 02
00 00 07 24 01 02 01 01 00 23 24 02 01 02 02 10
09 40 1F 00 11 2B 00 E0 2E 00 80 3E 00 22 56 00
C0 5D 00 00 7D 00 44 AC 00 80 BB 00 09 05 81 01
C0 00 01 00 00 07 25 01 01 00 00 00 09 04 02 00
01 03 00 00 00 09 21 01 01 00 01 22 60 00 07 05
82 03 40 00 01
```

HID report descriptor: the 96 bytes already in `usb.c`, unchanged. Keep the product ID below 0x1290: from there on the host may send an extra power request, `40 40 0000 0000 0000` (P OHCI+a18..a74).

### 2.2 PL2303 device (layout 2 only)

Matches published dumps of a real PL2303HX (bcdDevice 3.00, same endpoints).

```
Device (18)
12 01 10 01 00 00 00 40 7B 06 03 23 00 03 01 02
00 01
Configuration (39)
09 02 27 00 01 01 00 80 32 09 04 00 00 03 FF 00
00 00 07 05 81 03 0A 00 01 07 05 02 02 40 00 00
07 05 83 02 40 00 00
```

### 2.3 Single composite (layout 3, experiment)

Interfaces: 0 serial, 1 audio control, 2 audio streaming, 3 HID. Endpoints: 81 audio, 82 HID, 83 serial interrupt, 04 serial OUT, 85 serial IN. No interface association descriptor: the device class must stay 0/0/0.

```
Device (18)
12 01 00 02 00 00 00 40 AC 05 61 12 01 00 01 02
03 01
Configuration (179)
09 02 B3 00 04 01 00 C0 32 09 04 00 00 03 FF 00
00 00 07 05 83 03 0A 00 01 07 05 04 02 40 00 00
07 05 85 02 40 00 00 09 04 01 00 00 01 01 00 00
09 24 01 00 01 1E 00 01 02 0C 24 02 01 01 02 02
02 03 00 00 00 09 24 03 02 01 01 01 01 00 09 04
02 00 00 01 02 00 00 09 04 02 01 01 01 02 00 00
07 24 01 02 01 01 00 23 24 02 01 02 02 10 09 40
1F 00 11 2B 00 E0 2E 00 80 3E 00 22 56 00 C0 5D
00 00 7D 00 44 AC 00 80 BB 00 09 05 81 01 C0 00
01 00 00 07 25 01 01 00 00 00 09 04 03 00 01 03
00 00 00 09 21 01 01 00 01 22 60 00 07 05 82 03
40 00 01
```

## 3. USBSER

### 3.1 What it requires

| Item | Finding | Status |
|---|---|---|
| Endpoints | Opens the first three of the interface **by position**: interrupt IN, bulk OUT, bulk IN. Addresses are free | P SER 102a74-102ab4, 102ea4 |
| Interrupt endpoint | Required, must be first. The only type check made | P 102a44-102a5c |
| Types of the other two, endpoint count | Not checked | P 102a84 |
| Interface number, number of interfaces or configurations | Not checked. Never sends SET_INTERFACE or SET_CONFIGURATION | P 105da8-105ed4 |
| VID/PID, bcdDevice | Not checked in the DLL (only by the registry match) | P 105da8 |
| bMaxPacketSize0 | 64 = "HX" type, else old type. Changes one init value and the flow control mask | P 102a34-102a40, 103104 |
| Instances | One. State is in globals | P 105de8, 10a0c0 |
| COM number | Not in the DLL. It reads only `DeviceArrayIndex` and logs it. LIB opens `$device\COM12`; the index must come from `Drivers\USBSER`, whose text is not readable | P 101118, 10419c; LIB 13adc |

### 3.2 Control requests, in order

`wIndex` of class requests is hard-coded to **0** (P 102cc8-102cf4). On a composite, answer 21/20, 21/22 and 21/23 by request number, whatever interface 0 is.

| When | Request | Answer / data | Address |
|---|---|---|---|
| Attach | `40 01 0404 0000 0000` | ACK | P 1031dc |
| | `C0 01 8383 0000 0001` | 1 byte, e.g. 00 | P 103200 |
| | `40 01 0404 0001 0000` | ACK | |
| | `C0 01 8383 0000 0001` | 1 byte, e.g. 00. If the two bytes are 7B 06, the next three requests are skipped | P 103240, 102c04 |
| | `40 01 0000 0001 0000` | ACK | P 103104 |
| | `40 01 0001 0000 0000` | ACK | |
| | `40 01 0002 0044 0000` | ACK (0004 if bMaxPacketSize0 is not 64) | |
| Port open | `C0 01 0080 0000 0001` | 1 byte r, e.g. 00 | P 101e4c |
| | `40 01 0000 00xx 0000` | ACK. xx = r & 0F, or r \| 60 with CTS flow control (3F and 40 on the old type) | P 101e7c-101ed4 |
| | `21 22 0001 0000 0000` | ACK (DTR) | P 101988 |
| | `21 22 0003 0000 0000` | ACK (DTR + RTS) | P 101a94 |
| SetCommState | `21 20 0000 0000 0007` | Data `00 C2 01 00 00 00 08` = 115200 8N1. One request per **changed** field | P 101f6c-101ff0, 10206c |
| | `C0 01 0080 ...`, `40 01 0000 ...` | as above | P 102040 |
| | `21 22 0003 ...`, `21 22 0001 ...` | ACK. IpodLib disables RTS, so the final state is DTR only | P 103e78-103f04; LIB feb0 |
| Break (not used by LIB) | `21 23 FFFF 0000 0000`, `21 23 0000 ...` | ACK | P 101bac, 101b28 |
| Purge, timeouts, modem status, **close** | none. The device cannot see the port close | | P 101de0, 10228c, 101d34, 1012f8 |

- `GET_LINE_CODING` (A1 21) is never sent: all class requests go OUT (P, every caller of 102ca8 passes direction 0).
- Results are ignored, but every request waits without a timeout: never leave one unanswered (P 102d4c, 102e30).
- Never STALL EP0. No driver here resets the default pipe (P). Whether a stall leaves it blocked is up to usbd/ohci2 (I).

### 3.3 Data

| Topic | Finding | Status |
|---|---|---|
| **Data before the port exists** | The worker thread starts reading in attach (0x102c34, 0x102c54), and uses a pointer that COM_Init sets later, when attach calls ActivateDevice (0x105eb0). Any completed interrupt or bulk IN before that, even an empty one, dereferences NULL (or freed memory after a re-attach). **NAK both IN endpoints until COM12 exists** | P 0x103534-0x103544, 0x1033ec |
| Data right after DTR/RTS | Open resets the receive counters after those two requests: bytes sent in between are lost. Wait for the car's first bulk OUT | P 1044b4, 1013d8 |
| Interrupt packet | 10 bytes; byte 8 = status: 80 CTS, 02 DSR, 01 DCD, 08 RI, 04 break, 10/20/40 errors. The request does not allow short packets: always send exactly 10 | P 102f80, 103344-1033d0; short packet effect I |
| Status needed to transmit? | No. CTS matters only with CTS flow control, which LIB does not enable. No interrupt packet is ever required | P 101e7c, 103818; LIB fea4 |
| Bulk IN | One 64-byte request at a time, short packets allowed. Zero length is harmless once COM12 exists, open or not. A failed request is issued again without clearing the halt, so three errors end reception for good | P 0x102ee4, 0x102c44, 0x103534, 0x1035e0 |
| Bulk OUT | One transfer per WriteFile, any length. No zero-length packet added by this driver. Parse by content, not by packet | P 101674, 102f30 |
| Bulk OUT not drained | WriteFile blocks with no time limit. Always accept | P 104df0; LIB ff7c |
| One packet across two reads | A packet of up to 64 bytes becomes visible at once, **except** where the 2048-byte receive ring wraps: the rest then stays hidden until the next packet arrives. The ring restarts at each open, so keep replies under 2048 bytes per open | P 1038f8-103a78, 101504, 104564 |

This answers open points 1, 2 and 6 of `serial-adapter.md`. A 128-byte certificate (about 170 bytes in total) stays far below the limit.

## 4. IPODAUDIO + isochplay

| Topic | Finding | Status |
|---|---|---|
| Interface accepted | Class 1 whose first endpoint has attribute bit 0 set and is IN. Audio control and alternate 0 are refused, alternate 1 is accepted | P AUD 1584-15a8 |
| Why alternate 1 is offered | The host driver overwrites bNumInterfaces with the count of all interface descriptors, alternates included | P OHCI+bdc; effect I |
| Alternates | Streaming descriptors must be **contiguous**, with the zero-bandwidth one first and the endpoint one last. The last alternate sets the packet size | P AUD 1d4c-1fb8 |
| Class descriptors | General (7 bytes) then format type must directly follow the interface. At most 30 rates | order P 1dfc-1ef0; limit I (176-byte record) |
| Format, rates | Read but never compared with anything. Always plays 2 channels, 16 bits | P AUD 1dfc; LIB 106a0 |
| Interface numbers | Taken from the descriptors, any value works | P AUD 1bbc |
| SET_INTERFACE at attach | `01 0B 0000 <AS> 0000` | P AUD 16a8 |
| ... at each connect | alternate 0 before the handshake, alternate 1 after it | P LIB 10660, 10680; ISO 16e0, 1758 |
| Sampling rate | `22 01 0100 0081 0003`, 3 bytes little-endian. Sent at playback start and on each rate change. No GET_CUR | P AUD 2a34, 26e0; ISO 1128, 1238 |
| When | After streaming has already started. Do not wait for it | P ISO 1950 -> AUD 1824; ISO 10ec |
| Which rate | The one the iPod announces by iAP, default 44100 | `serial-adapter.md`, 4 |
| Transfers | 5 queued, each min(60, 12288 / wMaxPacketSize) frames: about 300 ms of buffer | P AUD 2250, 2590-25b8 |
| Short or empty packets | Fine, any length up to wMaxPacketSize. Data is simply joined | P AUD 23b8-2404 |
| **No answer in a frame** | Error 5 stops streaming for good and broadcasts "iPod lost" (0x2431). **One missed frame is enough** | P AUD 24d8-250c, 27a4-27e4; error 5 = device not responding I (OHCI codes) |
| Other errors | Up to 60 ms of sound dropped, streaming goes on | P AUD 2500-2518 |
| Audio missing or AIP1 not opened | IpodConnect disconnects and reports failure | P LIB 106bc-106f0 |
| `IpodAudioPresent` | Looks for "IPD1" in the active driver list, not for the audio device | P ISO 14a8-1644 |

## 5. USBHID + IPODHID

| Topic | Finding | Status |
|---|---|---|
| Endpoints | First IN endpoint that is not control. An OUT endpoint is ignored | P HID 1ce0-1d90 |
| HID descriptor | Must directly follow the interface descriptor | P HID 2164-219c, 225c |
| Report descriptor | `81 06 2200 <itf> <len>`. The answer must have **exactly** wDescriptorLength bytes | P HID 227c-230c |
| Boot subclass | Subclass 1 triggers SET_PROTOCOL `21 0B 0001 <itf>`. Keep 0 | P HID 21dc-2254 |
| SET_IDLE | `21 0A 0000 <itf> 0000`, after the report descriptor. Result ignored | P HID 28a0, 1a14 |
| Usage page, usage | Not checked | P HID 29ac (falls back to Default), IPH 1340 |
| Report IDs | Must be used. Up to 20 output entries, **listed by growing size, largest last** | P IPH 13c4, 15f0-1638, 165c |
| Car to device | Only `21 09 02<id> <itf> <len>`, no time limit. Never via an OUT endpoint | P IPH 1718-1740, HID 16b8 |
| Reading | Continuous interrupt requests of the largest input report size (64). Short reports allowed | P HID 1db8, 1e90 |
| Read queue | 512 reports, then a 3072-byte ring. A reader later than 500 ms loses data | P HID 2e18, 3294-32bc; IPH 11dc-1234 |
| Report ID and link byte from us | Both are dropped **without being looked at**; everything after them, padding included, joins the byte stream. Pad only the last report of a packet | P IPH 1238-1280 |
| Errors on the IN endpoint | Pipe reset, CLEAR_FEATURE after a stall, 25 ms pause, retry | P HID 1f3c-1f84 |

### 5.1 How a long packet is split (IPH 15c0)

wLength is the descriptor's report count, so each report carries **one byte less** than the descriptor allows.

| ID | Report count | wLength | Bytes on the wire | iAP bytes |
|---|---|---|---|---|
| 05 | 8 | 8 | id, link, data | 6 |
| 06 | 10 | 10 | | 8 |
| 07 | 14 | 14 | | 12 |
| 08 | 20 | 20 | | 18 |
| 09 | 63 | 63 | | 61 |

| Packet of n bytes | Reports | Link byte |
|---|---|---|
| n <= 61 | One: the first ID whose count is at least n + 2, zero padded | 00 |
| n > 61 | All with ID 09, 61 bytes each, the last one zero padded | 02 first, 03 middle, 01 last |

`usb_receive()` already copes, because it uses min(table size, received length - 2).

## 6. Composite question

| Point | Effect | Status |
|---|---|---|
| Vendor IDs | Blocks a single device (section 0) | P |
| USBSER wIndex 0 | Harmless if requests are told apart by number | P 102cc8 |
| Audio, HID interface numbers | Dynamic in both | P AUD 1bbc, HID 1554 |
| Audio control must be interface 0? | No | P AUD 1d24-1d84 |
| Single instance | One USBSER, one AIP1, one IPD1 | P / I |
| Several configurations | Only matter for 05AC:12xx (section 0) | P |
| Interface order | Drivers are probably loaded in descriptor order: serial, audio, HID last, because HID triggers the connection | I |
