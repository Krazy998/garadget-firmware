#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Garadget P1 — Stage-2 Swap OTA Layout & Protocol
 *
 * Internal 1 MB Flash (STM32F205RGY6):
 *   0x08000000 - 0x08003FFF ( 16 KB, Sector 0)     : Particle USB DFU Bootloader (UNTOUCHED)
 *   0x08004000 - 0x0800BFFF ( 32 KB, Sectors 1-2)  : Particle DCT1/DCT2          (UNTOUCHED)
 *   0x0800C000 - 0x0801FFFF ( 80 KB, Sectors 3-4)  : Legacy EEPROM               (UNTOUCHED)
 *   0x08020000 - 0x0803FFFF (128 KB, Sector 5)     : Stage-2 OTA Swap Bootloader (garadget-boot)
 *   0x08040000 - 0x080DFFFF (640 KB, Sectors 6-10) : Active FreeRTOS App         (garadget-app)
 *   0x080E0000 - 0x080FFFFF (128 KB, Sector 11)    : 128 KB Swap Scratch Sector
 *
 * External 1 MB SPI2 NOR Flash (MX25L8006E):
 *   0x000000   - 0x09FFFF   (640 KB)               : OTA Staging / Automatic Rollback Backup Slot
 *   0x0BD000   - 0x0BDFFF   (  4 KB)               : A/B OTA Control Block Slot B (boot v2+)
 *   0x0BE000   - 0x0BEFFF   (  4 KB)               : UI Rollback Version Metadata
 *   0x0BF000   - 0x0BFFFF   (  4 KB)               : A/B OTA Control Block Slot A
 *   0x0C0000   - 0x0FFFFF   (256 KB)               : LittleFS (UNTOUCHED across OTA)
 * ============================================================================ */

#define GARADGET_BOOT_BASE           0x08020000UL
#define GARADGET_APP_BASE            0x08040000UL
#define GARADGET_APP_SECTORS         5u
#define GARADGET_APP_SECTOR_SIZE     (128u * 1024u)
#define GARADGET_APP_MAX_SIZE        (GARADGET_APP_SECTORS * GARADGET_APP_SECTOR_SIZE) /* 640 KB */
#define GARADGET_APP_FIRST_SECTOR    6u
#define GARADGET_SCRATCH_BASE        0x080E0000UL
#define GARADGET_SCRATCH_SECTOR      11u

#define GARADGET_OTA_SPI_BASE        0x000000UL
#define GARADGET_OTA_CTRL_OFFSET_B   0x0BD000UL /* 4 KB Stage-2 A/B swap control block Slot B (boot v2+) */
#define GARADGET_OTA_META_OFFSET     0x0BE000UL /* 4 KB UI rollback metadata (versioned backup) */
#define GARADGET_OTA_CTRL_OFFSET     0x0BF000UL /* 4 KB Stage-2 A/B swap control block Slot A */
#define GARADGET_BOOT_ABI_AB_CTRL    1002u      /* module_version in 0x0802018E supporting A/B ctrl */

#define GARADGET_OTA_HDR_MAGIC       0x4F474447u /* "GDGO" */
#define GARADGET_OTA_HDR_VERSION     1u          /* Legacy 64 B unsigned header */
#define GARADGET_OTA_HDR_VERSION_V2  2u          /* 128 B header with 64 B ECDSA P-256 sig (r||s) */
#define GARADGET_OTA_FLAG_SIGNED     0x00000001u /* sig_rs holds ECDSA P-256 signature over bytes [0..60) */
#define GARADGET_OTA_CTRL_MAGIC      0x4341544Fu /* "OTAC" */
#define GARADGET_OTA_META_MAGIC      0x4D41544Fu /* "OTAM" */
#define GARADGET_OTA_MAX_TRIAL_BOOTS 2u

typedef enum {
    OTA_STATE_IDLE              = 0,
    OTA_STATE_PENDING           = 1, /* Validated image staged in SPI2 0x000000, ready to swap in */
    OTA_STATE_SWAPPING_APPLY    = 2, /* Mid-swap (new SPI2 -> internal, old internal -> SPI2) */
    OTA_STATE_TRIAL             = 3, /* New app booted; awaiting ota_confirm_boot() */
    OTA_STATE_SWAPPING_ROLLBACK = 4, /* Mid-rollback (old SPI2 -> internal) */
    OTA_STATE_ROLLED_BACK       = 5, /* Rolled back automatically after unconfirmed trial boots */
    OTA_STATE_FAILED            = 6, /* Staged image failed SHA-256 verification before swap */
} garadget_ota_state_t;

/* 64-byte header prepended to garadget-ota.bin (validated by /api/ota before flashing SPI2) */
typedef struct __attribute__((packed)) {
    uint32_t magic;          /* GARADGET_OTA_HDR_MAGIC */
    uint16_t header_ver;     /* GARADGET_OTA_HDR_VERSION */
    uint16_t header_size;    /* 64 */
    uint32_t image_size;     /* Raw app binary length in bytes (256 .. 655360) */
    uint32_t load_addr;      /* Must equal GARADGET_APP_BASE (0x08040000) */
    uint32_t flags;          /* Reserved (0) */
    uint8_t  sha256[32];     /* SHA-256 of raw app payload bytes [0 .. image_size) */
    char     fw_version[8];  /* NUL-padded ASCII version string, e.g. "4.0.0" */
    uint32_t header_crc32;   /* IEEE 802.3 CRC32 over bytes [0 .. 60) */
} garadget_ota_header_t;

/* 128-byte signed header v2 (garadget_ota_header_t + 64-byte ECDSA P-256 r||s signature) */
typedef struct __attribute__((packed)) {
    garadget_ota_header_t base;       /* 64 bytes (header_ver=2, header_size=128) */
    uint8_t               sig_rs[64]; /* Raw big-endian ECDSA P-256 signature (r[32] || s[32]) over SHA-256(base[0..60)) */
} garadget_ota_header_v2_t;

/* 64-byte rollback metadata stored in SPI2 at GARADGET_OTA_META_OFFSET (0x0BE000).
 * Kept separate from 0x0BF000 so existing Stage-2 bootloaders need zero USB DFU re-flash. */
typedef struct __attribute__((packed)) {
    uint32_t magic;            /* GARADGET_OTA_META_MAGIC */
    uint8_t  has_backup;       /* 1 if SPI2 0x000000 holds a verified previous firmware */
    uint8_t  pending_swap;     /* 1 between ota_stage_finish and trial boot confirmation */
    uint8_t  reserved[2];
    char     active_ver[16];   /* Currently running version string */
    char     backup_ver[16];   /* Previous version preserved in SPI2 for 1-click rollback */
    char     pending_ver[16];  /* Incoming version staged before swap */
    uint32_t backup_size;      /* Size of previous image in SPI2 */
    uint32_t crc32;            /* IEEE 802.3 CRC32 over bytes [0 .. 60) */
} garadget_ota_meta_t;

/* 64-byte control block stored in SPI2 NOR flash at GARADGET_OTA_CTRL_OFFSET (0x0BF000) */
typedef struct __attribute__((packed)) {
    uint32_t magic;          /* GARADGET_OTA_CTRL_MAGIC */
    uint8_t  state;          /* garadget_ota_state_t */
    uint8_t  swap_sector;    /* 0..5 current 128 KB sector index during swap */
    uint8_t  swap_phase;     /* 0=internal->scratch, 1=spi->internal, 2=scratch->spi */
    uint8_t  trial_boots;    /* Number of trial boot attempts on new image */
    uint32_t image_size;     /* Active/pending image size in bytes */
    uint32_t backup_size;    /* Previous image size (preserved for rollback) */
    uint8_t  sha256[32];     /* Expected SHA-256 of staged/trial image */
    char     fw_version[8];  /* Staged firmware version */
    uint32_t seq;            /* Monotonic sequence number for atomic A/B control sectors (0 in boot v1) */
    uint32_t crc32;          /* IEEE 802.3 CRC32 over bytes [0 .. 60) */
} garadget_ota_ctrl_t;

static inline uint32_t garadget_ota_crc32(const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static inline bool garadget_ota_validate_vectors(uint32_t initial_sp, uint32_t reset_vec) {
    /* STM32F205 128 KB SRAM: 0x20000000 .. 0x20020000 (4-byte aligned) */
    if (initial_sp < 0x20001000UL || initial_sp > 0x20020000UL || (initial_sp & 3u) != 0u) {
        return false;
    }
    /* Thumb reset vector must point inside Sectors 6..10 (0x08040000 .. 0x080DFFFF) */
    if ((reset_vec & 1u) == 0u) {
        return false;
    }
    const uint32_t addr = reset_vec & ~1UL;
    return (addr >= GARADGET_APP_BASE && addr < (GARADGET_APP_BASE + GARADGET_APP_MAX_SIZE));
}

static inline bool garadget_ota_validate_header(const garadget_ota_header_t* hdr) {
    if (!hdr) return false;
    if (hdr->magic != GARADGET_OTA_HDR_MAGIC) return false;
    const bool validV1 = (hdr->header_ver == GARADGET_OTA_HDR_VERSION &&
                          hdr->header_size == sizeof(garadget_ota_header_t));
    const bool validV2 = (hdr->header_ver == GARADGET_OTA_HDR_VERSION_V2 &&
                          hdr->header_size == sizeof(garadget_ota_header_v2_t));
    if (!validV1 && !validV2) return false;
    if (hdr->load_addr != GARADGET_APP_BASE) return false;
    if (hdr->image_size < 256u || hdr->image_size > GARADGET_APP_MAX_SIZE) return false;
    const uint32_t expected = garadget_ota_crc32(hdr, sizeof(garadget_ota_header_t) - sizeof(uint32_t));
    return hdr->header_crc32 == expected;
}

/* App-side OTA API (implemented in freertos/src/ota_p1.cpp) */
bool ota_confirm_boot_if_trial(void);
bool ota_is_trial_unconfirmed(void);
bool ota_boot_supports_ab_ctrl(void);
bool ota_read_ctrl(garadget_ota_ctrl_t* out);
bool ota_read_meta(garadget_ota_meta_t* out);
bool ota_verify_header_sig(const garadget_ota_header_v2_t* hdrV2);
bool ota_stage_begin(const garadget_ota_header_t* hdr);
bool ota_stage_begin_v2(const garadget_ota_header_v2_t* hdrV2, bool requireSigned,
                        char* errOut, size_t errCap);
bool ota_stage_write(const uint8_t* data, size_t len);
bool ota_stage_finish(char* errOut, size_t errCap);
void ota_stage_abort(void);
bool ota_request_rollback(char* errOut, size_t errCap);
bool ota_has_valid_backup(char backupVerOut[16]);
const char* ota_state_str(uint8_t state);

#ifdef __cplusplus
}
#endif
