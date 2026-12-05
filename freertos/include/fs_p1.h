#pragma once

#include <cstddef>
#include <cstdint>

#include "core/config.h"

namespace garadget_rtos {

bool fs_init();
bool fs_is_mounted();
bool fs_stats(uint32_t* usedBlocks, uint32_t* totalBlocks);

using FsListCallback = void (*)(const char* name, uint32_t size, void* ctx);
bool fs_list_root(FsListCallback cb, void* ctx);

// Power-loss-safe atomic LittleFS backend for garadget::ConfigManager.
class LittleFsConfigStorage : public garadget::ConfigStorage {
public:
    bool read(void* dst, size_t len) override;
    bool write(const void* src, size_t len) override;
};

struct WifiCredentials {
    uint32_t magic;
    char     ssid[33];
    char     pass[65];
    uint16_t reserved;
    uint32_t crc32;
};

bool fs_wifi_load(WifiCredentials* out);
bool fs_wifi_save(const char* ssid, const char* pass);
bool fs_wifi_clear();

/* Generic atomic file helpers for LittleFS (used by TLS cert/key storage) */
bool fs_file_exists(const char* path);
bool fs_read_file(const char* path, void* dst, size_t dstCap, size_t* outLen);
bool fs_write_file(const char* path, const void* src, size_t len);
bool fs_remove_file(const char* path);

}  // namespace garadget_rtos
