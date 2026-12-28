# Changelog

All notable changes to **Garadget Local Firmware** are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---

## [4.2.0] - 2026-12-22

### NEW FEATURES
- **Expanded Home Assistant Device Registry & Discovery Metadata**: Added hardware MAC connection (`cns: [["mac", ...]]`), Device UID serial number (`sn`), hardware identifier (`hw: "Particle P1 (STM32F205)"`), HTTPS-aware configuration URL (`cu: https://<ip>/` when HTTPS is enabled), and HA-recommended `origin` (`"o"`) metadata on all discovery payloads while keeping `sw` strictly as the firmware version (`4.2.0`).
- **Expanded Home Assistant MQTT Auto-Discovery (Zero Manual Config)**:
  - Auto-discovers 7 additional configuration controls via `set-config` templates: **Door Motion Time** (`mtt`), **Sensor Scan Interval** (`rdt`), **Sensor Samples** (`srr`), **Relay On Time** (`rlt`), **Relay Pause** (`rlp`, aligned `step: 10`), **Sensor Mode** (`smode` Select: `Laser` / `Switch (NO)` / `Switch (NC)`), and **Open Timeout Alert** (`aot`), with `dev_cla: "duration"` on all 5 timing entities.
  - Auto-discovers **IP Address** and **Wi-Fi SSID** diagnostic sensors from existing MQTT topics.
  - Added exact numeric `"time_s"` (elapsed seconds) to `garadget/<name>/status` alongside the legacy `"time"` string and updated the HA **Time in State** sensor (`_time`) to use `time_s` with `dev_cla: "duration"` (`s`) for native numeric automations.
- **Opt-In Extended Diagnostic Telemetry (`hadiag`)**:
  - Added an **Extended Diagnostic Telemetry** toggle under **Settings → MQTT & Home Assistant** (disabled by default to avoid unnecessary Home Assistant Recorder database growth).
  - When enabled, publishes `garadget/<name>/diagnostics` (retained, every 60 s) and auto-discovers 8 diagnostic entities in Home Assistant: **Uptime**, **Last Reset Reason**, **NTP Synchronised**, **CPU Utilisation** (windowed 60 s delta %), **Free Heap Memory** (KiB), **Minimum Free Heap Memory** (KiB), **Flash Storage Utilisation** (%), and **Raw Optical Sensor** (ADC). Toggling it off automatically removes those entities via empty retained discovery payloads.
- **Home Assistant Firmware Update Monitoring (REST Sensor Guide)**: Documented a ready-to-use Home Assistant `rest:` sensor configuration in `README.md` for monitoring new signed releases directly from Home Assistant while keeping the P1 100% air-gapped.

---

## [4.1.2] - 2026-12-06

### BUG FIXES
- **Self-Healing MQTT Availability (`LWT`)**: Subscribe to `garadget/<name>/LWT` and immediately re-publish `"Online"` (retained) whenever a stale or raced `"Offline"` LWT arrives while connected, plus re-assert `"Online"` on Home Assistant `homeassistant/status = online` birth messages, **Refresh HA Discovery**, and periodic 60 s heartbeats — preventing Home Assistant entities from getting stuck `Unavailable` after a broker restart or rapid TCP reconnect while the device is online.
- **Unique Hardware-Bound MQTT `clientId`**: Derive the MQTT 3.1.1 client ID (`<= 21` chars) from the Particle P1 hardware Device UID (`garadget-<uid12>`) instead of the door name so two Garadgets can never collide on `clientId` on the same broker.

---

## [4.1.1] - 2026-12-06

### SECURITY & SAFETY
- **Ignore Retained MQTT Messages on Command & Config Topics**: Inspect the MQTT fixed-header `RETAIN` bit (`header & 0x01`) on incoming `PUBLISH` packets and drop retained messages on `/command`, `/set-config`, `/set-threshold`, `/set-stealth`, and `/set-led-brightness` so a stray retained `open` or `reboot` can never re-trigger the garage door on Wi-Fi/broker reconnect (while keeping Home Assistant's retained `homeassistant/status` birth message working).
- **Strict JSON & Config Input Validation (No Silent Truncation)**:
  - Reject oversized (`> 31` chars) or non-printable-ASCII admin passwords (`apass`) and string config parameters (`nme`, `mqpw`, `mqus`, `hapfx`, `mqhost`, `ntp`) with HTTP `400` instead of silently truncating or stripping characters.
  - Properly decode printable ASCII `\uXXXX` escapes (e.g. `\u0040` → `@`) and reject invalid/non-ASCII `\uXXXX` escapes or JSON values exceeding `127` bytes instead of silently dropping characters.
  - Reject oversized `ssid`, `pass`, or `apass` values in SoftAP `/api/softap/configure`.
- **Network-Gated OTA Trial Confirmation & Smart Connectivity Watchdog**: Confirm a trial OTA boot only after uptime ≥ `10 s`, the HTTP web server is actively bound and listening, and Wi-Fi STA has an IP (or SoftAP is active with no saved Wi-Fi). If saved Wi-Fi credentials exist and networking fails to come up, automatically reboot so the Stage-2 bootloader rolls back a broken build (`60 s` timeout if the BCM43362 Wi-Fi radio failed to initialize; `300 s` / 5 min if the radio is healthy and waiting on an offline/rebooting router).
- **Stage-2 Bootloader v2 (Atomic A/B Control Sectors & Exact 2-Boot Limit — USB DFU Required)**:
  - Updated `garadget-boot` (Sector 5, `0x08020000`) to alternate swap control blocks across two SPI2 sectors (`0x0BF000` / `0x0BD000`) with a monotonic sequence number (`seq`) for true power-loss-safe swaps, and fixed the trial counter to strictly 2 boots (was 3).
  - **Upgrade note**: Wireless OTA (`garadget-ota.bin`) intentionally never writes Sector 5, so existing `v4.0.x` devices upgrading wirelessly keep **Bootloader v1** (the app auto-detects Bootloader v1 at `0x0802018E` and safely falls back to the single control sector `0x0BF000` with 3 trial boots, while still getting all app-side fixes including network-gated confirmation). To get **Bootloader v2** (atomic A/B control sectors + exact 2-boot limit), perform a one-time USB DFU flash of `garadget-freertos.bin` (`0x08020000`). Fresh `v4.1.1+` USB DFU installs include Bootloader v2 automatically.
- **Safer Build & CLI OTA Tooling**: Delegate root `make firmware`, `make flash`, and `make ota` safely to `freertos/` (moving legacy Device OS `0x080A0000` targets to `legacy-*` to prevent overwriting FreeRTOS flash), prompt interactively with hidden `getpass` input in `ota-upload.py` instead of passing `PASS=` in shell history, and document the app-vs-bootloader signing trust boundary in `SECURITY.md`.

---

## [4.0.1] - 2026-12-05

### SECURITY & OTA HARDENING
- **Prevent Stale Rollback After Aborted OTA**: Clear `has_backup` metadata in SPI2 (`0x0BE000`) immediately inside `ota_stage_begin()` before overwriting the shared SPI2 `0x000000` staging/backup slot, ensuring an interrupted upload can never leave the 1-click **Rollback** button pointing at partially written flash.
- **Pin Online Manifest & Release URLs in Web UI**: Enforce strict origin prefixes on `bin_url` (`https://krazy998.github.io/garadget-firmware/ota/`) and `release_url` (`https://github.com/Krazy998/garadget-firmware/`) in the Software Updates UI before enabling downloads or setting external links.
- **Eliminate `Host`-Header Open Redirect on Port 80**: When **Redirect HTTP → HTTPS** (`htpo`) is enabled, redirect strictly to the device's own LAN IP (`ns.ip`) and reject protocol-relative `//` paths instead of reflecting untrusted client `Host` headers.
- **Relay-Busy OTA Guard & Boundary Hardening**: Reject `/api/ota/begin`, `/api/ota`, and `/api/ota/rollback` with `503 Service Unavailable` (`relay_busy`) while a door relay click sequence is active, fix monolithic `POST /api/ota` `kMaxOta` for 128-byte v2 signed headers, use overflow-safe remaining-size checks in `ota_stage_write()`, and add `*.pem`/`*.key`/`*.p12`/`*.pfx` rules to `.gitignore`.

---

## [4.0.0] - 2026-12-05

**Major Release — Complete Rewrite from Particle Device OS to Standalone FreeRTOS V11.3.3.**
Garadget Local Firmware v4.0.0 replaces legacy Particle Device OS 3.3.1 from the ground up with a modern, 100% local, cloud-free **FreeRTOS V11.3.3** firmware stack for Particle P1 (`STM32F205RGY6 @ 120 MHz` + `BCM43362`), while leaving Particle's factory USB DFU bootloader (`0x08000000`) completely untouched for brick-proof recovery.

### MAJOR REWRITE — FREERTOS V11.3.3
- **Standalone FreeRTOS V11.3.3 OS Stack**: Complete move away from Particle Device OS to bare-metal **FreeRTOS V11.3.3**, **STM32CubeF2 HAL**, native **BCM43362** SDIO FullMAC Wi-Fi, **LwIP 2.2.1** TCP/IP (DHCP, Static IP, DNS, SNTPv4), power-loss-safe **LittleFS v2.11.3** on external SPI2 NOR flash (`MX25L8006E`), and **TinyUSB 0.21.0** CDC-ACM serial console.
- **Seamless Home Assistant Compatibility**: Preserves the exact lowercase Particle Device UID and MQTT Auto-Discovery topics so existing Home Assistant entities migrate cleanly with zero reconfiguration.

### SECURITY & ENCRYPTION
- **HTTPS with TLS 1.3 (`mbedTLS 3.6.8 LTS`)**: Opt-in local HTTPS web server (`port 443`) with on-demand ECDSA P-256 self-signed certificate generation in LittleFS (`/server.crt`, `/server.key`), ChaCha20-Poly1305 encryption, TLS 1.3 session tickets, and optional **Redirect HTTP → HTTPS** enforcement.
- **MQTTS (Encrypted MQTT)**: Full TLS 1.3 / TLS 1.2 encrypted MQTT broker support (`port 8883`) with custom Root CA upload (`/ca.pem`), RSA-PSS broker certificates, and explicit opt-in self-signed broker support.
- **Cryptographically Signed Releases (ECDSA P-256)**: Every official OTA firmware image is signed with **ECDSA P-256 + SHA-256** and verified directly on the P1 microcontroller before staging or flashing.

### DUAL-BANK OTA, ROLLBACK & CHANNELS
- **Dual-Bank Stage-2 Swap Bootloader**: Bare-metal 8.4 KB Stage-2 bootloader (`0x08020000`) with external SPI2 flash staging/backup bank, power-loss-safe sector swapping via Sector 11 scratch, SHA-256 read-back verification, and **automatic 2-boot trial rollback** if a new build fails to confirm.
- **1-Click Rollback to Previous Version**: Previous verified firmware is preserved in SPI2 backup storage with versioned metadata (`0x0BE000`), enabling instant **`Rollback to vX.Y.Z`** from the Web UI (**System → Software Updates**).
- **Browser-Assisted Auto Updates**: Disablable daily update checks fetched via your browser from signed GitHub Pages manifests (keeping the P1 100% air-gapped on firewalled IoT VLANs), inline **What's New** release notes drawer, **Verify & Install** over 2.5 KB keep-alive chunked HTTPS/HTTP, plus offline manual `.bin` upload.
- **Stable & Beta Release Channels**: Switch between **Stable** and **Beta** release channels directly in the Web UI at any time.

### REFINED WEB UI V2 & PROVISIONING
- **Modern 3-Tab Web UI Redesign**: Fast ~17 KB gzipped responsive interface with Dark/Light mode organized into **Dashboard** (live door animation, reflection threshold bar, quick controls), **Settings** (Network & HTTPS, MQTT & HA, Door/Sensor/LED, Alerts & Time), and **System** (diagnostics, Software Updates, maintenance).
- **Hardware Telemetry & Diagnostics**: Live `TIM5` 10 kHz per-task CPU & stack watermark profiler (`GET /api/perf`, `perf` CLI), heap & LittleFS stats, and persistent `Last Reset` fault diagnostics (`RTC->BKP2R/BKP3R` + `RCC->CSR`).
- **Built-In SoftAP Provisioning (`192.168.0.1`)**: Native BCM43362 SoftAP (`Garadget-XXXX`), zero-thread raw-UDP DHCP server, captive-portal DNS, and M-button hold (`3–6 s` SoftAP setup/password recovery, `8 s` Particle USB DFU).

### AUTOMATED CI/CD & RELEASE PIPELINE
- **End-to-End Release CI/CD**: Automated GitHub Actions pipelines for native C++17 unit tests + Flash/SRAM size gates (`freertos-ci.yml`), ECDSA P-256 signed Stable & Beta releases with GitHub Pages OTA feeds (`freertos-release.yml`), and weekly SHA-pinned upstream dependency update PRs (`dep-watch.yml`).

### UPGRADE NOTES
- **Upgrading from v3.x (Particle Device OS)**: Requires a single one-time USB DFU flash of `garadget-freertos.bin` to `0x08020000` (`dfu-util -d 2b04:d008 -a 0 -s 0x08020000:leave -D garadget-freertos.bin`). All future updates happen wirelessly via **System → Software Updates**.
- **Upgrading from v4.0.0-beta / v3.4.0-beta FreeRTOS**: Install wirelessly directly from **System → Software Updates** (switch to **Stable** channel and click **Verify & Install**).

---

## [3.4.0] - 2026-11-28

### Removed
- **Local LAN Auth Rate Limiting**: Removed `AuthRateLimiter` and `HTTP 429 Too Many Requests` lockouts from the LAN HTTP server, Web UI, and docs; local LAN rate limiting is intentionally omitted so trusted LAN automation clients and browser tabs cannot lock each other out on low-power P1 hardware.

### Security
- **Admin Password & Config Hardening**:
  - Updated `constantTimeEquals()` to eliminate early length-mismatch exits.
  - Restricted `nme` (Device Name) changes to `ConfigScope::Full` (`MQTT set-config` can no longer alter the device name / MQTT topic root).
  - Enforced `8–31` printable ASCII validation on admin passwords in both the LAN Web UI and SoftAP setup portal, and strict `"tzo"` length (`< 32`), printable ASCII, and `Timezone::setConfig()` validation in `ConfigManager::setParam()` and `ConfigManager::validate()`.
  - Enforced 4-byte alignment in `OtaValidator::validateHeader()` and canceled staged OTA if `finishOta()` fails.
- **Supply Chain & CI/CD Hardening**:
  - Hardened `scripts/setup-toolchain.sh` with `--proto '=https' --tlsv1.2` / TLS 1.2 git clones, atomic `.tmp` staging with `EXIT` cleanup trap, post-submodule `.cloned` marker, SHA-256 verification for GCC ARM 10.2.1 (`x86_64` / `aarch64`) and Device OS binaries, and optional `DEVICE_OS_COMMIT` pinning / exact tag verification.
  - Pinned all GitHub Actions in `.github/workflows/build.yml` to 40-character commit SHAs, added `.github/dependabot.yml` (monthly `github-actions`), added `concurrency` and job timeouts, verified `src/generated/` freshness and tag vs `kFirmwareVersion`, failed closed on missing `CHANGELOG.md` sections, and published `SHA256SUMS.txt` with releases.
  - Required `PASS` on `make ota` without echoing credentials on the command line, and moved `Makefile` space-path staging to a private `0700` per-UID/per-checkout directory (`make clean` now removes Device OS build objects and staging).

### Fixed
- **EEPROM v2 → v4 Migration**: Fixed `DeviceConfigV2` CRC32 offset calculation to account for `uint32_t` struct alignment (`376` bytes after `adminPass[32]`), preserving v3.0.x configs on upgrade.
- **SoftAP Cross-Thread State Machine & Setup UX**: Replaced non-atomic `volatile` flags in `softap_portal.cpp` with an atomic compare-and-swap `OpState` state machine, wired `onchange="apChanged()"` to manual security in `web/softap/index.html`, and rejected `0.0.0.0` for `sip`/`smask`/`sgw` before `/clear-wifi` runs.
- **Relay Safety, Watchdog & Non-Blocking Networking**:
  - Added bounded DNS caching/cooldown and `ApplicationWatchdog::checkin()` guards around `WiFi.resolve()` / `TCPClient::connect()` in MQTT and SNTP, plus exponential retry backoff in SNTP, UDP stale-packet draining, and `LI != 3` + `1 <= stratum <= 15` reply checks.
  - Added a write-stall deadline in `WebServer::sendBytes()` with `ApplicationWatchdog::checkin()`, deferred `System.reset()` until `!gDoor.isClickSequenceBusy()` (with 12s forced fallback and `forceRelayOff()`), forced relay/laser `LOW` in `onWatchdogTimeout()`, and refreshed `millis()` across `loop()` and command/alert handlers.
  - Fixed `DoorController::openPendingTimer_` minimum window (`relayTimeMs + 600ms`), `AlertEngine` immediate-timeout handling when `remMs == 0`, `WifiManager` `std::atomic<bool>` SoftAP flags + cached `deviceId`/`systemVersion`, `MqttClient` dropping `>= 512`-byte incoming payloads cleanly after `PUBACK`, and 64-bit `MonotonicMillis` uptime/duration tracking across 49.7-day `millis()` rollovers.
- **Web UI, Build & Docs**:
  - Kept `#authModal` visible in `doLogin()` until `loadConfig()` succeeds, cleared `authToken` & `sessionStorage` and paused `pollStatus()` on `401`, aligned MQTT topic previews with all 9 firmware topics, and prevented false reboot toasts in `saveIpCfg()` when network settings are unchanged.
  - Made `scripts/embed-web.py` write headers only when content changes, cleaned `.gitignore`, and aligned `README.md` and `SECURITY.md` with upgrade caveats, `clear-wifi` CLI, `Content-Type` requirements, DFU re-entry notes, and exact binary size.

---

## [3.3.0] - 2026-11-21

### Security
- **Eliminated LAN Password-Claim Window**: Removed `POST /api/setup-password` from the LAN HTTP server. Whenever no Web Admin Password is set (first boot, factory reset, or corrupt/incompatible EEPROM), the device automatically enters **SoftAP Wi-Fi Setup Mode** (`192.168.0.1`) instead of joining the LAN unprotected; passwords can only be initialized or reset via SoftAP (physical proximity) or USB Serial.
- **Stronger Admin Passwords & Exponential Brute-Force Backoff**:
  - Raised the minimum Web Admin Password length (`kMinAdminPassLen`) to **8 characters** for all new/updated passwords (existing shorter passwords remain accepted on login until changed).
  - Upgraded `AuthRateLimiter` to **8 IP slots** with exponential lockout backoff (`15s → 30s → 60s → 120s → 300s`, reset on successful auth) plus a **global fallback throttle** when all 8 slots are actively locked to block multi-IP spray attacks.
- **Restricted MQTT `set-config` Scope (`ConfigScope::Operational`)**: MQTT `garadget/<name>/set-config` now only permits operational sensor, door timing, alert, timezone, and LED parameters — blocking privileged network, static IP, MQTT broker, NTP, admin password, and `defaults` changes over MQTT.
- **Documented OTA Trust Model**: Clarified in `README.md` that anyone with the Web Admin Password has full code execution on the device via Local Web OTA.

### Fixed
- **Double `Open` Deduplication**: Added a post-open cooldown window (`clamp(readTimeMs * 3, 3s, motionTimeMs)`, cleared on state transition) plus an accelerated 500 ms follow-up sensor scan after `Open` from `Closed` so back-to-back `Open` commands (double-tap, HA retry, web + MQTT) cannot trigger a second click and stop the door.
- **Relay Pulse Protection Against Blocking Network Work**:
  - Added an independent Particle FreeRTOS one-shot software `Timer` safety cutoff (`relayTimeMs + 50 ms`) in `P1DoorHardware` so the opener relay always de-energizes even if `loop()` blocks.
  - Gated SNTP, MQTT, and Web Server ticks in `loop()` while `DoorController::isClickSequenceBusy()` is active, rejected `POST /api/ota` with `503 Service Unavailable` while the relay is busy, and forced the relay OFF before flash erase.
- **Thread-Safe SoftAP Portal**: Staged SoftAP `/load-config`, `/save-config`, and `/clear-wifi` operations through a synchronous handoff to `tickSoftApPortal()` on the application thread so `DeviceConfig` and `EEPROM` are never accessed concurrently from the system thread.
- **Multi-Day Night Alert Reset**: Cleared `nightFired_` when leaving the configured night window during daytime so a door left open across multiple days alerts once *each* night instead of only the first night.
- **MQTT & Web UI Reliability**:
  - Oversized incoming QoS 1 MQTT `PUBLISH` frames now extract the Packet Identifier and send `PUBACK` before dropping so brokers do not redeliver indefinitely.
  - Logged explicit warnings if HA discovery or config JSON ever truncates (`ConfigManager::toJson()` now returns `bool` and skips publishing truncated config).
  - Added a **Clear saved MQTT password** checkbox in the LAN Web UI (**MQTT & HA** tab).
  - Moved large JSON/payload buffers in `ha_mqtt.cpp`, `mqtt_client.cpp`, `softap_portal.cpp`, and `serial_cli.cpp` off the stack, cutting peak application-thread stack usage by ~2 KB.
  - Extracted pure `HttpRequestParser` (`src/core/http_request.h`) and expanded host unit tests to **11 suites** covering HTTP framing (`400`/`408`/`413`/`431`/OTA stop-at-headers), double-open deduplication, multi-night alerts, exponential/spray rate limiting, and `ConfigScope::Operational`.

---

## [3.2.2] - 2026-11-21

### Security
- **Server-Side SoftAP Password Enforcement**: SoftAP `POST /save-config` now enforces server-side that a Web Admin Password is configured (rolling back if omitted on first-time setup).
- **Fail-Closed Auth Token Check**: Updated `verifyAuthToken()` to fail closed (`false`) if `adminPass` is empty.
- **Hardware-RNG SNTP Nonce**: Upgraded SNTP Originate Timestamp nonces to use Particle P1's hardware-backed `random()` + `micros()` and added `gNtpUdp.flush()` to drain oversized datagrams cleanly.

### Fixed
- **Thread-Safe SoftAP Exit & Activity Tracking**: Deferred `WiFi.listen(false)` from `/exit-setup` to the main loop (350 ms delay) so HTTP responses flush cleanly before SoftAP tears down, and switched SoftAP activity tracking to cross-thread `volatile` flags.
- **SoftAP Static IP Pre-Validation & Recovery UX**: Validated Static IP/Subnet/Gateway fields in the SoftAP UI before `/clear-wifi` runs so typos don't clear saved Wi-Fi credentials, and exposed the **Set / Reset Admin Password Only (Keep Current Wi-Fi)** button whenever saved Wi-Fi exists.
- **SoftAP → LAN Config Snapshot Sync**: Resynced IP/MQTT change-detection snapshots and timezone upon exiting SoftAP so subsequent unrelated LAN saves don't trigger spurious reboots.
- **HTTP Server & Login Polish**: Added `408 Request Timeout` for truncated non-OTA request bodies, clamped `snprintf` header writes safely, cleared the login password field on submit, and added an `Invalid admin password` toast on `401`.

---

## [3.2.1] - 2026-11-21

### Security
- **Mandatory Web Admin Password Setup**: When no Web Admin Password is configured (first boot or after factory reset), all `/api/*` endpoints return `428 Precondition Required` and the LAN Web UI prompts the user to create an admin password (minimum 4 characters) via `POST /api/setup-password` before exposing door controls, settings, or OTA updates.
- **SoftAP Password Setup & Recovery**: Updated the SoftAP portal (`192.168.0.1`) to require setting a Web Admin Password alongside Wi-Fi on first-time setup, and added support for resetting a forgotten Web Admin Password directly in Wi-Fi Setup Mode (including a **Reset Admin Password Only** option via `/exit-setup` that keeps existing Wi-Fi credentials).
- **SNTP Anti-Spoofing**: Verified incoming UDP/123 replies against the expected NTP server IP, source port `123`, server mode (`4`), non-zero stratum (rejecting Kiss-o'-Death packets), and a 64-bit transmit timestamp nonce echoed in Originate Timestamp. Also added direct IPv4 literal parsing for air-gapped LAN NTP servers.
- **Per-IP Auth Rate Limiting**: Upgraded `AuthRateLimiter` to track failed attempts per client IP (4 slots) so failed requests from one LAN host cannot lock out the legitimate admin.
- **SoftAP Auto-Exit Timeout**: Automatically exits Wi-Fi Setup Mode after 10 minutes of inactivity when saved Wi-Fi credentials already exist (activity resets the timer).
- **CI & Supply-Chain Hardening**: Scoped GitHub Actions `contents: write` exclusively to the tag-triggered `release` job and added SHA-256 checksum verification for prebuilt Device OS 3.3.1 binaries in `scripts/setup-toolchain.sh`.

### Fixed
- **Atomic Config Validation & Rollback**: Added backup + `validate()` + rollback to `applyPipeConfig()` (preventing invalid `ipm=1` pipe commands from triggering a factory reset on reboot) and made `applyJsonConfig()` fail atomically instead of silently dropping invalid fields when another field succeeds.
- **JSON & HTTP Buffer Sizing**: Increased `toJson()` output buffers to `1152` bytes (`ha_mqtt.cpp`, `softap_portal.cpp`, `serial_cli.cpp`), `MqttClient::kBufferSize` to `1280` bytes, and `WebServer` request buffer to `2560` bytes with proper `413 Payload Too Large` and `431 Request Header Fields Too Large` responses.
- **OTA Flash Alignment & Header Length Validation**: Enforced exact chunk reads during streaming OTA so STM32F205 flash writes stay 4-byte aligned, verified `(endAddr - startAddr) + 4 == totalLength` in `OtaValidator::validateHeader()`, and temporarily restored LED visibility during OTA when Stealth Mode is active.
- **`clear-wifi` Static IP Cleanup**: Reset `ipMode = 0` (DHCP) in EEPROM when clearing Wi-Fi credentials from LAN, SoftAP, or Serial CLI so stale Static IP configs cannot make the device unreachable on a new subnet.
- **Reliability & UI Fixes**:
  - Guarded `checkModeButton()` against repeated EEPROM/DCT writes during a 10s factory-reset hold.
  - Applied timezone immediately on warm reboot (`setup()`) and ran DST checks whenever `Time.isValid()`.
  - Tuned MQTT keepalive `PINGREQ` to `75%` of `keepAliveSec` (refreshed on outgoing packets) with unconditional `gMqttTcp.stop()`, and debounced ±5% reflection-only MQTT publishes to at most once per 5 seconds.
  - Fixed Web UI `saveAdminPass()` to wait for HTTP `200 OK` before updating `sessionStorage`, fixed the MQTT topic preview regex, validated `POST /api/system` action names (`400` on unknown actions), updated running open-timeout timers immediately when `aot` changes, preserved SoftAP MQTT toggle state, and drove relay/laser latches `LOW` before setting `OUTPUT` mode.

---

## [3.2.0] - 2026-11-20

### Added
- **RGB LED Dimming & Stealth Mode**: Control status LED brightness (`0–100%`, `ledb`) and **Stealth Mode** (`leds`, completely turns off the status LED for dark garages) from the Web UI (**System** tab) or Home Assistant. LED brightness automatically restores during SoftAP setup mode so the blinking setup indicator stays visible.
- **Home Assistant Auto-Discovered LED Entities**: Automatically discovers a **Stealth Mode** `switch` (`garadget/<topic>/set-stealth`) and **LED Brightness** `number` slider (`garadget/<topic>/set-led-brightness`) under the Garadget P1 device, applying changes instantaneously without reconnecting MQTT.
- **Config Backup & Restore**: One-click **Export Config (.json)** (passwords safely omitted) and **Import Config (.json)** in the LAN Web UI (**System** tab).
- **Seamless EEPROM Schema Migration (v3 → v4)**: Preserves all existing v3.x settings (including Static IP & DNS) on OTA upgrade.

---

## [3.1.0] - 2026-11-20

### Added
- **Static IP & Custom DNS Support**: Configure DHCP or Static IPv4 (`sip`, `smask`, `sgw`, `sdns`) in both the LAN Web UI (**System** tab) and SoftAP setup portal (`192.168.0.1`), with atomic validation rollback and display of the active DNS server.
- **Seamless EEPROM Schema Migration (v2 → v3)**: Upgrading from `v3.0.x` preserves all existing MQTT, sensor, alert, and timezone settings automatically.
- **Forget Saved Wi-Fi Networks**: Added a **"Forget previously saved Wi-Fi networks"** checkbox (checked by default) in SoftAP setup (`POST /clear-wifi`), a **Forget Wi-Fi & Setup** button in the LAN System tab, and a `clear-wifi` USB Serial CLI command so old P1 credential slots don't hijack reconnects.
- **Security Hardening**:
  - Cross-origin CSRF protection (`Origin` vs `Host` validation + non-simple `Content-Type` enforcement) on all state-changing `/api/*` endpoints.
  - Security response headers (`X-Content-Type-Options: nosniff`, `X-Frame-Options: DENY`, and `Content-Security-Policy`).
  - Constant-time `X-Auth-Token` verification, header-boundary-strict HTTP parsing, and brute-force rate limiting (`429 Too Many Requests` for 10s after 5 consecutive failures).
  - HTML escaping (`esc()`) in both LAN and SoftAP Web UIs to prevent DOM XSS (including crafted nearby Wi-Fi SSIDs).
  - SoftAP `/save-config` heap allocation cap (`<= 1024` bytes) and ACL blocking `apass` changes or `defaults` resets from MQTT and SoftAP.
  - Redacted `set-config` payloads in USB serial logs and tighter OTA stream timeouts (2s header, 5s chunk idle, 30s total cap).

### Fixed
- **SoftAP Wi-Fi Provisioning (`configure-ap`)**:
  - Left-padded RSA-1024 ciphertext hex strings to 256 characters (128 bytes) to prevent leading-zero truncation bugs in Particle's `decrypt()`.
  - Switched SoftAP `POST` requests to `Content-Type: multipart/form-data` for full compatibility with Particle's WICED HTTP server and mobile captive portals.
  - Added dynamic ASN.1 DER parsing for the device `public-key` response and surfaced exact error/return codes in the SoftAP UI.

---

## [3.0.0] - 2026-11-20

### Added
- **Complete Cloud-Free C++17 Rewrite** targeting **Particle P1** (`PLATFORM=p1`, Platform ID 8) on **Particle Device OS 3.3.1** (latest supported OS for Gen 2 hardware).
- **Local LAN Web Dashboard (`http://<device-ip>/`)**: Offline, gzip-embedded responsive UI (dark/light theme) with live animated garage door state, Open/Stop/Close controls, live laser reflection meter with threshold marker, tabbed settings, optional Admin Password, and REST JSON API.
- **Local Web OTA Firmware Updates (`POST /api/ota`)**: Wireless `.bin` upload via the Web UI (**System** tab) or `make ota HOST=<ip>` with streaming Particle P1 header, flash bounds, and IEEE 802.3 CRC32 validation before committing.
- **Home Assistant MQTT Auto-Discovery & MQTT 3.1.1**: Zero-heap, non-blocking MQTT client supporting IPv4 + DNS hostnames, backwards-compatible `garadget/<name>/{status,command,config,set-config,alert,LWT}` topics, HA birth message refresh, and 8 auto-discovered entities (Cover, Reflection, Brightness, Wi-Fi Signal, Time in State, Last Alert, Sensor Threshold number, Reboot button) with `configuration_url`.
- **Local SNTP Client (UDP/123)** & **Fixed DST Engine**: Local clock synchronization without Particle Cloud plus full Northern and Southern Hemisphere DST support.
- **Runtime-Selectable Sensor Mode**: Switch between Laser Optical (`D2`/`A0`), Dry-Contact Switch NO (`D0`), and Dry-Contact Switch NC (`D0`) without recompiling.
- **Offline Build System & CI**: Self-contained `make toolchain` / `make firmware` / `make test` workflow, USB Serial CLI (`115200` baud), native host C++17 unit test suite, and GitHub Actions CI + automated Release publishing.

### Removed
- Removed all Particle Cloud and Garadget Cloud code (`PRODUCT_ID`, `Particle.connect()`, cloud variables/functions/events, `spark/` subscriptions).

### Fixed (vs. Legacy Garadget v1.26)
- Eliminated `sprintf` buffer overflows, MQTT heap leaks on config reload, infinite blocking TCP socket reads, unsigned integer underflow in laser reflection math, and unverified EEPROM config loads (now CRC32-protected with 60s `ApplicationWatchdog` and boot-safe `PIN_RELAY` LOW).

[4.2.0]: https://github.com/Krazy998/garadget-firmware/compare/v4.1.2...v4.2.0
[4.1.2]: https://github.com/Krazy998/garadget-firmware/compare/v4.1.1...v4.1.2
[4.1.1]: https://github.com/Krazy998/garadget-firmware/compare/v4.0.1...v4.1.1
[4.0.1]: https://github.com/Krazy998/garadget-firmware/compare/v4.0.0...v4.0.1
[4.0.0]: https://github.com/Krazy998/garadget-firmware/compare/v3.4.0...v4.0.0
[3.4.0]: https://github.com/Krazy998/garadget-firmware/compare/v3.3.0...v3.4.0
[3.3.0]: https://github.com/Krazy998/garadget-firmware/compare/v3.2.2...v3.3.0
[3.2.2]: https://github.com/Krazy998/garadget-firmware/compare/v3.2.1...v3.2.2
[3.2.1]: https://github.com/Krazy998/garadget-firmware/compare/v3.2.0...v3.2.1
[3.2.0]: https://github.com/Krazy998/garadget-firmware/compare/v3.1.0...v3.2.0
[3.1.0]: https://github.com/Krazy998/garadget-firmware/compare/v3.0.0...v3.1.0
[3.0.0]: https://github.com/Krazy998/garadget-firmware/releases/tag/v3.0.0
