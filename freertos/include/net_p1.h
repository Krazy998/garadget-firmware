#pragma once

#include <cstddef>
#include <cstdint>

#include "core/config.h"

namespace garadget_rtos {

struct NetStatus {
    bool     radioReady;
    bool     linkUp;
    bool     hasIp;
    bool     staticIpMode;
    bool     timeSynced;
    int32_t  rssi;
    char     ssid[33];
    char     ip[16];
    char     netmask[16];
    char     gateway[16];
    char     dns[16];
    char     mac[18];
    uint32_t unixTime;
    uint32_t ethTx;
    uint32_t ethRx;
    char     sntpServerIp[16];
};

/* Bring up LwIP 2.2.1 + BCM43362 Wi-Fi netif, apply IP mode from cfg, and
 * auto-join saved LittleFS Wi-Fi credentials (/wifi.bin) if present. */
bool net_init(const garadget::DeviceConfig& cfg);

/* Periodic pump called from wifi_task: drains SDIO F2 RX frames, handles
 * auto-reconnect and periodic SNTP sync. */
void net_poll(const garadget::DeviceConfig& cfg);

/* Reapply DHCP vs Static IP configuration without rebooting. */
void net_apply_ip_config(const garadget::DeviceConfig& cfg);

/* Join a 2.4 GHz Wi-Fi network (and optionally persist credentials to LittleFS). */
bool net_wifi_join(const char* ssid, const char* pass, bool save_creds,
                   const garadget::DeviceConfig& cfg);
void net_wifi_forget();

/* Thread-safe DNS resolution using LwIP 2.2.1. */
bool net_dns_resolve(const char* host, char ip_out[16]);

/* Strict SNTPv4 time sync against the exact configured server (IP or hostname). */
bool net_sntp_sync(const char* server, uint32_t* epoch_out, char server_ip_out[16]);

/* Live wall-clock helpers (returns 0 if not yet synced). */
bool     net_time_valid();
uint32_t net_unix_time();

void net_get_status(NetStatus* out);

}  // namespace garadget_rtos
