#include "sflash_p1.h"
#include "p1_board.h"

#include "stm32f2xx_hal.h"
#ifndef GARADGET_BOOTLOADER
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#endif

#define CMD_WREN        0x06u
#define CMD_RDSR        0x05u
#define CMD_READ        0x03u
#define CMD_PP          0x02u
#define CMD_SE_4K       0x20u
#define CMD_RDID        0x9Fu
#define SR_WIP_BIT      0x01u

static SPI_HandleTypeDef s_hspi;
#ifndef GARADGET_BOOTLOADER
static StaticSemaphore_t s_mutex_buf;
static SemaphoreHandle_t s_mutex = NULL;
#endif
static uint32_t          s_jedec_id = 0;
static bool              s_ready = false;

static inline void cs_low(void) {
    HAL_GPIO_WritePin(P1_SFLASH_PORT, P1_SFLASH_CS_PIN, GPIO_PIN_RESET);
}

static inline void cs_high(void) {
    HAL_GPIO_WritePin(P1_SFLASH_PORT, P1_SFLASH_CS_PIN, GPIO_PIN_SET);
}

static void lock_bus(void) {
#ifndef GARADGET_BOOTLOADER
    if (s_mutex != NULL && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
    }
#endif
}

static void unlock_bus(void) {
#ifndef GARADGET_BOOTLOADER
    if (s_mutex != NULL && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xSemaphoreGive(s_mutex);
    }
#endif
}

static bool spi_tx(const uint8_t* data, size_t len) {
    return HAL_SPI_Transmit(&s_hspi, (uint8_t*)data, (uint16_t)len, 250) == HAL_OK;
}

static bool spi_rx(uint8_t* data, size_t len) {
    return HAL_SPI_Receive(&s_hspi, data, (uint16_t)len, 250) == HAL_OK;
}

static bool wait_wip_clear(uint32_t timeout_ms) {
    const uint32_t start = HAL_GetTick();
    uint8_t cmd = CMD_RDSR;
    uint8_t sr = SR_WIP_BIT;

    while ((HAL_GetTick() - start) < timeout_ms) {
        p1_iwdg_feed();
        cs_low();
        const bool ok = spi_tx(&cmd, 1) && spi_rx(&sr, 1);
        cs_high();
        if (!ok) {
            return false;
        }
        if ((sr & SR_WIP_BIT) == 0u) {
            return true;
        }
#ifndef GARADGET_BOOTLOADER
        if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
#endif
    }
    return false;
}

static bool write_enable(void) {
    uint8_t cmd = CMD_WREN;
    cs_low();
    const bool ok = spi_tx(&cmd, 1);
    cs_high();
    return ok;
}

bool sflash_init(void) {
#ifndef GARADGET_BOOTLOADER
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
    }
#endif

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_SPI2_CLK_ENABLE();

    /* CS = PB12 (output push-pull, idle HIGH) */
    cs_high();
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin   = P1_SFLASH_CS_PIN;
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(P1_SFLASH_PORT, &gpio);

    /* SCK=PB13, MISO=PB14, MOSI=PB15 -> AF5 SPI2 */
    gpio.Pin       = P1_SFLASH_SCK_PIN | P1_SFLASH_MISO_PIN | P1_SFLASH_MOSI_PIN;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_HIGH;
    gpio.Alternate = GPIO_AF5_SPI2;
    HAL_GPIO_Init(P1_SFLASH_PORT, &gpio);

    /* APB1 = 30 MHz -> /4 = 7.5 MHz SPI clock */
    s_hspi.Instance               = P1_SFLASH_SPI;
    s_hspi.Init.Mode              = SPI_MODE_MASTER;
    s_hspi.Init.Direction         = SPI_DIRECTION_2LINES;
    s_hspi.Init.DataSize          = SPI_DATASIZE_8BIT;
    s_hspi.Init.CLKPolarity       = SPI_POLARITY_LOW;
    s_hspi.Init.CLKPhase          = SPI_PHASE_1EDGE;
    s_hspi.Init.NSS               = SPI_NSS_SOFT;
    s_hspi.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_4;
    s_hspi.Init.FirstBit          = SPI_FIRSTBIT_MSB;
    s_hspi.Init.TIMode            = SPI_TIMODE_DISABLE;
    s_hspi.Init.CRCCalculation    = SPI_CRCCALCULATION_DISABLE;
    s_hspi.Init.CRCPolynomial     = 7;

    if (HAL_SPI_Init(&s_hspi) != HAL_OK) {
        s_ready = false;
        return false;
    }

    uint8_t cmd = CMD_RDID;
    uint8_t id[3] = {0, 0, 0};
    cs_low();
    const bool ok = spi_tx(&cmd, 1) && spi_rx(id, 3);
    cs_high();

    if (!ok) {
        s_ready = false;
        return false;
    }

    s_jedec_id = ((uint32_t)id[0] << 16) | ((uint32_t)id[1] << 8) | (uint32_t)id[2];
    /* Valid NOR flash JEDEC ID must be neither 0x000000 nor 0xFFFFFF */
    s_ready = (s_jedec_id != 0x000000u && s_jedec_id != 0xFFFFFFu);
    return s_ready;
}

bool sflash_is_ready(void) {
    return s_ready;
}

uint32_t sflash_jedec_id(void) {
    return s_jedec_id;
}

bool sflash_read(uint32_t addr, void* dst, size_t len) {
    if (!s_ready || dst == NULL || len == 0 || addr + len > P1_SFLASH_TOTAL_BYTES) {
        return false;
    }
    lock_bus();
    bool ok = wait_wip_clear(500);
    if (ok) {
        uint8_t hdr[4] = {
            CMD_READ,
            (uint8_t)((addr >> 16) & 0xFFu),
            (uint8_t)((addr >> 8)  & 0xFFu),
            (uint8_t)(addr & 0xFFu),
        };
        cs_low();
        ok = spi_tx(hdr, 4) && spi_rx((uint8_t*)dst, len);
        cs_high();
    }
    unlock_bus();
    return ok;
}

bool sflash_write(uint32_t addr, const void* src, size_t len) {
    if (!s_ready || src == NULL || len == 0 || addr + len > P1_SFLASH_TOTAL_BYTES) {
        return false;
    }

    const uint8_t* p = (const uint8_t*)src;
    size_t remaining = len;
    uint32_t cur = addr;

    lock_bus();
    bool ok = true;
    while (remaining > 0 && ok) {
        const size_t page_off = cur % P1_SFLASH_PAGE_SIZE;
        size_t chunk = P1_SFLASH_PAGE_SIZE - page_off;
        if (chunk > remaining) {
            chunk = remaining;
        }

        ok = wait_wip_clear(500) && write_enable();
        if (ok) {
            uint8_t hdr[4] = {
                CMD_PP,
                (uint8_t)((cur >> 16) & 0xFFu),
                (uint8_t)((cur >> 8)  & 0xFFu),
                (uint8_t)(cur & 0xFFu),
            };
            cs_low();
            ok = spi_tx(hdr, 4) && spi_tx(p, chunk);
            cs_high();
        }
        if (ok) {
            ok = wait_wip_clear(500);
        }

        cur += chunk;
        p += chunk;
        remaining -= chunk;
    }
    unlock_bus();
    return ok;
}

bool sflash_erase_sector(uint32_t addr) {
    if (!s_ready || (addr % P1_SFLASH_SECTOR_SIZE) != 0u || addr >= P1_SFLASH_TOTAL_BYTES) {
        return false;
    }

    lock_bus();
    bool ok = wait_wip_clear(500) && write_enable();
    if (ok) {
        uint8_t hdr[4] = {
            CMD_SE_4K,
            (uint8_t)((addr >> 16) & 0xFFu),
            (uint8_t)((addr >> 8)  & 0xFFu),
            (uint8_t)(addr & 0xFFu),
        };
        cs_low();
        ok = spi_tx(hdr, 4);
        cs_high();
    }
    if (ok) {
        ok = wait_wip_clear(1000);
    }
    unlock_bus();
    return ok;
}
