# Garadget Local Firmware — Agent & Maintainer Guidelines

This repository builds standalone **FreeRTOS V11.3.3** firmware for the **Garadget** garage door controller (**Particle P1 / STM32F205RGY6 + BCM43362**). Follow these rules on every change.

---

## 1. Branching, PRs & Release Promotion
- **Permanent branches**:
  - `master` — default Stable branch. Stable releases publish via annotated `vX.Y.Z` tags (or manual `workflow_dispatch` on `master` with `channel=stable`) to `ota/stable/latest.json`.
  - `beta` — permanent Beta OTA channel branch. Pushes to `beta` publish signed `vX.Y.Z-beta.<run>` builds to `ota/beta/latest.json`.
  - `gh-pages` — managed exclusively by `.github/workflows/freertos-release.yml` (do not block `github-actions[bot]` from pushing to it).
- **Never Rebase-merge or Squash-merge between `beta` and `master`**:
  - Rewriting commit hashes on `master` splits its history from `beta` and leaves GitHub showing stale *"beta had recent pushes"* divergence.
  - Always promote `beta` → `master` via **Create a merge commit** (GitHub PR) or **`git merge --ff-only beta`** (CLI) so both branches share identical commit hashes.
  - Rebase/Squash is fine for short-lived feature or `deps/*` PRs that are deleted upon merge.
- **Avoid `gh-pages` push races**: Do not push `beta` and a `v*` tag at the exact same moment.
- **Docs-only updates**: Include `[skip ci]` in the commit message when updating only README/docs/screenshots so unnecessary builds don't run.
- **Changelog-driven release notes**: Always add a curated `## [X.Y.Z]` section to `CHANGELOG.md` matching `src/version.h` (`kFirmwareVersion`) before tagging or promoting; `scripts/generate_release_notes.py` pulls it directly into GitHub Releases and the Web UI's `latest.json`.

---

## 2. Hard Hardware & Flash Safety Rules
- **NEVER modify** Particle's factory USB DFU bootloader (`0x08000000–0x08003FFF`, Sector 0) or DCT (`0x08004000–0x0800BFFF`, Sectors 1–2). USB DFU recovery must remain 100% intact.
- **Relay (`PB4`) & Laser (`PB5`) safety**: Always force both pins `LOW` immediately on reset in both `garadget-boot` and `garadget-app`, on faults/watchdogs, and protect relay pulses with an independent cutoff timer. Reject OTA/rollback with `503` while a door click sequence is active.
- **Stage-2 Bootloader (`0x08020000`, Sector 5) vs App (`0x08040000`, Sectors 6–10)**:
  - Wireless OTA (`garadget-ota.bin`) **only** updates `garadget-app` (`0x08040000`); it never writes Sector 5.
  - Always keep `ota_p1.cpp` backward-compatible with older Stage-2 bootloaders by checking the bootloader ABI (`module_version` at `0x0802018E`: `< 1002` = Bootloader v1 single control sector `0x0BF000`; `>= 1002` = Bootloader v2 atomic A/B control sectors `0x0BF000`/`0x0BD000`).
  - Whenever a change lives in `freertos/boot/boot_main.c`, state explicitly in `CHANGELOG.md` and `README.md` that existing devices require a one-time USB DFU flash of `garadget-freertos.bin` to receive the bootloader update.

---

## 3. Security, Secrets & Repo Hygiene
- **Never commit** `.toolchain/`, `*.pem`, `*.key`, `*.p12`, `*.pfx`, proprietary Broadcom blobs (`43362A2`), real local LAN IPs, Wi-Fi SSIDs, passwords, or real Particle Device UIDs. Use generic placeholders (e.g. `192.168.1.50`) in docs and tests.
- **Signing key isolation**: `OTA_SIGNING_KEY_PEM` lives strictly in the protected GitHub **`release`** environment (restricted to `beta`, `master`, and `v*` tags). Never expose it to PR workflows.
- **Preserve core security invariants**:
  - Online OTA updates always enforce on-device **ECDSA P-256** verification (`freertos/include/ota_pubkey.h`) and pinned manifest/release URL prefixes in `web/index.html`.
  - Keep `ConfigScope::Operational` enforcement on MQTT `set-config`, and drop retained MQTT messages (`header & 0x01`) on all command/setter topics while continuing to allow retained `<haPrefix>/status` birth messages.
  - Reject oversized or non-printable-ASCII config/JSON inputs with HTTP `400` rather than silently truncating or stripping characters.
  - Keep `MBEDTLS_SSL_IN_CONTENT_LEN` / `OUT_CONTENT_LEN` at `4096` (required to leave SRAM headroom alongside MQTTS + 2 HTTPS slots on 128 KB SRAM) and stream OTA in 2.5 KB keep-alive chunks.

---

## 4. Verification Before Every Commit
1. If `web/index.html` changed, run `make web` so `src/generated/web_ui_gz.h` stays in sync (CI enforces `git diff --exit-code src/generated/`).
2. Run `make test` — all host C++17 unit test suites must pass with `-Wall -Wextra -Werror`.
3. Run `make -C freertos -j4` — both `garadget-boot` (`<= 128 KB`) and `garadget-app` (`<= 640 KB`, MSP headroom `>= 3 KB`) must compile cleanly with zero warnings.
