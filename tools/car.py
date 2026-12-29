#!/usr/bin/env python3
"""The computer plays the car (written for macOS). Usage: ./tools/car.py <command>

  list         which of our devices are connected
  adapter      reads the certificate from the adapter, as Blue&Me does
  ipod         handshake with the iPod, title and buttons
  log          copies the logs from the BLUEME disk (BOOTSEL button held for 3 seconds) to log/
  logs         the same without the button: the last starts, straight from the running program
  load NAME    installs uf2/NAME.uf2, "blueme" for example (the first time connect the Pico with BOOTSEL held)
  live         shows the log of the connected Pico for 20 seconds
  diagnose     how far did the car get? Reads the last logs copied, or the files given
  fake         tries these tools without a Pico

Needs: pip install pyserial pyusb libusb-package hidapi
"""
import ctypes, datetime, glob, os, re, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
HUB, ADAPTER, IPOD, DISK, BOOT = "soft hub", "adapter", "iPod", "disk with the logs", "Pico waiting for a program"
errors = 0


def result(ok, what, detail=""):
    global errors
    errors += not ok
    print(("  ok      " if ok else "  ERROR   ") + what + (f"  [{detail}]" if detail else ""))
    return ok


def hexs(b):
    return " ".join("%02X" % x for x in b[:24]) + (" ..." if len(b) > 24 else "")


# ---- USB

def devices():
    import libusb_package, usb.core  # noqa: F401
    find = lambda v, p: libusb_package.find(idVendor=v, idProduct=p)
    return {IPOD: find(0x05AC, 0x1261), ADAPTER: find(0x067B, 0x2303), HUB: find(0x0424, 0x2512), DISK: find(0x2E8A, 0x000A), BOOT: find(0x2E8A, 0x0003)}


def list_devices():
    for name, d in devices().items():
        print(f"  {'connected ' if d is not None else '-         '} {name}")


def ours():
    """Those that understand the requests for developers, see DEBUG_REQUEST in usb.c"""
    d = devices(); return [(n, d[n]) for n in (DISK, IPOD, ADAPTER, HUB) if d[n] is not None]


def stay():
    """The Pico detaches and attaches again until there is sound: not during tests at the computer"""
    for n, d in ours():
        try: d.ctrl_transfer(0x40, 0xB7, 0x6970, 5, None, 1000)
        except Exception: pass


def lines(d, index=3):
    b = b""
    while True:
        try: x = bytes(d.ctrl_transfer(0xC0, 0xB7, 0x6970, index, 192, 1000))
        except Exception: break
        b += x
        if len(x) < 192: break
    return b.decode("utf-8", "replace").replace("\r", "")


def live(seconds=20, until=None):
    v = ours()
    if not v: sys.exit("  None of our Picos is connected")
    text, end = "", time.time() + seconds
    while time.time() < end and not (until and until in text):
        for n, d in v:
            t = lines(d); text += t
            if t: print(t, end="", flush=True)
        time.sleep(0.3)
    return text


def load(name):
    f = os.path.join(HERE, "..", "uf2", name.removesuffix(".uf2") + ".uf2"); disk = "/Volumes/RPI-RP2"
    if not os.path.isfile(f): sys.exit("  There is no " + os.path.normpath(f))
    if not os.path.isdir(disk):
        for n, d in ours()[:1]:
            print("  restarting", n, "to wait for a program")
            try: d.ctrl_transfer(0x40, 0xB7, 0x6970, 1, None, 1000)
            except Exception: pass
        for _ in range(60):
            if os.path.isdir(disk): break
            time.sleep(0.25)
        else: sys.exit("  No disk RPI-RP2. Disconnect the Pico and connect it again with BOOTSEL held.")
    time.sleep(0.5)
    try: shutil.copyfile(f, disk + "/f.uf2")
    except OSError as e: print("  (the disk went away during the copy, that is normal:", e.strerror, ")")
    for _ in range(40):
        if not os.path.isdir(disk): print("  installed", name); return
        time.sleep(0.25)
    sys.exit("  The Pico did not restart")


# ---- adapter: messages of docs/serial-adapter.md, section 1.5

def ck(b):
    return bytes([0xFF - (sum(b) & 0xFF)])


def test_adapter(ask):
    def register(reg, n):
        body = bytes([2, 0x22, reg, n])
        r = ask(b"\x55" + body + ck(body), 5 + n)
        ok = len(r) == 5 + n and r[:4] == bytes([0xAA, 0x82, 0, n]) and ck(r[1:-1]) == r[-1:]
        result(ok, f"register {reg:02X}, {n} bytes", hexs(r))
        return r[4:-1] if ok else b""
    register(4, 4), register(2, 1), register(3, 1)
    size = int.from_bytes(register(0x30, 2) or b"\0\0", "big")
    result(1 <= size <= 1920, "length of the certificate", str(size))
    data, reg = b"", 0x31
    while len(data) < size and reg < 0x40:
        piece = register(reg, min(128, size - len(data)))
        if not piece: break
        data += piece; reg += 1
    result(len(data) == size, "certificate complete", f"{len(data)} bytes")


def adapter():
    ports = [p for p in glob.glob("/dev/cu.*") if "usbserial" in p.lower() or "pl2303" in p.lower()]
    if ports:
        import serial
        print("  port", ports[0])
        with serial.Serial(ports[0], 115200, timeout=1) as s:
            time.sleep(0.3); s.reset_input_buffer()
            def ask(b, n): s.write(b); return s.read(n)
            return test_adapter(ask)
    d = devices()[ADAPTER]
    if d is None: return result(False, "adapter connected")
    import usb.core
    d.set_configuration()
    for t, v, i, n in [(0x40, 0x0404, 0, None), (0xC0, 0x8383, 0, 1), (0x40, 0x0404, 1, None), (0xC0, 0x8383, 0, 1), (0x40, 0, 1, None), (0x40, 1, 0, None), (0x40, 2, 0x44, None), (0xC0, 0x80, 0, 1), (0x40, 0, 0, None)]:
        r = d.ctrl_transfer(t, 1, v, i, n, 1000)
        result(n is None or len(r) == n, f"request {t:02X} 01 {v:04X} {i:04X}")
    d.ctrl_transfer(0x21, 0x22, 1, 0, None, 1000); d.ctrl_transfer(0x21, 0x22, 3, 0, None, 1000)
    d.ctrl_transfer(0x21, 0x20, 0, 0, bytes([0, 0xC2, 1, 0, 0, 0, 8]), 1000); d.ctrl_transfer(0x21, 0x22, 1, 0, None, 1000)
    result(True, "port open")
    def ask(b, n):
        d.write(2, b, 1000); r = b""; end = time.time() + 1.5
        while len(r) < n and time.time() < end:  # the adapter may send empty packets, too
            try: r += bytes(d.read(0x83, 64, 1000))
            except usb.core.USBError: break
        return r
    test_adapter(ask)


# ---- iPod

OUT = {5: 7, 6: 9, 7: 13, 8: 19, 9: 62}  # useful bytes of each report


class Ipod:
    def __init__(self):
        import hid
        found = []
        for _ in range(60):  # the iPod may be pausing between two tries
            found = hid.enumerate(0x05AC, 0x1261)
            if found: break
            time.sleep(0.5)
        if not found: sys.exit("  iPod not connected (it appears some seconds after power on, and only when the phone plays)")
        stay()
        self.h = hid.device(); self.h.open_path(found[0]["path"])

    def send(self, b):
        done = 0
        while done < len(b):
            rest = len(b) - done
            i = next((k for k, n in OUT.items() if n >= rest), 9); n = min(rest, OUT[i])
            link = (1 if done else 0) | (2 if n < rest else 0)
            if self.h.write(bytes([i, link]) + b[done:done + n].ljust(OUT[i], b"\0")) < 0: sys.exit("  sending failed: " + self.h.error())
            done += n

    def piece(self, wait):
        return bytes(self.h.read(64, int(wait * 1000)))[2:]


class Fake:
    def __init__(self, lib): self.l = lib; self.l.fake_begin()
    def send(self, b): self.l.fake_iap(b, len(b))
    def piece(self, wait):
        o = ctypes.create_string_buffer(400); n = self.l.fake_iap_read(o); return o.raw[:n]


class Car:
    """Reads like IpodLib: skips everything up to a 55, knows the short form only."""
    def __init__(self, c): self.c, self.b = c, b""

    def send(self, *p):
        p = bytes(p); m = bytes([len(p)]) + p
        self.c.send(b"\x55" + m + bytes([-sum(m) & 0xFF]))

    def read(self, wait=1.0):
        end = time.time() + wait
        while True:
            self.b = self.b[self.b.index(0x55):] if 0x55 in self.b else b""
            if len(self.b) > 1 and len(self.b) >= self.b[1] + 3:
                n = self.b[1]; m, self.b = self.b[:n + 3], self.b[n + 3:]
                if sum(m[1:]) & 0xFF or not n: result(False, "packet", hexs(m)); return b""
                return m[2:-1]
            p = self.c.piece(max(0, end - time.time()))
            if not p and (time.time() >= end or isinstance(self.c, Fake)): return b""
            self.b += p


def test_ipod(c, buttons=True):
    a = Car(c); A = B = asked = done = False
    a.send(0, 0x13, 0, 0, 4, 0x11, 0, 0, 0, 2, 0, 0, 2, 0)
    while m := a.read():
        if m[:2] == b"\0\x19": A = m[2] == 0
        elif m[:2] == b"\x0a\x02": a.send(10, 3, 0, 0, 0x1F, 0x40, 0, 0, 0x7D, 0, 0, 0, 0xAC, 0x44, 0, 0, 0xBB, 0x80); B = True
        elif m[:2] == b"\x0a\x04": result(m[2:6] == b"\0\0\xac\x44", "sample rate 44100 Hz"); a.send(10, 0, 0, 4)
        elif m[:2] == b"\0\x10":
            if m[2] == 10: done = True; break
            a.send(0, 0x0F, 4 if m[2] == 0 else 10)
        if A and B and not asked: asked = True; a.send(0, 0x0F, 0)
    if not result(done, "handshake"): return
    a.send(0, 5); result(a.read()[:4] == b"\0\x02\0\x05", "extended mode")
    a.send(0, 0x0F, 4); m = a.read(); result(m[:3] == b"\0\x10\x04" and m[4] >= 13, "version", hexs(m))
    for cmd, name in ((0x20, "title"), (0x22, "artist"), (0x24, "album")):
        a.send(4, 0, cmd, 0, 0, 0, 1); m = a.read(); result(m[:3] == bytes([4, 0, cmd + 1]), name, m[3:].rstrip(b"\0").decode("latin-1"))
    a.send(4, 0, 0x1C); m = a.read(); result(m[:3] == b"\x04\0\x1d" and len(m) == 12, "status", {0: "stopped", 1: "playing", 2: "paused"}.get(m[-1] if m else 9, "?"))
    if buttons:
        a.send(4, 0, 0x29, 0x0B); result(a.read()[:4] == b"\x04\0\x01\0", "pause button")
        a.send(4, 0, 0x29, 0x0A); result(a.read()[:4] == b"\x04\0\x01\0", "play button")


# ---- logs. They hold titles and the name of the phone: think before you share them

def log_folder():
    a = os.path.join(HERE, "..", "log", datetime.datetime.now().strftime("%Y-%m-%d_%H%M%S")); os.makedirs(a); return a


def log():
    d = "/Volumes/BLUEME"
    if not os.path.isdir(d): sys.exit("  No disk BLUEME. Hold BOOTSEL for 3 seconds with the Pico connected.")
    a = log_folder()
    for f in sorted(glob.glob(d + "/LOG*.TXT")): shutil.copyfile(f, os.path.join(a, os.path.basename(f))); print("  copied", os.path.basename(f), os.path.getsize(f), "bytes")
    print("  to", os.path.realpath(a), " LOG1 is the start before this one, LOG2 the one before that, and so on")


def logs():
    v = sorted(ours(), key=lambda x: x[0] != HUB)
    if not v: sys.exit("  None of our Picos is connected")
    a = log_folder()
    for age in range(7):
        b = b""; bad = 0
        while bad < 20:
            try: x = bytes(v[0][1].ctrl_transfer(0xC0, 0xB7, 0x6970, 16 + age, 192, 800))
            except Exception: bad += 1; time.sleep(0.2); v = sorted(ours(), key=lambda x: x[0] != HUB) or v; continue
            if not x: break
            b += x
        open(f"{a}/LOG{age}.TXT", "wb").write(b); print(f"  LOG{age}.TXT {len(b)} bytes")
    print("  to", os.path.realpath(a), " LOG0 is this start, LOG1 the one before")


# ---- diagnosis: the steps in the order the car takes them (texts of usb.c, soft.c, serial.c)

STEPS = [
    ("the Pico has started", r"start \d+", "Log empty or damaged"),
    ("the car has seen something on USB", r"hub: reset by the car|usb: the car selected|hub: hub configured|DRIVER LOADED", "No power or no data: a cable for charging only, the wrong socket, or the car's USB is off"),
    ("it has accepted the hub", r"hub: hub configured", "The soft hub is not recognised: look at the line 'wire:'"),
    ("it has loaded the driver of the adapter", r"DRIVER LOADED", "The serial driver does not start. The adapter appears only when the phone plays: was there music?"),
    ("it has seen the iPod", r"usb: the car selected the iPod", "The iPod does not get configured"),
    ("it has loaded the driver of the iPod", r"reads the description of the iPod", "The HID driver does not start"),
    ("it has opened the port of the adapter", r"PORT OPEN", "The car did not try to connect, or too early: disconnect, wait 10 seconds, connect again"),
    ("it has read the certificate", r"chip < 55 02 22 31", "It stopped while it read the chip: look at the lines 'chip'"),
    ("it has greeted the iPod", r"iap < 55 \w\w 00 13", "Certificate read, but it does not talk to the iPod"),
    ("it has finished the handshake", r"iap < 55 \w\w 00 0f 0a", "Handshake interrupted: look at the lines 'iap'"),
    ("it has asked for sound", r"usb: the car wants sound", "Connected, but it does not ask for sound"),
    ("it has set the sample rate, so it plays", r"sets the sample rate", "Audio open, but not started"),
]


def diagnose(text):
    """Returns (steps reached, steps expected, advice)"""
    done = total = 0; advice = None
    for t in STEPS:
        total += 1; ok = re.search(t[1], text) is not None; done += ok
        if not ok and advice is None: advice = t[2]
        print(("  yes  " if ok else "  NO   ") + t[0])
    f = re.findall(r"wire: .*", text)
    if f:
        print("  " + f[-1]); n = [int(v) for v in re.findall(r"\d+", f[-1])]
        if n[2] and n[3] < n[2] * 0.9: print("  careful: many answers not confirmed, the soft hub is late or not heard well")
    for x in re.findall(r"(crashed at .*|restarted by the watchdog)", text): print("  careful, the Pico has restarted:", x)
    print("  =>", advice or "All steps reached: it works")
    return done, total, advice


def read_and_diagnose(files):
    if not files:
        c = sorted(glob.glob(os.path.join(HERE, "..", "log", "2*")))
        if not c: sys.exit("  No logs copied yet: first ./tools/car.py logs")
        files = sorted(glob.glob(c[-1] + "/LOG*.TXT"))
    for f in files:
        t = open(f, errors="replace").read()
        print("====", os.path.basename(f), "-", (t.split("\n") or [""])[0].strip()); diagnose(t)


def fake():
    t = tempfile.mkdtemp(); lib = t + "/fake.dylib"; s = os.path.join(HERE, "../firmware/src/")
    subprocess.run(["cc", "-shared", "-O1", "-o", lib, HERE + "/fake.c", s + "iap.c", s + "bridge.c"], check=True); l = ctypes.CDLL(lib)
    print("adapter"); l.fake_begin()
    def ask(b, n): o = ctypes.create_string_buffer(400); k = l.fake_serial(b, len(b), o); return o.raw[:k]
    test_adapter(ask)
    print("ipod"); test_ipod(Fake(l))
    print("diagnose")
    good = ("00:00.0 start 3, blueme 1\nhub: reset by the car\nhub: hub configured\nserial: DRIVER LOADED\nserial: PORT OPEN\nchip < 55 02 22 31 80 2a\nusb: the car selected the iPod\n"
            "usb: the car reads the description of the iPod\niap < 55 0e 00 13 00\niap < 55 03 00 0f 0a e4\nusb: the car wants sound\nusb: the car sets the sample rate\nwire: 900 packets, 800 for us, 100 answers with data, 99 confirmed, 1 not\n")
    a = diagnose(good); b = diagnose(good.split("serial: PORT")[0])
    result(a[2] is None and a[0] == a[1] == 12, "complete log recognised"); result(b[2] is not None and "iPod" in b[2], "interrupted log recognised", b[2])
    shutil.rmtree(t)


if __name__ == "__main__":
    c = {"list": list_devices, "adapter": adapter, "ipod": lambda: test_ipod(Ipod()), "log": log, "logs": logs, "fake": fake, "live": live}
    if len(sys.argv) >= 2 and sys.argv[1] == "diagnose": read_and_diagnose(sys.argv[2:]); sys.exit()
    if len(sys.argv) == 3 and sys.argv[1] == "load": load(sys.argv[2]); sys.exit()
    if len(sys.argv) != 2 or sys.argv[1] not in c: sys.exit(__doc__)
    c[sys.argv[1]]()
    if sys.argv[1] not in ("list", "log", "logs", "live"): print(f"{errors} errors" if errors else "all good")
    sys.exit(errors > 0)
