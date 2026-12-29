#!/usr/bin/env python3
"""Writes uf2/forget-phones.uf2: empties (0xFF) only the last 8 KB of the Pico W's flash, where BTstack keeps the
paired phones, the last one used, and the Bluetooth name. The program and the logs stay."""
import os, struct
START, END = 0x10000000 + 2 * 1024 * 1024 - 2 * 4096, 0x10000000 + 2 * 1024 * 1024  # PICO_FLASH_BANK_STORAGE_OFFSET
pages = range(START, END, 256)
b = b"".join(struct.pack("<8I", 0x0A324655, 0x9E5D5157, 0x2000, a, 256, i, len(pages), 0xE48BFF56) + b"\xff" * 256 + bytes(220) + struct.pack("<I", 0x0AB16F30)
             for i, a in enumerate(pages))
f = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "uf2", "forget-phones.uf2")
os.makedirs(os.path.dirname(f), exist_ok=True)
open(f, "wb").write(b); print(os.path.normpath(f), len(pages), "pages")
