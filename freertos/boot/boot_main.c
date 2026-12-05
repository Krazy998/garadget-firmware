/**
 * Garadget P1 — Bare-Metal Stage-2 OTA Swap Bootloader (0x08020000, Sector 5)
 *
 * Sits directly behind Particle's untouched 16 KB USB DFU bootloader (0x08000000).
 * Responsibilities:
 *   1. Immediately force Relay (PB4) and Laser (PB5) LOW on every reset.
 *   2. Read SPI2 OTA control block (0x0BF000).
 *   3. Verify SHA-256 of staged image in SPI2 (0x000000), execute power-loss-safe
 *      5-sector swap using Sector 11 (0x080E0000) as scratch so the previous working
 *      firmware is preserved in SPI2 for automatic rollback.
 *   4. Track trial boots (up to 2 attempts); automatically roll back if the new
 *      firmware fails to call ota_confirm_boot_if_trial().
 *   5. Validate 0x08040000 Cortex-M3 vector table and chain-boot garadget-app.
 *   6. Auto-drop to Particle Yellow DFU if no valid app exists (100% brick-proof).
 */

#include "ota_p1.h"
#include "p1_board.h"
#include "sflash_p1.h"

#include "stm32f2xx_hal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ============================================================================
 * Minimal standalone SHA-256 (FIPS 180-4, zero heap, ~1.2 KB Flash)
 * ============================================================================ */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  data[64];
    size_t   datalen;
} boot_sha256_t;

static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(boot_sha256_t* ctx, const uint8_t blk[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)blk[i * 4] << 24) |
               ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) |
               (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];

    for (int i = 0; i < 64; ++i) {
        const uint32_t S1  = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch  = (e & f) ^ ((~e) & g);
        const uint32_t t1  = h + S1 + ch + kSha256K[i] + w[i];
        const uint32_t S0  = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2  = S0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(boot_sha256_t* ctx) {
    ctx->datalen  = 0;
    ctx->bitlen   = 0;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(boot_sha256_t* ctx, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64u) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512ULL;
            ctx->datalen = 0u;
        }
    }
}

static void sha256_finish(boot_sha256_t* ctx, uint8_t hash[32]) {
    size_t i = ctx->datalen;
    ctx->data[i++] = 0x80u;
    if (i > 56u) {
        while (i < 64u) ctx->data[i++] = 0u;
        sha256_transform(ctx, ctx->data);
        i = 0u;
    }
    while (i < 56u) ctx->data[i++] = 0u;

    ctx->bitlen += (uint64_t)ctx->datalen * 8ULL;
    for (int j = 0; j < 8; ++j) {
        ctx->data[63 - j] = (uint8_t)(ctx->bitlen >> (j * 8));
    }
    sha256_transform(ctx, ctx->data);

    for (int j = 0; j < 8; ++j) {
        hash[j * 4]     = (uint8_t)(ctx->state[j] >> 24);
        hash[j * 4 + 1] = (uint8_t)(ctx->state[j] >> 16);
        hash[j * 4 + 2] = (uint8_t)(ctx->state[j] >> 8);
        hash[j * 4 + 3] = (uint8_t)(ctx->state[j]);
    }
}

/* ============================================================================
 * Minimal HAL / Board Primitives (no FreeRTOS, runs at 16 MHz HSI)
 * ============================================================================ */

static uint8_t s_page_buf[4096];

void p1_iwdg_feed(void) {
    IWDG->KR = 0xAAAAu;
}

HAL_StatusTypeDef HAL_InitTick(uint32_t TickPriority) {
    (void)TickPriority;
    return HAL_OK;
}

uint32_t HAL_GetTick(void) {
    const uint32_t cycles_per_ms = (SystemCoreClock >= 1000u) ? (SystemCoreClock / 1000u) : 16000u;
    return DWT->CYCCNT / cycles_per_ms;
}

void HAL_Delay(uint32_t Delay) {
    const uint32_t start = HAL_GetTick();
    while ((HAL_GetTick() - start) < Delay) {
        p1_iwdg_feed();
    }
}

static void boot_led_set(bool r, bool g, bool b) {
    /* Common-anode RGB LED on PA1(R), PA2(G), PA3(B) -> active LOW */
    HAL_GPIO_WritePin(P1_LED_PORT, P1_LED_RED_PIN,   r ? GPIO_PIN_RESET : GPIO_PIN_SET);
    HAL_GPIO_WritePin(P1_LED_PORT, P1_LED_GREEN_PIN, g ? GPIO_PIN_RESET : GPIO_PIN_SET);
    HAL_GPIO_WritePin(P1_LED_PORT, P1_LED_BLUE_PIN,  b ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

static void boot_enter_dfu(void) {
    HAL_GPIO_WritePin(P1_PIN_RELAY_PORT, P1_PIN_RELAY_PIN | P1_PIN_LASER_PIN, GPIO_PIN_RESET);
    boot_led_set(true, true, false); /* Yellow DFU cue */
    __disable_irq();
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
    RTC->BKP1R = P1_BKP_ENTER_DFU_REQUEST;
    HAL_PWR_DisableBkUpAccess();
    NVIC_SystemReset();
    for (;;) {}
}

static void boot_hw_init(void) {
    SCB->VTOR = GARADGET_BOOT_BASE;
    p1_iwdg_feed();

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    /* Switch cleanly to 16 MHz HSI in case previous software left PLL active */
    RCC_ClkInitTypeDef clk = {0};
    clk.ClockType    = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0);
    SystemCoreClock = 16000000UL;

    /* Force Relay (PB4) & Laser (PB5) LOW immediately */
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    HAL_GPIO_WritePin(P1_PIN_RELAY_PORT, P1_PIN_RELAY_PIN | P1_PIN_LASER_PIN, GPIO_PIN_RESET);
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin   = P1_PIN_RELAY_PIN | P1_PIN_LASER_PIN;
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_PULLDOWN;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOB, &gpio);

    /* Configure RGB LED pins as simple GPIO push-pull (OFF initially) */
    HAL_GPIO_WritePin(P1_LED_PORT, P1_LED_RED_PIN | P1_LED_GREEN_PIN | P1_LED_BLUE_PIN, GPIO_PIN_SET);
    gpio.Pin   = P1_LED_RED_PIN | P1_LED_GREEN_PIN | P1_LED_BLUE_PIN;
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    HAL_GPIO_Init(P1_LED_PORT, &gpio);
}

/* ============================================================================
 * OTA Control Block & Internal Flash Helpers
 * ============================================================================ */

static uint8_t s_active_ctrl_slot = 0u; /* 0 = Slot A (0x0BF000), 1 = Slot B (0x0BD000) */

static bool ctrl_read_slot(uint32_t offset, garadget_ota_ctrl_t* out) {
    if (!sflash_read(offset, out, sizeof(*out))) {
        return false;
    }
    if (out->magic != GARADGET_OTA_CTRL_MAGIC) {
        return false;
    }
    const uint32_t expected = garadget_ota_crc32(out, sizeof(*out) - sizeof(uint32_t));
    return out->crc32 == expected;
}

static bool ctrl_load(garadget_ota_ctrl_t* out) {
    garadget_ota_ctrl_t a, b;
    const bool okA = ctrl_read_slot(GARADGET_OTA_CTRL_OFFSET, &a);
    const bool okB = ctrl_read_slot(GARADGET_OTA_CTRL_OFFSET_B, &b);
    if (okA && okB) {
        if ((int32_t)(b.seq - a.seq) > 0) {
            *out = b;
            s_active_ctrl_slot = 1u;
        } else {
            *out = a;
            s_active_ctrl_slot = 0u;
        }
        return true;
    }
    if (okA) {
        *out = a;
        s_active_ctrl_slot = 0u;
        return true;
    }
    if (okB) {
        *out = b;
        s_active_ctrl_slot = 1u;
        return true;
    }
    s_active_ctrl_slot = 0u;
    return false;
}

static bool ctrl_save(garadget_ota_ctrl_t* ctrl) {
    /* Atomic A/B ping-pong: always write to the INACTIVE sector with seq+1 so a power loss
     * during erase/program leaves the previous CRC32-verified control block completely intact. */
    const uint8_t next_slot = (uint8_t)(s_active_ctrl_slot ^ 1u);
    const uint32_t dst_off  = (next_slot == 0u) ? GARADGET_OTA_CTRL_OFFSET : GARADGET_OTA_CTRL_OFFSET_B;
    ctrl->magic = GARADGET_OTA_CTRL_MAGIC;
    ctrl->seq   = ctrl->seq + 1u;
    if (ctrl->seq == 0u) {
        ctrl->seq = 1u;
    }
    ctrl->crc32 = garadget_ota_crc32(ctrl, sizeof(*ctrl) - sizeof(uint32_t));
    p1_iwdg_feed();
    if (!sflash_erase_sector(dst_off)) {
        return false;
    }
    p1_iwdg_feed();
    if (!sflash_write(dst_off, ctrl, sizeof(*ctrl))) {
        return false;
    }
    s_active_ctrl_slot = next_slot;
    return true;
}

static bool verify_spi_sha256(uint32_t size, const uint8_t expected[32]) {
    if (size < 256u || size > GARADGET_APP_MAX_SIZE) {
        return false;
    }
    boot_sha256_t sha;
    sha256_init(&sha);
    uint32_t off = 0;
    while (off < size) {
        p1_iwdg_feed();
        const uint32_t chunk = ((size - off) > sizeof(s_page_buf)) ? sizeof(s_page_buf) : (size - off);
        if (!sflash_read(GARADGET_OTA_SPI_BASE + off, s_page_buf, chunk)) {
            return false;
        }
        if (off == 0u) {
            uint32_t sp = 0, rv = 0;
            memcpy(&sp, s_page_buf + 0, 4);
            memcpy(&rv, s_page_buf + 4, 4);
            if (!garadget_ota_validate_vectors(sp, rv)) {
                return false;
            }
        }
        sha256_update(&sha, s_page_buf, chunk);
        off += chunk;
    }
    uint8_t digest[32];
    sha256_finish(&sha, digest);
    return memcmp(digest, expected, 32) == 0;
}

static bool verify_internal_sha256(uint32_t size, const uint8_t expected[32]) {
    if (size < 256u || size > GARADGET_APP_MAX_SIZE) {
        return false;
    }
    boot_sha256_t sha;
    sha256_init(&sha);
    const uint8_t* ptr = (const uint8_t*)GARADGET_APP_BASE;
    uint32_t off = 0;
    while (off < size) {
        p1_iwdg_feed();
        const uint32_t chunk = ((size - off) > 4096u) ? 4096u : (size - off);
        sha256_update(&sha, ptr + off, chunk);
        off += chunk;
    }
    uint8_t digest[32];
    sha256_finish(&sha, digest);
    return memcmp(digest, expected, 32) == 0;
}

static bool flash_erase_sector(uint32_t sector_num) {
    /* Guard: NEVER allow erasing Particle bootloader/DCT/EEPROM or Sector 5 (this bootloader) */
    if (sector_num < GARADGET_APP_FIRST_SECTOR || sector_num > GARADGET_SCRATCH_SECTOR) {
        return false;
    }
    p1_iwdg_feed();
    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);
    FLASH_EraseInitTypeDef er = {0};
    er.TypeErase    = FLASH_TYPEERASE_SECTORS;
    er.Sector       = sector_num;
    er.NbSectors    = 1;
    er.VoltageRange = FLASH_VOLTAGE_RANGE_3; /* 2.7..3.6 V -> 32-bit word programming */
    uint32_t err = 0;
    const HAL_StatusTypeDef st = HAL_FLASHEx_Erase(&er, &err);
    HAL_FLASH_Lock();
    p1_iwdg_feed();
    return (st == HAL_OK && err == 0xFFFFFFFFu);
}

static bool flash_program_buf(uint32_t dst_addr, const uint8_t* src, size_t len) {
    if (dst_addr < GARADGET_APP_BASE || (dst_addr + len) > (GARADGET_SCRATCH_BASE + GARADGET_APP_SECTOR_SIZE)) {
        return false;
    }
    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);
    bool ok = true;
    for (size_t off = 0; off < len; off += 4u) {
        if ((off & 0x3FFu) == 0u) {
            p1_iwdg_feed();
        }
        uint32_t word = 0xFFFFFFFFu;
        const size_t rem = len - off;
        memcpy(&word, src + off, rem >= 4u ? 4u : rem);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, dst_addr + off, word) != HAL_OK) {
            ok = false;
            break;
        }
    }
    HAL_FLASH_Lock();
    p1_iwdg_feed();
    return ok;
}

static bool copy_internal_to_internal(uint32_t src_addr, uint32_t dst_addr, uint32_t dst_sector) {
    if (!flash_erase_sector(dst_sector)) {
        return false;
    }
    return flash_program_buf(dst_addr, (const uint8_t*)src_addr, GARADGET_APP_SECTOR_SIZE);
}

static bool copy_spi_to_internal(uint32_t spi_addr, uint32_t dst_addr, uint32_t dst_sector) {
    if (!flash_erase_sector(dst_sector)) {
        return false;
    }
    for (uint32_t off = 0; off < GARADGET_APP_SECTOR_SIZE; off += sizeof(s_page_buf)) {
        p1_iwdg_feed();
        if (!sflash_read(spi_addr + off, s_page_buf, sizeof(s_page_buf))) {
            return false;
        }
        if (!flash_program_buf(dst_addr + off, s_page_buf, sizeof(s_page_buf))) {
            return false;
        }
    }
    return true;
}

static bool copy_internal_to_spi(uint32_t src_addr, uint32_t spi_addr) {
    const uint8_t* ptr = (const uint8_t*)src_addr;
    for (uint32_t off = 0; off < GARADGET_APP_SECTOR_SIZE; off += P1_SFLASH_SECTOR_SIZE) {
        p1_iwdg_feed();
        if (!sflash_erase_sector(spi_addr + off)) {
            return false;
        }
        if (!sflash_write(spi_addr + off, ptr + off, P1_SFLASH_SECTOR_SIZE)) {
            return false;
        }
    }
    return true;
}

/* Power-loss-safe 5-sector swap between Internal (0x08040000..0x080DFFFF) and SPI2 (0x000000..0x09FFFF)
 * using Internal Sector 11 (0x080E0000, 128 KB) as scratch. */
static bool run_swap(garadget_ota_ctrl_t* ctrl, bool is_rollback) {
    bool led_on = false;
    for (uint8_t s = ctrl->swap_sector; s < GARADGET_APP_SECTORS; ++s) {
        const uint32_t int_sector = GARADGET_APP_FIRST_SECTOR + s;
        const uint32_t int_addr   = GARADGET_APP_BASE + ((uint32_t)s * GARADGET_APP_SECTOR_SIZE);
        const uint32_t spi_addr   = GARADGET_OTA_SPI_BASE + ((uint32_t)s * GARADGET_APP_SECTOR_SIZE);

        /* Purple blink for OTA apply, Red/Blue blink for automatic rollback */
        led_on = !led_on;
        boot_led_set(led_on, false, is_rollback ? !led_on : led_on);

        if (ctrl->swap_phase == 0u) {
            if (!copy_internal_to_internal(int_addr, GARADGET_SCRATCH_BASE, GARADGET_SCRATCH_SECTOR)) {
                return false;
            }
            ctrl->swap_phase = 1u;
            if (!ctrl_save(ctrl)) return false;
        }
        if (ctrl->swap_phase == 1u) {
            if (!copy_spi_to_internal(spi_addr, int_addr, int_sector)) {
                return false;
            }
            ctrl->swap_phase = 2u;
            if (!ctrl_save(ctrl)) return false;
        }
        if (ctrl->swap_phase == 2u) {
            if (!copy_internal_to_spi(GARADGET_SCRATCH_BASE, spi_addr)) {
                return false;
            }
            ctrl->swap_sector = (uint8_t)(s + 1u);
            ctrl->swap_phase  = 0u;
            if (!ctrl_save(ctrl)) return false;
        }
    }

    /* Clean scratch sector after swap completes */
    flash_erase_sector(GARADGET_SCRATCH_SECTOR);
    boot_led_set(false, true, false); /* Brief green flash on swap completion */
    return true;
}

static void jump_to_app(void) {
    const uint32_t app_sp    = *(const volatile uint32_t*)(GARADGET_APP_BASE + 0u);
    const uint32_t app_reset = *(const volatile uint32_t*)(GARADGET_APP_BASE + 4u);

    if (!garadget_ota_validate_vectors(app_sp, app_reset)) {
        boot_enter_dfu();
    }

    p1_iwdg_feed();
    __disable_irq();
    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL  = 0;

    for (uint32_t i = 0; i < 8u; ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }

    SCB->VTOR = GARADGET_APP_BASE;
    __DSB();
    __ISB();

    __set_MSP(app_sp);
    __enable_irq();

    void (*app_entry)(void) = (void (*)(void))app_reset;
    app_entry();
    for (;;) {}
}

int main(void) {
    boot_hw_init();

    if (sflash_init()) {
        garadget_ota_ctrl_t ctrl;
        if (ctrl_load(&ctrl)) {
            switch (ctrl.state) {
                case OTA_STATE_PENDING:
                    if (verify_spi_sha256(ctrl.image_size, ctrl.sha256)) {
                        ctrl.state       = OTA_STATE_SWAPPING_APPLY;
                        ctrl.swap_sector = 0;
                        ctrl.swap_phase  = 0;
                        ctrl.trial_boots = 0;
                        ctrl_save(&ctrl);
                        if (run_swap(&ctrl, false)) {
                            if (verify_internal_sha256(ctrl.image_size, ctrl.sha256)) {
                                ctrl.state       = OTA_STATE_TRIAL;
                                ctrl.trial_boots = 1; /* Count this initial jump as trial boot #1 of 2 */
                                ctrl_save(&ctrl);
                            } else {
                                /* All 5 sectors swapped but SHA-256 mismatch -> symmetric 5-sector rollback */
                                ctrl.state       = OTA_STATE_SWAPPING_ROLLBACK;
                                ctrl.swap_sector = 0;
                                ctrl.swap_phase  = 0;
                                ctrl_save(&ctrl);
                                run_swap(&ctrl, true);
                                ctrl.state = OTA_STATE_FAILED;
                                ctrl_save(&ctrl);
                            }
                        } else {
                            /* Mid-swap flash/SPI error: keep saved (swap_sector, swap_phase) and retry on reset */
                            NVIC_SystemReset();
                        }
                    } else {
                        ctrl.state = OTA_STATE_FAILED;
                        ctrl_save(&ctrl);
                    }
                    break;

                case OTA_STATE_SWAPPING_APPLY:
                    /* Resume power-interrupted OTA apply cleanly from saved (swap_sector, swap_phase) */
                    if (run_swap(&ctrl, false)) {
                        if (verify_internal_sha256(ctrl.image_size, ctrl.sha256)) {
                            ctrl.state       = OTA_STATE_TRIAL;
                            ctrl.trial_boots = 1; /* Count this initial jump as trial boot #1 of 2 */
                            ctrl_save(&ctrl);
                        } else {
                            ctrl.state       = OTA_STATE_SWAPPING_ROLLBACK;
                            ctrl.swap_sector = 0;
                            ctrl.swap_phase  = 0;
                            ctrl_save(&ctrl);
                            run_swap(&ctrl, true);
                            ctrl.state = OTA_STATE_FAILED;
                            ctrl_save(&ctrl);
                        }
                    } else {
                        NVIC_SystemReset();
                    }
                    break;

                case OTA_STATE_TRIAL:
                    if (ctrl.trial_boots < GARADGET_OTA_MAX_TRIAL_BOOTS) {
                        ctrl.trial_boots++;
                        ctrl_save(&ctrl);
                    } else {
                        /* New firmware failed to confirm after 2 boots -> automatic rollback! */
                        ctrl.state       = OTA_STATE_SWAPPING_ROLLBACK;
                        ctrl.swap_sector = 0;
                        ctrl.swap_phase  = 0;
                        ctrl_save(&ctrl);
                        if (run_swap(&ctrl, true)) {
                            ctrl.state = OTA_STATE_ROLLED_BACK;
                        } else {
                            ctrl.state = OTA_STATE_FAILED;
                        }
                        ctrl_save(&ctrl);
                    }
                    break;

                case OTA_STATE_SWAPPING_ROLLBACK:
                    if (run_swap(&ctrl, true)) {
                        ctrl.state = OTA_STATE_ROLLED_BACK;
                    } else {
                        ctrl.state = OTA_STATE_FAILED;
                    }
                    ctrl_save(&ctrl);
                    break;

                default:
                    break;
            }
        }
    }

    jump_to_app();
}

void HardFault_Handler(void) { boot_enter_dfu(); }
void MemManage_Handler(void) { boot_enter_dfu(); }
void BusFault_Handler(void)  { boot_enter_dfu(); }
void UsageFault_Handler(void){ boot_enter_dfu(); }
