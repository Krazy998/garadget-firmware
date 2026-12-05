/**
 * Garadget Local Firmware — Phase 1 FreeRTOS V11.3.3 (Particle P1)
 *
 * Boots behind Particle's untouched 16 KB DFU bootloader at 0x08000000:
 *  - Forces Relay (PB4) & Laser (PB5) LOW before clocks or RTOS start
 *  - Runs FreeRTOS V11.3.3 on 120 MHz STM32F205 (26 MHz HSE)
 *  - External 1 MB SPI NOR flash (SPI2) + power-loss-safe LittleFS (256 KB @ 0x0C0000)
 *  - Reuses portable src/core (ConfigManager, DoorController, AlertEngine, Timezone)
 *  - Independent static FreeRTOS software timer safety cutoff for the opener relay
 *  - TIM2 hardware PWM RGB LED dimming + Stealth Mode
 *  - TinyUSB CDC-ACM bench CLI + 1200-baud / `dfu` / 3s M-button DFU trigger
 */

#include "p1_board.h"
#include "sflash_p1.h"
#include "fs_p1.h"
#include "hal_p1_door.h"
#include "bcm43362_sdio.h"
#include "bcm43362_wifi.h"
#include "net_p1.h"

#include "core/alert_engine.h"
#include "core/config.h"
#include "core/door_controller.h"
#include "core/types.h"

#include "stm32f2xx_hal.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "tusb.h"

#include <cstdio>
#include <cstring>

namespace {

constexpr uint32_t kMButtonDfuHoldMs = 3000;

enum class LedOverride : uint8_t {
    Auto,
    Manual,
};

volatile LedOverride g_led_override = LedOverride::Auto;
volatile uint8_t     g_manual_r = 0;
volatile uint8_t     g_manual_g = 0;
volatile uint8_t     g_manual_b = 0;
volatile bool        g_config_loaded_from_fs = false;

garadget_rtos::LittleFsConfigStorage g_fs_storage;
garadget::ConfigManager              g_cfg_mgr;
garadget_rtos::FreeRtosDoorHardware  g_door_hw;
garadget::DoorController             g_door(g_door_hw, g_cfg_mgr.data());
garadget::AlertEngine                g_alerts(g_cfg_mgr.data());

StaticSemaphore_t g_app_mutex_buf;
SemaphoreHandle_t g_app_mutex = nullptr;

TaskHandle_t g_wdg_task  = nullptr;
TaskHandle_t g_door_task = nullptr;
TaskHandle_t g_usb_task  = nullptr;
TaskHandle_t g_btn_task  = nullptr;

StaticTask_t g_wdg_tcb;
StackType_t  g_wdg_stack[192];

StaticTask_t g_door_tcb;
StackType_t  g_door_stack[512];

StaticTask_t g_usb_tcb;
StackType_t  g_usb_stack[768];

StaticTask_t g_btn_tcb;
StackType_t  g_btn_stack[192];

TaskHandle_t g_wifi_task = nullptr;
StaticTask_t g_wifi_tcb;
StackType_t  g_wifi_stack[640];

/* Off-stack scratch buffers for CLI JSON & Wi-Fi scan results */
char g_cli_json_buf[1024];
char g_last_alert_buf[128] = "none";
bcm_scan_result_t g_scan_results[24];

uint32_t now_ms() {
    return static_cast<uint32_t>(xTaskGetTickCount());
}

void cdc_write(const char* s) {
    if (!tud_cdc_connected() || !s) {
        return;
    }
    const size_t len = std::strlen(s);
    size_t sent = 0;
    while (sent < len && tud_cdc_connected()) {
        const uint32_t avail = tud_cdc_write_available();
        if (avail == 0) {
            tud_cdc_write_flush();
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        const uint32_t chunk = (len - sent > avail) ? avail : static_cast<uint32_t>(len - sent);
        sent += tud_cdc_write(s + sent, chunk);
    }
    tud_cdc_write_flush();
}

void on_door_status_changed(garadget::DoorStatus oldStatus, garadget::DoorStatus newStatus, void* ctx) {
    (void)oldStatus;
    (void)ctx;
    g_alerts.onStatusChange(newStatus, now_ms());
}

void on_alert_fired(const char* alertType, const char* alertData, const char* jsonPayload, void* ctx) {
    (void)jsonPayload;
    (void)ctx;
    std::snprintf(g_last_alert_buf, sizeof(g_last_alert_buf), "%s:%s @ %lu ms",
                  alertType ? alertType : "?",
                  alertData ? alertData : "",
                  static_cast<unsigned long>(now_ms()));
}

uint8_t scale_bright(uint8_t base, uint8_t pct) {
    return static_cast<uint8_t>((static_cast<uint32_t>(base) * pct) / 100u);
}

void update_status_led(uint32_t tick_idx, garadget::DoorStatus status, uint8_t stealth, uint8_t bright) {
    if (g_led_override == LedOverride::Manual) {
        p1_rgb_set_pwm(g_manual_r, g_manual_g, g_manual_b);
        return;
    }
    if (stealth != 0 || bright == 0) {
        p1_rgb_set_pwm(0, 0, 0);
        return;
    }

    uint8_t r = 0, g = 0, b = 0;
    switch (status) {
        case garadget::DoorStatus::Closed: {
            /* Gentle green heartbeat pulse (250 ms every 2 s) */
            const bool on = (tick_idx % 40) < 5;
            g = on ? 200 : 12;
            break;
        }
        case garadget::DoorStatus::Open:
            r = 255;
            g = 90; /* Warm amber */
            break;
        case garadget::DoorStatus::Opening:
        case garadget::DoorStatus::Closing: {
            const bool on = (tick_idx % 8) < 4;
            g = on ? 220 : 0;
            b = on ? 255 : 0; /* Blinking cyan */
            break;
        }
        case garadget::DoorStatus::Stopped:
            r = 220;
            b = 220; /* Magenta */
            break;
        default:
            b = 180;
            break;
    }

    p1_rgb_set_pwm(scale_bright(r, bright), scale_bright(g, bright), scale_bright(b, bright));
}

void print_help() {
    cdc_write(
        "\r\nGaradget P1 — FreeRTOS Phase 2B Console\r\n"
        "Commands:\r\n"
        "  help                          Show this help\r\n"
        "  info                          Kernel, clocks, UID, heap, stacks, flash & Wi-Fi\r\n"
        "  wifi info | scan | init       Inspect BCM43362 radio or scan 2.4 GHz networks\r\n"
        "  wifi join <ssid> [password]   Join Wi-Fi network & save credentials to LittleFS\r\n"
        "  wifi forget                   Disconnect & clear saved Wi-Fi credentials\r\n"
        "  net                           Show LwIP 2.2 IP, gateway, DNS, RSSI & SNTP time\r\n"
        "  dns <host>                    Resolve hostname via LwIP 2.2 DNS\r\n"
        "  sntp [server]                 Sync UTC/local clock via SNTPv4\r\n"
        "  status                        Door state, sensor reflection, ADC & alerts\r\n"
        "  scan                          Force immediate optical/switch sensor scan\r\n"
        "  open | close | stop | toggle  Trigger door controller & relay\r\n"
        "  config                        Show active redacted DeviceConfig JSON\r\n"
        "  set <key> <value>             Update config param & persist to LittleFS\r\n"
        "  defaults                      Reset config to factory defaults & save\r\n"
        "  flash                         Inspect SPI2 flash JEDEC ID & LittleFS files\r\n"
        "  rng | btn | led <...> | dfu | reboot\r\n\r\n");
}

void print_info() {
    char uid[25];
    p1_unique_id_hex(uid);

    uint32_t usedBlocks = 0, totalBlocks = 0;
    const bool fsOk = garadget_rtos::fs_stats(&usedBlocks, &totalBlocks);
    bcm_wifi_info_t wi;
    bcm_wifi_get_info(&wi);
    garadget_rtos::NetStatus ns{};
    garadget_rtos::net_get_status(&ns);

    char buf[768];
    std::snprintf(
        buf, sizeof(buf),
        "\r\n=== Garadget P1 (FreeRTOS Phase 2B) ===\r\n"
        "Firmware     : Garadget Local %s (FreeRTOS %s + LwIP 2.2.1)\r\n"
        "MCU          : STM32F205RGY6 @ %lu Hz (26 MHz HSE)\r\n"
        "Flash Base   : 0x%08lX (Particle DFU preserved at 0x08000000)\r\n"
        "Device UID   : %s\r\n"
        "SPI2 Flash   : %s (JEDEC=0x%06lX)\r\n"
        "LittleFS     : %s (%lu / %lu blocks used, cfg=%s)\r\n"
        "Wi-Fi / IP   : %s (stage=%s SSID=%.32s IP=%s MAC=%s)\r\n"
        "Uptime       : %lu ms\r\n"
        "Heap Free    : %u B (min ever: %u B)\r\n"
        "Stack HWM    : wdg=%u, door=%u, usb=%u, btn=%u, wifi=%u words\r\n\r\n",
        garadget::kFirmwareVersion,
        tskKERNEL_VERSION_NUMBER,
        static_cast<unsigned long>(SystemCoreClock),
        static_cast<unsigned long>(P1_APP_FLASH_BASE),
        uid,
        sflash_is_ready() ? "OK" : "ERROR",
        static_cast<unsigned long>(sflash_jedec_id()),
        fsOk ? "MOUNTED" : "ERROR",
        static_cast<unsigned long>(usedBlocks),
        static_cast<unsigned long>(totalBlocks),
        g_config_loaded_from_fs ? "loaded" : "defaults",
        ns.linkUp ? "CONNECTED" : (ns.radioReady ? "READY" : "NOT_READY"),
        wi.last_stage,
        ns.ssid[0] ? ns.ssid : "-",
        ns.ip,
        ns.mac,
        static_cast<unsigned long>(now_ms()),
        static_cast<unsigned>(xPortGetFreeHeapSize()),
        static_cast<unsigned>(xPortGetMinimumEverFreeHeapSize()),
        static_cast<unsigned>(g_wdg_task  ? uxTaskGetStackHighWaterMark(g_wdg_task)  : 0),
        static_cast<unsigned>(g_door_task ? uxTaskGetStackHighWaterMark(g_door_task) : 0),
        static_cast<unsigned>(g_usb_task  ? uxTaskGetStackHighWaterMark(g_usb_task)  : 0),
        static_cast<unsigned>(g_btn_task  ? uxTaskGetStackHighWaterMark(g_btn_task)  : 0),
        static_cast<unsigned>(g_wifi_task ? uxTaskGetStackHighWaterMark(g_wifi_task) : 0));
    cdc_write(buf);
}

void print_status() {
    xSemaphoreTake(g_app_mutex, portMAX_DELAY);
    const auto st = g_door.status();
    const auto rd = g_door.lastReading();
    const auto tMs = g_door.timeInStatusMs(now_ms());
    const bool relayOn = g_door.relayActive();
    const auto& cfg = g_cfg_mgr.data();
    const uint8_t smode = cfg.sensorMode;
    const uint8_t srt = cfg.sensorThreshold;
    const uint8_t ledb = cfg.ledBrightness;
    const uint8_t leds = cfg.ledStealth;
    xSemaphoreGive(g_app_mutex);

    char buf[384];
    std::snprintf(
        buf, sizeof(buf),
        "Status       : %s (for %lu s)\r\n"
        "Sensor Mode  : %s (threshold=%u%%)\r\n"
        "Reflection   : %u%% | Ambient: %u%% (raw ADC=%u / 4095)\r\n"
        "Relay        : %s | LED: %s (%u%%)\r\n"
        "Last Alert   : %s\r\n",
        garadget::doorStatusToString(st),
        static_cast<unsigned long>(tMs / 1000u),
        garadget::sensorModeToString(static_cast<garadget::SensorMode>(smode)),
        static_cast<unsigned>(srt),
        static_cast<unsigned>(rd.reflectionPct),
        static_cast<unsigned>(rd.brightnessPct),
        static_cast<unsigned>(rd.rawBase),
        relayOn ? "ACTIVE" : "OFF",
        leds ? "STEALTH" : "ON",
        static_cast<unsigned>(ledb),
        g_last_alert_buf);
    cdc_write(buf);
}

void list_fs_cb(const char* name, uint32_t size, void* ctx) {
    (void)ctx;
    char buf[96];
    std::snprintf(buf, sizeof(buf), "  /%s (%lu bytes)\r\n", name, static_cast<unsigned long>(size));
    cdc_write(buf);
}

void handle_command(const char* cmd) {
    if (std::strcmp(cmd, "help") == 0 || std::strcmp(cmd, "?") == 0) {
        print_help();
    } else if (std::strcmp(cmd, "info") == 0) {
        print_info();
    } else if (std::strcmp(cmd, "wifi info") == 0 || std::strcmp(cmd, "wifi") == 0) {
        bcm_wifi_info_t wi;
        bcm_wifi_get_info(&wi);
        char buf[384];
        std::snprintf(
            buf, sizeof(buf),
            "BCM43362     : %s (stage=%s, link=%s psk=%s, sdio_sta=0x%08lX r5=0x%08lX)\r\n"
            "Chip ID      : 0x%04X rev %u\r\n"
            "MAC Address  : %02X:%02X:%02X:%02X:%02X:%02X\r\n"
            "Radio FW     : %s\r\n"
            "SDPCM Frames : tx=%lu rx=%lu eth_tx=%lu eth_rx=%lu join_ev=%lu\r\n",
            wi.initialized ? "READY" : "NOT_READY",
            wi.last_stage,
            wi.link_up ? "UP" : "DOWN",
            wi.psk_keyed ? "KEYED" : "NO",
            static_cast<unsigned long>(bcm_sdio_last_sta()),
            static_cast<unsigned long>(bcm_sdio_last_r5()),
            static_cast<unsigned>(wi.chip_id),
            static_cast<unsigned>(wi.chip_rev),
            wi.mac[0], wi.mac[1], wi.mac[2], wi.mac[3], wi.mac[4], wi.mac[5],
            wi.fw_version[0] ? wi.fw_version : "(none)",
            static_cast<unsigned long>(wi.tx_frames),
            static_cast<unsigned long>(wi.rx_frames),
            static_cast<unsigned long>(wi.eth_tx_frames),
            static_cast<unsigned long>(wi.eth_rx_frames),
            static_cast<unsigned long>(wi.join_events));
        cdc_write(buf);
    } else if (std::strncmp(cmd, "wifi join ", 10) == 0) {
        const char* args = cmd + 10;
        const char* sp = std::strchr(args, ' ');
        char ssid[33] = {};
        const char* pass = "";
        if (sp) {
            const size_t slen = static_cast<size_t>(sp - args);
            if (slen == 0 || slen > 32) {
                cdc_write("ERROR: SSID must be 1..32 chars\r\n");
                return;
            }
            std::memcpy(ssid, args, slen);
            ssid[slen] = '\0';
            pass = sp + 1;
        } else {
            const size_t slen = std::strlen(args);
            if (slen == 0 || slen > 32) {
                cdc_write("Usage: wifi join <ssid> [password]\r\n");
                return;
            }
            std::memcpy(ssid, args, slen);
            ssid[slen] = '\0';
        }
        cdc_write("Joining Wi-Fi network & saving to LittleFS...\r\n");
        garadget::DeviceConfig cfgCopy{};
        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        cfgCopy = g_cfg_mgr.data();
        xSemaphoreGive(g_app_mutex);

        const bool ok = garadget_rtos::net_wifi_join(ssid, pass, true, cfgCopy);
        if (!ok) {
            bcm_wifi_info_t wi;
            bcm_wifi_get_info(&wi);
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Join FAILED (stage=%s)\r\n", wi.last_stage);
            cdc_write(buf);
        } else {
            cdc_write("Wi-Fi associated! Waiting up to 8s for IP...\r\n");
            for (int i = 0; i < 40; ++i) {
                vTaskDelay(pdMS_TO_TICKS(200));
                garadget_rtos::NetStatus ns{};
                garadget_rtos::net_get_status(&ns);
                if (ns.hasIp) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf), "Connected! IP=%s GW=%s DNS=%s RSSI=%ld dBm\r\n",
                                  ns.ip, ns.gateway, ns.dns, static_cast<long>(ns.rssi));
                    cdc_write(buf);
                    return;
                }
            }
            cdc_write("Associated, still waiting for DHCP lease (run 'net' to check).\r\n");
        }
    } else if (std::strcmp(cmd, "wifi forget") == 0) {
        garadget_rtos::net_wifi_forget();
        cdc_write("Disconnected and cleared /wifi.bin\r\n");
    } else if (std::strcmp(cmd, "net") == 0) {
        garadget_rtos::NetStatus ns{};
        garadget_rtos::net_get_status(&ns);
        char timeBuf[48] = "unsynced";
        if (ns.timeSynced) {
            xSemaphoreTake(g_app_mutex, portMAX_DELAY);
            const auto& tz = g_cfg_mgr.timezone();
            const int64_t localSec = static_cast<int64_t>(ns.unixTime) +
                                     static_cast<int64_t>(tz.offsetMinutesForUtc(static_cast<time_t>(ns.unixTime))) * 60;
            const uint32_t secOfDay = static_cast<uint32_t>((localSec % 86400 + 86400) % 86400);
            const unsigned hh = static_cast<unsigned>(secOfDay / 3600u);
            const unsigned mm = static_cast<unsigned>((secOfDay % 3600u) / 60u);
            const unsigned ss = static_cast<unsigned>(secOfDay % 60u);
            xSemaphoreGive(g_app_mutex);
            std::snprintf(timeBuf, sizeof(timeBuf), "epoch=%lu local=%02u:%02u:%02u (via %s)",
                          static_cast<unsigned long>(ns.unixTime), hh, mm, ss, ns.sntpServerIp);
        }
        char buf[384];
        std::snprintf(
            buf, sizeof(buf),
            "Wi-Fi Link   : %s (SSID=%.32s RSSI=%ld dBm)\r\n"
            "IP Mode      : %s\r\n"
            "IP Address   : %s / %s\r\n"
            "Gateway / DNS: %s / %s\r\n"
            "MAC Address  : %s\r\n"
            "Eth Packets  : tx=%lu rx=%lu\r\n"
            "SNTP Time    : %s\r\n",
            ns.linkUp ? "UP" : "DOWN",
            ns.ssid[0] ? ns.ssid : "-",
            static_cast<long>(ns.rssi),
            ns.staticIpMode ? "Static" : "DHCP",
            ns.ip, ns.netmask,
            ns.gateway, ns.dns,
            ns.mac,
            static_cast<unsigned long>(ns.ethTx),
            static_cast<unsigned long>(ns.ethRx),
            timeBuf);
        cdc_write(buf);
    } else if (std::strncmp(cmd, "dns ", 4) == 0) {
        const char* host = cmd + 4;
        char ip[16];
        if (garadget_rtos::net_dns_resolve(host, ip)) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "DNS %.48s -> %s\r\n", host, ip);
            cdc_write(buf);
        } else {
            cdc_write("DNS lookup failed\r\n");
        }
    } else if (std::strcmp(cmd, "sntp") == 0 || std::strncmp(cmd, "sntp ", 5) == 0) {
        char srv[64] = {};
        if (std::strncmp(cmd, "sntp ", 5) == 0) {
            std::snprintf(srv, sizeof(srv), "%s", cmd + 5);
        } else {
            xSemaphoreTake(g_app_mutex, portMAX_DELAY);
            std::snprintf(srv, sizeof(srv), "%s", g_cfg_mgr.data().ntpServer);
            xSemaphoreGive(g_app_mutex);
        }
        if (srv[0] == '\0') {
            cdc_write("No NTP server configured. Use 'set ntp <ip>' or 'sntp <ip>'.\r\n");
            return;
        }
        uint32_t epoch = 0;
        char ip[16] = {};
        if (garadget_rtos::net_sntp_sync(srv, &epoch, ip)) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "SNTP synced via %s (%s): UTC epoch=%lu\r\n",
                          srv, ip, static_cast<unsigned long>(epoch));
            cdc_write(buf);
        } else {
            cdc_write("SNTP sync failed\r\n");
        }
    } else if (std::strcmp(cmd, "wifi init") == 0) {
        cdc_write("Initializing BCM43362 over SDIO...\r\n");
        const bool ok = bcm_wifi_init();
        bcm_wifi_info_t wi;
        bcm_wifi_get_info(&wi);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "Wi-Fi init %s (chip=0x%04X stage=%s)\r\n",
                      ok ? "OK" : "FAILED",
                      static_cast<unsigned>(wi.chip_id), wi.last_stage);
        cdc_write(buf);
    } else if (std::strcmp(cmd, "wifi scan") == 0) {
        cdc_write("Scanning 2.4 GHz Wi-Fi networks (~3.5s)...\r\n");
        const int n = bcm_wifi_scan(g_scan_results,
                                    sizeof(g_scan_results) / sizeof(g_scan_results[0]),
                                    3500);
        if (n < 0) {
            cdc_write("ERROR: Wi-Fi scan failed (check 'wifi info')\r\n");
        } else if (n == 0) {
            cdc_write("No networks found.\r\n");
        } else {
            char line[128];
            std::snprintf(line, sizeof(line), "Found %d network(s):\r\n"
                          "  RSSI  CH  SEC   BSSID              SSID\r\n", n);
            cdc_write(line);
            for (int i = 0; i < n; ++i) {
                const auto& r = g_scan_results[i];
                std::snprintf(line, sizeof(line),
                              "  %4d  %2u  %-4s  %02X:%02X:%02X:%02X:%02X:%02X  %.32s\r\n",
                              static_cast<int>(r.rssi),
                              static_cast<unsigned>(r.channel),
                              bcm_security_str(r.security),
                              r.bssid[0], r.bssid[1], r.bssid[2],
                              r.bssid[3], r.bssid[4], r.bssid[5],
                              r.ssid[0] ? r.ssid : "<hidden>");
                cdc_write(line);
            }
        }
    } else if (std::strcmp(cmd, "status") == 0) {
        print_status();
    } else if (std::strcmp(cmd, "scan") == 0) {
        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        const auto rd = g_door.forceScan(now_ms());
        const auto st = g_door.status();
        xSemaphoreGive(g_app_mutex);
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "Scan => status=%s, reflection=%u%%, brightness=%u%%, rawADC=%u\r\n",
                      garadget::doorStatusToString(st),
                      static_cast<unsigned>(rd.reflectionPct),
                      static_cast<unsigned>(rd.brightnessPct),
                      static_cast<unsigned>(rd.rawBase));
        cdc_write(buf);
    } else if (std::strcmp(cmd, "open") == 0 || std::strcmp(cmd, "close") == 0 ||
               std::strcmp(cmd, "stop") == 0 || std::strcmp(cmd, "toggle") == 0) {
        garadget::DoorCommand dc = garadget::DoorCommand::None;
        if (std::strcmp(cmd, "open") == 0)        dc = garadget::DoorCommand::Open;
        else if (std::strcmp(cmd, "close") == 0)  dc = garadget::DoorCommand::Close;
        else if (std::strcmp(cmd, "stop") == 0)   dc = garadget::DoorCommand::Stop;
        else                                      dc = garadget::DoorCommand::Toggle;

        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        const bool ok = g_door.executeCommand(dc, now_ms());
        xSemaphoreGive(g_app_mutex);
        cdc_write(ok ? "Command accepted\r\n" : "Command rejected (busy)\r\n");
    } else if (std::strcmp(cmd, "config") == 0) {
        char uid[25];
        p1_unique_id_hex(uid);
        garadget_rtos::NetStatus ns{};
        garadget_rtos::net_get_status(&ns);
        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        const bool ok = g_cfg_mgr.toJson(g_cli_json_buf, sizeof(g_cli_json_buf),
                                         uid, "FreeRTOS " tskKERNEL_VERSION_NUMBER,
                                         ns.ssid, ns.ip, ns.mac);
        xSemaphoreGive(g_app_mutex);
        if (ok) {
            cdc_write(g_cli_json_buf);
            cdc_write("\r\n");
        } else {
            cdc_write("ERROR: config JSON truncated\r\n");
        }
    } else if (std::strncmp(cmd, "set ", 4) == 0) {
        const char* p = cmd + 4;
        const char* sp = std::strchr(p, ' ');
        if (!sp || sp == p) {
            cdc_write("Usage: set <key> <value>\r\n");
            return;
        }
        char key[24];
        const size_t klen = static_cast<size_t>(sp - p);
        if (klen >= sizeof(key)) {
            cdc_write("ERROR: key too long\r\n");
            return;
        }
        std::memcpy(key, p, klen);
        key[klen] = '\0';
        const char* val = sp + 1;

        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        const int rc = g_cfg_mgr.setParam(key, val, garadget::ConfigScope::Full);
        bool saved = true;
        if (rc > 0) {
            g_door_hw.setMaxRelayPulseMs(g_cfg_mgr.data().relayTimeMs + 50u);
            g_door_hw.configureSensorMode(static_cast<garadget::SensorMode>(g_cfg_mgr.data().sensorMode));
            saved = g_cfg_mgr.save(g_fs_storage);
            g_alerts.onConfigUpdated(now_ms());
            const garadget::DeviceConfig cfgSnap = g_cfg_mgr.data();
            xSemaphoreGive(g_app_mutex);
            if (std::strcmp(key, "ipm") == 0 || std::strcmp(key, "sip") == 0 ||
                std::strcmp(key, "smask") == 0 || std::strcmp(key, "sgw") == 0 ||
                std::strcmp(key, "sdns") == 0) {
                garadget_rtos::net_apply_ip_config(cfgSnap);
            }
            cdc_write(saved ? "Updated & saved to LittleFS\r\n" : "Updated (WARNING: LittleFS save failed)\r\n");
            return;
        }
        xSemaphoreGive(g_app_mutex);

        if (rc < 0) {
            cdc_write("ERROR: invalid key or value\r\n");
        } else if (rc == 0) {
            cdc_write("Unchanged\r\n");
        } else {
            cdc_write(saved ? "Updated & saved to LittleFS\r\n" : "Updated (WARNING: LittleFS save failed)\r\n");
        }
    } else if (std::strcmp(cmd, "defaults") == 0) {
        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        g_cfg_mgr.resetDefaults();
        g_door_hw.setMaxRelayPulseMs(g_cfg_mgr.data().relayTimeMs + 50u);
        g_door_hw.configureSensorMode(static_cast<garadget::SensorMode>(g_cfg_mgr.data().sensorMode));
        const bool saved = g_cfg_mgr.save(g_fs_storage);
        xSemaphoreGive(g_app_mutex);
        cdc_write(saved ? "Reset to defaults & saved to LittleFS\r\n" : "Reset (WARNING: save failed)\r\n");
    } else if (std::strcmp(cmd, "flash") == 0) {
        uint32_t used = 0, total = 0;
        const bool fsOk = garadget_rtos::fs_stats(&used, &total);
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "SPI2 NOR Flash: %s | JEDEC=0x%06lX | OTA slot=0x%06X (%u KB) | LittleFS=0x%06X (%lu/%lu blocks)\r\n",
                      sflash_is_ready() ? "OK" : "ERROR",
                      static_cast<unsigned long>(sflash_jedec_id()),
                      P1_SFLASH_OTA_OFFSET, P1_SFLASH_OTA_SIZE / 1024u,
                      P1_SFLASH_LFS_OFFSET,
                      static_cast<unsigned long>(used), static_cast<unsigned long>(total));
        cdc_write(buf);
        if (fsOk) {
            cdc_write("Files in LittleFS:\r\n");
            garadget_rtos::fs_list_root(list_fs_cb, nullptr);
        }
    } else if (std::strcmp(cmd, "rng") == 0) {
        char buf[128];
        uint32_t v[4] = {0, 0, 0, 0};
        const bool ok = p1_rng_read32(&v[0]) && p1_rng_read32(&v[1]) &&
                        p1_rng_read32(&v[2]) && p1_rng_read32(&v[3]);
        if (ok) {
            std::snprintf(buf, sizeof(buf), "HW RNG: %08lX %08lX %08lX %08lX\r\n",
                          static_cast<unsigned long>(v[0]), static_cast<unsigned long>(v[1]),
                          static_cast<unsigned long>(v[2]), static_cast<unsigned long>(v[3]));
        } else {
            std::snprintf(buf, sizeof(buf), "HW RNG: ERROR\r\n");
        }
        cdc_write(buf);
    } else if (std::strcmp(cmd, "btn") == 0) {
        cdc_write(p1_button_pressed() ? "M button: PRESSED\r\n" : "M button: released\r\n");
    } else if (std::strncmp(cmd, "led ", 4) == 0) {
        const char* arg = cmd + 4;
        if (std::strcmp(arg, "auto") == 0) {
            g_led_override = LedOverride::Auto;
            cdc_write("LED: auto status\r\n");
        } else {
            g_led_override = LedOverride::Manual;
            g_manual_r = (std::strcmp(arg, "r") == 0 || std::strcmp(arg, "w") == 0) ? 255 : 0;
            g_manual_g = (std::strcmp(arg, "g") == 0 || std::strcmp(arg, "c") == 0 || std::strcmp(arg, "w") == 0) ? 255 : 0;
            g_manual_b = (std::strcmp(arg, "b") == 0 || std::strcmp(arg, "c") == 0 || std::strcmp(arg, "w") == 0) ? 255 : 0;
            p1_rgb_set_pwm(g_manual_r, g_manual_g, g_manual_b);
            cdc_write("LED updated\r\n");
        }
    } else if (std::strcmp(cmd, "dfu") == 0) {
        cdc_write("Rebooting into Particle USB DFU Mode (yellow)...\r\n");
        vTaskDelay(pdMS_TO_TICKS(100));
        p1_enter_dfu();
    } else if (std::strcmp(cmd, "reboot") == 0) {
        cdc_write("Rebooting...\r\n");
        vTaskDelay(pdMS_TO_TICKS(100));
        p1_reboot();
    } else if (cmd[0] != '\0') {
        cdc_write("Unknown command. Type 'help'.\r\n");
    }
}

void watchdog_task(void* arg) {
    (void)arg;
    for (int i = 0; i < 4; ++i) {
        p1_iwdg_feed();
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    p1_clear_boot_retry_counter();

    for (;;) {
        p1_iwdg_feed();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void door_task(void* arg) {
    (void)arg;
    /* Initialize SPI2 flash, LittleFS, config, and door hardware inside RTOS context */
    sflash_init();
    if (garadget_rtos::fs_init()) {
        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        g_config_loaded_from_fs = g_cfg_mgr.load(g_fs_storage);
        if (!g_config_loaded_from_fs) {
            g_cfg_mgr.save(g_fs_storage);
        }
        xSemaphoreGive(g_app_mutex);
    } else {
        g_cfg_mgr.resetDefaults();
    }

    xSemaphoreTake(g_app_mutex, portMAX_DELAY);
    g_door_hw.setMaxRelayPulseMs(g_cfg_mgr.data().relayTimeMs + 50u);
    g_door_hw.init(static_cast<garadget::SensorMode>(g_cfg_mgr.data().sensorMode));
    g_door.setStatusCallback(on_door_status_changed, nullptr);
    g_alerts.setCallback(on_alert_fired, nullptr);
    g_door.init(now_ms());
    g_alerts.onInit(g_door.status(), now_ms());
    xSemaphoreGive(g_app_mutex);

    uint32_t tick_idx = 0;
    for (;;) {
        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        const uint32_t t = now_ms();
        g_door.tick(t);
        const bool timeValid = garadget_rtos::net_time_valid();
        uint16_t localMin = 0;
        if (timeValid) {
            const uint32_t utc = garadget_rtos::net_unix_time();
            const int64_t loc = static_cast<int64_t>(utc) +
                                static_cast<int64_t>(g_cfg_mgr.timezone().offsetMinutesForUtc(static_cast<time_t>(utc))) * 60;
            const uint32_t secOfDay = static_cast<uint32_t>((loc % 86400 + 86400) % 86400);
            localMin = static_cast<uint16_t>(secOfDay / 60u);
        }
        g_alerts.tick(g_door.status(), t, timeValid, localMin);
        const auto st = g_door.status();
        const uint8_t stealth = g_cfg_mgr.data().ledStealth;
        const uint8_t bright = g_cfg_mgr.data().ledBrightness;
        xSemaphoreGive(g_app_mutex);

        if (!p1_button_pressed()) {
            update_status_led(tick_idx, st, stealth, bright);
        }
        ++tick_idx;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void usb_task(void* arg) {
    (void)arg;
    tusb_rhport_init_t dev_init = {
        .role  = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL,
    };
    tusb_init(0, &dev_init);

    USB_OTG_FS->GCCFG &= ~(USB_OTG_GCCFG_VBUSBSEN | USB_OTG_GCCFG_VBUSASEN);
    USB_OTG_FS->GCCFG |= USB_OTG_GCCFG_NOVBUSSENS;

    char line[96];
    size_t pos = 0;
    bool greeted = false;

    for (;;) {
        tud_task_ext(10, false);

        if (tud_cdc_connected()) {
            if (!greeted) {
                greeted = true;
                vTaskDelay(pdMS_TO_TICKS(150));
                print_info();
                cdc_write("> ");
            }
            while (tud_cdc_available()) {
                const int ch = tud_cdc_read_char();
                if (ch < 0) {
                    break;
                }
                if (ch == '\r' || ch == '\n') {
                    cdc_write("\r\n");
                    line[pos] = '\0';
                    handle_command(line);
                    pos = 0;
                    cdc_write("> ");
                } else if ((ch == '\b' || ch == 127) && pos > 0) {
                    --pos;
                    cdc_write("\b \b");
                } else if (ch >= 32 && ch < 127 && pos + 1 < sizeof(line)) {
                    line[pos++] = static_cast<char>(ch);
                    char echo[2] = { static_cast<char>(ch), '\0' };
                    cdc_write(echo);
                }
            }
        } else {
            greeted = false;
            pos = 0;
        }
    }
}

void button_task(void* arg) {
    (void)arg;
    uint32_t hold_ms = 0;

    for (;;) {
        if (p1_button_pressed()) {
            hold_ms += 50;
            const bool on = ((hold_ms / 150) % 2) == 0;
            p1_rgb_set_pwm(on ? 255 : 0, on ? 220 : 0, 0); /* Yellow DFU cue */
            if (hold_ms >= kMButtonDfuHoldMs) {
                p1_enter_dfu();
            }
        } else {
            hold_ms = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void wifi_task(void* arg) {
    (void)arg;
    /* Let door_task mount LittleFS and load DeviceConfig first */
    vTaskDelay(pdMS_TO_TICKS(450));

    garadget::DeviceConfig cfgCopy{};
    xSemaphoreTake(g_app_mutex, portMAX_DELAY);
    cfgCopy = g_cfg_mgr.data();
    xSemaphoreGive(g_app_mutex);

    garadget_rtos::net_init(cfgCopy);

    for (;;) {
        xSemaphoreTake(g_app_mutex, portMAX_DELAY);
        cfgCopy = g_cfg_mgr.data();
        xSemaphoreGive(g_app_mutex);

        garadget_rtos::net_poll(cfgCopy);
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

}  // namespace

int main() {
    p1_early_safety_init();
    p1_clock_init();
    p1_gpio_init();
    p1_adc_init();
    p1_rng_init();
    p1_usb_init();
    p1_heap_prime();

    g_app_mutex = xSemaphoreCreateMutexStatic(&g_app_mutex_buf);

    g_wdg_task = xTaskCreateStatic(
        watchdog_task, "watchdog",
        sizeof(g_wdg_stack) / sizeof(g_wdg_stack[0]), nullptr,
        configMAX_PRIORITIES - 2, g_wdg_stack, &g_wdg_tcb);

    g_door_task = xTaskCreateStatic(
        door_task, "door",
        sizeof(g_door_stack) / sizeof(g_door_stack[0]), nullptr,
        4, g_door_stack, &g_door_tcb);

    g_usb_task = xTaskCreateStatic(
        usb_task, "usb_cdc",
        sizeof(g_usb_stack) / sizeof(g_usb_stack[0]), nullptr,
        3, g_usb_stack, &g_usb_tcb);

    g_btn_task = xTaskCreateStatic(
        button_task, "button",
        sizeof(g_btn_stack) / sizeof(g_btn_stack[0]), nullptr,
        2, g_btn_stack, &g_btn_tcb);

    g_wifi_task = xTaskCreateStatic(
        wifi_task, "wifi",
        sizeof(g_wifi_stack) / sizeof(g_wifi_stack[0]), nullptr,
        3, g_wifi_stack, &g_wifi_tcb);

    vTaskStartScheduler();
    p1_enter_dfu();
}
