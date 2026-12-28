# Garadget Local Firmware

[![FreeRTOS CI](https://github.com/Krazy998/garadget-firmware/actions/workflows/freertos-ci.yml/badge.svg)](https://github.com/Krazy998/garadget-firmware/actions/workflows/freertos-ci.yml)
[![Release](https://img.shields.io/github/v/release/Krazy998/garadget-firmware)](https://github.com/Krazy998/garadget-firmware/releases)
[![FreeRTOS](https://img.shields.io/badge/FreeRTOS-V11.3.3-22c55e)](https://github.com/FreeRTOS/FreeRTOS-Kernel)
[![mbedTLS](https://img.shields.io/badge/mbedTLS-3.6.8%20LTS%20(TLS%201.3)-0284c7)](https://github.com/Mbed-TLS/mbedtls)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

A complete, **100% local, cloud-free, standalone FreeRTOS V11.3.3** firmware rewrite for the **Garadget** garage door controller (**Particle P1 / STM32F205RGY6 + BCM43362**). Completely replaces Particle Device OS while preserving Particle's untouched USB DFU bootloader (`0x08000000`) for brick-proof recovery.

<p align="center">
  <img src="docs/Garadget_GUI.png" alt="Garadget Local Web UI — Dashboard" width="780">
</p>

<p align="center">
  <img src="docs/Garadget_Settings.png" alt="Garadget Local Web UI — Settings" width="386">
  <img src="docs/Garadget_System.jpg" alt="Garadget Local Web UI — System & FreeRTOS Diagnostics" width="386">
</p>

---

## Highlights

- **Standalone Modern Stack (Zero Particle Cloud / Zero Device OS)** — Built directly on **FreeRTOS V11.3.3**, **STM32CubeF2 HAL**, **TinyUSB**, **LittleFS** (power-loss-safe SPI NOR filesystem), **LwIP 2.2.1**, and **mbedTLS 3.6.8 LTS**.
- **TLS 1.3 HTTPS & MQTTS** — Optional local HTTPS web server (port `443`, opt-in toggle in Settings with auto-generated ECDSA P-256 certificate & optional HTTP → HTTPS redirect) plus **MQTTS** (`port 8883`) with custom `/ca.pem` support and ChaCha20-Poly1305 hardware-TRNG acceleration.
- **ECDSA P-256 Signed Dual-Channel OTA & Automatic Rollback** — Bare-metal **8.4 KB Stage-2 Swap Bootloader** (`0x08020000`) verifies SHA-256 and swaps firmware using an external SPI2 staging slot with **automatic 2-boot rollback** and a 1-click **`Rollback to vX.Y.Z`** button in the Web UI.
- **Software Updates Card (Stable & Beta Channels)** — Browser-assisted daily update checks against signed GitHub Pages manifests (keeps your P1 100% air-gapped on firewalled IoT VLANs!), inline release notes, **Verify & Install**, and offline manual `.bin` upload.
- **Clean 3-Tab Web UI v2** — Fast ~17 KB gzipped responsive dashboard with Dark/Light mode: **Dashboard** (live door graphic, reflection threshold bar, activity feed), **Settings** (Network & HTTPS, MQTT & HA, Door/Sensor/LED, Alerts & Time), and **System** (live TIM5 10 kHz per-task CPU & stack profiler, heap/LittleFS telemetry, Software Updates, and recovery actions).
- **Home Assistant Auto-Discovery** — Preserves the exact lowercase Particle Device UID and registers MAC, serial number, hardware info, HTTPS-aware admin URL, 5-state garage cover, reflection, ambient light, Wi-Fi RSSI, IP/SSID, time in state, alerts, door/sensor/relay tuning controls, **Stealth Mode** switch, **LED Brightness** slider, reboot button, plus opt-in **Extended Diagnostic Telemetry** (uptime, reset reason, NTP, CPU %, heap, flash %, raw ADC).
- **Zero-App SoftAP Provisioning (`192.168.0.1`)** — Built-in BCM43362 SoftAP (`Garadget-XXXX`), raw-UDP DHCP server, and captive-portal DNS for initial Wi-Fi setup or local Web Admin Password recovery without USB.

---

## First-Time Install (USB DFU — One Time Only)

Particle's factory 16 KB USB DFU bootloader at `0x08000000` and DCT (`0x08004000–0x0800BFFF`) are **never modified**, so USB DFU recovery always remains available. After this single USB flash, all future updates happen wirelessly via **Software Updates** in the Web UI or `make -C freertos ota`.

### 1. Install `dfu-util`
```bash
# Ubuntu / Debian
sudo apt update && sudo apt install -y dfu-util

# macOS
brew install dfu-util
```

### 2. Download `garadget-freertos.bin`
Download `garadget-freertos.bin` (combined Stage-2 bootloader + FreeRTOS app) from the latest [**GitHub Release**](https://github.com/Krazy998/garadget-firmware/releases).

### 3. Flash via USB DFU
Connect the Garadget with a **micro-USB data cable**, enter **DFU Mode** (hold **`M`** + tap **`R`**, keep holding **`M`** until the LED blinks **yellow**), and run:
```bash
dfu-util -d 2b04:d008 -a 0 -s 0x08020000:leave -D garadget-freertos.bin
```
*(On Linux without Particle udev rules, prefix with `sudo`.)*

---

## First-Time Setup

1. **Connect to Wi-Fi & Set Admin Password**: On a fresh flash (or anytime you hold **`M`** for **3 seconds** until the LED blinks **blue** and release), the device broadcasts open Wi-Fi **`Garadget-XXXX`** with a pulsing deep-blue LED. Connect and open **`http://192.168.0.1/`** (captive portal pops up automatically) to select your 2.4 GHz Wi-Fi network and set a **Web Admin Password** (8–31 printable ASCII characters).
2. **Open the Dashboard**: Visit **`http://<garadget-ip>/`** (find the IP in your router or via `info` over USB serial at `115200` baud) and unlock with your Web Admin Password.
3. **Optional — Enable HTTPS (TLS 1.3)**: Go to **Settings → Network & HTTPS**, toggle **Enable HTTPS Server (Port 443)** on, and click **Save HTTPS Settings** to generate an ECDSA P-256 certificate in LittleFS (and optionally enable **Redirect HTTP → HTTPS**).
4. **Connect Home Assistant / MQTT(S)**: Go to **Settings → MQTT & Home Assistant**, enter your broker host/port/credentials (enable **Use TLS (MQTTS)** for port `8883` and optionally upload `/ca.pem`).
5. **Calibrate**: Use the live **Reflection %** bar on the Dashboard to tune **Reflection Threshold** and **Door Motion Time** under **Settings → Door, Sensor & LED**.

---

## Wireless Software Updates & Rollback

Open **System → Software Updates** in the Web UI:
- **Online Verified Updates (Stable / Beta)**: When enabled in **Settings → Network & HTTPS → Software Update Policy**, your browser checks the signed GitHub Pages feed (`Stable` or `Beta` channel) once every 24 hours — **your P1 needs zero outbound internet access**. Clicking **Verify & Install** streams the signed `garadget-ota.bin` over LAN in 2.5 KB chunks while the P1 cryptographically verifies the **ECDSA P-256 signature** and **SHA-256 read-back** before swapping.
- **Offline Manual Upload**: Always available right below the online card — upload any local `garadget-ota.bin`, or from terminal:
  ```bash
  make -C freertos ota HOST=192.168.1.50
  ```
- **Automatic & 1-Click Rollback**: Every OTA swap preserves your previous working firmware in external SPI2 flash. A trial OTA boot only confirms after uptime ≥ `10 s` with Wi-Fi + HTTP serving; if networking fails to come up (`60 s` on radio init failure, `300 s` waiting for an offline router), it auto-reboots so the Stage-2 bootloader **automatically rolls back** after 2 unconfirmed boots (Bootloader v2) or 3 boots (Bootloader v1). You can also click **`Rollback to vX.Y.Z`** manually at any time.
- **Bootloader v2 Note (`v4.1.1+`)**: Wireless OTA only updates the FreeRTOS application (`0x08040000`), never the Stage-2 bootloader in Sector 5 (`0x08020000`). Existing `v4.0.x` devices upgrading wirelessly continue safely on Bootloader v1 (single control sector `0x0BF000`); flash `garadget-freertos.bin` once via USB DFU if you also want Bootloader v2's atomic A/B control sectors (`0x0BF000`/`0x0BD000`) and exact 2-boot limit (check `ota` over USB serial for `Boot ABI: v2 (A/B ctrl)`).

---

## Security & Trust Model

- **Cryptographically Signed OTA (ECDSA P-256)**: Online firmware installs always verify a 64-byte ECDSA P-256 signature against the public key baked into firmware (`freertos/include/ota_pubkey.h`). Offline manual uploads also require a valid signature by default (with an opt-in *"Allow unsigned offline dev builds"* toggle in Settings for local development).
- **Mandatory Admin Password & CSRF Protection**: All `/api/*` endpoints require a configured 8–31 char Web Admin Password (`X-Auth-Token`, constant-time compare) plus same-origin `Origin`/`Host` and non-simple `Content-Type` CSRF checks. Passwords can only be initialized or reset via physical proximity (SoftAP or USB Serial).
- **Air-Gapped IoT VLAN Friendly**: Browser-assisted update checks keep the P1 completely off the public internet — no outbound firewall rules required.
- **Optional Local TLS 1.3**: Enable HTTPS (`port 443`) and MQTTS (`port 8883`) to encrypt dashboard, OTA, and broker traffic on your LAN.
- **Scoped MQTT Access**: `garadget/<name>/set-config` over MQTT only allows operational sensor, door timing, alert, timezone, and LED changes — privileged network, broker, TLS, OTA, and password settings are blocked.
- See [SECURITY.md](SECURITY.md) for vulnerability reporting and full threat model.

---

## Reference & Developer Docs

<details>
<summary><strong>Internal & External Flash Memory Map (STM32F205 + MX25L8006E)</strong></summary>

### Internal 1 MB Flash (`STM32F205RGY6`)
| Address Range | Size | Sector(s) | Purpose |
| --- | --- | --- | --- |
| `0x08000000 – 0x08003FFF` | 16 KB | Sector 0 | Particle USB DFU Bootloader (**UNTOUCHED**) |
| `0x08004000 – 0x0800BFFF` | 32 KB | Sectors 1–2 | Particle DCT1/DCT2 (**UNTOUCHED**) |
| `0x0800C000 – 0x0801FFFF` | 80 KB | Sectors 3–4 | Legacy EEPROM (**UNTOUCHED**) |
| `0x08020000 – 0x0803FFFF` | 128 KB | Sector 5 | Garadget Stage-2 Swap Bootloader (~8.6 KB) |
| `0x08040000 – 0x080DFFFF` | 640 KB | Sectors 6–10 | Active FreeRTOS Application (`garadget-app`) |
| `0x080E0000 – 0x080FFFFF` | 128 KB | Sector 11 | OTA Swap Scratch Sector |

### External 1 MB SPI2 NOR Flash (`MX25L8006E`)
| Offset Range | Size | Purpose |
| --- | --- | --- |
| `0x000000 – 0x09FFFF` | 640 KB | OTA Staging / Automatic Rollback Backup Slot |
| `0x0BD000 – 0x0BDFFF` | 4 KB | Stage-2 A/B Swap Control Block Slot B (`OTAC`, Bootloader v2+) |
| `0x0BE000 – 0x0BEFFF` | 4 KB | Versioned Rollback Metadata (`OTAM`) |
| `0x0BF000 – 0x0BFFFF` | 4 KB | Stage-2 A/B Swap Control Block Slot A (`OTAC`) |
| `0x0C0000 – 0x0FFFFF` | 256 KB | LittleFS (`/config.bin`, `/wifi.bin`, `/server.crt`, `/server.key`, `/ca.pem`) |

</details>

<details>
<summary><strong>Building from Source (Ubuntu / Linux)</strong></summary>

```bash
# 1. Install prerequisites
sudo apt update && sudo apt install -y build-essential git curl python3 openssl dfu-util

# 2. Fetch GCC ARM 10.2.1, BCM43362 radio assets, and pinned FreeRTOS/mbedTLS/LwIP/TinyUSB/LittleFS deps
make toolchain
make -C freertos deps

# 3. Optional: generate your own ECDSA P-256 OTA signing keypair (gitignored private key)
python3 freertos/scripts/gen-ota-key.py

# 4. Run native C++17 host unit tests, embed Web UI, and compile Stage-2 boot + FreeRTOS app
make web && make test && make -C freertos -j4

# 5. Flash via USB DFU (first time) or wireless HTTPS OTA
make -C freertos flash-dfu
make -C freertos ota HOST=192.168.1.50
```

</details>

<details>
<summary><strong>MQTT Topics & Home Assistant Auto-Discovery</strong></summary>

Default topic root for Device Name `Garage`:

| Topic | Direction | Payload |
| --- | --- | --- |
| `garadget/Garage/LWT` | Publish (retained) | `Online` / `Offline` (self-healing if overwritten while connected) |
| `garadget/Garage/status` | Publish (retained) | `{"status":"closed","time":"5m","time_s":300,"sensor":84,"bright":40,"signal":-58,"ip":"192.168.1.50"}` |
| `garadget/Garage/config` | Publish (retained) | JSON config (passwords redacted) |
| `garadget/Garage/diagnostics` | Publish (retained, opt-in) | `{"uptime":14400,"reset":"SW_RESET","ntp":true,"cpu":0.5,"heap_free":33.2,"heap_min":30.7,"flash_pct":6.2,"raw_adc":2913}` *(every 60 s when **Extended Diagnostic Telemetry** is enabled)* |
| `garadget/Garage/alert` | Publish | `{"name":"Garage","type":"timeout","data":"20m"}` |
| `garadget/Garage/command` | Subscribe | `open`, `close`, `stop`, `toggle`, `get-status`, `get-config`, `reboot`, `refresh-discovery` |
| `garadget/Garage/set-config` | Subscribe | JSON or `key=val\|key=val` (operational keys only) |
| `garadget/Garage/set-threshold` | Subscribe | Integer `1`–`80` |
| `garadget/Garage/set-stealth` | Subscribe | `ON` / `OFF` |
| `garadget/Garage/set-led-brightness` | Subscribe | Integer `0`–`100` |
| `homeassistant/status` | Subscribe | Re-publishes discovery on HA `online` birth message |

### Monitoring Firmware Updates in Home Assistant (REST Sensor)
The Garadget P1 intentionally does **not** perform outbound GitHub update checks or expose an on-device MQTT `update` install entity:
- **Air-Gapped IoT VLAN Design**: The P1 requires zero outbound internet access; all online checks and signed binary fetches run through your browser or LAN host.
- **128 KB SRAM & 4 KB TLS Record Budget**: Keeping mbedTLS buffers at `4 KB` alongside MQTTS and HTTPS leaves ~34 KB free heap; GitHub Pages / Fastly CDN sends `16 KB` TLS records that exceed that budget.
- **Public Root CA Maintenance & Flash Storage**: Embedding and maintaining rotating public Root CA bundles for internet CDNs would consume limited internal Flash and risk breaking whenever upstream CAs rotate.

If you want update notifications directly inside Home Assistant, add this `rest:` sensor to your Home Assistant `configuration.yaml` (Home Assistant itself already has full internet access and an up-to-date CA store; switch `stable` to `beta` to track the Beta channel):

```yaml
rest:
  - resource: https://krazy998.github.io/garadget-firmware/ota/stable/latest.json
    scan_interval: 21600 # Check every 6 hours
    sensor:
      - name: "Garadget Latest Firmware"
        unique_id: garadget_latest_firmware_stable
        value_template: "{{ value_json.version }}"
        icon: mdi:package-up
        json_attributes:
          - tag
          - channel
          - published_human
          - release_url
          - notes
```

You can then compare `states('sensor.garadget_latest_firmware')` against your Garadget device's installed version (`device_attr('cover.<your_door>', 'sw_version')`) in a Home Assistant template or notification automation, and click the device's **Visit** link in Home Assistant to open the Web UI and run **Verify & Install**.

</details>

<details>
<summary><strong>Local REST API & USB Serial CLI</strong></summary>

### REST API (`http://` or `https://<garadget-ip>`)
All `/api/*` endpoints require `X-Auth-Token: <admin-password>` and CSRF headers (`Content-Type: application/json` for JSON endpoints, `application/octet-stream` for OTA chunks, `application/x-pem-file` for CA cert).

| Method & Path | Description |
| --- | --- |
| `GET /` | Gzipped Web UI v2 dashboard |
| `GET /api/status` | Door state, sensor readings, network, MQTT, NTP, uptime & alert history |
| `GET /api/perf` | Hardware `TIM5` per-task CPU %, stack HWM, heap, LittleFS, RSSI, reset cause & OTA state |
| `GET /api/config` / `POST /api/config` | Read or atomically update configuration parameters |
| `GET /api/tls` / `POST /api/tls/regen` / `POST /api/tls/ca` | Inspect TLS state, regenerate ECDSA P-256 HTTPS cert, upload/clear `/ca.pem` |
| `GET /api/ota/info` / `POST /api/ota/rollback` | Query OTA signing key ID & backup version; trigger 1-click Stage-2 rollback |
| `POST /api/ota/{begin,chunk,finish}` | Keep-alive 2.5 KB chunked ECDSA-verified OTA upload |
| `POST /api/command` / `POST /api/system` | Door commands (`open\|close\|stop\|toggle`) & maintenance actions |

### USB Serial CLI (`115200` baud via TinyUSB CDC-ACM)
`help` · `info` · `perf` · `ota` · `tls [regen | clear-ca]` · `wifi info | scan | join | ap [stop] | forget` · `net` · `mqtt` · `dns <host>` · `sntp [server]` · `status` · `scan` · `open | close | stop | toggle` · `config` · `set <key> <val>` · `defaults` · `flash` · `rng` · `btn` · `led <...>` · `dfu` · `reboot`

</details>

<details>
<summary><strong>Hardware Pinout & Physical M-Button</strong></summary>

| Pin | Function |
| --- | --- |
| `D2` (`PB5`) | Laser emitter (forced `LOW` on reset, 1 ms scan pulse) |
| `A0` (`PC5`) | Phototransistor analog input (12-bit `ADC1_IN15`) |
| `D3` (`PB4`) | Opener relay driver (forced `LOW` on reset + independent FreeRTOS safety cutoff timer) |
| `D0` (`PB7`) | Optional dry-contact reed/limit switch (`INPUT_PULLUP` in Switch NO/NC mode) |
| `M` button (`PC7`) | Hold **3–6 s** (blinking **blue**) & release = SoftAP Setup (`192.168.0.1`) · Hold **8 s** (blinking **yellow**) = Particle USB DFU |

</details>

<details>
<summary><strong>Automated CI/CD & Release Channels</strong></summary>

- **PR Validation (`.github/workflows/freertos-ci.yml`)**: Verifies embedded Web UI freshness, runs all host unit tests (`-Werror`), builds Stage-2 boot + FreeRTOS app, and enforces Flash (`<= 640 KB`) and MSP stack (`>= 3 KB`) gates.
- **Upstream Dependency Watcher (`.github/workflows/dep-watch.yml`)**: Checks **FreeRTOS-Kernel**, **mbedTLS 3.6 LTS**, **LwIP**, **LittleFS**, **TinyUSB**, and **STM32CubeF2 HAL** weekly and opens SHA-pinned update PRs automatically.
- **Dual-Channel Signed Releases (`.github/workflows/freertos-release.yml`)**: Signs `garadget-ota.bin` with `OTA_SIGNING_KEY_PEM` (ECDSA P-256) inside the protected `release` environment, publishes GitHub Releases/Pre-Releases with auto-categorized changelogs, and updates GitHub Pages (`ota/stable/` on `v*` tags, `ota/beta/` on `beta` pushes).

</details>

---

## Credits & License

- **Changelog**: See [CHANGELOG.md](CHANGELOG.md) for full release history.
- **Original Project**: Based on the [Garadget](https://github.com/Garadget/firmware) project by Denis Grisak. This is an independent, unofficial, cloud-free rewrite.
- **License**: GNU General Public License v3.0 — see [LICENSE](LICENSE).
