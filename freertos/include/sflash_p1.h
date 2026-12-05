#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Particle P1 external 1 MB SPI NOR flash (MX25L8006E on SPI2: PB12-PB15) */
#define P1_SFLASH_TOTAL_BYTES   (1024u * 1024u)
#define P1_SFLASH_SECTOR_SIZE   4096u
#define P1_SFLASH_PAGE_SIZE     256u
#define P1_SFLASH_SECTOR_COUNT  (P1_SFLASH_TOTAL_BYTES / P1_SFLASH_SECTOR_SIZE)

/* Flash Partitioning:
 *   0x000000 - 0x0BFFFF (768 KB, 192 sectors): Reserved for MCUboot OTA staging slot
 *   0x0C0000 - 0x0FFFFF (256 KB,  64 sectors): LittleFS persistent storage */
#define P1_SFLASH_OTA_OFFSET    0x000000u
#define P1_SFLASH_OTA_SIZE      (768u * 1024u)
#define P1_SFLASH_LFS_OFFSET    0x0C0000u
#define P1_SFLASH_LFS_SIZE      (256u * 1024u)
#define P1_SFLASH_LFS_BLOCKS    (P1_SFLASH_LFS_SIZE / P1_SFLASH_SECTOR_SIZE)

bool sflash_init(void);
bool sflash_is_ready(void);
uint32_t sflash_jedec_id(void);
bool sflash_read(uint32_t addr, void* dst, size_t len);
bool sflash_write(uint32_t addr, const void* src, size_t len);
bool sflash_erase_sector(uint32_t addr);

#ifdef __cplusplus
}
#endif
