# Serial adapter (COM12) protocol, as used by IpodLib.dll

Source: static analysis of IpodLib.dll (version string "01.29", image base 0x10000000). The firmware is built after it, and the car accepts it.

- **P** = proven by the code at the given address. **I** = inferred.
- COREDLL imports are by ordinal only. Their names are inferred from the arguments: 113/118 Get/SetCommState, 114/119 Get/SetCommTimeouts, 168 CreateFileW, 170/171 Read/WriteFile, 175 FlushFileBuffers, 496 Sleep, 497 WaitForSingleObject.
- "Bridge" = the serial device behind `$device\COM12`. "iPod" = the device behind `IPD1:`.

## 0. Rules that matter most

| # | Rule | Status |
|---|---|---|
| 1 | Bridge requests start with 0x55, replies with 0xAA. Checksum = 0xFF - (sum of all bytes after the start byte) mod 256. | P 0x10006b0c, 0x10006bf8, 0x100069a4 |
| 2 | **Never send an unrequested, wrong or badly checksummed byte on COM12.** The first bad byte ends the car's reader thread; every later read fails at once until the port is reopened. | P 0x10006fa8 -> 0x10007048, 0x1000405c |
| 3 | The first 4 bytes of a 0x82 reply (`AA 82 st len`) must reach the car together: status+len is one ReadFile whose short count is not checked. Send them in one USB packet. | P 0x10006a30-0x10006a4c; packet advice I |
| 4 | Reply within 1 s. There are no retries on the bridge. | P 0x1000fa3c, 0x100059f8 |
| 5 | The certificate is never validated by the DLL. Any bytes will do. Use a length of 128 (one chunk, one iAP section). | P 0x10005210; advice I |
| 6 | The signature (0x17) is **not** required for success. If the iPod never sends 0x17, the bridge is only read. | P 0x1000b87c, 0x1000bb30 |
| 7 | Handshake success on the 3rd attempt is reported as failure. Only attempts 1 and 2 count. | P 0x1000b63c, 0x1000bd44 |
| 8 | iPod -> car packets must use the short form (LEN 1..255). A long-form packet fails the checksum test and closes all ports. | P 0x1000f490, 0x100048e8 |

## 1. Wire format

### 1.1 Requests (car -> bridge)

Built by 0x10006b0c, sent with one WriteFile + flush (0x1000fb8c). There is no length field for the whole frame.

| Request | Bytes | Built at | Used? |
|---|---|---|---|
| Command 0 | `55 00 arg ck` | 0x100063dc | **Never** (no caller in the DLL) |
| Write register | `55 01 23 reg len data[len] ck` | 0x10006454 | Only for the signature |
| Read register | `55 02 22 reg len ck` | 0x100064ec | Always |

`22`/`23` look like the coprocessor's I2C address with the R/W bit (I). The emulator can treat them as constants.

Checksum (P 0x10006bf8): sum of every byte after 0x55 up to the last byte before `ck`, then `ck = 0xFF - (sum & 0xFF)`. This is not the iAP checksum, which is `0x100 - sum` (0x100036fc).

### 1.2 Replies (bridge -> car)

Received at 0x10006910, parsed at 0x100066d8. Checksum: same formula, over every byte after 0xAA (0x10006a74, 0x10006bb8).

| Type | Bytes | Meaning | Accepted for |
|---|---|---|---|
| 0x80 | `AA 80 st ck` | Status only | Nothing the car sends. Probably the answer to command 0 (I) |
| 0x81 | `AA 81 st ck` | Write result | Writes only (0x10005758, 0x10005db4, 0x10005e78) |
| 0x82 | `AA 82 st len data[len] ck` | Read result | Reads only (0x10005a54 and the same test in each reader) |

| Field | Rule | Address |
|---|---|---|
| st | 0 = success. Any other value = failure; values are not told apart. | 0x10005a70, 0x10005774 |
| len | Must equal the requested length exactly. Exception: certificate chunks, see 1.4. | 0x10005a94, 0x10005094, 0x10005c34, 0x100058d4 |
| len on error | `len` must still be present (`AA 82 01 00 7C`), because the receiver always reads it. | 0x10006a30 |
| multi-byte values | Big-endian. | 0x10005940 (device ID), 0x10005c64 (cert length), 0x10006040 (signature length), 0x10005d20 (challenge length) |

A wrong type or status makes that one operation fail. A bad start byte, unknown type or bad checksum also ends the reader thread (rule 2).

### 1.3 Registers

| Reg | Dir | Len | Content | Car's check | Address |
|---|---|---|---|---|---|
| 0x04 | R | 4 | Device ID | None. 0 is accepted, but then the iAP option bits are 0 instead of 2 | 0x1000598c, 0x1000d29c |
| 0x02 | R | 1 | Auth version, major | None | 0x10004f88 |
| 0x03 | R | 1 | Auth version, minor | None | 0x100050e4 |
| 0x30 | R | 2 | Certificate length | 1..1920 (0x0780), otherwise the connection fails | 0x10005b24, 0x10005240 |
| 0x31.. | R | <=128 | Certificate data | Total must equal the length | 0x10005210 |
| 0x20 | W | 2 | Challenge length (`00 14`) | reply 0x81, st 0 | 0x10005d2c |
| 0x21 | W | 20 | Challenge | reply 0x81, st 0 | 0x10005df0 |
| 0x10 | W | 1 | `01` = start signature | reply 0x81, st 0 | 0x10005688 |
| 0x10 | R | 1 | Status. Done when bit 7 = 0 and bits 6..4 = 1, e.g. `10` | polled | 0x100054a4, 0x1000612c |
| 0x11 | R | 2 | Signature length | Not checked. **Must be 1..128**: the car's buffer is a 128-byte stack array | 0x10005f08, 0x1000bb5c |
| 0x12 | R | sig. length | Signature | One single read | 0x100057c8 |

### 1.4 Certificate chunks (P 0x10005210)

- Request length = min(128, remaining). The register starts at 0x31 and goes up by 1 per chunk. The maximum of 1920 bytes gives 15 chunks, 0x31..0x3F.
- A reply with `len` 0 or > 128 aborts (0x10005380, 0x100053a8).
- A shorter chunk is accepted and the next register is read. The final total must match exactly (0x10005430).
- Never return more than requested: the car copies `len` bytes into a buffer sized to the certificate length.
- Avoid lengths that are multiples of 500: the car then announces one extra, empty iAP section (0x1000b65c computes `length / 500` as the last index).

### 1.5 Worked examples

Data values are samples. All checksums were computed with the formula above.

| Step | Car -> bridge | Bridge -> car |
|---|---|---|
| Read reg 4 (ID 0x00000200) | `55 02 22 04 04 D3` | `AA 82 00 04 00 00 02 00 77` |
| Read reg 2 (major 2) | `55 02 22 02 01 D8` | `AA 82 00 01 02 7A` |
| Read reg 3 (minor 0) | `55 02 22 03 01 D7` | `AA 82 00 01 00 7C` |
| Read reg 0x30 (900) | `55 02 22 30 02 A9` | `AA 82 00 02 03 84 F4` |
| Read reg 0x30 (128) | same | `AA 82 00 02 00 80 FB` |
| Write challenge length | `55 01 23 20 02 00 14 A5` | `AA 81 00 7E` |
| Write challenge 00..13 | `55 01 23 21 14 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10 11 12 13 E8` | `AA 81 00 7E` |
| Start signature | `55 01 23 10 01 01 C9` | `AA 81 00 7E` |
| Poll status (done) | `55 02 22 10 01 CA` | `AA 82 00 01 10 6C` |
| Signature length (128) | `55 02 22 11 02 C8` | `AA 82 00 02 00 80 FB` |
| Signature | `55 02 22 12 80 49` | `AA 82 00 80 <128 bytes> ck` |
| Write refused | | `AA 81 01 7D` |
| Read refused | | `AA 82 01 00 7C` |

900-byte certificate, 8 chunks:

| Reg | Offset | Len | Request |
|---|---|---|---|
| 31 | 0 | 128 | `55 02 22 31 80 2A` |
| 32 | 128 | 128 | `55 02 22 32 80 29` |
| 33 | 256 | 128 | `55 02 22 33 80 28` |
| 34 | 384 | 128 | `55 02 22 34 80 27` |
| 35 | 512 | 128 | `55 02 22 35 80 26` |
| 36 | 640 | 128 | `55 02 22 36 80 25` |
| 37 | 768 | 128 | `55 02 22 37 80 24` |
| 38 | 896 | 4 | `55 02 22 38 04 9F` |

A 128-byte reply is 133 bytes long: `AA 82 00 80 <128> ck`. With 128 zero bytes, ck = `FD`.

## 2. Order of operations

### 2.1 Serial port

| Item | Value | Address |
|---|---|---|
| Name | `$device\COM12` | 0x10013adc |
| Open | CreateFileW, read+write, no sharing, OPEN_EXISTING | 0x1000fe40 |
| DCB | 115200, 8 data bits, no parity, 1 stop bit | 0x100072a0, 0x1000fea4-0x1000fed4 |
| RTS | fRtsControl set to 0 (disabled) | 0x1000feb0 |
| DTR, CTS, XON | Left at the driver's defaults. No other comm call is imported | 0x1000fea4 |
| Timeouts | ReadInterval 0xFFFFFFFF, all others 0: ReadFile returns at once | 0x1000ff6c-0x1000ff9c |
| Read loop | If 0 bytes: Sleep(100), try again, forever. A ReadFile error ends the thread | 0x1000fc58 |
| Purge | None. Results of the DCB and timeout calls are ignored | 0x1000fd60 |
| Reply timeout | 1 s per reply, started after the write is flushed | 0x1000fa3c |

Do not wait for DTR or RTS before answering (I; follows from the RTS and DTR rows).

### 2.2 Sequence

| # | Step | On failure | Address |
|---|---|---|---|
| 1 | IpodConnect selects the zero-bandwidth audio interface | ignored | 0x10010660 |
| 2 | Open COM12, start reader thread | connect fails, IPD1 is never opened | 0x1000b3c8, 0x10004e90 |
| 3 | Open `IPD1:`, start its reader thread | connect fails | 0x100072e0 |
| 4 | Read reg 4, 2, 3, 0x30, 0x31.. | connect fails, no iAP message is sent | 0x1000b5d0-0x1000b620 |
| 5 | iAP handshake, up to 3 attempts (section 3) | connect fails | 0x1000b650 |
| 6 | If `logo_bmw.bmp` can be opened: image upload | skipped if the file is missing | 0x10007378, 0x10013b54 |
| 7 | Close COM12 (after success and after failure) | | 0x1000b438 |

- There is no reset, no command 0 and no retry of a bridge transaction.
- The message queue is emptied before reg 4, 2, 0x30 and the first chunk, but not between reg 2 and 3 or between chunks (0x10005288).
- All registers are read again at each IpodConnect: the certificate cache is dropped on close (0x10004f40).
- COM12 is closed once the handshake ends, so no bridge traffic exists during playback.
- Expected time for step 4: up to about 100 ms per transaction because of the Sleep(100) poll (I). That is 12 transactions for 900 bytes, 5 for 128 bytes.

## 3. iAP handshake (0x1000b5a4)

### 3.1 Framing on IPD1 (P 0x1000f490, 0x1000f7b4, 0x1000cd4c)

`55 LEN lingo cmd data ck`, with no leading 0xFF; ck = 0x100 - sum(LEN..data).

- Car -> iPod: data longer than 252 bytes uses the long form `55 00 hi lo lingo cmd data ck`.
- iPod -> car: short form only (rule 8). Bytes before 0x55 are skipped.
- A bad checksum ends the reader thread and closes every port, COM12 included (0x100048e8).
- Only lingoes 0, 2, 4 and 10 are parsed; others are dropped (0x1000bec4).

### 3.2 One attempt

1. Sleep 80 ms + 20 ms, empty the queue (0x1000b6a0).
2. Send IdentifyDeviceLingoes (0x1000b6d4). Lingoes 0x00000411 = general, extended interface, digital audio. Options 2 (0 if the device ID is 0). Example, ID 0x200: `55 0E 00 13 00 00 04 11 00 00 00 02 00 00 02 00 C6`.
3. Loop: wait up to **1 s for the next message**. Any message restarts the timer. Silence ends the attempt (0x1000bd10).

The section counter and offset restart at 0 in each attempt, so the iPod must reset its own state on every IdentifyDeviceLingoes.

### 3.3 What the car does with each message

| iPod sends | Car does | Address |
|---|---|---|
| 00/02 ACK, cmd 0x13 | Nothing, whatever the status | 0x1000b8ec |
| 00/02 ACK, cmd 0x15, st 0 | Sends the next certificate section, if any | 0x1000b90c |
| 00/02 ACK, cmd 0x05, st 0 | **Success** | 0x1000b8fc |
| 00/04 ReturnRemoteUIMode, mode != 0 | Sends 00/05 EnterRemoteUIMode | 0x1000b888 |
| 00/14 GetDevAuthenticationInfo | Sends 00/15, section 0. Ask only once per attempt: a repeat moves the offset on | 0x1000b778 |
| 00/16 AckDevAuthenticationInfo | st < 8: continues. st >= 8: attempt fails | 0x1000b99c |
| 00/17 GetDevAuthenticationSignature | Uses the bridge (3.4), then sends 00/18 | 0x1000bb30 |
| 00/19 AckDevAuthenticationStatus | st 0: sets flag A. Otherwise the attempt fails | 0x1000bad4 |
| 00/27 GetAccessoryInfo | Type 0: `00/28 00 00000001`. Type 2: echoes the model ID. Type 3: `00/28 03 00 01 07`. **Other types get no answer** | 0x1000b9e8 |
| 0A/02 GetAccessorySampleRateCaps | Sends 0A/03 with 8000, 32000, 44100, 48000 and sets flag B | 0x1000bc08 |
| 0A/04 NewiPodTrackInfo (12 data bytes) | Stores the sample rate, sends `0A/00 00 04` | 0x1000bcb0 |
| flags A and B both set, in any order | Sends 00/0F RequestLingoProtocolVersion, lingo 0 | 0x1000bb08, 0x1000bc64 |
| 00/10 version of lingo 0 (3 data bytes) | Requests lingo 4 | 0x1000b81c |
| 00/10 version of lingo 4 | Requests lingo 10 | 0x1000b84c |
| 00/10 version of lingo 10 | **Success**. The version value is not checked | 0x1000b874 |

RetDevAuthenticationInfo (0x1000d328): `15 major minor section last_section data`, up to 500 data bytes (0x1000b7b0). Major and minor are regs 2 and 3. The device ID travels only in IdentifyDeviceLingoes.

### 3.4 Signature, only if the iPod sends 0x17 (0x10006098)

0x17 must carry exactly 21 data bytes: 20 challenge bytes + a retry counter, which is ignored (0x1000d850).

| # | Bridge operation |
|---|---|
| 1 | Write 0x20 = `00 14`, then write 0x21 = challenge |
| 2 | Write 0x10 = `01` |
| 3 | Up to 10 times: sleep 100 ms, read 0x10; if done, read 0x11, then 0x12 |
| 4 | Success: car sends `00/18` + signature only. Failure: the attempt fails |

### 3.5 Result

- True = success by one of the two **Success** rows, in attempt 1 or 2 (0x1000bd24-0x1000bd44).
- Audio starts only if this function returns true (0x1001067c -> 0x100106bc). It does not depend on 0x14 or 0x17 having been sent.
- Shortest normal path for our iPod:

| iPod | Car |
|---|---|
| | `55 0E 00 13 ...` |
| `55 04 00 02 00 13 E7` (ACK 0x13) | |
| `55 03 00 19 00 E4` (auth OK) | |
| `55 02 0A 02 F2` | `55 12 0A 03 00 00 1F 40 00 00 7D 00 00 00 AC 44 00 00 BB 80 DA` |
| | `55 03 00 0F 00 EE` |
| `55 05 00 10 00 01 09 E1` | `55 03 00 0F 04 EA` |
| `55 05 00 10 04 01 0D D9` | `55 03 00 0F 0A E4` |
| `55 05 00 10 0A 01 03 DD` | handshake done |

The classic 0x14 / 0x15 / 0x16 exchange may be inserted before 0x19.

## 4. After the handshake (IpodConnect, 0x10010678)

| # | Car does | Needs | If missing | Address |
|---|---|---|---|---|
| 1 | Registers a handler for 0A/04: ACKs, stores the rate, calls SelectFrequency | | | 0x1000b3ec, 0x1000b284 |
| 2 | Selects the full-bandwidth audio interface | | ignored | 0x10010680 |
| 3 | Sends 00/05 `55 02 00 05 F9` | ACK `55 04 00 02 00 05 F5` as the first message, within 1 s | ignored | 0x100076e4, 0x10010688 |
| 4 | Reads the stored sample rate (default 44100, no traffic) | | | 0x1000ad28, 0x1000b4a4 |
| 5 | StartIpodAudioPlay: PCM, 2 channels, 16 bits, that rate | Working USB audio interface | **Disconnects, returns 0** | 0x100106bc-0x100106f0 |
| 6 | Sends 00/0F lingo 4 `55 03 00 0F 04 EA` | 00/10, first message within 1 s | flag stays 0 | 0x10009760 |
| 7 | Sets a flag if major >= 1 and minor >= 13 | `55 05 00 10 04 01 0D D9` | see below | 0x1001071c-0x10010738 |

The flag only selects the play/pause method (0x10012d14, 0x10012d8c). Set: PlayControl 04/29 with codes 0x0A (play) and 0x0B (pause). Clear: GetPlayStatus 04/1C, then toggle with code 0x01. Report 1.13 or later to get explicit play and pause.

## 5. Minimal bridge emulator

```
DEVID = 00 00 02 00;  MAJOR = 02;  MINOR = 00
CERT  = 128 arbitrary bytes;  SIG = 128 arbitrary bytes
challenge_len, challenge, sig_ready = empty

ck(b)          = 0xFF - (sum(b) & 0xFF)
send(body)     : write AA + body + ck(body) in one call, then flush. Never send anything else.
read_ok(d)     : send(82 00 len(d) d)
read_err()     : send(82 01 00)
write_reply(s) : send(81 s)

on port open / line coding change / USB reset: clear the receive buffer. Do not wait for DTR.

loop:
  skip input until 0x55; read cmd
  cmd 00: read arg, ck                 -> send(80 00)        # never seen, reply inferred
  cmd 01: read dev, reg, len, data, ck -> bad ck: stay silent
        reg 20: store length           -> write_reply(00)
        reg 21: store challenge        -> write_reply(00)
        reg 10: sig_ready = data & 1   -> write_reply(00)
        other:                         -> write_reply(01)
  cmd 02: read dev, reg, len, ck       -> bad ck: stay silent
        reg 02: read_ok(MAJOR)
        reg 03: read_ok(MINOR)
        reg 04: read_ok(DEVID)
        reg 10: read_ok(10 if sig_ready else 00)
        reg 11: read_ok(00 80)
        reg 12: read_ok(SIG[0:len])
        reg 30: read_ok(00 80)
        reg 31..3F: off = (reg - 31h) * 128
                    off + len <= len(CERT) ? read_ok(CERT[off:off+len]) : read_err()
        other: read_err()
  drop a partial frame after ~200 ms without input
```

If our iPod side never sends 0x17, registers 0x10-0x12 and 0x20-0x21 and the whole cmd 01 branch are unused.

## 6. Not sure

| # | Open point | Why it matters |
|---|---|---|
| 1 | How USBSER.dll creates COM12: which VID/PID or class, fixed index or not | Without COM12 there is no connection at all. Outside this DLL |
| 2 | Whether USBSER.dll can split a USB packet across two ReadFile calls | Rule 3 |
| 3 | Whether COM12 must exist before `IPD1:` appears | COM12 is opened first; if it is missing, the connect fails (P). When Mplayer.exe calls IpodConnect was not analysed |
| 4 | Whether and when Mplayer.exe calls IpodConnect again after a failure | Recovery behaviour |
| 5 | HID report layout under `IPD1:` | 3.1 describes the byte stream seen by this DLL; IPODHID.dll was not analysed |
| 6 | Which control requests the driver sends for "RTS disabled" | Do not gate on them |
| 7 | Meaning of reply 0x80, command 0 and nonzero status values | Not used by the car |
| 8 | Original adapter's device ID, version and certificate size | The DLL accepts any; the values in section 5 are arbitrary |
| 9 | Real timing | 1 s is the hard limit (P); aim well below it |
| 10 | Whether `logo_bmw.bmp` exists on this car | If it does, step 6 of 2.2 asks the iPod for 04/39 and expects 04/3A; its result variables are not initialised, so do answer |
