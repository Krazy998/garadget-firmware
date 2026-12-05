#!/usr/bin/env python3
"""Build-time extractor for BCM43362 radio firmware + P1 (BCM9WCDUSI14) NVRAM.

Reads directly from .toolchain/deviceOS/3.3.1/ (already downloaded by `make toolchain`)
and writes C source files into freertos/build/generated/ so no proprietary Broadcom
blobs are ever committed to git.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib


def write_if_changed(path: str, content: str) -> bool:
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8") as f:
            if f.read() == content:
                return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(content)
    return True


def bytes_to_c_array(sym: str, data: bytes) -> str:
    lines = [
        "#include <stdint.h>",
        "",
        f"const uint32_t {sym}_len = {len(data)}u;",
        f"__attribute__((aligned(4))) const uint8_t {sym}[{len(data)}] = {{",
    ]
    for i in range(0, len(data), 16):
        chunk = data[i : i + 16]
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def extract_fw(root: str, out_c: str) -> int:
    ar = os.path.join(root, ".toolchain/gcc-arm/10.2.1/bin/arm-none-eabi-ar")
    objcopy = os.path.join(root, ".toolchain/gcc-arm/10.2.1/bin/arm-none-eabi-objcopy")
    res_a = os.path.join(root, ".toolchain/deviceOS/3.3.1/hal/src/photon/lib/resources.a")

    if not os.path.exists(res_a):
        print(f"ERROR: Missing {res_a}. Run `make toolchain` from repo root first.", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory() as td:
        subprocess.check_call([ar, "x", res_a, "43362A2_bin_z.o"], cwd=td)
        subprocess.check_call(
            [objcopy, "-O", "binary", "-j", ".rodata.wifi_firmware_image_data", "43362A2_bin_z.o", "blob.z"],
            cwd=td,
        )
        comp = open(os.path.join(td, "blob.z"), "rb").read()

    raw = zlib.decompress(comp, -15)
    # Pad to 4-byte boundary for clean SDIO transfers
    if len(raw) % 4 != 0:
        raw += b"\x00" * (4 - (len(raw) % 4))

    changed = write_if_changed(out_c, bytes_to_c_array("g_bcm43362_fw", raw))
    status = "generated" if changed else "unchanged"
    print(f"BCM43362 firmware: {len(raw)} bytes ({status})")
    return 0


def extract_nvram(root: str, out_c: str) -> int:
    hdr = os.path.join(root, ".toolchain/deviceOS/3.3.1/hal/src/photon/platforms/BCM9WCDUSI14/wifi_nvram_image.h")
    if not os.path.exists(hdr):
        print(f"ERROR: Missing {hdr}. Run `make toolchain` from repo root first.", file=sys.stderr)
        return 1

    text = open(hdr, "r", encoding="utf-8").read()
    # Select the default (!WIFI_NVRAM_LTXP) RF power block
    text = re.sub(r"#else\s*\n\s*\"maxp2ga0=62\".*?#endif", "", text, flags=re.S)

    entries = []
    for line in text.splitlines():
        m = re.match(r'\s*"([^"]+)"\s*"\\x00"', line)
        if m:
            kv = m.group(1)
            # Omit placeholder MAC so BCM43362 uses its factory OTP MAC (or runtime DCT MAC)
            if kv.startswith("macaddr="):
                continue
            entries.append(kv)

    if len(entries) < 20:
        print(f"ERROR: Unexpectedly few NVRAM entries parsed ({len(entries)})", file=sys.stderr)
        return 1

    # Broadcom NVRAM format in chip RAM: key=val\0 ... \0, padded to 4-byte multiple,
    # followed by 4-byte footer token = ((~nwords & 0xFFFF) << 16) | (nwords & 0xFFFF).
    blob = bytearray()
    for kv in entries:
        blob.extend(kv.encode("ascii"))
        blob.append(0)
    blob.append(0)  # Double-NUL terminator
    while len(blob) % 4 != 0:
        blob.append(0)

    nwords = len(blob) // 4
    token = (((~nwords) & 0xFFFF) << 16) | (nwords & 0xFFFF)
    blob.extend(struct.pack("<I", token))

    changed = write_if_changed(out_c, bytes_to_c_array("g_bcm43362_nvram", bytes(blob)))
    status = "generated" if changed else "unchanged"
    print(f"BCM43362 P1 NVRAM: {len(entries)} keys, {len(blob)} bytes ({status})")
    return 0


def main() -> int:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <repo_root> <gen_dir>", file=sys.stderr)
        return 2
    root = os.path.abspath(sys.argv[1])
    gen_dir = os.path.abspath(sys.argv[2])
    rc = extract_fw(root, os.path.join(gen_dir, "bcm43362_fw.c"))
    if rc != 0:
        return rc
    return extract_nvram(root, os.path.join(gen_dir, "bcm43362_nvram.c"))


if __name__ == "__main__":
    sys.exit(main())
