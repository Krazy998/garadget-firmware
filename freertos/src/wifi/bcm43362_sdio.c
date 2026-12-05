#include "bcm43362_sdio.h"
#include "p1_board.h"

#include "stm32f2xx_hal.h"
#include "FreeRTOS.h"
#include "task.h"

#include <string.h>

/* ============================================================================
 * Particle P1 (WM-N-BM-14) BCM43362 Hardware Connections (verified via objdump)
 *   WL_REG_ON (Reset) : PB8  (active HIGH = running, LOW = reset)
 *   32.768 kHz Clock  : PA8  (MCO1 AF0, LSE source)
 *   OOB IRQ           : PB9  (active HIGH)
 *   SDIO_CK           : PC12 (AF12)
 *   SDIO_CMD          : PD2  (AF12)
 *   SDIO_D0..D3       : PC8, PC9, PC10, PC11 (AF12)
 * ============================================================================ */

#define P1_WIFI_RST_PORT       GPIOB
#define P1_WIFI_RST_PIN        GPIO_PIN_8
#define P1_WIFI_OOB_PORT       GPIOB
#define P1_WIFI_OOB_PIN        GPIO_PIN_9
#define P1_WIFI_CLK32K_PORT    GPIOA
#define P1_WIFI_CLK32K_PIN     GPIO_PIN_8

/* Broadcom SDIO F0 CCCR & F1 Backplane Window registers */
#define CCCR_IOEN              0x02u
#define CCCR_IORDY             0x03u
#define CCCR_BICTRL            0x07u
#define CCCR_F0_BLKSIZE_0      0x10u
#define CCCR_F0_BLKSIZE_1      0x11u
#define CCCR_F1_BLKSIZE_0      0x110u
#define CCCR_F1_BLKSIZE_1      0x111u
#define CCCR_F2_BLKSIZE_0      0x210u
#define CCCR_F2_BLKSIZE_1      0x211u

#define F1_BP_ADDR_LOW         0x1000Au
#define F1_BP_ADDR_MID         0x1000Bu
#define F1_BP_ADDR_HIGH        0x1000Cu
#define F1_CHIP_CLOCK_CSR      0x1000Eu

#define SBSDIO_ALP_AVAIL_REQ   0x08u
#define SBSDIO_ALP_AVAIL       0x40u
#define SBSDIO_BP_ADDR_MASK    0x00007FFFu
#define SBSDIO_BP_WIN_MASK     0xFFFF8000u
#define SBSDIO_SB_ACCESS_32B   0x00008000u

#define SDIO_ICR_ALL_FLAGS     0x00C007FFu
#define SDIO_CMD_ERR_MASK      (SDIO_STA_CCRCFAIL | SDIO_STA_CTIMEOUT)
#define SDIO_DATA_ERR_MASK     (SDIO_STA_DCRCFAIL | SDIO_STA_DTIMEOUT | \
                                SDIO_STA_TXUNDERR | SDIO_STA_RXOVERR | SDIO_STA_STBITERR)

static uint32_t s_bp_window = 0xFFFFFFFFu;
static uint32_t s_last_sta = 0u;
static uint32_t s_last_r5  = 0u;
static uint8_t  s_cmd53_bounce[2048] __attribute__((aligned(4)));

uint32_t bcm_sdio_last_sta(void) { return s_last_sta; }
uint32_t bcm_sdio_last_r5(void)  { return s_last_r5; }

static void delay_ms(uint32_t ms) {
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    } else {
        HAL_Delay(ms);
    }
}

static void sdio_set_clock(uint32_t clkdiv, bool four_bit, bool hwfc) {
    uint32_t clkcr = (clkdiv & 0xFFu) | SDIO_CLKCR_CLKEN;
    if (four_bit) {
        clkcr |= SDIO_CLKCR_WIDBUS_0; /* 4-bit wide bus */
    }
    if (hwfc) {
        clkcr |= SDIO_CLKCR_HWFC_EN;  /* Hardware flow control prevents FIFO overrun/underrun */
    }
    SDIO->CLKCR = clkcr;
    /* SDIO spec requires >= 3 SDIO_CK + 2 PCLK2 cycles after CLKCR update */
    for (volatile int i = 0; i < 64; ++i) {
        __NOP();
    }
}

static bool sdio_send_cmd(uint8_t cmd_idx, uint32_t arg, uint32_t wait_resp,
                          bool check_crc, uint32_t* resp1) {
    SDIO->ICR = SDIO_ICR_ALL_FLAGS;
    SDIO->ARG = arg;
    SDIO->CMD = (cmd_idx & 0x3Fu) | wait_resp | SDIO_CMD_CPSMEN;

    uint32_t timeout = 200000u;
    if (wait_resp == 0u) {
        while (((SDIO->STA & SDIO_STA_CMDSENT) == 0u) && --timeout) {}
        SDIO->ICR = SDIO_ICR_ALL_FLAGS;
        return timeout > 0u;
    }

    while (((SDIO->STA & (SDIO_STA_CMDREND | SDIO_STA_CCRCFAIL | SDIO_STA_CTIMEOUT)) == 0u) && --timeout) {}
    const uint32_t sta = SDIO->STA;
    if (timeout == 0u || (sta & SDIO_STA_CTIMEOUT) != 0u) {
        SDIO->ICR = SDIO_ICR_ALL_FLAGS;
        return false;
    }
    if (check_crc && (sta & SDIO_STA_CCRCFAIL) != 0u) {
        SDIO->ICR = SDIO_ICR_ALL_FLAGS;
        return false;
    }
    if (resp1 != NULL) {
        *resp1 = SDIO->RESP1;
    }
    SDIO->ICR = SDIO_STA_CMDREND | SDIO_STA_CCRCFAIL;
    return true;
}

bool bcm_sdio_cmd52_read(uint8_t func, uint32_t addr, uint8_t* out) {
    const uint32_t arg = ((uint32_t)(func & 0x7u) << 28) | ((addr & 0x1FFFFu) << 9);
    uint32_t resp = 0;
    if (!sdio_send_cmd(52, arg, SDIO_CMD_WAITRESP_0, true, &resp)) {
        return false;
    }
    /* R5 response flags in bits [15:8]; error bits are 0xCB */
    if (((resp >> 8) & 0xCBu) != 0u) {
        return false;
    }
    if (out != NULL) {
        *out = (uint8_t)(resp & 0xFFu);
    }
    return true;
}

bool bcm_sdio_cmd52_write(uint8_t func, uint32_t addr, uint8_t val) {
    const uint32_t arg = (1u << 31) | ((uint32_t)(func & 0x7u) << 28) |
                         ((addr & 0x1FFFFu) << 9) | (uint32_t)val;
    uint32_t resp = 0;
    if (!sdio_send_cmd(52, arg, SDIO_CMD_WAITRESP_0, true, &resp)) {
        return false;
    }
    return (((resp >> 8) & 0xCBu) == 0u);
}

static uint32_t log2_pow2(uint32_t n) {
    uint32_t p = 0;
    while ((1u << p) < n && p < 14u) {
        ++p;
    }
    return p;
}

/* Low-level CMD53 transfer:
 *  - block_mode == true:  len MUST be a multiple of BCM_SDIO_BLOCK_SIZE (64), <= 511*64
 *  - block_mode == false: len MUST be a power of 2 in [1..64] (STM32F205 DBLOCKSIZE requirement) */
static bool sdio_cmd53_xfer(uint8_t func, uint32_t addr, bool write, bool incr_addr,
                            bool block_mode, uint8_t* buf, size_t len) {
    if (buf == NULL || len == 0 || ((uintptr_t)buf & 3u) != 0u) {
        return false;
    }

    uint32_t count = 0;
    uint32_t dblocksize = 0;
    if (block_mode) {
        if ((len % BCM_SDIO_BLOCK_SIZE) != 0u) {
            return false;
        }
        count = (uint32_t)(len / BCM_SDIO_BLOCK_SIZE);
        if (count == 0u || count > 511u) {
            return false;
        }
        dblocksize = 6u; /* 2^6 = 64 bytes */
    } else {
        if (len > 64u || (len & (len - 1u)) != 0u) {
            return false;
        }
        count = (uint32_t)len;
        dblocksize = log2_pow2((uint32_t)len);
    }

    const uint32_t arg = (write ? (1u << 31) : 0u) |
                         ((uint32_t)(func & 0x7u) << 28) |
                         (block_mode ? (1u << 27) : 0u) |
                         (incr_addr ? (1u << 26) : 0u) |
                         ((addr & 0x1FFFFu) << 9) |
                         (count & 0x1FFu);

    SDIO->DCTRL = 0u;
    SDIO->ICR   = SDIO_ICR_ALL_FLAGS;
    SDIO->DTIMER = 0x00FFFFFFu;
    SDIO->DLEN   = (uint32_t)len;

    const uint32_t dctrl = (dblocksize << 4) |
                           SDIO_DCTRL_SDIOEN |
                           (write ? 0u : SDIO_DCTRL_DTDIR) |
                           SDIO_DCTRL_DTEN;

    uint32_t resp = 0;
    if (!write) {
        /* Arm RX DPSM before issuing CMD53 so we never miss the first data clock */
        SDIO->DCTRL = dctrl;
        if (!sdio_send_cmd(53, arg, SDIO_CMD_WAITRESP_0, true, &resp) ||
            (((resp >> 8) & 0xCBu) != 0u)) {
            SDIO->DCTRL = 0u;
            SDIO->ICR = SDIO_ICR_ALL_FLAGS;
            return false;
        }

        uint32_t* wbuf = (uint32_t*)buf;
        const size_t total_words = (len + 3u) / 4u;
        size_t words_read = 0;
        uint32_t timeout = 500000u;

        taskENTER_CRITICAL();
        while (words_read < total_words && timeout--) {
            const uint32_t sta = SDIO->STA;
            if ((sta & SDIO_STA_RXFIFOHF) != 0u && (total_words - words_read) >= 8u) {
                for (int i = 0; i < 8; ++i) {
                    wbuf[words_read++] = SDIO->FIFO;
                }
                continue;
            }
            if ((sta & SDIO_STA_RXDAVL) != 0u) {
                wbuf[words_read++] = SDIO->FIFO;
                /* Allow APB2 STA sync before re-reading RXDAVL */
                __DSB();
                __NOP(); __NOP(); __NOP(); __NOP();
                continue;
            }
            if ((sta & SDIO_DATA_ERR_MASK) != 0u) {
                s_last_sta = sta;
                s_last_r5  = resp;
                SDIO->DCTRL = 0u;
                SDIO->ICR = SDIO_ICR_ALL_FLAGS;
                taskEXIT_CRITICAL();
                return false;
            }
            if ((sta & SDIO_STA_DATAEND) != 0u && (sta & SDIO_STA_RXDAVL) == 0u) {
                break;
            }
        }

        while (((SDIO->STA & (SDIO_STA_DATAEND | SDIO_DATA_ERR_MASK)) == 0u) && timeout--) {
            if ((SDIO->STA & SDIO_STA_RXDAVL) != 0u) {
                (void)SDIO->FIFO;
                __DSB();
            }
        }
        const uint32_t final_sta = SDIO->STA;
        SDIO->DCTRL = 0u;
        SDIO->ICR = SDIO_ICR_ALL_FLAGS;
        taskEXIT_CRITICAL();

        const bool ok = (words_read == total_words) && ((final_sta & SDIO_DATA_ERR_MASK) == 0u);
        if (!ok) {
            s_last_sta = final_sta;
            s_last_r5  = resp;
        }
        return ok;
    } else {
        /* For TX, wait for CMD53 R5 response, then enable DPSM and feed FIFO safely */
        if (!sdio_send_cmd(53, arg, SDIO_CMD_WAITRESP_0, true, &resp) ||
            (((resp >> 8) & 0xCBu) != 0u)) {
            s_last_sta = SDIO->STA;
            s_last_r5  = resp;
            SDIO->DCTRL = 0u;
            SDIO->ICR = SDIO_ICR_ALL_FLAGS;
            return false;
        }

        const uint32_t* wbuf = (const uint32_t*)buf;
        const size_t total_words = (len + 3u) / 4u;
        size_t words_written = 0;
        uint32_t timeout = 500000u;

        taskENTER_CRITICAL();
        SDIO->DCTRL = dctrl;

        /* Preload up to 16 words (64 B) into the empty 32-word hardware FIFO immediately */
        const size_t initial_burst = (total_words < 16u) ? total_words : 16u;
        for (size_t i = 0; i < initial_burst; ++i) {
            SDIO->FIFO = wbuf[words_written++];
        }

        /* For transfers > 64 B, push 8 words whenever TXFIFOHE guarantees >= 8 free slots */
        while (words_written < total_words && timeout--) {
            const uint32_t sta = SDIO->STA;
            if ((sta & SDIO_DATA_ERR_MASK) != 0u) {
                s_last_sta = sta;
                s_last_r5  = resp;
                SDIO->DCTRL = 0u;
                SDIO->ICR = SDIO_ICR_ALL_FLAGS;
                taskEXIT_CRITICAL();
                return false;
            }
            if ((sta & SDIO_STA_TXFIFOHE) != 0u) {
                const size_t rem = total_words - words_written;
                const size_t burst = (rem < 8u) ? rem : 8u;
                for (size_t i = 0; i < burst; ++i) {
                    SDIO->FIFO = wbuf[words_written++];
                }
                __DSB();
                __NOP(); __NOP(); __NOP(); __NOP();
            }
        }

        timeout = 500000u;
        while (((SDIO->STA & (SDIO_STA_DATAEND | SDIO_DATA_ERR_MASK)) == 0u) && timeout--) {}
        const uint32_t final_sta = SDIO->STA;
        SDIO->DCTRL = 0u;
        SDIO->ICR = SDIO_ICR_ALL_FLAGS;
        taskEXIT_CRITICAL();

        const bool ok = (words_written == total_words) &&
                        ((final_sta & SDIO_STA_DATAEND) != 0u) &&
                        ((final_sta & SDIO_DATA_ERR_MASK) == 0u);
        if (!ok) {
            s_last_sta = final_sta;
            s_last_r5  = resp;
        }
        return ok;
    }
}

static bool sdio_set_bp_window(uint32_t addr) {
    const uint32_t win = addr & SBSDIO_BP_WIN_MASK;
    if (win == s_bp_window) {
        return true;
    }
    if (!bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_BP_ADDR_LOW,  (uint8_t)((win >> 8)  & 0xFFu)) ||
        !bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_BP_ADDR_MID,  (uint8_t)((win >> 16) & 0xFFu)) ||
        !bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_BP_ADDR_HIGH, (uint8_t)((win >> 24) & 0xFFu))) {
        s_bp_window = 0xFFFFFFFFu;
        return false;
    }
    s_bp_window = win;
    return true;
}

bool bcm_sdio_bp_read8(uint32_t addr, uint8_t* out) {
    if (!sdio_set_bp_window(addr)) {
        return false;
    }
    return bcm_sdio_cmd52_read(BCM_SDIO_FUNC_1, addr & SBSDIO_BP_ADDR_MASK, out);
}

bool bcm_sdio_bp_write8(uint32_t addr, uint8_t val) {
    if (!sdio_set_bp_window(addr)) {
        return false;
    }
    return bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, addr & SBSDIO_BP_ADDR_MASK, val);
}

bool bcm_sdio_bp_read32(uint32_t addr, uint32_t* out) {
    if (out == NULL || !sdio_set_bp_window(addr)) {
        return false;
    }
    uint32_t val __attribute__((aligned(4))) = 0;
    const uint32_t off = (addr & SBSDIO_BP_ADDR_MASK) | SBSDIO_SB_ACCESS_32B;
    if (!sdio_cmd53_xfer(BCM_SDIO_FUNC_1, off, false, true, false, (uint8_t*)&val, 4)) {
        return false;
    }
    *out = val;
    return true;
}

bool bcm_sdio_bp_write32(uint32_t addr, uint32_t val) {
    if (!sdio_set_bp_window(addr)) {
        return false;
    }
    uint32_t tmp __attribute__((aligned(4))) = val;
    const uint32_t off = (addr & SBSDIO_BP_ADDR_MASK) | SBSDIO_SB_ACCESS_32B;
    return sdio_cmd53_xfer(BCM_SDIO_FUNC_1, off, true, true, false, (uint8_t*)&tmp, 4);
}

bool bcm_sdio_bp_write_buf(uint32_t bp_addr, const uint8_t* src, size_t len) {
    if (src == NULL || len == 0) {
        return false;
    }
    size_t offset = 0;
    while (offset < len) {
        p1_iwdg_feed();
        const uint32_t cur = bp_addr + (uint32_t)offset;
        if (!sdio_set_bp_window(cur)) {
            return false;
        }
        const uint32_t win_off = cur & SBSDIO_BP_ADDR_MASK;
        size_t chunk = len - offset;
        const size_t win_rem = 0x8000u - win_off;
        if (chunk > win_rem) {
            chunk = win_rem;
        }
        if (chunk > sizeof(s_cmd53_bounce)) {
            chunk = sizeof(s_cmd53_bounce);
        }

        /* Cap F1 backplane transfers to 64 B (16 words = half of STM32F205's 32-word FIFO) */
        if (chunk >= BCM_SDIO_BLOCK_SIZE) {
            memcpy(s_cmd53_bounce, src + offset, BCM_SDIO_BLOCK_SIZE);
            if (!sdio_cmd53_xfer(BCM_SDIO_FUNC_1, win_off | SBSDIO_SB_ACCESS_32B,
                                 true, true, true, s_cmd53_bounce, BCM_SDIO_BLOCK_SIZE)) {
                return false;
            }
            offset += BCM_SDIO_BLOCK_SIZE;
        } else if (chunk >= 4u && (cur & 3u) == 0u) {
            uint32_t w = 0;
            memcpy(&w, src + offset, 4);
            if (!bcm_sdio_bp_write32(cur, w)) {
                return false;
            }
            offset += 4u;
        } else {
            if (!bcm_sdio_bp_write8(cur, src[offset])) {
                return false;
            }
            offset += 1u;
        }
    }
    return true;
}

bool bcm_sdio_bp_read_buf(uint32_t bp_addr, uint8_t* dst, size_t len) {
    if (dst == NULL || len == 0) {
        return false;
    }
    size_t offset = 0;
    while (offset < len) {
        p1_iwdg_feed();
        const uint32_t cur = bp_addr + (uint32_t)offset;
        if (!sdio_set_bp_window(cur)) {
            return false;
        }
        const uint32_t win_off = cur & SBSDIO_BP_ADDR_MASK;
        size_t chunk = len - offset;
        const size_t win_rem = 0x8000u - win_off;
        if (chunk > win_rem) {
            chunk = win_rem;
        }
        if (chunk > sizeof(s_cmd53_bounce)) {
            chunk = sizeof(s_cmd53_bounce);
        }

        if (chunk >= BCM_SDIO_BLOCK_SIZE) {
            if (!sdio_cmd53_xfer(BCM_SDIO_FUNC_1, win_off | SBSDIO_SB_ACCESS_32B,
                                 false, true, true, s_cmd53_bounce, BCM_SDIO_BLOCK_SIZE)) {
                return false;
            }
            memcpy(dst + offset, s_cmd53_bounce, BCM_SDIO_BLOCK_SIZE);
            offset += BCM_SDIO_BLOCK_SIZE;
        } else if (chunk >= 4u && (cur & 3u) == 0u) {
            uint32_t w = 0;
            if (!bcm_sdio_bp_read32(cur, &w)) {
                return false;
            }
            memcpy(dst + offset, &w, 4);
            offset += 4u;
        } else {
            if (!bcm_sdio_bp_read8(cur, &dst[offset])) {
                return false;
            }
            offset += 1u;
        }
    }
    return true;
}

bool bcm_sdio_f2_write(const uint8_t* frame, size_t len) {
    if (frame == NULL || len == 0 || len > sizeof(s_cmd53_bounce)) {
        return false;
    }
    const size_t padded = (len + BCM_SDIO_BLOCK_SIZE - 1u) & ~(size_t)(BCM_SDIO_BLOCK_SIZE - 1u);
    if (padded > sizeof(s_cmd53_bounce)) {
        return false;
    }
    memcpy(s_cmd53_bounce, frame, len);
    if (padded > len) {
        memset(s_cmd53_bounce + len, 0, padded - len);
    }
    /* F2 FIFO always writes to address 0 in block mode (incr_addr=true per Broadcom SDIO spec) */
    return sdio_cmd53_xfer(BCM_SDIO_FUNC_2, 0u, true, true, true, s_cmd53_bounce, padded);
}

bool bcm_sdio_f2_read(uint8_t* dst, size_t len) {
    if (dst == NULL || len == 0 || len > sizeof(s_cmd53_bounce)) {
        return false;
    }
    if (len <= 64u && (len & (len - 1u)) == 0u) {
        if (!sdio_cmd53_xfer(BCM_SDIO_FUNC_2, 0u, false, true, false, s_cmd53_bounce, len)) {
            return false;
        }
        memcpy(dst, s_cmd53_bounce, len);
        return true;
    }
    const size_t padded = (len + BCM_SDIO_BLOCK_SIZE - 1u) & ~(size_t)(BCM_SDIO_BLOCK_SIZE - 1u);
    if (padded > sizeof(s_cmd53_bounce)) {
        return false;
    }
    if (!sdio_cmd53_xfer(BCM_SDIO_FUNC_2, 0u, false, true, true, s_cmd53_bounce, padded)) {
        return false;
    }
    memcpy(dst, s_cmd53_bounce, len);
    return true;
}

bool bcm_sdio_oob_irq_active(void) {
    return HAL_GPIO_ReadPin(P1_WIFI_OOB_PORT, P1_WIFI_OOB_PIN) == GPIO_PIN_SET;
}

static void init_32khz_sleep_clock(void) {
    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();

    /* Enable 32.768 kHz LSE crystal for BCM43362 LPO sleep clock */
    RCC->BDCR |= RCC_BDCR_LSEON;
    uint32_t start = HAL_GetTick();
    while (((RCC->BDCR & RCC_BDCR_LSERDY) == 0u) && ((HAL_GetTick() - start) < 500u)) {
        p1_iwdg_feed();
    }

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin       = P1_WIFI_CLK32K_PIN;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = GPIO_AF0_MCO;
    HAL_GPIO_Init(P1_WIFI_CLK32K_PORT, &gpio);

    HAL_RCC_MCOConfig(RCC_MCO1, RCC_MCO1SOURCE_LSE, RCC_MCODIV_1);
}

static void init_sdio_gpios(void) {
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_SDIO_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};

    /* WL_REG_ON / RESET = PB8 (start LOW = reset asserted) */
    HAL_GPIO_WritePin(P1_WIFI_RST_PORT, P1_WIFI_RST_PIN, GPIO_PIN_RESET);
    gpio.Pin   = P1_WIFI_RST_PIN;
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(P1_WIFI_RST_PORT, &gpio);

    /* OOB_IRQ = PB9 (input, pull-down) */
    gpio.Pin   = P1_WIFI_OOB_PIN;
    gpio.Mode  = GPIO_MODE_INPUT;
    gpio.Pull  = GPIO_PULLDOWN;
    HAL_GPIO_Init(P1_WIFI_OOB_PORT, &gpio);

    /* PC8..PC11 (SDIO_D0..D3) with internal pull-up */
    gpio.Pin       = GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_PULLUP;
    gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF12_SDIO;
    HAL_GPIO_Init(GPIOC, &gpio);

    /* PC12 (SDIO_CK) no pull */
    gpio.Pin       = GPIO_PIN_12;
    gpio.Pull      = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOC, &gpio);

    /* PD2 (SDIO_CMD) with internal pull-up */
    gpio.Pin       = GPIO_PIN_2;
    gpio.Pull      = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOD, &gpio);
}

void bcm_sdio_power_off(void) {
    HAL_GPIO_WritePin(P1_WIFI_RST_PORT, P1_WIFI_RST_PIN, GPIO_PIN_RESET);
    SDIO->POWER = 0u;
    s_bp_window = 0xFFFFFFFFu;
}

bool bcm_sdio_init(const char** err_stage) {
    s_bp_window = 0xFFFFFFFFu;

    init_32khz_sleep_clock();
    init_sdio_gpios();

    /* Reset STM32 SDIO peripheral cleanly */
    __HAL_RCC_SDIO_FORCE_RESET();
    delay_ms(2);
    __HAL_RCC_SDIO_RELEASE_RESET();
    delay_ms(2);

    /* Power-cycle BCM43362 via PB8 (WL_REG_ON) */
    HAL_GPIO_WritePin(P1_WIFI_RST_PORT, P1_WIFI_RST_PIN, GPIO_PIN_RESET);
    delay_ms(25);
    HAL_GPIO_WritePin(P1_WIFI_RST_PORT, P1_WIFI_RST_PIN, GPIO_PIN_SET);
    delay_ms(120);

    /* Start SDIO at 400 kHz, 1-bit bus for enumeration (48 MHz / (118 + 2) = 400 kHz) */
    SDIO->POWER = SDIO_POWER_PWRCTRL_0 | SDIO_POWER_PWRCTRL_1;
    sdio_set_clock(118u, false, false);
    delay_ms(5);

    /* 1. CMD0 (GO_IDLE_STATE) */
    sdio_send_cmd(0, 0, 0, false, NULL);
    delay_ms(5);

    /* 2. CMD5 (IO_SEND_OP_COND) — R4 response has no CRC7 check */
    uint32_t resp = 0;
    bool ok = false;
    for (int i = 0; i < 20; ++i) {
        if (sdio_send_cmd(5, 0, SDIO_CMD_WAITRESP_0, false, &resp)) {
            ok = true;
            break;
        }
        delay_ms(5);
    }
    if (!ok) {
        if (err_stage) *err_stage = "CMD5_probe";
        return false;
    }

    const uint32_t ocr = resp & 0x00FF8000u;
    ok = false;
    for (int i = 0; i < 50; ++i) {
        if (sdio_send_cmd(5, ocr ? ocr : 0x00300000u, SDIO_CMD_WAITRESP_0, false, &resp) &&
            (resp & (1u << 31)) != 0u) {
            ok = true;
            break;
        }
        delay_ms(10);
    }
    if (!ok) {
        if (err_stage) *err_stage = "CMD5_ready";
        return false;
    }

    /* 3. CMD3 (SEND_RELATIVE_ADDR) */
    if (!sdio_send_cmd(3, 0, SDIO_CMD_WAITRESP_0, true, &resp)) {
        if (err_stage) *err_stage = "CMD3_rca";
        return false;
    }
    const uint32_t rca = resp & 0xFFFF0000u;

    /* 4. CMD7 (SELECT_CARD) */
    if (!sdio_send_cmd(7, rca, SDIO_CMD_WAITRESP_0, true, &resp)) {
        if (err_stage) *err_stage = "CMD7_select";
        return false;
    }

    /* 5. Switch card + STM32 SDIO to 4-bit wide bus + 12 MHz + Hardware Flow Control */
    if (!bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_BICTRL, 0x82u)) {
        if (err_stage) *err_stage = "CCCR_4bit";
        return false;
    }
    /* 48 MHz / (2 + 2) = 12 MHz, 4-bit; HWFC disabled due to STM32F205 ES0005 erratum */
    sdio_set_clock(2u, true, false);

    /* 6. Configure 64-byte block sizes on F0, F1, F2 */
    if (!bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_F0_BLKSIZE_0, BCM_SDIO_BLOCK_SIZE) ||
        !bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_F0_BLKSIZE_1, 0u) ||
        !bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_F1_BLKSIZE_0, BCM_SDIO_BLOCK_SIZE) ||
        !bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_F1_BLKSIZE_1, 0u) ||
        !bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_F2_BLKSIZE_0, BCM_SDIO_BLOCK_SIZE) ||
        !bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_F2_BLKSIZE_1, 0u)) {
        if (err_stage) *err_stage = "CCCR_blksize";
        return false;
    }

    /* 7. Enable Function 1 (Backplane) and wait for IORDY */
    if (!bcm_sdio_cmd52_write(BCM_SDIO_FUNC_0, CCCR_IOEN, 0x02u)) {
        if (err_stage) *err_stage = "F1_enable";
        return false;
    }
    ok = false;
    for (int i = 0; i < 100; ++i) {
        uint8_t rdy = 0;
        if (bcm_sdio_cmd52_read(BCM_SDIO_FUNC_0, CCCR_IORDY, &rdy) && (rdy & 0x02u) != 0u) {
            ok = true;
            break;
        }
        delay_ms(5);
    }
    if (!ok) {
        if (err_stage) *err_stage = "F1_ready";
        return false;
    }

    /* 8. Request ALP clock (powers up 26 MHz crystal on BCM43362) */
    if (!bcm_sdio_cmd52_write(BCM_SDIO_FUNC_1, F1_CHIP_CLOCK_CSR, SBSDIO_ALP_AVAIL_REQ)) {
        if (err_stage) *err_stage = "ALP_req";
        return false;
    }
    ok = false;
    for (int i = 0; i < 100; ++i) {
        uint8_t csr = 0;
        if (bcm_sdio_cmd52_read(BCM_SDIO_FUNC_1, F1_CHIP_CLOCK_CSR, &csr) &&
            (csr & SBSDIO_ALP_AVAIL) != 0u) {
            ok = true;
            break;
        }
        delay_ms(5);
    }
    if (!ok) {
        if (err_stage) *err_stage = "ALP_avail";
        return false;
    }

    if (err_stage) *err_stage = "ok";
    return true;
}
