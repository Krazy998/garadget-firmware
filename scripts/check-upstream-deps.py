#!/usr/bin/env python3
"""Checks upstream GitHub releases/tags for FreeRTOS dependencies pinned in
scripts/setup-freertos-deps.sh, updates tags + 40-char commit SHAs in-place,
and writes a Markdown PR body when updates are found.
"""
import json
import os
import re
import sys
import urllib.request

DEPS = [
    ("FreeRTOS-Kernel",      "FreeRTOS/FreeRTOS-Kernel",          "FREERTOS",    r"^V\d+\.\d+\.\d+$",              "release"),
    ("stm32f2xx-hal-driver", "STMicroelectronics/stm32f2xx-hal-driver", "HAL_F2", r"^v\d+\.\d+\.\d+$",             "tag"),
    ("tinyusb",              "hathach/tinyusb",                   "TINYUSB",     r"^\d+\.\d+\.\d+$",               "release"),
    ("littlefs",             "littlefs-project/littlefs",         "LITTLEFS",    r"^v\d+\.\d+\.\d+$",              "release"),
    ("lwip",                 "lwip-tcpip/lwip",                   "LWIP",        r"^STABLE-\d+_\d+_\d+_RELEASE$",  "tag"),
    ("mbedtls",              "Mbed-TLS/mbedtls",                  "MBEDTLS",     r"^v3\.6\.\d+$",                  "release"),
]


def gh_get(path: str):
    req = urllib.request.Request(
        f"https://api.github.com/{path}",
        headers={
            "Accept": "application/vnd.github+json",
            "User-Agent": "garadget-dep-watch",
        },
    )
    tok = os.environ.get("GITHUB_TOKEN", "").strip()
    if tok:
        req.add_header("Authorization", f"Bearer {tok}")
    with urllib.request.urlopen(req, timeout=20) as resp:
        return json.loads(resp.read().decode("utf-8"))


def ver_tuple(tag: str):
    return tuple(int(x) for x in re.findall(r"\d+", tag))


def latest_matching_tag(repo: str, pattern: str, mode: str):
    rx = re.compile(pattern)
    if mode == "release":
        items = gh_get(f"repos/{repo}/releases?per_page=30")
        cands = [r["tag_name"] for r in items if not r.get("draft") and not r.get("prerelease") and rx.match(r["tag_name"])]
    else:
        items = gh_get(f"repos/{repo}/tags?per_page=40")
        cands = [t["name"] for t in items if rx.match(t["name"])]
    if not cands:
        return None
    cands.sort(key=ver_tuple, reverse=True)
    return cands[0]


def resolve_commit_sha(repo: str, tag: str) -> str:
    ref = gh_get(f"repos/{repo}/git/ref/tags/{tag}")
    obj = ref["object"]
    if obj["type"] == "tag":
        obj = gh_get(f"repos/{repo}/git/tags/{obj['sha']}")["object"]
    return obj["sha"]


def main() -> int:
    script_path = os.path.join("scripts", "setup-freertos-deps.sh")
    src = open(script_path, "r", encoding="utf-8").read()
    updated = src
    changes = []

    for name, repo, prefix, pattern, mode in DEPS:
        m_tag = re.search(rf'^{prefix}_TAG="([^"]+)"', updated, re.M)
        m_sha = re.search(rf'^{prefix}_COMMIT="([0-9a-f]{{40}})"', updated, re.M)
        if not m_tag or not m_sha:
            continue
        cur_tag, cur_sha = m_tag.group(1), m_sha.group(1)
        try:
            new_tag = latest_matching_tag(repo, pattern, mode)
            if not new_tag or ver_tuple(new_tag) <= ver_tuple(cur_tag):
                print(f"  [OK] {name}: {cur_tag} (latest)")
                continue
            new_sha = resolve_commit_sha(repo, new_tag)
        except Exception as exc:
            print(f"  [WARN] {name}: check failed ({exc})", file=sys.stderr)
            continue

        updated = re.sub(rf'^{prefix}_TAG="[^"]+"', f'{prefix}_TAG="{new_tag}"', updated, flags=re.M)
        updated = re.sub(rf'^{prefix}_COMMIT="[0-9a-f]{{40}}"', f'{prefix}_COMMIT="{new_sha}"', updated, flags=re.M)
        changes.append((name, repo, cur_tag, new_tag, new_sha))
        print(f"  [UPDATE] {name}: {cur_tag} -> {new_tag} ({new_sha[:12]})")

    if not changes:
        print("All FreeRTOS dependencies are up to date.")
        return 0

    with open(script_path, "w", encoding="utf-8") as f:
        f.write(updated)

    body_lines = [
        "## Automated FreeRTOS Dependency Updates",
        "",
        "| Dependency | Previous | New | Verified Commit |",
        "|---|---|---|---|",
    ]
    for name, repo, old_t, new_t, sha in changes:
        body_lines.append(
            f"| [{name}](https://github.com/{repo}) | `{old_t}` | [`{new_t}`](https://github.com/{repo}/releases/tag/{new_t}) | `{sha[:12]}` |"
        )
    body_lines += [
        "",
        "CI will automatically run `make web`, `make test`, full STM32F205 ARM compilation, and Flash/SRAM safety gates on this PR.",
    ]

    out_body = os.environ.get("PR_BODY_OUT", "")
    if out_body:
        with open(out_body, "w", encoding="utf-8") as f:
            f.write("\n".join(body_lines) + "\n")

    summary = ", ".join(f"{n} {nt}" for n, _, _, nt, _ in changes)
    out_title = os.environ.get("PR_TITLE_OUT", "")
    if out_title:
        with open(out_title, "w", encoding="utf-8") as f:
            f.write(f"chore(deps): bump {summary}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
