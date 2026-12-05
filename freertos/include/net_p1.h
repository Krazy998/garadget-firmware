#pragma once

#include <cstddef>
#include <cstdint>

#include "bcm43362_wifi.h"
#include "core/config.h"

namespace garadget_rtos {

struct NetStatus {
    bool     radioReady;
    bool     linkUp;
    bool     apMode;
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

/* Periodic pump called from wifi_task: drains SDIO F2 RX frames and handles
 * Wi-Fi auto-reconnect (never performs blocking DNS/socket I/O while link is UP). */
void net_poll(const garadget::DeviceConfig& cfg);

/* Periodic SNTP sync pump — call from a task other than wifi_task so SDIO RX never stalls. */
void net_sntp_tick(const garadget::DeviceConfig& cfg);

/* Request an immediate SNTP sync on the next net_sntp_tick() cycle. */
void net_request_sntp_sync();

/* Apply DHCP vs Static IP configuration; returns true if the IP config changed. */
bool net_apply_ip_config(const garadget::DeviceConfig& cfg);

/* Join a 2.4 GHz Wi-Fi network (and optionally persist credentials to LittleFS). */
bool net_wifi_join(const char* ssid, const char* pass, bool save_creds,
                   const garadget::DeviceConfig& cfg);
void net_wifi_forget();

/* SoftAP 192.168.0.1 Wi-Fi & Admin Password setup mode */
bool   net_softap_start();
void   net_softap_stop(const garadget::DeviceConfig& cfg);
bool   net_is_softap();
void   net_softap_ssid(char out[33]);
size_t net_softap_get_scan(bcm_scan_result_t* out, size_t maxOut, bool rescan);

/* Thread-safe DNS resolution using LwIP 2.2.1. */
bool net_dns_resolve(const char* host, char ip_out[16]);

/* Strict SNTPv4 time sync against the exact configured server (IP or hostname). */
bool net_sntp_sync(const char* server, uint32_t* epoch_out, char server_ip_out[16]);

/* Live wall-clock helpers (returns 0 if not yet synced). */
bool     net_time_valid();
uint32_t net_unix_time();

/* Fast, zero-IOCTL helpers safe to call frequently from any task. */
bool     net_is_ready();
int32_t  net_cached_rssi();

void net_get_status(NetStatus* out);
void mqtt_tcp_last_status(char* out, size_t outCap);
void mqtt_set_io_yield_hooks(void (*pre_block)(), void (*post_block)());
void mqtt_set_tls_options(bool enabled, bool insecure, const char* sniHost);

}  // namespace garadget_rtos
