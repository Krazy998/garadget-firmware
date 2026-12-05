#include "ota_p1.h"
#include "ota_pubkey.h"
#include "p1_board.h"
#include "sflash_p1.h"
#include "version.h"

#include "mbedtls/bignum.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/sha256.h"

#include <cstdio>
#include <cstring>

namespace {

struct OtaStageState {
    bool                   active         = false;
    garadget_ota_header_t  hdr{};
    uint32_t               written        = 0;
    uint32_t               flushed        = 0;
    uint32_t               nextEraseAddr  = GARADGET_OTA_SPI_BASE;
    bool                   vectorsChecked = false;
    uint8_t                first8[8]{};
    uint8_t                pageBuf[P1_SFLASH_PAGE_SIZE]{};
    size_t                 pageFill       = 0;
    mbedtls_sha256_context sha{};
};

OtaStageState s_ota;

bool ctrl_read_slot(uint32_t offset, garadget_ota_ctrl_t* out) {
    if (!out || !sflash_is_ready()) {
        return false;
    }
    if (!sflash_read(offset, out, sizeof(*out))) {
        return false;
    }
    if (out->magic != GARADGET_OTA_CTRL_MAGIC) {
        return false;
    }
    const uint32_t expected = garadget_ota_crc32(out, sizeof(*out) - sizeof(uint32_t));
    return out->crc32 == expected;
}

bool ctrl_load_with_slot(garadget_ota_ctrl_t* out, uint8_t* activeSlot) {
    if (activeSlot) *activeSlot = 0u;
    if (!out || !sflash_is_ready()) {
        return false;
    }
    if (!ota_boot_supports_ab_ctrl()) {
        return ctrl_read_slot(GARADGET_OTA_CTRL_OFFSET, out);
    }
    garadget_ota_ctrl_t a{}, b{};
    const bool okA = ctrl_read_slot(GARADGET_OTA_CTRL_OFFSET, &a);
    const bool okB = ctrl_read_slot(GARADGET_OTA_CTRL_OFFSET_B, &b);
    if (okA && okB) {
        if (static_cast<int32_t>(b.seq - a.seq) > 0) {
            *out = b;
            if (activeSlot) *activeSlot = 1u;
        } else {
            *out = a;
            if (activeSlot) *activeSlot = 0u;
        }
        return true;
    }
    if (okA) {
        *out = a;
        if (activeSlot) *activeSlot = 0u;
        return true;
    }
    if (okB) {
        *out = b;
        if (activeSlot) *activeSlot = 1u;
        return true;
    }
    return false;
}

bool ctrl_save(garadget_ota_ctrl_t* ctrl) {
    if (!ctrl || !sflash_is_ready()) {
        return false;
    }
    uint32_t dstOff = GARADGET_OTA_CTRL_OFFSET;
    if (ota_boot_supports_ab_ctrl()) {
        garadget_ota_ctrl_t cur{};
        uint8_t activeSlot = 0u;
        const bool hasCur = ctrl_load_with_slot(&cur, &activeSlot);
        const uint32_t nextSeq = hasCur ? (cur.seq + 1u) : 1u;
        ctrl->seq = (nextSeq == 0u) ? 1u : nextSeq;
        const uint8_t nextSlot = hasCur ? static_cast<uint8_t>(activeSlot ^ 1u) : 0u;
        dstOff = (nextSlot == 0u) ? GARADGET_OTA_CTRL_OFFSET : GARADGET_OTA_CTRL_OFFSET_B;
    } else {
        ctrl->seq = 0u;
    }
    ctrl->magic = GARADGET_OTA_CTRL_MAGIC;
    ctrl->crc32 = garadget_ota_crc32(ctrl, sizeof(*ctrl) - sizeof(uint32_t));
    p1_iwdg_feed();
    if (!sflash_erase_sector(dstOff)) {
        return false;
    }
    p1_iwdg_feed();
    return sflash_write(dstOff, ctrl, sizeof(*ctrl));
}

bool meta_save(garadget_ota_meta_t* meta) {
    if (!meta || !sflash_is_ready()) {
        return false;
    }
    meta->magic = GARADGET_OTA_META_MAGIC;
    meta->crc32 = garadget_ota_crc32(meta, sizeof(*meta) - sizeof(uint32_t));
    p1_iwdg_feed();
    if (!sflash_erase_sector(GARADGET_OTA_META_OFFSET)) {
        return false;
    }
    p1_iwdg_feed();
    return sflash_write(GARADGET_OTA_META_OFFSET, meta, sizeof(*meta));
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

bool ota_boot_supports_ab_ctrl(void) {
    /* Read Stage-2 bootloader's p1_module_info_t.module_version at 0x08020184 + 10 */
    const uint16_t bootVer = *reinterpret_cast<const volatile uint16_t*>(GARADGET_BOOT_BASE + 0x18Eu);
    return (bootVer >= GARADGET_BOOT_ABI_AB_CTRL) && (bootVer != 0xFFFFu);
}

bool ota_read_ctrl(garadget_ota_ctrl_t* out) {
    return ctrl_load_with_slot(out, nullptr);
}

bool ota_is_trial_unconfirmed(void) {
    garadget_ota_ctrl_t ctrl{};
    return ota_read_ctrl(&ctrl) && (ctrl.state == OTA_STATE_TRIAL);
}

bool ota_read_meta(garadget_ota_meta_t* out) {
    if (!out || !sflash_is_ready()) {
        return false;
    }
    if (!sflash_read(GARADGET_OTA_META_OFFSET, out, sizeof(*out))) {
        return false;
    }
    if (out->magic != GARADGET_OTA_META_MAGIC) {
        return false;
    }
    const uint32_t expected = garadget_ota_crc32(out, sizeof(*out) - sizeof(uint32_t));
    return out->crc32 == expected;
}

bool ota_verify_header_sig(const garadget_ota_header_v2_t* hdrV2) {
    if (!hdrV2 || !garadget_ota_validate_header(&hdrV2->base)) {
        return false;
    }
    if (hdrV2->base.header_ver != GARADGET_OTA_HDR_VERSION_V2 ||
        (hdrV2->base.flags & GARADGET_OTA_FLAG_SIGNED) == 0u) {
        return false;
    }

    uint8_t msgHash[32];
    if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(&hdrV2->base),
                       sizeof(garadget_ota_header_t) - sizeof(uint32_t),
                       msgHash, 0) != 0) {
        return false;
    }

    mbedtls_ecp_group grp;
    mbedtls_ecp_point Q;
    mbedtls_mpi r, s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&Q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    p1_iwdg_feed();
    int rc = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    if (rc == 0) {
        rc = mbedtls_ecp_point_read_binary(&grp, &Q, kOtaSigningPubKey, sizeof(kOtaSigningPubKey));
    }
    if (rc == 0) {
        rc = mbedtls_mpi_read_binary(&r, hdrV2->sig_rs, 32u);
    }
    if (rc == 0) {
        rc = mbedtls_mpi_read_binary(&s, hdrV2->sig_rs + 32u, 32u);
    }
    if (rc == 0) {
        p1_iwdg_feed();
        rc = mbedtls_ecdsa_verify(&grp, msgHash, sizeof(msgHash), &Q, &r, &s);
    }
    p1_iwdg_feed();

    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&Q);
    mbedtls_ecp_group_free(&grp);
    return rc == 0;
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
    if (!ctrl_save(&ctrl)) {
        return false;
    }

    /* Promote previous version into confirmed rollback backup metadata */
    garadget_ota_meta_t meta{};
    if (ota_read_meta(&meta) && meta.pending_swap != 0u) {
        std::snprintf(meta.backup_ver, sizeof(meta.backup_ver), "%s",
                      meta.active_ver[0] ? meta.active_ver : "prev");
        std::snprintf(meta.active_ver, sizeof(meta.active_ver), "%s", garadget::kFirmwareVersion);
        meta.pending_ver[0] = '\0';
        meta.pending_swap   = 0u;
        meta.has_backup     = 1u;
        meta_save(&meta);
    }
    return true;
}

bool ota_stage_begin(const garadget_ota_header_t* hdr) {
    if (s_ota.active) {
        ota_stage_abort();
    }
    if (!sflash_is_ready() || !garadget_ota_validate_header(hdr)) {
        return false;
    }

    /* Staging overwrites SPI2 0x000000 (shared with the previous rollback backup).
     * Clear has_backup immediately so an aborted/failed transfer can never leave a
     * stale rollback button pointing at partially written SPI2 flash. */
    garadget_ota_meta_t meta{};
    if (ota_read_meta(&meta) && (meta.has_backup != 0u || meta.pending_swap != 0u)) {
        meta.has_backup    = 0u;
        meta.pending_swap  = 0u;
        meta.backup_ver[0] = '\0';
        meta.backup_size   = 0u;
        meta_save(&meta);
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

bool ota_stage_begin_v2(const garadget_ota_header_v2_t* hdrV2, bool requireSigned,
                        char* errOut, size_t errCap) {
    if (!hdrV2 || !garadget_ota_validate_header(&hdrV2->base)) {
        set_err(errOut, errCap, "invalid_ota_header");
        return false;
    }

    const bool isSigned = (hdrV2->base.header_ver == GARADGET_OTA_HDR_VERSION_V2) &&
                          ((hdrV2->base.flags & GARADGET_OTA_FLAG_SIGNED) != 0u);
    if (isSigned) {
        if (!ota_verify_header_sig(hdrV2)) {
            set_err(errOut, errCap, "invalid_signature");
            return false;
        }
    } else if (requireSigned) {
        set_err(errOut, errCap, "signature_required");
        return false;
    }

    if (!ota_stage_begin(&hdrV2->base)) {
        set_err(errOut, errCap, "ota_stage_init_failed");
        return false;
    }
    return true;
}

bool ota_stage_write(const uint8_t* data, size_t len) {
    if (!s_ota.active || !data) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    if (len > (s_ota.hdr.image_size - s_ota.written)) {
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

    /* Record current running version so trial confirm promotes it to rollback backup */
    garadget_ota_meta_t meta{};
    ota_read_meta(&meta);
    std::snprintf(meta.active_ver, sizeof(meta.active_ver), "%s", garadget::kFirmwareVersion);
    char incoming[9] = {};
    std::memcpy(incoming, s_ota.hdr.fw_version, 8);
    std::snprintf(meta.pending_ver, sizeof(meta.pending_ver), "%s", incoming);
    meta.backup_size  = prevSize;
    meta.pending_swap = 1u;
    meta_save(&meta);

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

bool ota_has_valid_backup(char backupVerOut[16]) {
    if (backupVerOut) backupVerOut[0] = '\0';
    if (!sflash_is_ready()) return false;

    garadget_ota_meta_t meta{};
    if (!ota_read_meta(&meta) || meta.has_backup == 0u || meta.backup_ver[0] == '\0') {
        return false;
    }

    /* Confirm SPI2 slot 0x000000 holds a valid Cortex-M3 app vector table */
    uint32_t vec[2] = {0, 0};
    if (!sflash_read(GARADGET_OTA_SPI_BASE, vec, sizeof(vec))) {
        return false;
    }
    if (!garadget_ota_validate_vectors(vec[0], vec[1])) {
        return false;
    }
    if (backupVerOut) {
        std::snprintf(backupVerOut, 16, "%s", meta.backup_ver);
    }
    return true;
}

bool ota_request_rollback(char* errOut, size_t errCap) {
    char backVer[16] = {};
    if (!ota_has_valid_backup(backVer)) {
        set_err(errOut, errCap, "no_valid_backup");
        return false;
    }

    garadget_ota_ctrl_t ctrl{};
    ota_read_ctrl(&ctrl);
    ctrl.magic       = GARADGET_OTA_CTRL_MAGIC;
    ctrl.state       = OTA_STATE_SWAPPING_ROLLBACK;
    ctrl.swap_sector = 0;
    ctrl.swap_phase  = 0;
    ctrl.trial_boots = 0;
    if (!ctrl_save(&ctrl)) {
        set_err(errOut, errCap, "ctrl_write_failed");
        return false;
    }

    /* Swap version labels in metadata so post-rollback UI reflects the restored version */
    garadget_ota_meta_t meta{};
    if (ota_read_meta(&meta)) {
        char cur[16] = {};
        std::snprintf(cur, sizeof(cur), "%s", garadget::kFirmwareVersion);
        std::snprintf(meta.active_ver, sizeof(meta.active_ver), "%s", backVer);
        std::snprintf(meta.backup_ver, sizeof(meta.backup_ver), "%s", cur);
        meta.pending_swap = 0u;
        meta.has_backup   = 1u;
        meta_save(&meta);
    }
    return true;
}

}  // extern "C"
