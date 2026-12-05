#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Particle P1 (USI WM-N-BM-14 / STM32F205RGY6 + BCM43362) Hardware Map
 * Verified against Particle Device OS 3.3.1 (PLATFORM_ID = 8)
 * ============================================================================ */

#define P1_PLATFORM_ID               8u
#ifndef P1_APP_FLASH_BASE
#define P1_APP_FLASH_BASE            0x08040000UL
#endif
#define P1_BOOT_FLASH_BASE           0x08020000UL
#define P1_HSE_HZ                    26000000UL  /* 26 MHz crystal on WM-N-BM-14 */
#define P1_SYSCLK_HZ                 120000000UL /* PLL: 26/26 * 240 / 2 = 120 MHz */
#define P1_USB_SDIO_RNG_HZ           48000000UL  /* PLLQ: 240 / 5 = 48 MHz */

/* Particle DFU Bootloader contract (RTC->BKP1R) */
#define P1_BKP_BOOT_OK               0xFFFFu
#define P1_BKP_ENTER_DFU_REQUEST     0xEDFAu     /* ENTER_DFU_APP_REQUEST */

/* STM32F205 96-bit factory Unique Device ID */
#define P1_STM32_UID_BASE            0x1FFF7A10UL

/* RGB Status LED (common-anode -> ACTIVE LOW, TIM2 CH2/CH3/CH4 AF1) */
#define P1_LED_PORT                  GPIOA
#define P1_LED_RED_PIN               GPIO_PIN_1  /* PA1 (TIM2_CH2) */
#define P1_LED_GREEN_PIN             GPIO_PIN_2  /* PA2 (TIM2_CH3) */
#define P1_LED_BLUE_PIN              GPIO_PIN_3  /* PA3 (TIM2_CH4) */

/* Setup / Mode Button ("M") -> internal pull-up, ACTIVE LOW */
#define P1_BTN_PORT                  GPIOC
#define P1_BTN_PIN                   GPIO_PIN_7  /* PC7 */

/* Garadget Application Pins (matches src/version.h) */
#define P1_PIN_SWITCH_PORT           GPIOB
#define P1_PIN_SWITCH_PIN            GPIO_PIN_7  /* D0 = PB7 (Dry-contact switch) */
#define P1_PIN_LASER_PORT            GPIOB
#define P1_PIN_LASER_PIN             GPIO_PIN_5  /* D2 = PB5 (Laser emitter, active HIGH) */
#define P1_PIN_RELAY_PORT            GPIOB
#define P1_PIN_RELAY_PIN             GPIO_PIN_4  /* D3 = PB4 (Opener relay, active HIGH, NJTRST at reset) */
#define P1_PIN_PHOTO_PORT            GPIOC
#define P1_PIN_PHOTO_PIN             GPIO_PIN_5  /* A0 = PC5 (ADC1_IN15) */

/* External 1 MB SPI NOR Flash (MX25L8006E on SPI2) */
#define P1_SFLASH_SPI                SPI2
#define P1_SFLASH_PORT               GPIOB
#define P1_SFLASH_CS_PIN             GPIO_PIN_12 /* PB12 */
#define P1_SFLASH_SCK_PIN            GPIO_PIN_13 /* PB13 (AF5) */
#define P1_SFLASH_MISO_PIN           GPIO_PIN_14 /* PB14 (AF5) */
#define P1_SFLASH_MOSI_PIN           GPIO_PIN_15 /* PB15 (AF5) */

/* USB OTG FS (BM-14 / P1 uses OTG_FS, VBUS sensing disabled) */
#define P1_USB_PORT                  GPIOA
#define P1_USB_DM_PIN                GPIO_PIN_11 /* PA11 (AF10) */
#define P1_USB_DP_PIN                GPIO_PIN_12 /* PA12 (AF10) */

/* Board initialization & safety API */
void     p1_early_safety_init(void);
void     p1_clock_init(void);
void     p1_gpio_init(void);
void     p1_adc_init(void);
void     p1_usb_init(void);
void     p1_rng_init(void);
void     p1_heap_prime(void);

void     p1_iwdg_feed(void);
void     p1_clear_boot_retry_counter(void);
void     p1_enter_dfu(void) __attribute__((noreturn));
void     p1_reboot(void) __attribute__((noreturn));

void     p1_set_relay(bool active);
void     p1_set_laser(bool active);
void     p1_relay_force_off(void);
void     p1_laser_force_off(void);

void     p1_switch_configure(bool enable_pullup);
bool     p1_switch_read_low(void);
uint16_t p1_adc_read_photo(void);

void     p1_rgb_set_pwm(uint8_t r, uint8_t g, uint8_t b);
void     p1_rgb_set(bool r, bool g, bool b);
bool     p1_button_pressed(void);
bool     p1_rng_read32(uint32_t* out);
void     p1_unique_id_hex(char out[25]);
void     p1_reset_reason_str(char* out, uint32_t cap);

/* Hardware 32-bit TIM5 10 kHz counter for FreeRTOS runtime CPU profiling */
void     p1_runtime_stats_init(void);
uint32_t p1_runtime_stats_counter(void);

#ifdef __cplusplus
}
#endif
