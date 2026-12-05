#pragma once

/* STM32CubeF2 HAL configuration for Particle P1 (STM32F205RGY6, 26 MHz HSE) */

#define HAL_MODULE_ENABLED
#define HAL_CORTEX_MODULE_ENABLED
#define HAL_DMA_MODULE_ENABLED
#define HAL_FLASH_MODULE_ENABLED
#define HAL_GPIO_MODULE_ENABLED
#define HAL_IWDG_MODULE_ENABLED
#define HAL_PWR_MODULE_ENABLED
#define HAL_RCC_MODULE_ENABLED
#define HAL_RNG_MODULE_ENABLED
#define HAL_RTC_MODULE_ENABLED
#define HAL_SPI_MODULE_ENABLED
#define HAL_TIM_MODULE_ENABLED
#define HAL_ADC_MODULE_ENABLED

/* Particle P1 (USI WM-N-BM-14) uses a 26 MHz HSE crystal */
#if !defined(HSE_VALUE)
#define HSE_VALUE               ((uint32_t)26000000U)
#endif

#if !defined(HSE_STARTUP_TIMEOUT)
#define HSE_STARTUP_TIMEOUT     ((uint32_t)100U)
#endif

#if !defined(HSI_VALUE)
#define HSI_VALUE               ((uint32_t)16000000U)
#endif

#if !defined(LSI_VALUE)
#define LSI_VALUE               ((uint32_t)32000U)
#endif

#if !defined(LSE_VALUE)
#define LSE_VALUE               ((uint32_t)32768U)
#endif

#if !defined(LSE_STARTUP_TIMEOUT)
#define LSE_STARTUP_TIMEOUT     ((uint32_t)5000U)
#endif

#if !defined(EXTERNAL_CLOCK_VALUE)
#define EXTERNAL_CLOCK_VALUE    ((uint32_t)12288000U)
#endif

#define VDD_VALUE               ((uint32_t)3300U)
#define TICK_INT_PRIORITY       ((uint32_t)15U)
#define USE_RTOS                0U
#define PREFETCH_ENABLE         1U
#define INSTRUCTION_CACHE_ENABLE 1U
#define DATA_CACHE_ENABLE       1U

#define USE_HAL_ADC_REGISTER_CALLBACKS  0U
#define USE_HAL_RNG_REGISTER_CALLBACKS  0U
#define USE_HAL_RTC_REGISTER_CALLBACKS  0U
#define USE_HAL_SPI_REGISTER_CALLBACKS  0U
#define USE_HAL_TIM_REGISTER_CALLBACKS  0U

#include "stm32f2xx_hal_rcc.h"
#include "stm32f2xx_hal_gpio.h"
#include "stm32f2xx_hal_dma.h"
#include "stm32f2xx_hal_cortex.h"
#include "stm32f2xx_hal_flash.h"
#include "stm32f2xx_hal_iwdg.h"
#include "stm32f2xx_hal_pwr.h"
#include "stm32f2xx_hal_rng.h"
#include "stm32f2xx_hal_rtc.h"
#include "stm32f2xx_hal_spi.h"
#include "stm32f2xx_hal_tim.h"
#include "stm32f2xx_hal_adc.h"

#define assert_param(expr) ((void)0U)
