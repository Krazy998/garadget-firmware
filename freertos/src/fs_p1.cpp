#include "fs_p1.h"
#include "sflash_p1.h"

#include "lfs.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include <cstring>

namespace garadget_rtos {

namespace {

constexpr const char* kConfigPath    = "/config.bin";
constexpr const char* kConfigTmpPath = "/config.tmp";
constexpr const char* kWifiPath      = "/wifi.bin";
constexpr const char* kWifiTmpPath   = "/wifi.tmp";
constexpr uint32_t    kWifiMagic     = 0x57494631u; /* "WIF1" */

// Static buffers so LittleFS performs zero dynamic heap allocations
alignas(4) uint8_t g_lfs_read_buf[256];
alignas(4) uint8_t g_lfs_prog_buf[256];
alignas(4) uint8_t g_lfs_lookahead_buf[32];
alignas(4) uint8_t g_lfs_file_buf[256];

lfs_t            g_lfs;
bool             g_mounted = false;
StaticSemaphore_t g_fs_mutex_buf;
SemaphoreHandle_t g_fs_mutex = nullptr;

int bd_read(const struct lfs_config* c, lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size) {
    (void)c;
    const uint32_t addr = P1_SFLASH_LFS_OFFSET + (block * P1_SFLASH_SECTOR_SIZE) + off;
    return sflash_read(addr, buffer, size) ? LFS_ERR_OK : LFS_ERR_IO;
}

int bd_prog(const struct lfs_config* c, lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size) {
    (void)c;
    const uint32_t addr = P1_SFLASH_LFS_OFFSET + (block * P1_SFLASH_SECTOR_SIZE) + off;
    return sflash_write(addr, buffer, size) ? LFS_ERR_OK : LFS_ERR_IO;
}

int bd_erase(const struct lfs_config* c, lfs_block_t block) {
    (void)c;
    const uint32_t addr = P1_SFLASH_LFS_OFFSET + (block * P1_SFLASH_SECTOR_SIZE);
    return sflash_erase_sector(addr) ? LFS_ERR_OK : LFS_ERR_IO;
}

int bd_sync(const struct lfs_config* c) {
    (void)c;
    return LFS_ERR_OK;
}

const struct lfs_config g_lfs_cfg = {
    .context          = nullptr,
    .read             = bd_read,
    .prog             = bd_prog,
    .erase            = bd_erase,
    .sync             = bd_sync,
    .read_size        = 1,
    .prog_size        = 1,
    .block_size       = P1_SFLASH_SECTOR_SIZE,
    .block_count      = P1_SFLASH_LFS_BLOCKS,
    .block_cycles     = 500,
    .cache_size       = sizeof(g_lfs_read_buf),
    .lookahead_size   = sizeof(g_lfs_lookahead_buf),
    .compact_thresh   = 0,
    .read_buffer      = g_lfs_read_buf,
    .prog_buffer      = g_lfs_prog_buf,
    .lookahead_buffer = g_lfs_lookahead_buf,
    .name_max         = 64,
    .file_max         = 0,
    .attr_max         = 0,
    .metadata_max     = 0,
    .inline_max       = 0,
};

struct FsLock {
    FsLock() {
        if (g_fs_mutex && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            xSemaphoreTake(g_fs_mutex, portMAX_DELAY);
        }
    }
    ~FsLock() {
        if (g_fs_mutex && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            xSemaphoreGive(g_fs_mutex);
        }
    }
};

}  // namespace

bool fs_init() {
    if (!sflash_is_ready()) {
        return false;
    }
    if (g_fs_mutex == nullptr) {
        g_fs_mutex = xSemaphoreCreateMutexStatic(&g_fs_mutex_buf);
    }

    FsLock lock;
    int err = lfs_mount(&g_lfs, &g_lfs_cfg);
    if (err != LFS_ERR_OK) {
        // First boot on blank/DeviceOS external flash: format only our 256 KB partition at 0x0C0000
        err = lfs_format(&g_lfs, &g_lfs_cfg);
        if (err == LFS_ERR_OK) {
            err = lfs_mount(&g_lfs, &g_lfs_cfg);
        }
    }
    g_mounted = (err == LFS_ERR_OK);
    return g_mounted;
}

bool fs_is_mounted() {
    return g_mounted;
}

bool fs_stats(uint32_t* usedBlocks, uint32_t* totalBlocks) {
    if (!g_mounted) {
        return false;
    }
    FsLock lock;
    const lfs_ssize_t used = lfs_fs_size(&g_lfs);
    if (used < 0) {
        return false;
    }
    if (usedBlocks)  *usedBlocks  = static_cast<uint32_t>(used);
    if (totalBlocks) *totalBlocks = P1_SFLASH_LFS_BLOCKS;
    return true;
}

bool fs_list_root(FsListCallback cb, void* ctx) {
    if (!g_mounted || !cb) {
        return false;
    }
    FsLock lock;
    lfs_dir_t dir;
    if (lfs_dir_open(&g_lfs, &dir, "/") != LFS_ERR_OK) {
        return false;
    }
    lfs_info info;
    while (lfs_dir_read(&g_lfs, &dir, &info) > 0) {
        if (info.type == LFS_TYPE_REG) {
            cb(info.name, info.size, ctx);
        }
    }
    lfs_dir_close(&g_lfs, &dir);
    return true;
}

bool LittleFsConfigStorage::read(void* dst, size_t len) {
    if (!g_mounted || !dst || len == 0) {
        return false;
    }
    FsLock lock;
    lfs_file_t file;
    struct lfs_file_config fcfg = {};
    fcfg.buffer = g_lfs_file_buf;

    if (lfs_file_opencfg(&g_lfs, &file, kConfigPath, LFS_O_RDONLY, &fcfg) != LFS_ERR_OK) {
        return false;
    }
    const lfs_ssize_t got = lfs_file_read(&g_lfs, &file, dst, static_cast<lfs_size_t>(len));
    lfs_file_close(&g_lfs, &file);
    return (got == static_cast<lfs_ssize_t>(len));
}

bool LittleFsConfigStorage::write(const void* src, size_t len) {
    if (!g_mounted || !src || len == 0) {
        return false;
    }
    FsLock lock;
    lfs_file_t file;
    struct lfs_file_config fcfg = {};
    fcfg.buffer = g_lfs_file_buf;

    if (lfs_file_opencfg(&g_lfs, &file, kConfigTmpPath,
                         LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg) != LFS_ERR_OK) {
        return false;
    }
    const lfs_ssize_t wrote = lfs_file_write(&g_lfs, &file, src, static_cast<lfs_size_t>(len));
    const int closeErr = lfs_file_close(&g_lfs, &file);
    if (wrote != static_cast<lfs_ssize_t>(len) || closeErr != LFS_ERR_OK) {
        lfs_remove(&g_lfs, kConfigTmpPath);
        return false;
    }
    return lfs_rename(&g_lfs, kConfigTmpPath, kConfigPath) == LFS_ERR_OK;
}

bool fs_wifi_load(WifiCredentials* out) {
    if (!g_mounted || !out) {
        return false;
    }
    FsLock lock;
    lfs_file_t file;
    struct lfs_file_config fcfg = {};
    fcfg.buffer = g_lfs_file_buf;

    if (lfs_file_opencfg(&g_lfs, &file, kWifiPath, LFS_O_RDONLY, &fcfg) != LFS_ERR_OK) {
        return false;
    }
    WifiCredentials creds{};
    const lfs_ssize_t got = lfs_file_read(&g_lfs, &file, &creds, sizeof(creds));
    lfs_file_close(&g_lfs, &file);

    if (got != static_cast<lfs_ssize_t>(sizeof(creds)) || creds.magic != kWifiMagic) {
        return false;
    }
    creds.ssid[32] = '\0';
    creds.pass[64] = '\0';
    const uint32_t calc = garadget::ConfigManager::computeCrc32(&creds, sizeof(creds) - sizeof(creds.crc32));
    if (calc != creds.crc32 || creds.ssid[0] == '\0') {
        return false;
    }
    *out = creds;
    return true;
}

bool fs_wifi_save(const char* ssid, const char* pass) {
    if (!g_mounted || !ssid || ssid[0] == '\0') {
        return false;
    }
    const size_t slen = std::strlen(ssid);
    const size_t plen = pass ? std::strlen(pass) : 0u;
    if (slen > 32u || plen > 64u) {
        return false;
    }

    WifiCredentials creds{};
    creds.magic = kWifiMagic;
    std::memcpy(creds.ssid, ssid, slen);
    if (plen > 0u) {
        std::memcpy(creds.pass, pass, plen);
    }
    creds.crc32 = garadget::ConfigManager::computeCrc32(&creds, sizeof(creds) - sizeof(creds.crc32));

    FsLock lock;
    lfs_file_t file;
    struct lfs_file_config fcfg = {};
    fcfg.buffer = g_lfs_file_buf;

    if (lfs_file_opencfg(&g_lfs, &file, kWifiTmpPath,
                         LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg) != LFS_ERR_OK) {
        return false;
    }
    const lfs_ssize_t wrote = lfs_file_write(&g_lfs, &file, &creds, sizeof(creds));
    const int closeErr = lfs_file_close(&g_lfs, &file);
    if (wrote != static_cast<lfs_ssize_t>(sizeof(creds)) || closeErr != LFS_ERR_OK) {
        lfs_remove(&g_lfs, kWifiTmpPath);
        return false;
    }
    return lfs_rename(&g_lfs, kWifiTmpPath, kWifiPath) == LFS_ERR_OK;
}

bool fs_wifi_clear() {
    if (!g_mounted) {
        return false;
    }
    FsLock lock;
    const int err = lfs_remove(&g_lfs, kWifiPath);
    return (err == LFS_ERR_OK || err == LFS_ERR_NOENT);
}

bool fs_file_exists(const char* path) {
    if (!g_mounted || !path || path[0] == '\0') {
        return false;
    }
    FsLock lock;
    lfs_info info;
    return lfs_stat(&g_lfs, path, &info) == LFS_ERR_OK && info.type == LFS_TYPE_REG;
}

bool fs_read_file(const char* path, void* dst, size_t dstCap, size_t* outLen) {
    if (outLen) *outLen = 0;
    if (!g_mounted || !path || !dst || dstCap == 0) {
        return false;
    }
    FsLock lock;
    lfs_file_t file;
    struct lfs_file_config fcfg = {};
    fcfg.buffer = g_lfs_file_buf;

    if (lfs_file_opencfg(&g_lfs, &file, path, LFS_O_RDONLY, &fcfg) != LFS_ERR_OK) {
        return false;
    }
    const lfs_soff_t fsize = lfs_file_size(&g_lfs, &file);
    if (fsize < 0 || static_cast<size_t>(fsize) > dstCap) {
        lfs_file_close(&g_lfs, &file);
        return false;
    }
    const lfs_ssize_t n = (fsize > 0) ? lfs_file_read(&g_lfs, &file, dst, static_cast<lfs_size_t>(fsize)) : 0;
    lfs_file_close(&g_lfs, &file);
    if (n != fsize) {
        return false;
    }
    if (outLen) *outLen = static_cast<size_t>(n);
    return true;
}

bool fs_write_file(const char* path, const void* src, size_t len) {
    if (!g_mounted || !path || path[0] == '\0' || (!src && len > 0)) {
        return false;
    }
    char tmpPath[72];
    const size_t plen = std::strlen(path);
    if (plen + 5 >= sizeof(tmpPath)) {
        return false;
    }
    std::memcpy(tmpPath, path, plen);
    std::memcpy(tmpPath + plen, ".tmp", 5);

    FsLock lock;
    lfs_file_t file;
    struct lfs_file_config fcfg = {};
    fcfg.buffer = g_lfs_file_buf;

    if (lfs_file_opencfg(&g_lfs, &file, tmpPath,
                         LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg) != LFS_ERR_OK) {
        return false;
    }
    const lfs_ssize_t wrote = (len > 0) ? lfs_file_write(&g_lfs, &file, src, static_cast<lfs_size_t>(len)) : 0;
    const int closeErr = lfs_file_close(&g_lfs, &file);
    if (wrote != static_cast<lfs_ssize_t>(len) || closeErr != LFS_ERR_OK) {
        lfs_remove(&g_lfs, tmpPath);
        return false;
    }
    return lfs_rename(&g_lfs, tmpPath, path) == LFS_ERR_OK;
}

bool fs_remove_file(const char* path) {
    if (!g_mounted || !path || path[0] == '\0') {
        return false;
    }
    FsLock lock;
    const int err = lfs_remove(&g_lfs, path);
    return (err == LFS_ERR_OK || err == LFS_ERR_NOENT);
}

}  // namespace garadget_rtos
