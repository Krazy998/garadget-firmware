#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BCM_SEC_OPEN = 0,
    BCM_SEC_WEP  = 1,
    BCM_SEC_WPA  = 2,
    BCM_SEC_WPA2 = 3,
} bcm_security_t;

typedef struct {
    char           ssid[33];
    uint8_t        bssid[6];
    int16_t        rssi;
    uint8_t        channel;
    bcm_security_t security;
} bcm_scan_result_t;

typedef struct {
    bool     initialized;
    bool     link_up;
    bool     ap_mode;
    bool     psk_keyed;
    uint16_t chip_id;
    uint8_t  chip_rev;
    uint8_t  mac[6];
    char     ssid[33];
    char     fw_version[96];
    char     last_stage[48];
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t eth_tx_frames;
    uint32_t eth_rx_frames;
    uint32_t scan_events;
    uint32_t join_events;
} bcm_wifi_info_t;

typedef void (*bcm_eth_rx_cb_t)(const uint8_t* frame, size_t len, void* ctx);
typedef void (*bcm_link_cb_t)(bool link_up, void* ctx);

/* Initialize BCM43362 over SDIO, upload 43362A2 firmware + P1 NVRAM, boot ARM CM3,
 * bring up SDPCM F2 control channel, and query MAC + radio firmware version. */
bool bcm_wifi_init(void);
void bcm_wifi_get_info(bcm_wifi_info_t* out);

/* Register callbacks for SDPCM Channel 2 Ethernet frames & link-state changes. */
void bcm_wifi_set_callbacks(bcm_eth_rx_cb_t eth_cb, bcm_link_cb_t link_cb, void* ctx);

/* Drain pending F2 RX frames (Ethernet data + async link events + TX credits).
 * Call periodically from wifi_task (e.g., every 5 ms). Returns frames processed. */
int  bcm_wifi_poll(void);

/* Transmit a raw 802.3 Ethernet frame over SDPCM Channel 2. */
bool bcm_wifi_send_eth(const uint8_t* frame, size_t len);

/* Join a WPA2-PSK (or Open if pass is NULL/empty) 2.4 GHz network. */
bool bcm_wifi_join(const char* ssid, const char* pass, uint32_t timeout_ms);
void bcm_wifi_disconnect(void);
bool bcm_wifi_get_rssi(int32_t* rssi_out);

/* Start / stop open 2.4 GHz SoftAP mode on primary interface (e.g. "Garadget-XXXX", ch 6). */
bool bcm_wifi_start_ap(const char* ssid, uint8_t channel);
void bcm_wifi_stop_ap(void);

/* Perform a live 2.4 GHz active Wi-Fi scan. Returns number of unique networks found, or -1 on error. */
int  bcm_wifi_scan(bcm_scan_result_t* results, size_t max_results, uint32_t timeout_ms);

const char* bcm_security_str(bcm_security_t sec);

#ifdef __cplusplus
}
#endif
