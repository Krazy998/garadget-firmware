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
    uint16_t chip_id;
    uint8_t  chip_rev;
    uint8_t  mac[6];
    char     fw_version[96];
    char     last_stage[48];
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t scan_events;
} bcm_wifi_info_t;

/* Initialize BCM43362 over SDIO, upload 43362A2 firmware + P1 NVRAM, boot ARM CM3,
 * bring up SDPCM F2 control channel, and query MAC + radio firmware version. */
bool bcm_wifi_init(void);
void bcm_wifi_get_info(bcm_wifi_info_t* out);

/* Perform a live 2.4 GHz active Wi-Fi scan. Returns number of unique networks found, or -1 on error. */
int  bcm_wifi_scan(bcm_scan_result_t* results, size_t max_results, uint32_t timeout_ms);

const char* bcm_security_str(bcm_security_t sec);

#ifdef __cplusplus
}
#endif
