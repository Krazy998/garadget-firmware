# Security Policy

## Supported Versions

Security fixes are released on the **Stable** and **Beta** FreeRTOS firmware channels and can be installed wirelessly via signed OTA updates in the Web UI.

| Version | Supported |
| --- | --- |
| `4.x` FreeRTOS (`Stable` / `Beta`) | :white_check_mark: Actively Supported |
| `3.4.x` (Legacy Device OS 3.3.1) | :warning: Maintenance / Upgrade to v4.0.0 FreeRTOS |
| `< 3.4.0` / Legacy Particle Cloud | :x: Not supported |

---

## Reporting a Vulnerability

**Please do not report security vulnerabilities through public GitHub issues, discussions, or pull requests.**

Instead, use GitHub's built-in **Private Vulnerability Reporting**:

1. Go to [**Report a vulnerability**](https://github.com/Krazy998/garadget-firmware/security/advisories/new) (under the repository's **Security → Advisories** tab).
2. Include as much detail as possible:
   - Affected firmware version & channel (e.g., `v4.0.0 FreeRTOS Stable`)
   - Component affected (HTTPS/HTTP Web Server, SoftAP portal, MQTT/MQTTS client, SNTP client, ECDSA OTA verifier, Stage-2 bootloader, etc.)
   - Clear reproduction steps or proof-of-concept request/payload
   - Expected impact and any suggested fix
3. Please allow reasonable time (best-effort volunteer response, typically within **7 days**) to investigate and coordinate a fix before public disclosure.

---

## Scope & Threat Model

This firmware runs on resource-constrained **Particle P1** (`STM32F205RGY6`, 128 KB SRAM, 640 KB app flash) hardware and is designed strictly for **trusted local networks (LAN / IoT VLAN)**.

### In Scope
- Authentication or CSRF bypasses on `/api/*`
- Bypassing **ECDSA P-256** OTA signature verification, SHA-256 read-back verification, or Stage-2 swap/rollback protections
- Memory safety bugs (buffer overflows, integer underflows/overflows, crashes, stack overflows, or hangs)
- Escaping MQTT `set-config` operational scope (`ConfigScope::Operational`) into privileged network, broker, TLS, OTA, or password settings
- Unsafe relay or laser behavior during boot, OTA swap, fault/watchdog reset, or network activity
- SNTP spoofing or XSS/injection vulnerabilities in the embedded LAN or SoftAP Web UIs

### Known Hardware & Design Boundaries (Out of Scope)
- **Self-Signed Local HTTPS Certificate**: Opt-in HTTPS (`port 443`) uses an on-device ECDSA P-256 self-signed certificate stored in LittleFS. Verify the SHA-256 fingerprint on first trust. Never expose the device directly to the public internet or port-forward ports 80/443.
- **Physical Access & Bootloader Trust Boundary**: Anyone with physical access to the Garadget can hold the `M` button for 3–6 seconds to enter SoftAP setup/password reset (`192.168.0.1`), hold for 8 seconds to enter Particle's intentionally unsigned USB DFU bootloader (`0x08000000`), or connect via micro-USB (Serial CLI / DFU flashing). Accordingly, **ECDSA P-256** OTA signature verification is enforced in `garadget-app` before staging any image to external SPI2 flash, while the bare-metal Stage-2 bootloader verifies **SHA-256** integrity from the swap control block during flash swaps; direct physical modification of the external SPI2 NOR flash chip is out of scope alongside physical USB DFU access.
- **Optional Unsigned Offline Dev Builds (`otaunsig`)**: Online updates from GitHub always require a valid ECDSA P-256 signature. If an administrator explicitly enables `otaunsig` in Settings for local development, anyone holding the Web Admin Password can upload unsigned local `.bin` images.
- **Active SoftAP Setup Mode**: While explicitly in Wi-Fi Setup Mode (`Garadget-XXXX` / `192.168.0.1`), the local provisioning portal is intentionally unauthenticated for initial setup and local password recovery. SoftAP endpoints are completely disabled during normal STA LAN operation.
- **No Local LAN Brute-Force Rate Limiting**: Per-IP lockout controls are intentionally omitted so legitimate automation clients and browser tabs on trusted LANs cannot lock each other out.

---

## Recommended Deployment Practices

- Use a unique, strong **Web Admin Password** (8–31 printable ASCII characters).
- Keep **Allow Unsigned Offline Dev Builds** (`otaunsig`) **OFF** for production use so only ECDSA P-256 signed firmware can be flashed.
- Enable **HTTPS (port 443)** + **Redirect HTTP → HTTPS** and **MQTTS (port 8883)** with a uploaded Root CA (`/ca.pem`) if your LAN/IoT VLAN is shared with untrusted devices.
- Place the Garadget on a segmented **IoT VLAN** with no inbound port-forwarding (browser-assisted update checks require zero outbound internet access from the P1 itself).
