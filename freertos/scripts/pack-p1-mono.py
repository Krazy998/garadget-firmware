#!/usr/bin/env python3
"""Appends Particle P1 big-endian CRC32 trailer and validates bootloader header."""
import struct
import sys
import zlib

FLASH_BASE = 0x08020000
FLASH_END  = 0x08100000
INFO_OFF   = 0x184
PLATFORM_P1 = 8
MOD_FUNC_MONO = 3


def main() -> int:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <raw.bin> <packed.bin>", file=sys.stderr)
        return 2

    raw = bytearray(open(sys.argv[1], "rb").read())
    if len(raw) < INFO_OFF + 24:
        print(f"ERROR: raw binary too small ({len(raw)} bytes)", file=sys.stderr)
        return 1

    # Pad payload to 4-byte boundary so _module_end matches len(raw)
    while len(raw) % 4 != 0:
        raw.append(0xFF)

    initial_sp, reset_vec = struct.unpack_from("<II", raw, 0)
    if (initial_sp & 0x2FF10000) != 0x20000000:
        print(f"ERROR: initial SP 0x{initial_sp:08X} fails Particle APP_START_MASK check", file=sys.stderr)
        return 1
    if not (FLASH_BASE <= reset_vec < FLASH_END):
        print(f"ERROR: reset vector 0x{reset_vec:08X} out of P1 flash range", file=sys.stderr)
        return 1

    start, end, _res, _flags, ver, plat, fn, idx = struct.unpack_from("<IIBBHHBB", raw, INFO_OFF)
    if start != FLASH_BASE:
        print(f"ERROR: module_start_address=0x{start:08X}, expected 0x{FLASH_BASE:08X}", file=sys.stderr)
        return 1
    if end != FLASH_BASE + len(raw):
        print(f"ERROR: module_end_address=0x{end:08X} != 0x{FLASH_BASE + len(raw):08X}", file=sys.stderr)
        return 1
    if end + 4 > FLASH_END:
        print(f"ERROR: binary exceeds 896 KB flash slot (end=0x{end:08X})", file=sys.stderr)
        return 1
    if plat != PLATFORM_P1 or fn != MOD_FUNC_MONO or idx != 0:
        print(f"ERROR: bad module header (plat={plat}, fn={fn}, idx={idx})", file=sys.stderr)
        return 1

    crc = zlib.crc32(raw) & 0xFFFFFFFF
    packed = bytes(raw) + struct.pack(">I", crc)
    with open(sys.argv[2], "wb") as f:
        f.write(packed)

    free_bytes = (FLASH_END - FLASH_BASE) - len(packed)
    print(
        f"Packed P1 FreeRTOS binary: {len(packed)} bytes ({len(packed)/1024:.1f} KB), "
        f"free={free_bytes} B ({free_bytes/1024:.1f} KB), SP=0x{initial_sp:08X}, "
        f"ver={ver}, CRC32=0x{crc:08X}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
