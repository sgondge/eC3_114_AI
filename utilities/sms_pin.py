#!/usr/bin/env python3
"""eCOOK3 1.1.4 SMS command PIN.

Usage:  python sms_pin.py <serial_id> <secret_key_hex>
  serial_id       decimal Serial ID, e.g. 542530001
  secret_key_hex  32 hex digits, bytes in flash order (as Emulated_EEPROM_Read_Secret_Key() prints them)

SMS to the stove:  ATEC <PIN> GR   (GSM reboot)      ATEC <PIN> FR   (factory reset)
Must match sms_pin() in project/AP/ota_commands.c: FNV-1a 64 over "SMS1", serial (4 bytes LE),
key (16 bytes), mod 1,000,000, shown as 6 digits.
"""
import sys

def sms_pin(serial_id: int, key: bytes) -> str:
    h = 0xCBF29CE484222325
    for b in b"SMS1" + serial_id.to_bytes(4, "little") + key:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return "%06d" % (h % 1000000)

if __name__ == "__main__":
    if len(sys.argv) != 3 or len(sys.argv[2]) != 32:
        sys.exit(__doc__)
    key = bytes.fromhex(sys.argv[2])
    if key == b"\xff" * 16:
        print("warning: key is unprogrammed (all FF); this PIN depends on the serial only", file=sys.stderr)
    print(sms_pin(int(sys.argv[1]), key))
