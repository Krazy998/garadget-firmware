#!/usr/bin/env python3
"""Streams garadget-ota.bin over a single keep-alive HTTPS connection using 2560 B chunks."""
import http.client
import json
import os
import ssl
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
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <host> <garadget-ota.bin>", file=sys.stderr)
        return 2

    host, bin_path = sys.argv[1], sys.argv[2]
    token = os.environ.get("GARADGET_OTA_PASS", "")
    if not token:
        print("ERROR: GARADGET_OTA_PASS env var not set", file=sys.stderr)
        return 2

    blob = open(bin_path, "rb").read()
    if len(blob) < 320:
        print(f"ERROR: OTA file too small ({len(blob)} B)", file=sys.stderr)
        return 1

    ctx = ssl._create_unverified_context()
    conn = http.client.HTTPSConnection(host, 443, timeout=15, context=ctx)
    t0 = time.monotonic()

    try:
        post_bin(conn, "/api/ota/begin", token, blob[:64])
        payload = blob[64:]
        total = len(payload)
        sent = 0
        while sent < total:
            end = min(sent + CHUNK_SIZE, total)
            post_bin(conn, "/api/ota/chunk", token, payload[sent:end])
            sent = end
            pct = (sent * 100) // total
            sys.stdout.write(f"\rUploading over HTTPS: {pct:3d}% ({sent}/{total} B)")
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
