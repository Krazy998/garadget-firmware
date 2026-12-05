#!/usr/bin/env python3
"""Generates structured categorized Markdown release notes & GitHub Pages OTA latest.json."""
import argparse
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys


def extract_changelog_section(version: str, changelog_path: str = "CHANGELOG.md") -> str:
    """Extract curated release notes for `## [X.Y.Z]` from CHANGELOG.md if present."""
    if not os.path.isfile(changelog_path):
        return ""
    base_ver = version.lstrip("v").split("-", 1)[0]
    pattern = re.compile(rf"^##\s+\[{re.escape(base_ver)}\](?:\s|$)")
    capturing = False
    out = []
    with open(changelog_path, "r", encoding="utf-8") as f:
        for line in f:
            if pattern.match(line):
                capturing = True
                continue
            if capturing:
                if line.startswith("## ") or line.startswith("---"):
                    break
                if re.match(r"^\[[^\]]+\]:\s*https?://", line):
                    break
                out.append(line.rstrip())
    text = "\n".join(out).strip()
    return (text + "\n") if text else ""


def tag_exists(tag_name: str) -> bool:
    try:
        subprocess.check_output(
            ["git", "rev-parse", "-q", "--verify", f"refs/tags/{tag_name}"],
            stderr=subprocess.DEVNULL,
        )
        return True
    except subprocess.CalledProcessError:
        return False


def git_commits_since(prev_ref: str):
    rng = f"{prev_ref}..HEAD" if prev_ref else "HEAD"
    try:
        out = subprocess.check_output(
            ["git", "log", rng, "--no-merges", "--pretty=format:%s"],
            text=True,
            stderr=subprocess.DEVNULL,
        )
    except subprocess.CalledProcessError:
        return []
    return [line.strip() for line in out.splitlines() if line.strip()]


def categorize(commits):
    buckets = {
        "SECURITY": [],
        "NEW FEATURES": [],
        "BUG FIXES": [],
        "DEPENDENCY UPDATES": [],
        "OTHER CHANGES": [],
    }
    for c in commits:
        low = c.lower()
        if any(k in low for k in ("sec:", "security", "ecdsa", "tls", "https", "cve", "csrf", "auth", "sign")):
            buckets["SECURITY"].append(c)
        elif any(k in low for k in ("deps", "bump ", "freertos", "mbedtls", "littlefs", "tinyusb", "lwip")):
            buckets["DEPENDENCY UPDATES"].append(c)
        elif any(k in low for k in ("fix", "bug", "crash", "leak", "stall", "timeout", "rollback")):
            buckets["BUG FIXES"].append(c)
        elif any(k in low for k in ("feat", "phase", "add ", "ui ", "softap", "ota", "portal")):
            buckets["NEW FEATURES"].append(c)
        else:
            buckets["OTHER CHANGES"].append(c)
    return buckets


def format_markdown(version: str, channel: str, buckets: dict) -> str:
    lines = []
    for title in ("SECURITY", "NEW FEATURES", "BUG FIXES", "DEPENDENCY UPDATES", "OTHER CHANGES"):
        items = buckets.get(title) or []
        if not items:
            continue
        lines.append(f"### {title}")
        for it in items[:20]:
            clean = re.sub(r"^(feat|fix|chore|sec|ci|docs)(\([^)]+\))?:\s*", "", it, flags=re.I)
            lines.append(f"- {clean}")
        lines.append("")
    if not lines:
        lines.append(f"- Maintenance {channel} release {version}")
    return "\n".join(lines).strip() + "\n"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", required=True)
    ap.add_argument("--channel", choices=("stable", "beta"), required=True)
    ap.add_argument("--prev-tag", default="")
    ap.add_argument("--ota-bin", required=True)
    ap.add_argument("--release-url", required=True)
    ap.add_argument("--bin-url", required=True)
    ap.add_argument("--changelog", default="CHANGELOG.md")
    ap.add_argument("--notes-out", required=True)
    ap.add_argument("--manifest-out", required=True)
    args = ap.parse_args()

    commits = git_commits_since(args.prev_tag)
    base_ver = args.version.lstrip("v").split("-", 1)[0]
    curated_md = extract_changelog_section(args.version, args.changelog)

    if args.channel == "stable" and curated_md:
        notes_md = curated_md
    elif args.channel == "beta" and curated_md and not tag_exists(f"v{base_ver}"):
        buckets = categorize(commits)
        delta_md = format_markdown(args.version, args.channel, buckets) if commits else ""
        notes_md = curated_md
        if delta_md:
            notes_md = curated_md.rstrip() + "\n\n### RECENT BETA CHANGES\n" + "\n".join(
                f"- {re.sub(r'^(feat|fix|chore|sec|ci|docs)(\([^)]+\))?:\s*', '', c, flags=re.I)}"
                for c in commits[:15]
            ) + "\n"
    else:
        buckets = categorize(commits)
        notes_md = format_markdown(args.version, args.channel, buckets)

    blob = open(args.ota_bin, "rb").read()
    sha256 = hashlib.sha256(blob).hexdigest()
    now_iso = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    now_human = datetime.datetime.now(datetime.timezone.utc).strftime("%d %b %Y")

    os.makedirs(os.path.dirname(os.path.abspath(args.notes_out)), exist_ok=True)
    with open(args.notes_out, "w", encoding="utf-8") as f:
        f.write(notes_md)

    manifest = {
        "version": args.version.lstrip("v"),
        "tag": args.version if args.version.startswith("v") else f"v{args.version}",
        "channel": args.channel,
        "published_at": now_iso,
        "published_human": now_human,
        "signed": "ecdsa-p256",
        "size": len(blob),
        "sha256": sha256,
        "bin_url": args.bin_url,
        "release_url": args.release_url,
        "notes": notes_md,
    }
    os.makedirs(os.path.dirname(os.path.abspath(args.manifest_out)), exist_ok=True)
    with open(args.manifest_out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")

    print(f"Generated release notes ({len(commits)} commits) & manifest for {manifest['tag']} ({args.channel})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
