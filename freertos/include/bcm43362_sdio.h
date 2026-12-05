#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* BCM43362 SDIO Function numbers */
#define BCM_SDIO_FUNC_0  0u  /* CCCR / Bus control */
#define BCM_SDIO_FUNC_1  1u  /* Backplane (regs + chip RAM) */
#define BCM_SDIO_FUNC_2  2u  /* WLAN SDPCM control & data FIFO */

#define BCM_SDIO_BLOCK_SIZE 64u

/* Bring up LSE 32.768 kHz MCO1 (PA8), release WL_REG_ON (PB8), enumerate SDIO,
 * switch to 4-bit 12 MHz with hardware flow control, and enable F1 + ALP clock. */
bool bcm_sdio_init(const char** err_stage);
void bcm_sdio_power_off(void);

/* CMD52: single-byte direct register R/W */
bool bcm_sdio_cmd52_read(uint8_t func, uint32_t addr, uint8_t* out);
bool bcm_sdio_cmd52_write(uint8_t func, uint32_t addr, uint8_t val);

/* F1 Backplane windowing + 8/32-bit register access + bulk RAM transfer */
bool bcm_sdio_bp_read8(uint32_t addr, uint8_t* out);
bool bcm_sdio_bp_write8(uint32_t addr, uint8_t val);
bool bcm_sdio_bp_read32(uint32_t addr, uint32_t* out);
bool bcm_sdio_bp_write32(uint32_t addr, uint32_t val);
bool bcm_sdio_bp_write_buf(uint32_t bp_addr, const uint8_t* src, size_t len);
bool bcm_sdio_bp_read_buf(uint32_t bp_addr, uint8_t* dst, size_t len);

/* F2 WLAN FIFO frame R/W (automatically rounds to 64-byte CMD53 blocks when > 64 B) */
bool bcm_sdio_f2_write(const uint8_t* frame, size_t len);
bool bcm_sdio_f2_read(uint8_t* dst, size_t len);

/* Check whether BCM43362 F2 data/control IRQ is pending (via OOB PB9 or F0 INTPEND) */
bool bcm_sdio_oob_irq_active(void);

/* Diagnostic flags from the last failed SDIO transfer */
uint32_t bcm_sdio_last_sta(void);
uint32_t bcm_sdio_last_r5(void);

#ifdef __cplusplus
}
#endif
