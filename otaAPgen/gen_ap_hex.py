#!/usr/bin/env python3
"""Generate the OTA application image (AP only) from the combined Keil HEX.

The combined HT32.hex holds the IAP bootloader (0x0000) and the application
(0x3000). OTA stoves keep their bootloader, so the OTA payload must hold only
the application range, with its real addresses, as an Intel HEX file.

Usage:
    python gen_ap_hex.py [--input HT32.hex] [--output out/AP.hex]
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_INPUT = os.path.join(HERE, "..", "MDK_ARMv5", "HT32", "54253", "Obj", "HT32.hex")
DEFAULT_OUTPUT = os.path.join(HERE, "out", "AP.hex")

# Must match region AP in MDK_ARMv5/linker.lin. AP_END is the "fw" reboot
# marker word, which the image must never cover.
AP_START = 0x00003000
AP_END = 0x00018BFC

RECORD_LEN = 16


def parse_hex(path):
    """Return ({address: byte}, start_linear_address or None)."""
    mem = {}
    start = None
    upper = 0
    with open(path, "r", encoding="ascii") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line:
                continue
            if not line.startswith(":"):
                raise ValueError(f"{path}:{lineno}: not an Intel HEX record")
            rec = bytes.fromhex(line[1:])
            if len(rec) < 5 or len(rec) != rec[0] + 5:
                raise ValueError(f"{path}:{lineno}: bad record length")
            if sum(rec) & 0xFF:
                raise ValueError(f"{path}:{lineno}: bad checksum")
            count, addr, rtype = rec[0], (rec[1] << 8) | rec[2], rec[3]
            data = rec[4:4 + count]
            if rtype == 0x00:
                base = upper + addr
                for i, b in enumerate(data):
                    mem[base + i] = b
            elif rtype == 0x01:
                break
            elif rtype == 0x02:
                upper = ((data[0] << 8) | data[1]) << 4
            elif rtype == 0x04:
                upper = ((data[0] << 8) | data[1]) << 16
            elif rtype == 0x05:
                start = struct.unpack(">I", data)[0]
            elif rtype == 0x03:
                pass
            else:
                raise ValueError(f"{path}:{lineno}: unknown record type {rtype:02X}")
    return mem, start


def record(rtype, addr, data=b""):
    body = bytes([len(data), (addr >> 8) & 0xFF, addr & 0xFF, rtype]) + data
    return ":" + (body + bytes([(-sum(body)) & 0xFF])).hex().upper()


def write_hex(path, mem, start):
    lines = []
    upper = None
    addrs = sorted(mem)
    i = 0
    while i < len(addrs):
        addr = addrs[i]
        chunk = bytearray([mem[addr]])
        j = i + 1
        # Contiguous bytes, same 64 KB segment, up to one record.
        while (j < len(addrs) and len(chunk) < RECORD_LEN
               and addrs[j] == addr + len(chunk)
               and (addrs[j] >> 16) == (addr >> 16)
               and (addr + len(chunk)) % RECORD_LEN != 0):
            chunk.append(mem[addrs[j]])
            j += 1
        if (addr >> 16) != upper:
            upper = addr >> 16
            lines.append(record(0x04, 0, struct.pack(">H", upper)))
        lines.append(record(0x00, addr & 0xFFFF, bytes(chunk)))
        i = j
    if start is not None:
        lines.append(record(0x05, 0, struct.pack(">I", start)))
    lines.append(record(0x01, 0))
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="ascii", newline="\r\n") as f:
        f.write("\n".join(lines) + "\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--input", default=DEFAULT_INPUT, help="combined Keil HEX (default: %(default)s)")
    ap.add_argument("--output", default=DEFAULT_OUTPUT, help="AP-only HEX (default: %(default)s)")
    args = ap.parse_args()

    # Always replace the previous image: remove it first so a failed run
    # can never leave a stale AP.hex behind.
    if os.path.exists(args.output):
        os.remove(args.output)

    mem, start = parse_hex(args.input)
    app = {a: b for a, b in mem.items() if AP_START <= a < AP_END}
    dropped_low = sum(1 for a in mem if a < AP_START)
    beyond = sorted(a for a in mem if a >= AP_END)

    if beyond:
        sys.exit(f"error: {len(beyond)} bytes at/above 0x{AP_END:08X} "
                 f"(first 0x{beyond[0]:08X}); image overlaps the fw marker / store")
    if not app:
        sys.exit(f"error: no data in 0x{AP_START:08X}..0x{AP_END:08X}")
    if any(a not in app for a in range(AP_START, AP_START + 8)):
        sys.exit(f"error: no vector table at 0x{AP_START:08X}")

    sp, reset = struct.unpack("<II", bytes(app[AP_START + k] for k in range(8)))
    if not (AP_START <= (reset & ~1) < AP_END):
        sys.exit(f"error: reset vector 0x{reset:08X} outside the application")
    if start is not None and start != reset:
        print(f"warning: start address 0x{start:08X} != reset vector 0x{reset:08X}")

    write_hex(args.output, app, start)

    lo, hi = min(app), max(app)
    print(f"input : {os.path.abspath(args.input)}")
    print(f"output: {os.path.abspath(args.output)}")
    print(f"range : 0x{lo:08X}..0x{hi:08X} ({len(app)} bytes, "
          f"{AP_END - hi - 1} bytes free before 0x{AP_END:08X})")
    print(f"SP=0x{sp:08X} Reset=0x{reset:08X}; dropped {dropped_low} IAP bytes below 0x{AP_START:08X}")


if __name__ == "__main__":
    main()
