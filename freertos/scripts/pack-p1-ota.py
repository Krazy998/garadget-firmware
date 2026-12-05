#!/usr/bin/env python3
"""Packs Garadget FreeRTOS P1 Phase 5A images:
  1. garadget-ota.bin      : 64-byte garadget_ota_header_t + garadget-app.raw.bin (for HTTPS /api/ota)
  2. garadget-freertos.bin : 128 KB padded garadget-boot.bin (Sector 5) + garadget-app.raw.bin (Sectors 6..10)
                             for one-time USB DFU install at 0x08020000.
"""
import hashlib
import re
import struct
import sys
import zlib

BOOT_SECTOR_SIZE = 128 * 1024
APP_BASE         = 0x08040000
APP_MAX_SIZE     = 5 * 128 * 1024  # 640 KB (Sectors 6..10)
OTA_HDR_MAGIC    = 0x4F474447      # "GDGO"
OTA_HDR_VER      = 1
OTA_HDR_SIZE     = 64


def read_fw_version(version_h_path: str) -> str:
    try:
        txt = open(version_h_path, "r", encoding="utf-8").read()
        m = re.search(r'kFirmwareVersion\s*=\s*"([^"]+)"', txt)
        if m:
            return m.group(1)
    except OSError:
        pass
    return "0.0.0"


def main() -> int:
    if len(sys.argv) != 6:
        print(
            f"Usage: {sys.argv[0]} <boot.bin> <app.raw.bin> <version.h> <out-ota.bin> <out-full.bin>",
            file=sys.stderr,
        )
        return 2

    boot_path, app_path, ver_h_path, out_ota_path, out_full_path = sys.argv[1:6]

    boot = open(boot_path, "rb").read()
    app = bytearray(open(app_path, "rb").read())

    if len(boot) < 0x1A0 or len(boot) > BOOT_SECTOR_SIZE:
        print(f"ERROR: garadget-boot.bin size {len(boot)} B out of Sector 5 bounds (max {BOOT_SECTOR_SIZE} B)", file=sys.stderr)
        return 1

    while len(app) % 4 != 0:
        app.append(0xFF)

    if len(app) < 256 or len(app) > APP_MAX_SIZE:
        print(f"ERROR: garadget-app size {len(app)} B out of 640 KB app slot bounds", file=sys.stderr)
        return 1

    sp, reset_vec = struct.unpack_from("<II", app, 0)
    if not (0x20001000 <= sp <= 0x20020000 and (sp & 3) == 0):
        print(f"ERROR: invalid app initial SP 0x{sp:08X}", file=sys.stderr)
        return 1
    if (reset_vec & 1) == 0 or not (APP_BASE <= (reset_vec & ~1) < APP_BASE + APP_MAX_SIZE):
        print(f"ERROR: invalid app Thumb reset vector 0x{reset_vec:08X}", file=sys.stderr)
        return 1

    fw_ver = read_fw_version(ver_h_path)
    fw_ver_bytes = fw_ver.encode("ascii", errors="ignore")[:7].ljust(8, b"\x00")
    digest = hashlib.sha256(app).digest()

    hdr_no_crc = struct.pack(
        "<IHHIII32s8s",
        OTA_HDR_MAGIC,
        OTA_HDR_VER,
        OTA_HDR_SIZE,
        len(app),
        APP_BASE,
        0,
        digest,
        fw_ver_bytes,
    )
    assert len(hdr_no_crc) == 60
    hdr_crc = zlib.crc32(hdr_no_crc) & 0xFFFFFFFF
    hdr = hdr_no_crc + struct.pack("<I", hdr_crc)
    assert len(hdr) == OTA_HDR_SIZE

    with open(out_ota_path, "wb") as f:
        f.write(hdr)
        f.write(app)

    boot_padded = boot + (b"\xFF" * (BOOT_SECTOR_SIZE - len(boot)))
    assert len(boot_padded) == BOOT_SECTOR_SIZE
    with open(out_full_path, "wb") as f:
        f.write(boot_padded)
        f.write(app)

    app_free = APP_MAX_SIZE - len(app)
    print(
        f"Packed Phase 5A OTA + DFU images (v{fw_ver}):\n"
        f"  Stage-2 Boot : {len(boot)} B ({len(boot)/1024:.1f} KB / 128.0 KB Sector 5)\n"
        f"  FreeRTOS App : {len(app)} B ({len(app)/1024:.1f} KB / 640.0 KB, free={app_free} B / {app_free/1024:.1f} KB)\n"
        f"  Wireless OTA : {out_ota_path} ({len(hdr)+len(app)} B, SHA-256={digest.hex()[:16]}...)\n"
        f"  USB DFU Full : {out_full_path} ({len(boot_padded)+len(app)} B @ 0x08020000)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
