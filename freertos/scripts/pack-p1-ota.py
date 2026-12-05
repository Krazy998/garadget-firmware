#!/usr/bin/env python3
"""Packs Garadget FreeRTOS P1 Phase 5A/6 images:
  1. garadget-ota.bin      : 128-byte v2 garadget_ota_header_v2_t (ECDSA P-256 signed when key present)
                             + garadget-app.raw.bin (for HTTPS/HTTP /api/ota/*)
  2. garadget-freertos.bin : 128 KB padded garadget-boot.bin (Sector 5) + garadget-app.raw.bin (Sectors 6..10)
                             for one-time USB DFU install at 0x08020000.
"""
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib

BOOT_SECTOR_SIZE = 128 * 1024
APP_BASE         = 0x08040000
APP_MAX_SIZE     = 5 * 128 * 1024  # 640 KB (Sectors 6..10)
OTA_HDR_MAGIC    = 0x4F474447      # "GDGO"
OTA_HDR_VER_V2   = 2
OTA_HDR_SIZE_V2  = 128
OTA_FLAG_SIGNED  = 0x00000001


def read_fw_version(version_h_path: str) -> str:
    env_ver = os.environ.get("GARADGET_FW_VERSION", "").strip()
    if env_ver:
        return env_ver.lstrip("v")
    try:
        txt = open(version_h_path, "r", encoding="utf-8").read()
        m = re.search(r'kFirmwareVersion\s*=\s*"([^"]+)"', txt)
        if m:
            return m.group(1)
    except OSError:
        pass
    return "0.0.0"


def der_to_raw_rs(der: bytes) -> bytes:
    """Decode ASN.1 DER ECDSA signature SEQUENCE { INTEGER r, INTEGER s } -> 64-byte r||s."""
    if len(der) < 8 or der[0] != 0x30:
        raise ValueError("Invalid DER ECDSA signature")
    pos = 2
    if der[1] & 0x80:
        pos = 2 + (der[1] & 0x7F)
    vals = []
    for _ in range(2):
        if der[pos] != 0x02:
            raise ValueError("Expected ASN.1 INTEGER")
        ilen = der[pos + 1]
        pos += 2
        raw = der[pos:pos + ilen]
        pos += ilen
        raw = raw.lstrip(b"\x00")
        if len(raw) > 32:
            raise ValueError("ECDSA component exceeds 32 bytes")
        vals.append(raw.rjust(32, b"\x00"))
    return vals[0] + vals[1]


def sign_ecdsa_p256(msg: bytes, key_pem_bytes: bytes) -> bytes:
    with tempfile.NamedTemporaryFile(mode="wb", delete=False) as kf, \
         tempfile.NamedTemporaryFile(mode="wb", delete=False) as mf:
        kf.write(key_pem_bytes)
        key_path = kf.name
        mf.write(msg)
        msg_path = mf.name
    try:
        os.chmod(key_path, 0o600)
        der_sig = subprocess.check_output(
            ["openssl", "dgst", "-sha256", "-sign", key_path, msg_path],
            stderr=subprocess.DEVNULL,
        )
        # Self-verify immediately against derived public key
        pub_pem = subprocess.check_output(
            ["openssl", "ec", "-in", key_path, "-pubout"],
            stderr=subprocess.DEVNULL,
        )
        with tempfile.NamedTemporaryFile(mode="wb", delete=False) as pf, \
             tempfile.NamedTemporaryFile(mode="wb", delete=False) as sf:
            pf.write(pub_pem)
            pub_path = pf.name
            sf.write(der_sig)
            sig_path = sf.name
        try:
            subprocess.check_call(
                ["openssl", "dgst", "-sha256", "-verify", pub_path, "-signature", sig_path, msg_path],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        finally:
            os.unlink(pub_path)
            os.unlink(sig_path)
        return der_to_raw_rs(der_sig)
    finally:
        os.unlink(key_path)
        os.unlink(msg_path)


def load_signing_key(repo_root: str):
    env_pem = os.environ.get("OTA_SIGNING_KEY_PEM", "").strip()
    if env_pem:
        return (env_pem + "\n").encode("utf-8"), "env:OTA_SIGNING_KEY_PEM"
    env_file = os.environ.get("OTA_SIGNING_KEY_FILE", "").strip()
    if env_file and os.path.isfile(env_file):
        return open(env_file, "rb").read(), env_file
    local_key = os.path.join(repo_root, ".toolchain", "ota-signing-key.pem")
    if os.path.isfile(local_key):
        return open(local_key, "rb").read(), ".toolchain/ota-signing-key.pem"
    return None, None


def main() -> int:
    if len(sys.argv) != 6:
        print(
            f"Usage: {sys.argv[0]} <boot.bin> <app.raw.bin> <version.h> <out-ota.bin> <out-full.bin>",
            file=sys.stderr,
        )
        return 2

    boot_path, app_path, ver_h_path, out_ota_path, out_full_path = sys.argv[1:6]
    script_dir = os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.abspath(os.path.join(script_dir, "..", ".."))

    boot = open(boot_path, "rb").read()
    app = bytearray(open(app_path, "rb").read())

    if len(boot) < 0x1A0 or len(boot) > BOOT_SECTOR_SIZE:
        print(f"ERROR: garadget-boot.bin size {len(boot)} B out of Sector 5 bounds", file=sys.stderr)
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

    key_pem, key_src = load_signing_key(repo_root)
    flags = OTA_FLAG_SIGNED if key_pem else 0

    hdr_no_crc = struct.pack(
        "<IHHIII32s8s",
        OTA_HDR_MAGIC,
        OTA_HDR_VER_V2,
        OTA_HDR_SIZE_V2,
        len(app),
        APP_BASE,
        flags,
        digest,
        fw_ver_bytes,
    )
    assert len(hdr_no_crc) == 60
    hdr_crc = zlib.crc32(hdr_no_crc) & 0xFFFFFFFF
    hdr_base = hdr_no_crc + struct.pack("<I", hdr_crc)
    assert len(hdr_base) == 64

    if key_pem:
        sig_rs = sign_ecdsa_p256(hdr_no_crc, key_pem)
        assert len(sig_rs) == 64
        sig_note = f"ECDSA-P256 SIGNED ({key_src})"
    else:
        sig_rs = b"\x00" * 64
        sig_note = "UNSIGNED (no signing key found)"

    hdr_v2 = hdr_base + sig_rs
    assert len(hdr_v2) == OTA_HDR_SIZE_V2

    with open(out_ota_path, "wb") as f:
        f.write(hdr_v2)
        f.write(app)

    boot_padded = boot + (b"\xFF" * (BOOT_SECTOR_SIZE - len(boot)))
    assert len(boot_padded) == BOOT_SECTOR_SIZE
    with open(out_full_path, "wb") as f:
        f.write(boot_padded)
        f.write(app)

    app_free = APP_MAX_SIZE - len(app)
    print(
        f"Packed OTA v2 + DFU images (v{fw_ver}, {sig_note}):\n"
        f"  Stage-2 Boot : {len(boot)} B ({len(boot)/1024:.1f} KB / 128.0 KB Sector 5)\n"
        f"  FreeRTOS App : {len(app)} B ({len(app)/1024:.1f} KB / 640.0 KB, free={app_free} B / {app_free/1024:.1f} KB)\n"
        f"  Wireless OTA : {out_ota_path} ({len(hdr_v2)+len(app)} B, SHA-256={digest.hex()[:16]}...)\n"
        f"  USB DFU Full : {out_full_path} ({len(boot_padded)+len(app)} B @ 0x08020000)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
