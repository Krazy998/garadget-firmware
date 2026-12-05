#!/usr/bin/env python3
"""Streams garadget-ota.bin (v1 64B or v2 128B signed header) over keep-alive HTTPS/HTTP."""
import getpass
import http.client
import json
import os
import ssl
import struct
import sys
import time

CHUNK_SIZE = 2560


def post_bin(conn, path: str, token: str, payload: bytes) -> dict:
    headers = {
        "Content-Type": "application/octet-stream",
        "X-Auth-Token": token,
        "Content-Length": str(len(payload)),
        "Connection": "keep-alive",
    }
    conn.request("POST", path, body=payload, headers=headers)
    resp = conn.getresponse()
    raw = resp.read()
    try:
        data = json.loads(raw.decode("utf-8", errors="replace"))
    except Exception:
        data = {"ok": False, "error": raw.decode("utf-8", errors="replace")}
    if resp.status != 200 or not data.get("ok"):
        raise RuntimeError(f"{path} failed (HTTP {resp.status}): {data}")
    return data


def main() -> int:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <host> <garadget-ota.bin> [--http]", file=sys.stderr)
        return 2

    host, bin_path = sys.argv[1], sys.argv[2]
    use_http = "--http" in sys.argv[3:]
    token = os.environ.get("GARADGET_OTA_PASS", "")
    if not token:
        if sys.stdin.isatty():
            token = getpass.getpass(f"Admin password for {host}: ")
        if not token:
            print("ERROR: set GARADGET_OTA_PASS env var or enter password interactively", file=sys.stderr)
            return 2

    blob = open(bin_path, "rb").read()
    if len(blob) < 320:
        print(f"ERROR: OTA file too small ({len(blob)} B)", file=sys.stderr)
        return 1

    magic, hdr_ver, hdr_size = struct.unpack_from("<IHH", blob, 0)
    if magic != 0x4F474447 or hdr_size not in (64, 128):
        print(f"ERROR: unrecognized OTA header (magic=0x{magic:08X}, ver={hdr_ver}, size={hdr_size})", file=sys.stderr)
        return 1

    if use_http:
        conn = http.client.HTTPConnection(host, 80, timeout=15)
        proto = "HTTP"
    else:
        ctx = ssl._create_unverified_context()
        conn = http.client.HTTPSConnection(host, 443, timeout=15, context=ctx)
        proto = "HTTPS"
    t0 = time.monotonic()

    try:
        post_bin(conn, "/api/ota/begin", token, blob[:hdr_size])
        payload = blob[hdr_size:]
        total = len(payload)
        sent = 0
        while sent < total:
            end = min(sent + CHUNK_SIZE, total)
            post_bin(conn, "/api/ota/chunk", token, payload[sent:end])
            sent = end
            pct = (sent * 100) // total
            sys.stdout.write(f"\rUploading over {proto} (v{hdr_ver}): {pct:3d}% ({sent}/{total} B)")
            sys.stdout.flush()
        print("\nVerifying SHA-256 read-back & arming Stage-2 swap...")
        res = post_bin(conn, "/api/ota/finish", token, b"")
        dt = time.monotonic() - t0
        print(f"OTA verified in {dt:.1f}s! Response: {json.dumps(res)}")
        return 0
    finally:
        conn.close()


if __name__ == "__main__":
    sys.exit(main())
