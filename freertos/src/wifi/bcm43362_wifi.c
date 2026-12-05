#include "bcm43362_wifi.h"
#include "bcm43362_sdio.h"
#include "p1_board.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include <stdio.h>
#include <string.h>

/* Build-time extracted 43362A2 firmware & P1 NVRAM (freertos/build/generated/) */
extern const uint8_t  g_bcm43362_fw[];
extern const uint32_t g_bcm43362_fw_len;
extern const uint8_t  g_bcm43362_nvram[];
extern const uint32_t g_bcm43362_nvram_len;

/* BCM43362 Backplane & Core constants (from chips/43362/chip_constants.h) */
#define CHIP_RAM_SIZE              0x0003C000u
#define CHIPCOMMON_BASE            0x18000000u
#define SDIO_CORE_BASE             0x18002000u
#define SDIO_INT_STATUS            (SDIO_CORE_BASE + 0x20u)
#define SDIO_INT_HOST_MASK         (SDIO_CORE_BASE + 0x24u)
#define I_HMB_SW_MASK              0x000000F0u

#define ARMCM3_WRAPPER_BASE        0x18103000u
#define SOCSRAM_WRAPPER_BASE       0x18104000u
#define AI_IOCTRL_OFFSET           0x0408u
#define AI_RESETCTRL_OFFSET        0x0800u
#define SICF_CLOCK_EN              0x01u
#define SICF_FGC                   0x02u
#define AIRC_RESET                 0x01u

/* SDIO CCCR / F1 registers */
#define CCCR_IOEN                  0x02u
#define CCCR_IORDY                 0x03u
#define CCCR_INTEN                 0x04u
#define F1_F2_WATERMARK            0x10008u
#define F1_FRAME_CONTROL           0x1000Du
#define F1_CHIP_CLOCK_CSR          0x1000Eu
#define SBSDIO_HT_AVAIL_REQ        0x10u
#define SBSDIO_HT_AVAIL            0x80u
#define SFC_RF_TERM                0x01u

/* SDPCM & CDC IOCTL constants */
#define SDPCM_CHAN_CTRL            0u
#define SDPCM_CHAN_EVENT           1u
#define SDPCM_CHAN_DATA            2u
#define BDC_HEADER_VER_2           0x20u

#define WLC_UP                     2u
#define WLC_DOWN                   3u
#define WLC_SET_INFRA              20u
#define WLC_SET_AUTH               22u
#define WLC_SET_SSID               26u
#define WLC_SET_CHANNEL            30u
#define WLC_DISASSOC               52u
#define WLC_SET_AP                 118u
#define WLC_GET_RSSI               127u
#define WLC_SET_WSEC               134u
#define WLC_SET_WPA_AUTH           165u
#define WLC_GET_VAR                262u
#define WLC_SET_VAR                263u
#define WLC_SET_WSEC_PMK           268u

#define WSEC_NONE                  0x0000u
#define WSEC_TKIP_AES              0x0006u /* TKIP_ENABLED (2) | AES_ENABLED (4) */
#define WPA_AUTH_DISABLED          0x0000u
#define WPA2_AUTH_PSK              0x0080u
#define WSEC_PASSPHRASE_FLAG       0x0001u

#define CDCF_IOC_SET               0x02u
#define CDCF_IOC_ID_SHIFT          16u
#define CDCF_IOC_ERROR             0x01u

/* Broadcom async event codes */
#define WLC_E_SET_SSID             0u
#define WLC_E_DEAUTH_IND           6u
#define WLC_E_DISASSOC_IND         12u
#define WLC_E_LINK                 16u
#define WLC_E_PSK_SUP              46u
#define WLC_E_ESCAN_RESULT         69u

#define WLC_E_STATUS_SUCCESS       0u
#define WLC_E_STATUS_PARTIAL       8u
#define WLC_EVENT_MSG_LINK         0x0001u
#define WLC_SUP_KEYED              6u
#define WLC_SUP_TIMEOUT            10u

#define DOT11_CAP_PRIVACY          0x0010u
#define DOT11_IE_RSN               0x30u
#define DOT11_IE_VENDOR            0xDDu

typedef struct __attribute__((packed)) {
    uint16_t len;
    uint16_t inv_len;
    uint8_t  seq;
    uint8_t  chan_flags;
    uint8_t  next_len;
    uint8_t  hdr_len;
    uint8_t  flow_ctrl;
    uint8_t  credit;
    uint16_t reserved;
} sdpcm_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t cmd;
    uint32_t len;
    uint32_t flags;
    uint32_t status;
} cdc_hdr_t;

typedef struct __attribute__((packed)) {
    uint8_t flags;
    uint8_t priority;
    uint8_t flags2;
    uint8_t data_offset; /* in 32-bit words */
} bdc_hdr_t;

typedef struct {
    uint32_t SSID_len;
    uint8_t  SSID[32];
} wlc_ssid_t;

typedef struct {
    uint16_t key_len;
    uint16_t flags;
    uint8_t  key[64];
} wsec_pmk_t;

typedef struct {
    wlc_ssid_t ssid;
    uint8_t    bssid[6];
    int8_t     bss_type;
    int8_t     scan_type;
    int32_t    nprobes;
    int32_t    active_time;
    int32_t    passive_time;
    int32_t    home_time;
    int32_t    channel_num;
    uint16_t   channel_list[1];
} wl_scan_params_t;

typedef struct {
    uint32_t         version;
    uint16_t         action;
    uint16_t         sync_id;
    wl_scan_params_t params;
} wl_escan_params_t;

typedef struct {
    uint32_t version;
    uint32_t length;
    uint8_t  BSSID[6];
    uint16_t beacon_period;
    uint16_t capability;
    uint8_t  SSID_len;
    uint8_t  SSID[32];
    struct {
        uint32_t count;
        uint8_t  rates[16];
    } rateset;
    uint16_t chanspec;
    uint16_t atim_window;
    uint8_t  dtim_period;
    int16_t  RSSI;
    int8_t   phy_noise;
    uint8_t  n_cap;
    uint32_t nbss_cap;
    uint8_t  ctl_ch;
    uint32_t reserved32[1];
    uint8_t  flags;
    uint8_t  reserved[3];
    uint8_t  basic_mcs[16];
    uint16_t ie_offset;
    uint32_t ie_length;
    int16_t  SNR;
} wl_bss_info_t;

typedef struct {
    uint32_t buflen;
    uint32_t version;
    uint16_t sync_id;
    uint16_t bss_count;
} wl_escan_result_hdr_t;

typedef struct __attribute__((packed)) {
    uint8_t  dst[6];
    uint8_t  src[6];
    uint16_t ethertype;
    uint16_t subtype;
    uint16_t bcm_len;
    uint8_t  bcm_ver;
    uint8_t  oui[3];
    uint16_t usr_subtype;
    /* wl_event_msg_t (48 bytes, BIG-ENDIAN) */
    uint16_t version;
    uint16_t flags;
    uint32_t event_type;
    uint32_t status;
    uint32_t reason;
    uint32_t auth_type;
    uint32_t datalen;
    uint8_t  addr[6];
    char     ifname[16];
    uint8_t  ifidx;
    uint8_t  bsscfgidx;
} bcm_event_pkt_t;

static StaticSemaphore_t s_wifi_mutex_buf;
static SemaphoreHandle_t s_wifi_mutex = NULL;

static bcm_wifi_info_t s_info;
static uint8_t  s_tx_seq = 0;
static uint8_t  s_tx_max_seq = 1;
static uint16_t s_ioctl_id = 1;
static uint8_t  s_tx_buf[1600] __attribute__((aligned(4)));
static uint8_t  s_rx_buf[2048] __attribute__((aligned(4)));

static bcm_eth_rx_cb_t s_eth_rx_cb = NULL;
static bcm_link_cb_t   s_link_cb   = NULL;
static void*           s_cb_ctx    = NULL;

/* Active join tracking state (protected by s_wifi_mutex) */
static bool s_join_in_progress = false;
static bool s_join_need_psk    = false;
static bool s_join_ssid_ok     = false;
static bool s_join_failed      = false;
static bool s_link_notified    = false;

static uint16_t be16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t be32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

static void set_stage(const char* s) {
    snprintf(s_info.last_stage, sizeof(s_info.last_stage), "%s", s ? s : "");
}

static void lock_wifi(void) {
    if (s_wifi_mutex && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    }
}

static void unlock_wifi(void) {
    if (s_wifi_mutex && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xSemaphoreGive(s_wifi_mutex);
    }
}

static void notify_link_state_locked(bool up) {
    if (s_link_notified == up) {
        return;
    }
    s_link_notified = up;
    bcm_link_cb_t cb = s_link_cb;
    void* ctx = s_cb_ctx;
    if (cb) {
        unlock_wifi();
        cb(up, ctx);
        lock_wifi();
    }
}

static bool disable_core(uint32_t wrapper_base) {
    uint8_t dummy = 0;
    if (!bcm_sdio_bp_read8(wrapper_base + AI_RESETCTRL_OFFSET, &dummy)) {
        return false;
    }
    if ((dummy & AIRC_RESET) != 0u) {
        return true;
    }
    if (!bcm_sdio_bp_write8(wrapper_base + AI_IOCTRL_OFFSET, SICF_FGC | SICF_CLOCK_EN) ||
        !bcm_sdio_bp_read8(wrapper_base + AI_IOCTRL_OFFSET, &dummy) ||
        !bcm_sdio_bp_write8(wrapper_base + AI_RESETCTRL_OFFSET, AIRC_RESET)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!bcm_sdio_bp_write8(wrapper_base + AI_IOCTRL_OFFSET, 0u) ||
        !bcm_sdio_bp_read8(wrapper_base + AI_IOCTRL_OFFSET, &dummy)) {
        return false;
    }
    return true;
}

static bool reset_core(uint32_t wrapper_base) {
    uint8_t dummy = 0;
    if (!disable_core(wrapper_base)) {
        return false;
    }
    if (!bcm_sdio_bp_write8(wrapper_base + AI_IOCTRL_OFFSET, SICF_FGC | SICF_CLOCK_EN) ||
        !bcm_sdio_bp_read8(wrapper_base + AI_IOCTRL_OFFSET, &dummy) ||
        !bcm_sdio_bp_write8(wrapper_base + AI_RESETCTRL_OFFSET, 0u)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!bcm_sdio_bp_write8(wrapper_base + AI_IOCTRL_OFFSET, SICF_CLOCK_EN) ||
        !bcm_sdio_bp_read8(wrapper_base + AI_IOCTRL_OFFSET, &dummy)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    return true;
}

static void handle_async_event_locked(const uint8_t* frame, size_t len) {
    const sdpcm_hdr_t* sdpcm = (const sdpcm_hdr_t*)frame;
    if (len < sdpcm->hdr_len + sizeof(bdc_hdr_t)) {
        return;
    }
    const bdc_hdr_t* bdc = (const bdc_hdr_t*)(frame + sdpcm->hdr_len);
    const size_t eth_off = (size_t)sdpcm->hdr_len + sizeof(bdc_hdr_t) + ((size_t)bdc->data_offset * 4u);
    if (eth_off + sizeof(bcm_event_pkt_t) > len) {
        return;
    }

    const bcm_event_pkt_t* ev = (const bcm_event_pkt_t*)(frame + eth_off);
    if (be16(ev->ethertype) != 0x886Cu) {
        return;
    }

    const uint32_t ev_type   = be32(ev->event_type);
    const uint32_t ev_status = be32(ev->status);
    const uint16_t ev_flags  = be16(ev->flags);

    /* In SoftAP mode, client join/leave events must not drop the AP's LwIP link */
    if (s_info.ap_mode) {
        return;
    }

    switch (ev_type) {
        case WLC_E_SET_SSID:
            ++s_info.join_events;
            if (ev_status == WLC_E_STATUS_SUCCESS) {
                s_join_ssid_ok = true;
            } else {
                s_join_failed = true;
                s_info.link_up = false;
                s_info.psk_keyed = false;
                notify_link_state_locked(false);
            }
            break;

        case WLC_E_LINK:
            ++s_info.join_events;
            if ((ev_flags & WLC_EVENT_MSG_LINK) != 0u) {
                s_info.link_up = true;
                if (!s_join_need_psk || s_info.psk_keyed) {
                    notify_link_state_locked(true);
                }
            } else {
                s_info.link_up = false;
                s_info.psk_keyed = false;
                notify_link_state_locked(false);
            }
            break;

        case WLC_E_PSK_SUP:
            ++s_info.join_events;
            if (ev_status == WLC_SUP_KEYED) {
                s_info.psk_keyed = true;
                if (s_info.link_up) {
                    notify_link_state_locked(true);
                }
            } else if (ev_status == WLC_SUP_TIMEOUT) {
                s_join_failed = true;
                s_info.psk_keyed = false;
            }
            break;

        case WLC_E_DEAUTH_IND:
        case WLC_E_DISASSOC_IND:
            ++s_info.join_events;
            s_info.link_up = false;
            s_info.psk_keyed = false;
            notify_link_state_locked(false);
            break;

        default:
            break;
    }
}

static void handle_data_frame_locked(const uint8_t* frame, size_t len) {
    const sdpcm_hdr_t* sdpcm = (const sdpcm_hdr_t*)frame;
    if (len < sdpcm->hdr_len + sizeof(bdc_hdr_t)) {
        return;
    }
    const bdc_hdr_t* bdc = (const bdc_hdr_t*)(frame + sdpcm->hdr_len);
    const size_t eth_off = (size_t)sdpcm->hdr_len + sizeof(bdc_hdr_t) + ((size_t)bdc->data_offset * 4u);
    if (eth_off + 14u > len) {
        return;
    }
    const size_t eth_len = len - eth_off;
    ++s_info.eth_rx_frames;

    bcm_eth_rx_cb_t cb = s_eth_rx_cb;
    void* ctx = s_cb_ctx;
    if (cb && eth_len <= 1536u) {
        /* on_bcm_eth_rx copies directly into an LwIP PBUF_POOL and posts to tcpip_input
         * without re-entering bcm_wifi_*, avoiding a 1600-byte bounce buffer & extra memcpy. */
        cb(frame + eth_off, eth_len, ctx);
    }
}

/* Read one SDPCM frame from SDIO F2 into s_rx_buf.
 * Returns >0 (frame len), 0 (empty FIFO), or -1 (bus error). */
static int sdpcm_read_frame_locked(void) {
    uint16_t tag[2] = {0, 0};
    if (!bcm_sdio_f2_read((uint8_t*)tag, 4)) {
        return -1;
    }
    const uint16_t len = tag[0];
    const uint16_t inv = tag[1];
    if ((len | inv) == 0u) {
        return 0;
    }
    if ((uint16_t)(len ^ inv) != 0xFFFFu || len < sizeof(sdpcm_hdr_t) || len > sizeof(s_rx_buf)) {
        bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_FRAME_CONTROL, SFC_RF_TERM);
        return -1;
    }

    memcpy(s_rx_buf, tag, 4);
    const size_t rem = len - 4u;
    if (!bcm_sdio_f2_read(s_rx_buf + 4, rem)) {
        bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_FRAME_CONTROL, SFC_RF_TERM);
        return -1;
    }
    ++s_info.rx_frames;

    const sdpcm_hdr_t* sdpcm = (const sdpcm_hdr_t*)s_rx_buf;
    s_tx_max_seq = sdpcm->credit;
    return (int)len;
}

static bool wait_tx_credit_locked(uint32_t timeout_ms) {
    const uint32_t start = xTaskGetTickCount();
    while ((uint8_t)(s_tx_max_seq - s_tx_seq) == 0u) {
        if ((xTaskGetTickCount() - start) >= pdMS_TO_TICKS(timeout_ms)) {
            /* Allow fallback send so we never deadlock if credit counter wrapped */
            return true;
        }
        const int rlen = sdpcm_read_frame_locked();
        if (rlen > (int)sizeof(sdpcm_hdr_t)) {
            const uint8_t chan = ((const sdpcm_hdr_t*)s_rx_buf)->chan_flags & 0x0Fu;
            if (chan == SDPCM_CHAN_EVENT) {
                handle_async_event_locked(s_rx_buf, (size_t)rlen);
            } else if (chan == SDPCM_CHAN_DATA) {
                handle_data_frame_locked(s_rx_buf, (size_t)rlen);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
    return true;
}

static bool sdpcm_send_ioctl(uint32_t cmd, bool is_set, const void* in_data, size_t in_len,
                             void* out_data, size_t* out_len, uint32_t timeout_ms) {
    const size_t data_len = (out_len && *out_len > in_len) ? *out_len : in_len;
    const size_t total_len = sizeof(sdpcm_hdr_t) + sizeof(cdc_hdr_t) + data_len;
    if (total_len > sizeof(s_tx_buf)) {
        return false;
    }

    wait_tx_credit_locked(100);

    memset(s_tx_buf, 0, total_len);
    const uint16_t req_id = ++s_ioctl_id;

    sdpcm_hdr_t* sdpcm = (sdpcm_hdr_t*)s_tx_buf;
    sdpcm->len        = (uint16_t)total_len;
    sdpcm->inv_len    = (uint16_t)~total_len;
    sdpcm->seq        = s_tx_seq++;
    sdpcm->chan_flags = SDPCM_CHAN_CTRL;
    sdpcm->hdr_len    = sizeof(sdpcm_hdr_t);

    cdc_hdr_t* cdc = (cdc_hdr_t*)(s_tx_buf + sizeof(sdpcm_hdr_t));
    cdc->cmd    = cmd;
    cdc->len    = (uint32_t)data_len;
    cdc->flags  = ((uint32_t)req_id << CDCF_IOC_ID_SHIFT) | (is_set ? CDCF_IOC_SET : 0u);
    cdc->status = 0u;

    if (in_data && in_len > 0) {
        memcpy(s_tx_buf + sizeof(sdpcm_hdr_t) + sizeof(cdc_hdr_t), in_data, in_len);
    }

    if (!bcm_sdio_f2_write(s_tx_buf, total_len)) {
        return false;
    }
    ++s_info.tx_frames;

    const uint32_t start = xTaskGetTickCount();
    while ((xTaskGetTickCount() - start) < pdMS_TO_TICKS(timeout_ms)) {
        p1_iwdg_feed();
        const int rlen = sdpcm_read_frame_locked();
        if (rlen <= 0) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        const sdpcm_hdr_t* rx_sdpcm = (const sdpcm_hdr_t*)s_rx_buf;
        const uint8_t chan = rx_sdpcm->chan_flags & 0x0Fu;
        if (chan == SDPCM_CHAN_EVENT) {
            handle_async_event_locked(s_rx_buf, (size_t)rlen);
            continue;
        }
        if (chan == SDPCM_CHAN_DATA) {
            handle_data_frame_locked(s_rx_buf, (size_t)rlen);
            continue;
        }
        if (chan != SDPCM_CHAN_CTRL) {
            continue;
        }
        if (rx_sdpcm->hdr_len < sizeof(sdpcm_hdr_t) ||
            (size_t)rlen < rx_sdpcm->hdr_len + sizeof(cdc_hdr_t)) {
            continue;
        }
        const cdc_hdr_t* rx_cdc = (const cdc_hdr_t*)(s_rx_buf + rx_sdpcm->hdr_len);
        const uint16_t resp_id = (uint16_t)(rx_cdc->flags >> CDCF_IOC_ID_SHIFT);
        if (resp_id != req_id) {
            continue;
        }
        if ((rx_cdc->flags & CDCF_IOC_ERROR) != 0u) {
            return false;
        }
        const uint8_t* payload = s_rx_buf + rx_sdpcm->hdr_len + sizeof(cdc_hdr_t);
        const size_t avail = (size_t)rlen - (rx_sdpcm->hdr_len + sizeof(cdc_hdr_t));
        if (out_data && out_len) {
            const size_t copy_len = (avail < *out_len) ? avail : *out_len;
            memcpy(out_data, payload, copy_len);
            *out_len = copy_len;
        }
        return true;
    }
    return false;
}

static bool iovar_set(const char* name, const void* val, size_t val_len) {
    uint8_t buf[256];
    const size_t nlen = strlen(name) + 1u;
    if (nlen + val_len > sizeof(buf)) {
        return false;
    }
    memcpy(buf, name, nlen);
    if (val && val_len > 0) {
        memcpy(buf + nlen, val, val_len);
    }
    return sdpcm_send_ioctl(WLC_SET_VAR, true, buf, nlen + val_len, NULL, NULL, 1000);
}

static bool iovar_set_u32(const char* name, uint32_t v) {
    return iovar_set(name, &v, sizeof(v));
}

static bool iovar_get(const char* name, void* out, size_t* out_len) {
    const size_t nlen = strlen(name) + 1u;
    return sdpcm_send_ioctl(WLC_GET_VAR, false, name, nlen, out, out_len, 1000);
}

static void enable_event_bit(uint8_t evmask[16], uint32_t ev) {
    if (ev < 128u) {
        evmask[ev / 8u] |= (uint8_t)(1u << (ev % 8u));
    }
}

static bcm_security_t parse_bss_security(const wl_bss_info_t* bss, size_t max_len) {
    bool has_rsn = false;
    bool has_wpa = false;

    if (bss->ie_offset >= sizeof(wl_bss_info_t) - 4 && bss->ie_offset < max_len) {
        size_t ie_len = bss->ie_length;
        if (bss->ie_offset + ie_len > max_len) {
            ie_len = max_len - bss->ie_offset;
        }
        const uint8_t* ie = ((const uint8_t*)bss) + bss->ie_offset;
        size_t pos = 0;
        while (pos + 2u <= ie_len) {
            const uint8_t id = ie[pos];
            const uint8_t elen = ie[pos + 1u];
            if (pos + 2u + elen > ie_len) {
                break;
            }
            if (id == DOT11_IE_RSN) {
                has_rsn = true;
            } else if (id == DOT11_IE_VENDOR && elen >= 4u &&
                       ie[pos + 2u] == 0x00u && ie[pos + 3u] == 0x50u &&
                       ie[pos + 4u] == 0xF2u && ie[pos + 5u] == 0x01u) {
                has_wpa = true;
            }
            pos += 2u + elen;
        }
    }

    if (has_rsn) return BCM_SEC_WPA2;
    if (has_wpa) return BCM_SEC_WPA;
    if ((bss->capability & DOT11_CAP_PRIVACY) != 0u) return BCM_SEC_WEP;
    return BCM_SEC_OPEN;
}

static void record_scan_bss(const wl_bss_info_t* bss, size_t avail,
                            bcm_scan_result_t* results, size_t max_results, size_t* count) {
    if (avail < sizeof(wl_bss_info_t)) {
        return;
    }
    const size_t slen = (bss->SSID_len <= 32u) ? bss->SSID_len : 32u;

    for (size_t i = 0; i < *count; ++i) {
        if (memcmp(results[i].bssid, bss->BSSID, 6) == 0) {
            if (bss->RSSI > results[i].rssi) {
                results[i].rssi = bss->RSSI;
            }
            if (results[i].ssid[0] == '\0' && slen > 0) {
                memcpy(results[i].ssid, bss->SSID, slen);
                results[i].ssid[slen] = '\0';
            }
            return;
        }
    }

    if (*count >= max_results) {
        return;
    }
    bcm_scan_result_t* dst = &results[*count];
    memset(dst, 0, sizeof(*dst));
    memcpy(dst->ssid, bss->SSID, slen);
    dst->ssid[slen] = '\0';
    memcpy(dst->bssid, bss->BSSID, 6);
    dst->rssi     = bss->RSSI;
    dst->channel  = (uint8_t)(bss->chanspec & 0xFFu);
    dst->security = parse_bss_security(bss, avail);
    (*count)++;
}

void bcm_wifi_set_callbacks(bcm_eth_rx_cb_t eth_cb, bcm_link_cb_t link_cb, void* ctx) {
    if (s_wifi_mutex == NULL) {
        s_wifi_mutex = xSemaphoreCreateMutexStatic(&s_wifi_mutex_buf);
    }
    lock_wifi();
    s_eth_rx_cb = eth_cb;
    s_link_cb   = link_cb;
    s_cb_ctx    = ctx;
    unlock_wifi();
}

bool bcm_wifi_init(void) {
    if (s_wifi_mutex == NULL) {
        s_wifi_mutex = xSemaphoreCreateMutexStatic(&s_wifi_mutex_buf);
    }

    lock_wifi();
    memset(&s_info, 0, sizeof(s_info));
    s_tx_seq = 0;
    s_tx_max_seq = 1;
    s_ioctl_id = 1;
    s_join_in_progress = false;
    s_link_notified = false;

    const char* sdio_stage = NULL;
    if (!bcm_sdio_init(&sdio_stage)) {
        set_stage(sdio_stage ? sdio_stage : "sdio_init");
        unlock_wifi();
        return false;
    }

    uint32_t chip_reg = 0;
    if (!bcm_sdio_bp_read32(CHIPCOMMON_BASE, &chip_reg)) {
        set_stage("read_chip_id");
        unlock_wifi();
        return false;
    }
    s_info.chip_id  = (uint16_t)(chip_reg & 0xFFFFu);
    s_info.chip_rev = (uint8_t)((chip_reg >> 16) & 0x0Fu);
    if (s_info.chip_id != 0xA962u) {
        set_stage("unexpected_chip_id");
        unlock_wifi();
        return false;
    }

    if (!disable_core(ARMCM3_WRAPPER_BASE)) {
        set_stage("disable_armcm3");
        unlock_wifi();
        return false;
    }
    if (!reset_core(SOCSRAM_WRAPPER_BASE)) {
        set_stage("reset_socsram");
        unlock_wifi();
        return false;
    }

    if (!bcm_sdio_bp_write_buf(0x00000000u, g_bcm43362_fw, g_bcm43362_fw_len)) {
        set_stage("upload_fw");
        unlock_wifi();
        return false;
    }
    uint8_t verify[64];
    if (!bcm_sdio_bp_read_buf(0x00000000u, verify, sizeof(verify)) ||
        memcmp(verify, g_bcm43362_fw, sizeof(verify)) != 0) {
        set_stage("verify_fw");
        unlock_wifi();
        return false;
    }

    const uint32_t nvram_addr = CHIP_RAM_SIZE - g_bcm43362_nvram_len;
    if (!bcm_sdio_bp_write_buf(nvram_addr, g_bcm43362_nvram, g_bcm43362_nvram_len)) {
        set_stage("upload_nvram");
        unlock_wifi();
        return false;
    }

    if (!reset_core(ARMCM3_WRAPPER_BASE)) {
        set_stage("boot_armcm3");
        unlock_wifi();
        return false;
    }

    if (!bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_CHIP_CLOCK_CSR, SBSDIO_HT_AVAIL_REQ)) {
        set_stage("ht_clk_req");
        unlock_wifi();
        return false;
    }
    bool ht_ok = false;
    for (int i = 0; i < 200; ++i) {
        p1_iwdg_feed();
        uint8_t csr = 0;
        if (bcm_sdio_cmd52_read(BCM_SDIO_FUNC_1, F1_CHIP_CLOCK_CSR, &csr) &&
            (csr & SBSDIO_HT_AVAIL) != 0u) {
            ht_ok = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!ht_ok) {
        set_stage("ht_clk_timeout");
        unlock_wifi();
        return false;
    }

    if (!bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_IOEN, 0x06u)) {
        set_stage("f2_enable");
        unlock_wifi();
        return false;
    }
    bool f2_ok = false;
    for (int i = 0; i < 400; ++i) {
        p1_iwdg_feed();
        uint8_t rdy = 0;
        if (bcm_sdio_cmd52_read(BCM_SDIO_FUNC_0, CCCR_IORDY, &rdy) && (rdy & 0x04u) != 0u) {
            f2_ok = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!f2_ok) {
        set_stage("f2_ready_timeout");
        unlock_wifi();
        return false;
    }

    bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_F2_WATERMARK, 8u);
    bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_INTEN, 0x07u);
    bcm_sdio_bp_write32(SDIO_INT_HOST_MASK, I_HMB_SW_MASK);
    uint32_t int_sta = 0;
    if (bcm_sdio_bp_read32(SDIO_INT_STATUS, &int_sta) && int_sta != 0u) {
        bcm_sdio_bp_write32(SDIO_INT_STATUS, int_sta);
    }

    size_t mac_len = sizeof(s_info.mac);
    if (!iovar_get("cur_etheraddr", s_info.mac, &mac_len)) {
        set_stage("ioctl_mac");
        unlock_wifi();
        return false;
    }

    size_t ver_len = sizeof(s_info.fw_version) - 1u;
    if (iovar_get("ver", s_info.fw_version, &ver_len)) {
        s_info.fw_version[ver_len] = '\0';
        for (size_t i = 0; s_info.fw_version[i] != '\0'; ++i) {
            if (s_info.fw_version[i] == '\r' || s_info.fw_version[i] == '\n') {
                s_info.fw_version[i] = ' ';
            }
        }
    }

    iovar_set_u32("mpc", 0u);
    iovar_set_u32("roam_off", 1u);
    iovar_set_u32("bus:txglom", 0u);
    uint32_t infra = 1u;
    sdpcm_send_ioctl(WLC_SET_INFRA, true, &infra, sizeof(infra), NULL, NULL, 1000);
    sdpcm_send_ioctl(WLC_UP, true, NULL, 0, NULL, NULL, 1000);

    uint8_t evmask[16];
    memset(evmask, 0, sizeof(evmask));
    enable_event_bit(evmask, WLC_E_SET_SSID);
    enable_event_bit(evmask, WLC_E_DEAUTH_IND);
    enable_event_bit(evmask, WLC_E_DISASSOC_IND);
    enable_event_bit(evmask, WLC_E_LINK);
    enable_event_bit(evmask, WLC_E_PSK_SUP);
    enable_event_bit(evmask, WLC_E_ESCAN_RESULT);
    iovar_set("event_msgs", evmask, sizeof(evmask));

    s_info.initialized = true;
    set_stage("ready");
    unlock_wifi();
    return true;
}

void bcm_wifi_get_info(bcm_wifi_info_t* out) {
    if (!out) return;
    lock_wifi();
    *out = s_info;
    unlock_wifi();
}

int bcm_wifi_poll(void) {
    if (s_wifi_mutex == NULL) {
        return 0;
    }
    lock_wifi();
    if (!s_info.initialized) {
        unlock_wifi();
        return 0;
    }

    int processed = 0;
    for (int i = 0; i < 16; ++i) {
        const int rlen = sdpcm_read_frame_locked();
        if (rlen <= 0) {
            break;
        }
        ++processed;
        if (rlen > (int)sizeof(sdpcm_hdr_t)) {
            const uint8_t chan = ((const sdpcm_hdr_t*)s_rx_buf)->chan_flags & 0x0Fu;
            if (chan == SDPCM_CHAN_DATA) {
                handle_data_frame_locked(s_rx_buf, (size_t)rlen);
            } else if (chan == SDPCM_CHAN_EVENT) {
                handle_async_event_locked(s_rx_buf, (size_t)rlen);
            }
        }
    }
    unlock_wifi();
    return processed;
}

bool bcm_wifi_send_eth(const uint8_t* frame, size_t len) {
    if (!frame || len < 14u || (sizeof(sdpcm_hdr_t) + sizeof(bdc_hdr_t) + len) > sizeof(s_tx_buf)) {
        return false;
    }

    lock_wifi();
    if (!s_info.initialized || (!s_info.link_up && !s_info.ap_mode)) {
        unlock_wifi();
        return false;
    }

    wait_tx_credit_locked(100);

    const size_t total_len = sizeof(sdpcm_hdr_t) + sizeof(bdc_hdr_t) + len;
    sdpcm_hdr_t* sdpcm = (sdpcm_hdr_t*)s_tx_buf;
    memset(sdpcm, 0, sizeof(*sdpcm));
    sdpcm->len        = (uint16_t)total_len;
    sdpcm->inv_len    = (uint16_t)~total_len;
    sdpcm->seq        = s_tx_seq++;
    sdpcm->chan_flags = SDPCM_CHAN_DATA;
    sdpcm->hdr_len    = sizeof(sdpcm_hdr_t);

    bdc_hdr_t* bdc = (bdc_hdr_t*)(s_tx_buf + sizeof(sdpcm_hdr_t));
    bdc->flags       = BDC_HEADER_VER_2;
    bdc->priority    = 0u;
    bdc->flags2      = 0u; /* Interface 0 = STA */
    bdc->data_offset = 0u;

    memcpy(s_tx_buf + sizeof(sdpcm_hdr_t) + sizeof(bdc_hdr_t), frame, len);

    const bool ok = bcm_sdio_f2_write(s_tx_buf, total_len);
    if (ok) {
        ++s_info.tx_frames;
        ++s_info.eth_tx_frames;
    }
    unlock_wifi();
    return ok;
}

bool bcm_wifi_join(const char* ssid, const char* pass, uint32_t timeout_ms) {
    if (!ssid || ssid[0] == '\0') {
        return false;
    }
    const size_t ssid_len = strlen(ssid);
    if (ssid_len > 32u) {
        return false;
    }
    const size_t pass_len = pass ? strlen(pass) : 0u;
    if (pass_len > 64u || (pass_len > 0u && pass_len < 8u)) {
        return false;
    }

    lock_wifi();
    if (!s_info.initialized) {
        unlock_wifi();
        return false;
    }
    if (s_info.ap_mode) {
        sdpcm_send_ioctl(WLC_DOWN, true, NULL, 0, NULL, NULL, 1000);
        uint32_t ap_off = 0u;
        sdpcm_send_ioctl(WLC_SET_AP, true, &ap_off, sizeof(ap_off), NULL, NULL, 1000);
        sdpcm_send_ioctl(WLC_UP, true, NULL, 0, NULL, NULL, 1000);
        s_info.ap_mode = false;
    }

    /* Reset previous association cleanly */
    sdpcm_send_ioctl(WLC_DISASSOC, true, NULL, 0, NULL, NULL, 500);
    s_info.link_up = false;
    s_info.psk_keyed = false;
    s_join_in_progress = true;
    s_join_need_psk = (pass_len > 0u);
    s_join_ssid_ok = false;
    s_join_failed = false;
    notify_link_state_locked(false);

    uint32_t infra = 1u;
    uint32_t auth  = 0u; /* OPEN_AUTH */
    sdpcm_send_ioctl(WLC_SET_INFRA, true, &infra, sizeof(infra), NULL, NULL, 1000);
    sdpcm_send_ioctl(WLC_SET_AUTH, true, &auth, sizeof(auth), NULL, NULL, 1000);

    if (pass_len > 0u) {
        uint32_t wsec     = WSEC_TKIP_AES;
        uint32_t wpa_auth = WPA2_AUTH_PSK;
        iovar_set_u32("sup_wpa", 1u);
        sdpcm_send_ioctl(WLC_SET_WSEC, true, &wsec, sizeof(wsec), NULL, NULL, 1000);
        sdpcm_send_ioctl(WLC_SET_WPA_AUTH, true, &wpa_auth, sizeof(wpa_auth), NULL, NULL, 1000);

        wsec_pmk_t pmk;
        memset(&pmk, 0, sizeof(pmk));
        pmk.key_len = (uint16_t)pass_len;
        pmk.flags   = WSEC_PASSPHRASE_FLAG;
        memcpy(pmk.key, pass, pass_len);
        if (!sdpcm_send_ioctl(WLC_SET_WSEC_PMK, true, &pmk, sizeof(pmk), NULL, NULL, 1000)) {
            set_stage("join_pmk_err");
            s_join_in_progress = false;
            unlock_wifi();
            return false;
        }
    } else {
        uint32_t wsec     = WSEC_NONE;
        uint32_t wpa_auth = WPA_AUTH_DISABLED;
        iovar_set_u32("sup_wpa", 0u);
        sdpcm_send_ioctl(WLC_SET_WSEC, true, &wsec, sizeof(wsec), NULL, NULL, 1000);
        sdpcm_send_ioctl(WLC_SET_WPA_AUTH, true, &wpa_auth, sizeof(wpa_auth), NULL, NULL, 1000);
    }

    wlc_ssid_t wssid;
    memset(&wssid, 0, sizeof(wssid));
    wssid.SSID_len = (uint32_t)ssid_len;
    memcpy(wssid.SSID, ssid, ssid_len);
    if (!sdpcm_send_ioctl(WLC_SET_SSID, true, &wssid, sizeof(wssid), NULL, NULL, 1000)) {
        set_stage("join_ssid_err");
        s_join_in_progress = false;
        unlock_wifi();
        return false;
    }

    set_stage("joining");
    const uint32_t start = xTaskGetTickCount();
    bool joined = false;
    while ((xTaskGetTickCount() - start) < pdMS_TO_TICKS(timeout_ms)) {
        p1_iwdg_feed();
        const int rlen = sdpcm_read_frame_locked();
        if (rlen > (int)sizeof(sdpcm_hdr_t)) {
            const uint8_t chan = ((const sdpcm_hdr_t*)s_rx_buf)->chan_flags & 0x0Fu;
            if (chan == SDPCM_CHAN_EVENT) {
                handle_async_event_locked(s_rx_buf, (size_t)rlen);
            } else if (chan == SDPCM_CHAN_DATA) {
                handle_data_frame_locked(s_rx_buf, (size_t)rlen);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        if (s_info.link_up && (!s_join_need_psk || s_info.psk_keyed)) {
            joined = true;
            break;
        }
        if (s_join_failed) {
            break;
        }
    }

    s_join_in_progress = false;
    if (joined) {
        memcpy(s_info.ssid, ssid, ssid_len);
        s_info.ssid[ssid_len] = '\0';
        set_stage("connected");
        notify_link_state_locked(true);
    } else {
        s_info.ssid[0] = '\0';
        set_stage(s_join_failed ? "join_auth_fail" : "join_timeout");
        notify_link_state_locked(false);
    }

    unlock_wifi();
    return joined;
}

void bcm_wifi_disconnect(void) {
    lock_wifi();
    if (s_info.initialized) {
        sdpcm_send_ioctl(WLC_DISASSOC, true, NULL, 0, NULL, NULL, 500);
        s_info.link_up = false;
        s_info.psk_keyed = false;
        s_info.ssid[0] = '\0';
        set_stage("disconnected");
        notify_link_state_locked(false);
    }
    unlock_wifi();
}

bool bcm_wifi_get_rssi(int32_t* rssi_out) {
    if (!rssi_out) return false;
    lock_wifi();
    if (!s_info.initialized || !s_info.link_up || s_info.ap_mode) {
        unlock_wifi();
        return false;
    }
    int32_t val = 0;
    size_t len = sizeof(val);
    const bool ok = sdpcm_send_ioctl(WLC_GET_RSSI, false, &val, sizeof(val), &val, &len, 500);
    unlock_wifi();
    if (ok) {
        *rssi_out = val;
    }
    return ok;
}

bool bcm_wifi_start_ap(const char* ssid, uint8_t channel) {
    if (!ssid || ssid[0] == '\0') {
        return false;
    }
    const size_t ssid_len = strlen(ssid);
    if (ssid_len > 32u) {
        return false;
    }
    if (channel < 1u || channel > 11u) {
        channel = 6u;
    }

    lock_wifi();
    if (!s_info.initialized) {
        unlock_wifi();
        return false;
    }

    /* Tear down any active STA link cleanly first */
    sdpcm_send_ioctl(WLC_DISASSOC, true, NULL, 0, NULL, NULL, 500);
    s_info.link_up = false;
    s_info.psk_keyed = false;
    s_info.ap_mode = false;
    notify_link_state_locked(false);

    /* BCM43362 primary-interface SoftAP bringup sequence */
    sdpcm_send_ioctl(WLC_DOWN, true, NULL, 0, NULL, NULL, 1000);
    iovar_set_u32("mpc", 0u);

    uint32_t ap_on = 1u;
    if (!sdpcm_send_ioctl(WLC_SET_AP, true, &ap_on, sizeof(ap_on), NULL, NULL, 1000)) {
        set_stage("ap_set_mode_err");
        uint32_t ap_off = 0u;
        sdpcm_send_ioctl(WLC_SET_AP, true, &ap_off, sizeof(ap_off), NULL, NULL, 1000);
        sdpcm_send_ioctl(WLC_UP, true, NULL, 0, NULL, NULL, 1000);
        unlock_wifi();
        return false;
    }

    uint32_t ch = channel;
    sdpcm_send_ioctl(WLC_SET_CHANNEL, true, &ch, sizeof(ch), NULL, NULL, 1000);

    uint32_t auth     = 0u; /* OPEN_AUTH */
    uint32_t wsec     = WSEC_NONE;
    uint32_t wpa_auth = WPA_AUTH_DISABLED;
    sdpcm_send_ioctl(WLC_SET_AUTH, true, &auth, sizeof(auth), NULL, NULL, 1000);
    sdpcm_send_ioctl(WLC_SET_WSEC, true, &wsec, sizeof(wsec), NULL, NULL, 1000);
    sdpcm_send_ioctl(WLC_SET_WPA_AUTH, true, &wpa_auth, sizeof(wpa_auth), NULL, NULL, 1000);
    iovar_set_u32("closednet", 0u);

    if (!sdpcm_send_ioctl(WLC_UP, true, NULL, 0, NULL, NULL, 1000)) {
        set_stage("ap_up_err");
        unlock_wifi();
        return false;
    }

    wlc_ssid_t wssid;
    memset(&wssid, 0, sizeof(wssid));
    wssid.SSID_len = (uint32_t)ssid_len;
    memcpy(wssid.SSID, ssid, ssid_len);
    if (!sdpcm_send_ioctl(WLC_SET_SSID, true, &wssid, sizeof(wssid), NULL, NULL, 1000)) {
        set_stage("ap_ssid_err");
        unlock_wifi();
        return false;
    }

    /* Explicitly enable BSS 0 on APSTA firmware builds */
    struct { uint32_t bsscfg_idx; uint32_t enable; } bss_up = { 0u, 1u };
    iovar_set("bss", &bss_up, sizeof(bss_up));

    memcpy(s_info.ssid, ssid, ssid_len);
    s_info.ssid[ssid_len] = '\0';
    s_info.ap_mode = true;
    s_info.link_up = true;
    set_stage("softap");
    notify_link_state_locked(true);
    unlock_wifi();
    return true;
}

void bcm_wifi_stop_ap(void) {
    lock_wifi();
    if (s_info.initialized && s_info.ap_mode) {
        sdpcm_send_ioctl(WLC_DOWN, true, NULL, 0, NULL, NULL, 1000);
        uint32_t ap_off = 0u;
        uint32_t infra  = 1u;
        sdpcm_send_ioctl(WLC_SET_AP, true, &ap_off, sizeof(ap_off), NULL, NULL, 1000);
        sdpcm_send_ioctl(WLC_SET_INFRA, true, &infra, sizeof(infra), NULL, NULL, 1000);
        sdpcm_send_ioctl(WLC_UP, true, NULL, 0, NULL, NULL, 1000);
        s_info.ap_mode = false;
        s_info.link_up = false;
        s_info.ssid[0] = '\0';
        set_stage("ready");
        notify_link_state_locked(false);
    }
    unlock_wifi();
}

int bcm_wifi_scan(bcm_scan_result_t* results, size_t max_results, uint32_t timeout_ms) {
    if (!results || max_results == 0) {
        return -1;
    }

    lock_wifi();
    if (!s_info.initialized) {
        unlock_wifi();
        return -1;
    }

    wl_escan_params_t ep;
    memset(&ep, 0, sizeof(ep));
    ep.version = 1u;
    ep.action  = 1u;
    ep.sync_id = 0x1234u;
    memset(ep.params.bssid, 0xFF, 6);
    ep.params.bss_type     = 2;
    ep.params.scan_type    = 0;
    ep.params.nprobes      = 2;
    ep.params.active_time  = 40;
    ep.params.passive_time = 110;
    ep.params.home_time    = 45;
    ep.params.channel_num  = 0;

    if (!iovar_set("escan", &ep, sizeof(ep) - sizeof(ep.params.channel_list))) {
        unlock_wifi();
        return -1;
    }

    size_t count = 0;
    const uint32_t start = xTaskGetTickCount();
    while ((xTaskGetTickCount() - start) < pdMS_TO_TICKS(timeout_ms)) {
        p1_iwdg_feed();
        const int rlen = sdpcm_read_frame_locked();
        if (rlen <= 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        const sdpcm_hdr_t* sdpcm = (const sdpcm_hdr_t*)s_rx_buf;
        const uint8_t chan = sdpcm->chan_flags & 0x0Fu;
        if (chan == SDPCM_CHAN_DATA) {
            handle_data_frame_locked(s_rx_buf, (size_t)rlen);
            continue;
        }
        if (chan != SDPCM_CHAN_EVENT) {
            continue;
        }
        if ((size_t)rlen < sdpcm->hdr_len + sizeof(bdc_hdr_t)) {
            continue;
        }
        const bdc_hdr_t* bdc = (const bdc_hdr_t*)(s_rx_buf + sdpcm->hdr_len);
        const size_t eth_off = (size_t)sdpcm->hdr_len + sizeof(bdc_hdr_t) + ((size_t)bdc->data_offset * 4u);
        if (eth_off + sizeof(bcm_event_pkt_t) > (size_t)rlen) {
            continue;
        }

        const bcm_event_pkt_t* ev = (const bcm_event_pkt_t*)(s_rx_buf + eth_off);
        if (be16(ev->ethertype) != 0x886Cu) {
            continue;
        }
        const uint32_t ev_type = be32(ev->event_type);
        if (ev_type != WLC_E_ESCAN_RESULT) {
            handle_async_event_locked(s_rx_buf, (size_t)rlen);
            continue;
        }

        ++s_info.scan_events;
        const uint32_t ev_status = be32(ev->status);
        const size_t data_off = eth_off + sizeof(bcm_event_pkt_t);
        if (ev_status == WLC_E_STATUS_PARTIAL && data_off + sizeof(wl_escan_result_hdr_t) <= (size_t)rlen) {
            const wl_escan_result_hdr_t* hdr = (const wl_escan_result_hdr_t*)(s_rx_buf + data_off);
            size_t bss_off = data_off + sizeof(wl_escan_result_hdr_t);
            for (uint16_t b = 0; b < hdr->bss_count && bss_off + sizeof(wl_bss_info_t) <= (size_t)rlen; ++b) {
                const wl_bss_info_t* bss = (const wl_bss_info_t*)(s_rx_buf + bss_off);
                const size_t avail = (size_t)rlen - bss_off;
                record_scan_bss(bss, avail, results, max_results, &count);
                if (bss->length < sizeof(wl_bss_info_t)) {
                    break;
                }
                bss_off += bss->length;
            }
        } else if (ev_status == WLC_E_STATUS_SUCCESS) {
            break;
        }
    }

    for (size_t i = 0; i < count; ++i) {
        for (size_t j = i + 1; j < count; ++j) {
            if (results[j].rssi > results[i].rssi) {
                bcm_scan_result_t tmp = results[i];
                results[i] = results[j];
                results[j] = tmp;
            }
        }
    }

    unlock_wifi();
    return (int)count;
}

const char* bcm_security_str(bcm_security_t sec) {
    switch (sec) {
        case BCM_SEC_OPEN: return "OPEN";
        case BCM_SEC_WEP:  return "WEP";
        case BCM_SEC_WPA:  return "WPA";
        case BCM_SEC_WPA2: return "WPA2";
        default:           return "?";
    }
}
