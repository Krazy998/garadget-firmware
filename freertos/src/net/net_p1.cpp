#include "net_p1.h"
#include "bcm43362_wifi.h"
#include "fs_p1.h"
#include "p1_board.h"
#include "softap_srv_p1.h"

#include "lwip/api.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/inet.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"
#include "netif/ethernet.h"

#include "FreeRTOS.h"
#include "task.h"

#include <cstdio>
#include <cstring>

namespace garadget_rtos {

namespace {

constexpr uint32_t kNtpEpochOffset    = 2208988800u; /* 1900 -> 1970 */
constexpr uint32_t kSntpSyncIntervalS = 3600u;       /* Re-sync hourly once synced */
constexpr uint32_t kReconnectBaseMs   = 5000u;
constexpr uint32_t kReconnectMaxMs    = 60000u;

struct netif g_netif;
bool         g_lwip_started = false;
bool         g_netif_added  = false;
bool         g_dhcp_active  = false;
bool         g_static_mode  = false;
bool         g_softap_mode  = false;
char         g_softap_ssid[33] = {};
char         g_hostname[32] = "garadget";

constexpr size_t kMaxCachedAps = 12u;
bcm_scan_result_t g_cached_aps[kMaxCachedAps];
size_t            g_cached_ap_count = 0;

/* Track last applied IP configuration so unrelated config saves never reset DHCP */
bool         g_ip_cfg_applied    = false;
uint8_t      g_last_ip_mode      = 0;
uint8_t      g_last_static_ip[4]   = {};
uint8_t      g_last_static_mask[4] = {};
uint8_t      g_last_static_gw[4]   = {};
uint8_t      g_last_static_dns[4]  = {};

/* Synced UTC wall clock: unix = g_sync_epoch + (now_ms - g_sync_tick_ms) / 1000 */
bool         g_time_synced   = false;
volatile bool g_sntp_force   = false;
uint32_t     g_sync_epoch    = 0;
uint32_t     g_sync_tick_ms  = 0;
uint32_t     g_last_sntp_try = 0;
uint32_t     g_sntp_backoff  = 30000u;
char         g_sntp_ip[16]   = "0.0.0.0";

/* Auto-reconnect & cached RSSI state (avoids firing SDIO IOCTLs 20x/sec) */
uint32_t     g_last_reconn_ms = 0;
uint32_t     g_reconn_backoff = kReconnectBaseMs;
int32_t      g_cached_rssi    = 0;
uint32_t     g_last_rssi_ms   = 0;
bool         g_rssi_valid     = false;

uint8_t      g_tx_linear[1600];

uint32_t tick_ms() {
    return static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

err_t bcm_netif_output(struct netif* netif, struct pbuf* p) {
    (void)netif;
    if (!p || p->tot_len == 0 || p->tot_len > sizeof(g_tx_linear)) {
        return ERR_BUF;
    }
    const uint16_t len = p->tot_len;
    pbuf_copy_partial(p, g_tx_linear, len, 0);
    return bcm_wifi_send_eth(g_tx_linear, len) ? ERR_OK : ERR_IF;
}

err_t bcm_netif_init(struct netif* netif) {
    bcm_wifi_info_t wi;
    bcm_wifi_get_info(&wi);

    netif->name[0]    = 'w';
    netif->name[1]    = 'l';
    netif->hostname   = g_hostname;
    netif->output     = etharp_output;
    netif->linkoutput = bcm_netif_output;
    netif->mtu        = 1500;
    netif->hwaddr_len = 6;
    std::memcpy(netif->hwaddr, wi.mac, 6);
    netif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    return ERR_OK;
}

void on_bcm_eth_rx(const uint8_t* frame, size_t len, void* ctx) {
    (void)ctx;
    if (!g_netif_added || !frame || len < 14u || len > 1536u) {
        return;
    }
    struct pbuf* p = pbuf_alloc(PBUF_RAW, static_cast<u16_t>(len), PBUF_POOL);
    if (!p) {
        return;
    }
    if (pbuf_take(p, frame, static_cast<u16_t>(len)) != ERR_OK) {
        pbuf_free(p);
        return;
    }
    if (g_netif.input(p, &g_netif) != ERR_OK) {
        pbuf_free(p);
    }
}

void tcpip_link_up_cb(void* arg) {
    (void)arg;
    if (!g_netif_added) return;
    netif_set_link_up(&g_netif);
    if (!g_softap_mode && !g_static_mode && !g_dhcp_active) {
        dhcp_start(&g_netif);
        g_dhcp_active = true;
    }
}

void tcpip_link_down_cb(void* arg) {
    (void)arg;
    if (!g_netif_added) return;
    netif_set_link_down(&g_netif);
    if (g_dhcp_active) {
        dhcp_stop(&g_netif);
        g_dhcp_active = false;
    }
}

void on_bcm_link_change(bool up, void* ctx) {
    (void)ctx;
    if (!g_netif_added) return;
    tcpip_callback(up ? tcpip_link_up_cb : tcpip_link_down_cb, nullptr);
}

void ip4_to_str(const ip4_addr_t* addr, char out[16]) {
    if (!addr || ip4_addr_isany_val(*addr)) {
        std::snprintf(out, 16, "0.0.0.0");
    } else {
        ip4addr_ntoa_r(addr, out, 16);
    }
}

bool has_valid_ip() {
    if (!g_netif_added || !netif_is_link_up(&g_netif)) {
        return false;
    }
    return !ip4_addr_isany_val(*netif_ip4_addr(&g_netif));
}

}  // namespace

bool net_apply_ip_config(const garadget::DeviceConfig& cfg) {
    if (!g_netif_added) {
        return false;
    }

    const bool unchanged = g_ip_cfg_applied &&
        (cfg.ipMode == g_last_ip_mode) &&
        (cfg.ipMode == 0u ||
         (std::memcmp(cfg.staticIp,   g_last_static_ip,   4) == 0 &&
          std::memcmp(cfg.staticMask, g_last_static_mask, 4) == 0 &&
          std::memcmp(cfg.staticGw,   g_last_static_gw,   4) == 0 &&
          std::memcmp(cfg.staticDns,  g_last_static_dns,  4) == 0));
    if (unchanged) {
        return false;
    }

    g_ip_cfg_applied = true;
    g_last_ip_mode   = cfg.ipMode;
    std::memcpy(g_last_static_ip,   cfg.staticIp,   4);
    std::memcpy(g_last_static_mask, cfg.staticMask, 4);
    std::memcpy(g_last_static_gw,   cfg.staticGw,   4);
    std::memcpy(g_last_static_dns,  cfg.staticDns,  4);

    LOCK_TCPIP_CORE();
    if (cfg.ipMode == 1u) {
        g_static_mode = true;
        if (g_dhcp_active) {
            dhcp_stop(&g_netif);
            g_dhcp_active = false;
        }
        ip4_addr_t ip, mask, gw, dns;
        IP4_ADDR(&ip,   cfg.staticIp[0],   cfg.staticIp[1],   cfg.staticIp[2],   cfg.staticIp[3]);
        IP4_ADDR(&mask, cfg.staticMask[0], cfg.staticMask[1], cfg.staticMask[2], cfg.staticMask[3]);
        IP4_ADDR(&gw,   cfg.staticGw[0],   cfg.staticGw[1],   cfg.staticGw[2],   cfg.staticGw[3]);
        IP4_ADDR(&dns,  cfg.staticDns[0],  cfg.staticDns[1],  cfg.staticDns[2],  cfg.staticDns[3]);
        netif_set_addr(&g_netif, &ip, &mask, &gw);
        if (!ip4_addr_isany_val(dns)) {
            dns_setserver(0, &dns);
        }
    } else {
        g_static_mode = false;
        if (!g_dhcp_active) {
            ip4_addr_t zero;
            ip4_addr_set_zero(&zero);
            netif_set_addr(&g_netif, &zero, &zero, &zero);
            if (netif_is_link_up(&g_netif)) {
                dhcp_start(&g_netif);
                g_dhcp_active = true;
            }
        }
    }
    UNLOCK_TCPIP_CORE();
    return true;
}

bool net_init(const garadget::DeviceConfig& cfg) {
    if (!g_lwip_started) {
        tcpip_init(nullptr, nullptr);
        g_lwip_started = true;
    }

    /* Sanitize hostname from deviceName */
    size_t hlen = 0;
    for (size_t i = 0; cfg.deviceName[i] != '\0' && hlen + 1 < sizeof(g_hostname); ++i) {
        const char c = cfg.deviceName[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-') {
            g_hostname[hlen++] = c;
        }
    }
    if (hlen == 0) {
        std::snprintf(g_hostname, sizeof(g_hostname), "garadget");
    } else {
        g_hostname[hlen] = '\0';
    }

    bcm_wifi_set_callbacks(on_bcm_eth_rx, on_bcm_link_change, nullptr);
    if (!bcm_wifi_init()) {
        return false;
    }

    if (!g_netif_added) {
        LOCK_TCPIP_CORE();
        ip4_addr_t zero;
        ip4_addr_set_zero(&zero);
        netif_add(&g_netif, &zero, &zero, &zero, nullptr, bcm_netif_init, tcpip_input);
        netif_set_default(&g_netif);
        netif_set_up(&g_netif);
        g_netif_added = true;
        UNLOCK_TCPIP_CORE();
    }

    net_apply_ip_config(cfg);

    /* Auto-connect if Wi-Fi credentials were saved in LittleFS; otherwise start SoftAP setup */
    WifiCredentials creds{};
    if (fs_wifi_load(&creds)) {
        bcm_wifi_join(creds.ssid, creds.pass, 12000);
        g_last_reconn_ms = tick_ms();
    } else {
        net_softap_start();
    }

    return true;
}

void net_poll(const garadget::DeviceConfig& cfg) {
    (void)cfg;
    /* Drain all pending SDIO F2 RX frames promptly */
    while (bcm_wifi_poll() > 0) {}

    if (g_softap_mode) {
        return;
    }

    const uint32_t now = tick_ms();
    bcm_wifi_info_t wi;
    bcm_wifi_get_info(&wi);

    /* Auto-reconnect on link drop if credentials exist */
    if (wi.initialized && !wi.link_up) {
        g_rssi_valid = false;
        g_cached_rssi = 0;
        if ((now - g_last_reconn_ms) >= g_reconn_backoff) {
            g_last_reconn_ms = now;
            WifiCredentials creds{};
            if (fs_wifi_load(&creds)) {
                if (bcm_wifi_join(creds.ssid, creds.pass, 10000)) {
                    g_reconn_backoff = kReconnectBaseMs;
                } else {
                    g_reconn_backoff = (g_reconn_backoff < kReconnectMaxMs)
                                           ? (g_reconn_backoff * 2u)
                                           : kReconnectMaxMs;
                }
            }
        }
    } else if (wi.initialized && wi.link_up) {
        /* Refresh RSSI at most once every 5s in wifi_task (instead of per-tick from mqtt_task) */
        if (!g_rssi_valid || (now - g_last_rssi_ms) >= 5000u) {
            int32_t rssi = 0;
            if (bcm_wifi_get_rssi(&rssi)) {
                g_cached_rssi = rssi;
                g_rssi_valid = true;
            }
            g_last_rssi_ms = now;
        }
    }
}

void net_request_sntp_sync() {
    g_sntp_force    = true;
    g_sntp_backoff  = 30000u;
    g_last_sntp_try = 0u;
}

void net_sntp_tick(const garadget::DeviceConfig& cfg) {
    if (g_softap_mode || !has_valid_ip() || cfg.ntpServer[0] == '\0') {
        return;
    }
    const uint32_t now = tick_ms();
    const uint32_t interval_ms = g_time_synced ? (kSntpSyncIntervalS * 1000u) : g_sntp_backoff;
    if (g_sntp_force || g_last_sntp_try == 0u || (now - g_last_sntp_try) >= interval_ms) {
        g_sntp_force    = false;
        g_last_sntp_try = now;
        uint32_t epoch = 0;
        char ip_buf[16];
        if (net_sntp_sync(cfg.ntpServer, &epoch, ip_buf)) {
            g_sntp_backoff = 30000u;
        } else {
            g_sntp_backoff = (g_sntp_backoff < 300000u) ? (g_sntp_backoff * 2u) : 300000u;
        }
    }
}

bool net_wifi_join(const char* ssid, const char* pass, bool save_creds,
                   const garadget::DeviceConfig& cfg) {
    net_apply_ip_config(cfg);
    if (save_creds) {
        fs_wifi_save(ssid, pass);
    }
    const bool ok = bcm_wifi_join(ssid, pass, 12000);
    g_last_reconn_ms = tick_ms();
    if (ok) {
        g_reconn_backoff = kReconnectBaseMs;
        g_last_sntp_try = 0u; /* Trigger prompt SNTP sync once IP arrives */
    }
    return ok;
}

void net_wifi_forget() {
    fs_wifi_clear();
    bcm_wifi_disconnect();
}

bool net_softap_start() {
    if (!g_netif_added) {
        return false;
    }
    if (g_softap_mode) {
        return true;
    }

    /* Pre-scan 2.4 GHz networks while still in STA mode so the setup dropdown is populated immediately */
    const int found = bcm_wifi_scan(g_cached_aps, kMaxCachedAps, 2500);
    g_cached_ap_count = (found > 0) ? static_cast<size_t>(found) : 0u;

    /* Build unique SSID: Garadget-XXXX (last 4 hex chars of Device UID, uppercase) */
    char uid[25];
    p1_unique_id_hex(uid);
    char suffix[5];
    for (int i = 0; i < 4; ++i) {
        char c = uid[20 + i];
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
        suffix[i] = c;
    }
    suffix[4] = '\0';
    std::snprintf(g_softap_ssid, sizeof(g_softap_ssid), "Garadget-%s", suffix);

    LOCK_TCPIP_CORE();
    if (g_dhcp_active) {
        dhcp_stop(&g_netif);
        g_dhcp_active = false;
    }
    g_softap_mode = true;
    ip4_addr_t ip, mask, gw;
    IP4_ADDR(&ip,   192, 168, 0, 1);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    IP4_ADDR(&gw,   192, 168, 0, 1);
    netif_set_addr(&g_netif, &ip, &mask, &gw);
    UNLOCK_TCPIP_CORE();

    if (!bcm_wifi_start_ap(g_softap_ssid, 6u)) {
        g_softap_mode = false;
        return false;
    }

    LOCK_TCPIP_CORE();
    netif_set_link_up(&g_netif);
    UNLOCK_TCPIP_CORE();

    softap_srv_start(&g_netif);
    return true;
}

void net_softap_stop(const garadget::DeviceConfig& cfg) {
    if (!g_softap_mode) {
        return;
    }
    softap_srv_stop();
    bcm_wifi_stop_ap();
    g_softap_mode = false;
    g_ip_cfg_applied = false;
    net_apply_ip_config(cfg);
    g_last_reconn_ms = 0;
    g_reconn_backoff = kReconnectBaseMs;
}

bool net_is_softap() {
    return g_softap_mode;
}

void net_softap_ssid(char out[33]) {
    if (!out) return;
    std::snprintf(out, 33, "%s", g_softap_ssid[0] ? g_softap_ssid : "Garadget-Setup");
}

size_t net_softap_get_scan(bcm_scan_result_t* out, size_t maxOut, bool rescan) {
    if (rescan && !g_softap_mode) {
        const int found = bcm_wifi_scan(g_cached_aps, kMaxCachedAps, 2500);
        if (found >= 0) {
            g_cached_ap_count = static_cast<size_t>(found);
        }
    } else if (rescan && g_softap_mode) {
        /* Try live escan during SoftAP; keep cached list if radio refuses mid-AP scan */
        const int found = bcm_wifi_scan(g_cached_aps, kMaxCachedAps, 2000);
        if (found > 0) {
            g_cached_ap_count = static_cast<size_t>(found);
        }
    }
    if (!out || maxOut == 0u) {
        return g_cached_ap_count;
    }
    const size_t n = (g_cached_ap_count < maxOut) ? g_cached_ap_count : maxOut;
    if (n > 0u) {
        std::memcpy(out, g_cached_aps, n * sizeof(bcm_scan_result_t));
    }
    return n;
}

bool net_dns_resolve(const char* host, char ip_out[16]) {
    if (!host || host[0] == '\0' || !has_valid_ip()) {
        return false;
    }
    ip_addr_t addr;
    if (ipaddr_aton(host, &addr)) {
        if (ip_out) ip4_to_str(ip_2_ip4(&addr), ip_out);
        return true;
    }
    if (netconn_gethostbyname(host, &addr) != ERR_OK) {
        return false;
    }
    if (ip_out) {
        ip4_to_str(ip_2_ip4(&addr), ip_out);
    }
    return true;
}

bool net_sntp_sync(const char* server, uint32_t* epoch_out, char server_ip_out[16]) {
    if (!server || server[0] == '\0' || !has_valid_ip()) {
        return false;
    }

    char ip_str[16];
    if (!net_dns_resolve(server, ip_str)) {
        return false;
    }

    struct sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = lwip_htons(123);
    if (lwip_inet_pton(AF_INET, ip_str, &dst.sin_addr) != 1) {
        return false;
    }

    const int sock = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        return false;
    }

    struct timeval tv{};
    tv.tv_sec  = 2;
    tv.tv_usec = 0;
    lwip_setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    uint8_t pkt[48];
    std::memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x23u; /* LI=0, VN=4, Mode=3 (Client) */

    /* Randomize Transmit Timestamp (bytes 40..47) as anti-spoofing nonce */
    uint32_t n1 = 0, n2 = 0;
    p1_rng_read32(&n1);
    p1_rng_read32(&n2);
    std::memcpy(pkt + 40, &n1, 4);
    std::memcpy(pkt + 44, &n2, 4);

    if (lwip_sendto(sock, pkt, sizeof(pkt), 0,
                    reinterpret_cast<const struct sockaddr*>(&dst), sizeof(dst)) != sizeof(pkt)) {
        lwip_close(sock);
        return false;
    }

    uint8_t resp[48];
    struct sockaddr_in src{};
    socklen_t srclen = sizeof(src);
    const int rlen = lwip_recvfrom(sock, resp, sizeof(resp), 0,
                                   reinterpret_cast<struct sockaddr*>(&src), &srclen);
    lwip_close(sock);

    if (rlen < 48) {
        return false;
    }
    /* Strict SNTP validation: source IP match, Server mode (4), LI != 3, 1 <= stratum <= 15, matching nonce */
    if (src.sin_addr.s_addr != dst.sin_addr.s_addr) {
        return false;
    }
    const uint8_t li   = (resp[0] >> 6) & 0x03u;
    const uint8_t mode = resp[0] & 0x07u;
    const uint8_t stratum = resp[1];
    if (li == 3u || mode != 4u || stratum < 1u || stratum > 15u) {
        return false;
    }
    if (std::memcmp(resp + 24, pkt + 40, 8) != 0) {
        return false;
    }

    const uint32_t ntp_sec = (static_cast<uint32_t>(resp[40]) << 24) |
                             (static_cast<uint32_t>(resp[41]) << 16) |
                             (static_cast<uint32_t>(resp[42]) << 8)  |
                             static_cast<uint32_t>(resp[43]);
    if (ntp_sec < kNtpEpochOffset) {
        return false;
    }

    const uint32_t unix_sec = ntp_sec - kNtpEpochOffset;
    g_sync_epoch   = unix_sec;
    g_sync_tick_ms = tick_ms();
    g_time_synced  = true;
    std::snprintf(g_sntp_ip, sizeof(g_sntp_ip), "%s", ip_str);

    if (epoch_out) *epoch_out = unix_sec;
    if (server_ip_out) std::snprintf(server_ip_out, 16, "%s", ip_str);
    return true;
}

bool net_time_valid() {
    return g_time_synced;
}

uint32_t net_unix_time() {
    if (!g_time_synced) {
        return 0u;
    }
    return g_sync_epoch + ((tick_ms() - g_sync_tick_ms) / 1000u);
}

bool net_is_ready() {
    return !g_softap_mode && has_valid_ip();
}

int32_t net_cached_rssi() {
    return g_rssi_valid ? g_cached_rssi : 0;
}

void net_get_status(NetStatus* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));

    bcm_wifi_info_t wi;
    bcm_wifi_get_info(&wi);
    out->radioReady   = wi.initialized;
    out->linkUp       = wi.link_up;
    out->apMode       = g_softap_mode;
    out->staticIpMode = g_static_mode;
    out->timeSynced   = g_time_synced;
    out->unixTime     = net_unix_time();
    out->ethTx        = wi.eth_tx_frames;
    out->ethRx        = wi.eth_rx_frames;
    std::snprintf(out->ssid, sizeof(out->ssid), "%s", wi.ssid);
    std::snprintf(out->mac, sizeof(out->mac), "%02X:%02X:%02X:%02X:%02X:%02X",
                  wi.mac[0], wi.mac[1], wi.mac[2], wi.mac[3], wi.mac[4], wi.mac[5]);
    std::snprintf(out->sntpServerIp, sizeof(out->sntpServerIp), "%s", g_sntp_ip);
    out->rssi = (wi.link_up && g_rssi_valid) ? g_cached_rssi : 0;

    if (g_netif_added) {
        LOCK_TCPIP_CORE();
        out->hasIp = !ip4_addr_isany_val(*netif_ip4_addr(&g_netif));
        ip4_to_str(netif_ip4_addr(&g_netif), out->ip);
        ip4_to_str(netif_ip4_netmask(&g_netif), out->netmask);
        ip4_to_str(netif_ip4_gw(&g_netif), out->gateway);
        const ip_addr_t* dns0 = dns_getserver(0);
        ip4_to_str(dns0 ? ip_2_ip4(dns0) : nullptr, out->dns);
        UNLOCK_TCPIP_CORE();
    } else {
        std::snprintf(out->ip, sizeof(out->ip), "0.0.0.0");
        std::snprintf(out->netmask, sizeof(out->netmask), "0.0.0.0");
        std::snprintf(out->gateway, sizeof(out->gateway), "0.0.0.0");
        std::snprintf(out->dns, sizeof(out->dns), "0.0.0.0");
    }
}

}  // namespace garadget_rtos
