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

}  // namespace garadget_rtos
