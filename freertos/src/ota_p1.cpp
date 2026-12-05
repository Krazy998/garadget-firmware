#include "ota_p1.h"
#include "p1_board.h"
#include "sflash_p1.h"

#include "mbedtls/sha256.h"

#include <cstdio>
#include <cstring>

namespace {

struct OtaStageState {
    bool                   active        = false;
    garadget_ota_header_t  hdr{};
    uint32_t               written       = 0;
    uint32_t               flushed       = 0;
    uint32_t               nextEraseAddr = GARADGET_OTA_SPI_BASE;
    bool                   vectorsChecked = false;
    uint8_t                first8[8]{};
    uint8_t                pageBuf[P1_SFLASH_PAGE_SIZE]{};
    size_t                 pageFill      = 0;
    mbedtls_sha256_context sha{};
};

OtaStageState s_ota;

bool ctrl_save(garadget_ota_ctrl_t* ctrl) {
    if (!ctrl || !sflash_is_ready()) {
        return false;
    }
    ctrl->magic = GARADGET_OTA_CTRL_MAGIC;
    ctrl->crc32 = garadget_ota_crc32(ctrl, sizeof(*ctrl) - sizeof(uint32_t));
    p1_iwdg_feed();
    if (!sflash_erase_sector(GARADGET_OTA_CTRL_OFFSET)) {
        return false;
    }
    p1_iwdg_feed();
    return sflash_write(GARADGET_OTA_CTRL_OFFSET, ctrl, sizeof(*ctrl));
}

bool flush_page(void) {
    if (s_ota.pageFill == 0u) {
        return true;
    }
    const uint32_t dstAddr = GARADGET_OTA_SPI_BASE + s_ota.flushed;
    const uint32_t endAddr = dstAddr + static_cast<uint32_t>(s_ota.pageFill);
    if (endAddr > GARADGET_OTA_SPI_BASE + GARADGET_APP_MAX_SIZE) {
        return false;
    }

    while (s_ota.nextEraseAddr < endAddr) {
        p1_iwdg_feed();
        if (!sflash_erase_sector(s_ota.nextEraseAddr)) {
            return false;
        }
        s_ota.nextEraseAddr += P1_SFLASH_SECTOR_SIZE;
    }

    p1_iwdg_feed();
    if (!sflash_write(dstAddr, s_ota.pageBuf, s_ota.pageFill)) {
        return false;
    }
    s_ota.flushed += static_cast<uint32_t>(s_ota.pageFill);
    s_ota.pageFill = 0u;
    return true;
}

bool verify_spi_readback(uint32_t size, const uint8_t expected[32]) {
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    if (mbedtls_sha256_starts(&sha, 0) != 0) {
        mbedtls_sha256_free(&sha);
        return false;
    }

    uint32_t off = 0;
    bool ok = true;
    while (off < size) {
        p1_iwdg_feed();
        const uint32_t chunk = ((size - off) > sizeof(s_ota.pageBuf)) ? sizeof(s_ota.pageBuf) : (size - off);
        if (!sflash_read(GARADGET_OTA_SPI_BASE + off, s_ota.pageBuf, chunk) ||
            mbedtls_sha256_update(&sha, s_ota.pageBuf, chunk) != 0) {
            ok = false;
            break;
        }
        off += chunk;
    }

    uint8_t digest[32];
    if (ok && mbedtls_sha256_finish(&sha, digest) != 0) {
        ok = false;
    }
    mbedtls_sha256_free(&sha);
    return ok && (std::memcmp(digest, expected, 32) == 0);
}

void set_err(char* errOut, size_t errCap, const char* msg) {
    if (errOut && errCap > 0) {
        std::snprintf(errOut, errCap, "%s", msg ? msg : "ota_error");
    }
}

}  // namespace

extern "C" {

const char* ota_state_str(uint8_t state) {
    switch (state) {
        case OTA_STATE_IDLE:              return "idle";
        case OTA_STATE_PENDING:           return "pending_swap";
        case OTA_STATE_SWAPPING_APPLY:    return "swapping_apply";
        case OTA_STATE_TRIAL:             return "trial_unconfirmed";
        case OTA_STATE_SWAPPING_ROLLBACK: return "swapping_rollback";
        case OTA_STATE_ROLLED_BACK:       return "rolled_back";
        case OTA_STATE_FAILED:            return "failed";
        default:                          return "unknown";
    }
}

bool ota_read_ctrl(garadget_ota_ctrl_t* out) {
    if (!out || !sflash_is_ready()) {
        return false;
    }
    if (!sflash_read(GARADGET_OTA_CTRL_OFFSET, out, sizeof(*out))) {
        return false;
    }
    if (out->magic != GARADGET_OTA_CTRL_MAGIC) {
        return false;
    }
    const uint32_t expected = garadget_ota_crc32(out, sizeof(*out) - sizeof(uint32_t));
    return out->crc32 == expected;
}

bool ota_confirm_boot_if_trial(void) {
    garadget_ota_ctrl_t ctrl{};
    if (!ota_read_ctrl(&ctrl)) {
        return false;
    }
    if (ctrl.state != OTA_STATE_TRIAL) {
        return false;
    }
    ctrl.state       = OTA_STATE_IDLE;
    ctrl.trial_boots = 0;
    ctrl.swap_sector = 0;
    ctrl.swap_phase  = 0;
    return ctrl_save(&ctrl);
}

bool ota_stage_begin(const garadget_ota_header_t* hdr) {
    if (s_ota.active) {
        ota_stage_abort();
    }
    if (!sflash_is_ready() || !garadget_ota_validate_header(hdr)) {
        return false;
    }

    s_ota.hdr            = *hdr;
    s_ota.written        = 0;
    s_ota.flushed        = 0;
    s_ota.nextEraseAddr  = GARADGET_OTA_SPI_BASE;
    s_ota.vectorsChecked = false;
    s_ota.pageFill       = 0;
    std::memset(s_ota.first8, 0, sizeof(s_ota.first8));

    mbedtls_sha256_init(&s_ota.sha);
    if (mbedtls_sha256_starts(&s_ota.sha, 0) != 0) {
        mbedtls_sha256_free(&s_ota.sha);
        return false;
    }
    s_ota.active = true;
    return true;
}

bool ota_stage_write(const uint8_t* data, size_t len) {
    if (!s_ota.active || !data) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    if (s_ota.written + len > s_ota.hdr.image_size) {
        ota_stage_abort();
        return false;
    }

    /* Capture and validate the Cortex-M3 vector table on the very first 8 bytes */
    if (!s_ota.vectorsChecked) {
        for (size_t i = 0; i < len && (s_ota.written + i) < 8u; ++i) {
            s_ota.first8[s_ota.written + i] = data[i];
        }
        if (s_ota.written + len >= 8u) {
            uint32_t sp = 0, rv = 0;
            std::memcpy(&sp, s_ota.first8 + 0, 4);
            std::memcpy(&rv, s_ota.first8 + 4, 4);
            if (!garadget_ota_validate_vectors(sp, rv)) {
                ota_stage_abort();
                return false;
            }
            s_ota.vectorsChecked = true;
        }
    }

    if (mbedtls_sha256_update(&s_ota.sha, data, len) != 0) {
        ota_stage_abort();
        return false;
    }

    size_t off = 0;
    while (off < len) {
        const size_t space = sizeof(s_ota.pageBuf) - s_ota.pageFill;
        const size_t take  = ((len - off) < space) ? (len - off) : space;
        std::memcpy(s_ota.pageBuf + s_ota.pageFill, data + off, take);
        s_ota.pageFill += take;
        off += take;

        if (s_ota.pageFill == sizeof(s_ota.pageBuf)) {
            if (!flush_page()) {
                ota_stage_abort();
                return false;
            }
        }
    }

    s_ota.written += static_cast<uint32_t>(len);
    return true;
}

bool ota_stage_finish(char* errOut, size_t errCap) {
    if (!s_ota.active) {
        set_err(errOut, errCap, "ota_not_active");
        return false;
    }
    if (s_ota.written != s_ota.hdr.image_size) {
        set_err(errOut, errCap, "size_mismatch");
        ota_stage_abort();
        return false;
    }
    if (!s_ota.vectorsChecked) {
        set_err(errOut, errCap, "invalid_vectors");
        ota_stage_abort();
        return false;
    }
    if (!flush_page()) {
        set_err(errOut, errCap, "spi_write_failed");
        ota_stage_abort();
        return false;
    }

    uint8_t digest[32];
    const int rc = mbedtls_sha256_finish(&s_ota.sha, digest);
    mbedtls_sha256_free(&s_ota.sha);
    s_ota.active = false;

    if (rc != 0 || std::memcmp(digest, s_ota.hdr.sha256, 32) != 0) {
        set_err(errOut, errCap, "sha256_mismatch");
        return false;
    }

    /* Full SPI2 NOR read-back verification before arming Stage-2 swap bootloader */
    if (!verify_spi_readback(s_ota.hdr.image_size, s_ota.hdr.sha256)) {
        set_err(errOut, errCap, "spi_verify_failed");
        return false;
    }

    garadget_ota_ctrl_t ctrl{};
    garadget_ota_ctrl_t prev{};
    const uint32_t prevSize = ota_read_ctrl(&prev) ? prev.image_size : 0u;

    ctrl.magic       = GARADGET_OTA_CTRL_MAGIC;
    ctrl.state       = OTA_STATE_PENDING;
    ctrl.swap_sector = 0;
    ctrl.swap_phase  = 0;
    ctrl.trial_boots = 0;
    ctrl.image_size  = s_ota.hdr.image_size;
    ctrl.backup_size = prevSize;
    std::memcpy(ctrl.sha256, s_ota.hdr.sha256, 32);
    std::memcpy(ctrl.fw_version, s_ota.hdr.fw_version, sizeof(ctrl.fw_version));

    if (!ctrl_save(&ctrl)) {
        set_err(errOut, errCap, "ctrl_write_failed");
        return false;
    }
    return true;
}

void ota_stage_abort(void) {
    if (s_ota.active) {
        mbedtls_sha256_free(&s_ota.sha);
        s_ota.active = false;
    }
    s_ota.written  = 0;
    s_ota.flushed  = 0;
    s_ota.pageFill = 0;
}

}  // extern "C"
