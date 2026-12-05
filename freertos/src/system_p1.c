#include "p1_board.h"

#include "stm32f2xx_hal.h"
#include "FreeRTOS.h"
#include "task.h"
#include "tusb.h"

#include <stddef.h>
#include <stdio.h>

#define P1_FAULT_TAG_ASSERT      0xFA010000u
#define P1_FAULT_TAG_STACK       0xFA020000u
#define P1_FAULT_TAG_HARDFAULT   0xFA030000u
#define P1_FAULT_TAG_MEMMANAGE   0xFA040000u
#define P1_FAULT_TAG_BUSFAULT    0xFA050000u
#define P1_FAULT_TAG_USAGEFAULT  0xFA060000u
#define P1_FAULT_TAG_MASK        0xFFFF0000u

static uint32_t s_reset_csr = 0;
static uint32_t s_last_fault_code = 0;
static uint32_t s_last_fault_info = 0;

static RNG_HandleTypeDef s_hrng;
static TIM_HandleTypeDef s_htim2;
static ADC_HandleTypeDef s_hadc1;
static bool s_rng_ready = false;
static bool s_pwm_ready = false;
static bool s_adc_ready = false;

static void dwt_init(void) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

/* Override weak STM32 HAL tick hooks so FreeRTOS owns SysTick cleanly */
HAL_StatusTypeDef HAL_InitTick(uint32_t TickPriority) {
    (void)TickPriority;
    return HAL_OK;
}

uint32_t HAL_GetTick(void) {
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        return (uint32_t)xTaskGetTickCount();
    }
    const uint32_t cycles_per_ms = (SystemCoreClock >= 1000u) ? (SystemCoreClock / 1000u) : 16000u;
    return DWT->CYCCNT / cycles_per_ms;
}

void HAL_Delay(uint32_t Delay) {
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        vTaskDelay(pdMS_TO_TICKS(Delay));
        return;
    }
    const uint32_t start = HAL_GetTick();
    while ((HAL_GetTick() - start) < Delay) {
        p1_iwdg_feed();
    }
}

void p1_iwdg_feed(void) {
    IWDG->KR = 0xAAAAu;
}

void p1_set_relay(bool active) {
    HAL_GPIO_WritePin(P1_PIN_RELAY_PORT, P1_PIN_RELAY_PIN, active ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void p1_set_laser(bool active) {
    HAL_GPIO_WritePin(P1_PIN_LASER_PORT, P1_PIN_LASER_PIN, active ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void p1_relay_force_off(void) {
    p1_set_relay(false);
}

void p1_laser_force_off(void) {
    p1_set_laser(false);
}

void p1_early_safety_init(void) {
    /* Ensure interrupts vector to our firmware at 0x08040000 */
    SCB->VTOR = P1_APP_FLASH_BASE;
    p1_iwdg_feed();
    dwt_init();

    /* Capture hardware reset flags + any persisted software fault code from previous boot */
    s_reset_csr = RCC->CSR;
    RCC->CSR |= RCC_CSR_RMVF;
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
    s_last_fault_code = RTC->BKP2R;
    s_last_fault_info = RTC->BKP3R;
    RTC->BKP2R = 0u;
    RTC->BKP3R = 0u;
    HAL_PWR_DisableBkUpAccess();

    /* Force Relay (PB4 / NJTRST) and Laser (PB5) to push-pull LOW immediately */
    __HAL_RCC_GPIOB_CLK_ENABLE();
    HAL_GPIO_WritePin(P1_PIN_RELAY_PORT, P1_PIN_RELAY_PIN | P1_PIN_LASER_PIN, GPIO_PIN_RESET);

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin   = P1_PIN_RELAY_PIN | P1_PIN_LASER_PIN;
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_PULLDOWN;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOB, &gpio);
}

void p1_clock_init(void) {
    /* Configure NVIC to 4 preemption priority bits, 0 subpriority bits (required by FreeRTOS) */
    HAL_NVIC_SetPriorityGrouping(NVIC_PRIORITYGROUP_4);

    /* Switch safely to HSI first in case the bootloader left PLL running */
    RCC_ClkInitTypeDef clk_hsi = {0};
    clk_hsi.ClockType      = RCC_CLOCKTYPE_SYSCLK;
    clk_hsi.SYSCLKSource   = RCC_SYSCLKSOURCE_HSI;
    HAL_RCC_ClockConfig(&clk_hsi, FLASH_LATENCY_0);

    /* Particle P1 (WM-N-BM-14): 26 MHz HSE -> VCO=240 MHz -> SYSCLK=120 MHz, USB/SDIO/RNG=48 MHz */
    RCC_OscInitTypeDef osc = {0};
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    osc.HSEState       = RCC_HSE_ON;
    osc.PLL.PLLState   = RCC_PLL_ON;
    osc.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
    osc.PLL.PLLM       = 26;
    osc.PLL.PLLN       = 240;
    osc.PLL.PLLP       = RCC_PLLP_DIV2;
    osc.PLL.PLLQ       = 5;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
        p1_enter_dfu();
    }

    RCC_ClkInitTypeDef clk = {0};
    clk.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                         RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;  /* 120 MHz */
    clk.APB1CLKDivider = RCC_HCLK_DIV4;    /*  30 MHz (TIM2 clock = 60 MHz) */
    clk.APB2CLKDivider = RCC_HCLK_DIV2;    /*  60 MHz (ADC1 clock = 15 MHz @ /4) */
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_3) != HAL_OK) {
        p1_enter_dfu();
    }

    __HAL_FLASH_PREFETCH_BUFFER_ENABLE();
    __HAL_FLASH_INSTRUCTION_CACHE_ENABLE();
    __HAL_FLASH_DATA_CACHE_ENABLE();
    SystemCoreClockUpdate();
    p1_iwdg_feed();
}

void p1_gpio_init(void) {
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_TIM2_CLK_ENABLE();

    /* RGB LED (PA1=TIM2_CH2 Red, PA2=TIM2_CH3 Green, PA3=TIM2_CH4 Blue), active LOW */
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin       = P1_LED_RED_PIN | P1_LED_GREEN_PIN | P1_LED_BLUE_PIN;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = GPIO_AF1_TIM2;
    HAL_GPIO_Init(P1_LED_PORT, &gpio);

    /* TIM2 clock = 60 MHz; prescaler = 234 -> ~256.4 kHz; ARR = 255 -> ~1.0 kHz PWM */
    s_htim2.Instance               = TIM2;
    s_htim2.Init.Prescaler         = 234;
    s_htim2.Init.CounterMode       = TIM_COUNTERMODE_UP;
    s_htim2.Init.Period            = 255;
    s_htim2.Init.ClockDivision     = TIM_CLOCKDIVISION_DIV1;
    s_htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;

    if (HAL_TIM_PWM_Init(&s_htim2) == HAL_OK) {
        TIM_OC_InitTypeDef oc = {0};
        oc.OCMode     = TIM_OCMODE_PWM1;
        oc.Pulse      = 255; /* Common-anode active LOW: 255/255 HIGH = LED OFF */
        oc.OCPolarity = TIM_OCPOLARITY_HIGH;
        oc.OCFastMode = TIM_OCFAST_DISABLE;

        HAL_TIM_PWM_ConfigChannel(&s_htim2, &oc, TIM_CHANNEL_2);
        HAL_TIM_PWM_ConfigChannel(&s_htim2, &oc, TIM_CHANNEL_3);
        HAL_TIM_PWM_ConfigChannel(&s_htim2, &oc, TIM_CHANNEL_4);

        HAL_TIM_PWM_Start(&s_htim2, TIM_CHANNEL_2);
        HAL_TIM_PWM_Start(&s_htim2, TIM_CHANNEL_3);
        HAL_TIM_PWM_Start(&s_htim2, TIM_CHANNEL_4);
        s_pwm_ready = true;
    }

    /* Mode / Setup Button ("M") on PC7 — active LOW with internal pull-up */
    gpio.Pin       = P1_BTN_PIN;
    gpio.Mode      = GPIO_MODE_INPUT;
    gpio.Pull      = GPIO_PULLUP;
    gpio.Speed     = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = 0;
    HAL_GPIO_Init(P1_BTN_PORT, &gpio);
}

void p1_adc_init(void) {
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_ADC1_CLK_ENABLE();

    /* PC5 = A0 photoresistor -> ADC1_IN15 */
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin  = P1_PIN_PHOTO_PIN;
    gpio.Mode = GPIO_MODE_ANALOG;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(P1_PIN_PHOTO_PORT, &gpio);

    s_hadc1.Instance                   = ADC1;
    s_hadc1.Init.ClockPrescaler        = ADC_CLOCK_SYNC_PCLK_DIV4; /* 60 MHz / 4 = 15 MHz */
    s_hadc1.Init.Resolution            = ADC_RESOLUTION_12B;
    s_hadc1.Init.ScanConvMode          = DISABLE;
    s_hadc1.Init.ContinuousConvMode    = DISABLE;
    s_hadc1.Init.DiscontinuousConvMode = DISABLE;
    s_hadc1.Init.ExternalTrigConvEdge  = ADC_EXTERNALTRIGCONVEDGE_NONE;
    s_hadc1.Init.ExternalTrigConv      = ADC_SOFTWARE_START;
    s_hadc1.Init.DataAlign             = ADC_DATAALIGN_RIGHT;
    s_hadc1.Init.NbrOfConversion       = 1;
    s_hadc1.Init.DMAContinuousRequests = DISABLE;
    s_hadc1.Init.EOCSelection          = ADC_EOC_SINGLE_CONV;

    if (HAL_ADC_Init(&s_hadc1) == HAL_OK) {
        ADC_ChannelConfTypeDef ch = {0};
        ch.Channel      = ADC_CHANNEL_15;
        ch.Rank         = 1;
        ch.SamplingTime = ADC_SAMPLETIME_84CYCLES;
        s_adc_ready = (HAL_ADC_ConfigChannel(&s_hadc1, &ch) == HAL_OK);
    }
}

uint16_t p1_adc_read_photo(void) {
    if (!s_adc_ready) {
        return 0;
    }
    if (HAL_ADC_Start(&s_hadc1) != HAL_OK) {
        return 0;
    }
    uint16_t val = 0;
    if (HAL_ADC_PollForConversion(&s_hadc1, 10) == HAL_OK) {
        val = (uint16_t)(HAL_ADC_GetValue(&s_hadc1) & 0x0FFFu);
    }
    HAL_ADC_Stop(&s_hadc1);
    return val;
}

void p1_switch_configure(bool enable_pullup) {
    __HAL_RCC_GPIOB_CLK_ENABLE();
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin   = P1_PIN_SWITCH_PIN;
    gpio.Mode  = enable_pullup ? GPIO_MODE_INPUT : GPIO_MODE_ANALOG;
    gpio.Pull  = enable_pullup ? GPIO_PULLUP : GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(P1_PIN_SWITCH_PORT, &gpio);
}

bool p1_switch_read_low(void) {
    return HAL_GPIO_ReadPin(P1_PIN_SWITCH_PORT, P1_PIN_SWITCH_PIN) == GPIO_PIN_RESET;
}

void p1_usb_init(void) {
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    __HAL_RCC_USB_OTG_FS_CLK_ENABLE();

    /* PA11 (DM) and PA12 (DP) -> AF10 OTG_FS */
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin       = P1_USB_DM_PIN | P1_USB_DP_PIN;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF10_OTG_FS;
    HAL_GPIO_Init(P1_USB_PORT, &gpio);

    /* Disable VBUS sensing (PA9 is UART1_TX on BM-14, not VBUS) */
    USB_OTG_FS->GCCFG &= ~(USB_OTG_GCCFG_VBUSBSEN | USB_OTG_GCCFG_VBUSASEN);
    USB_OTG_FS->GCCFG |= USB_OTG_GCCFG_NOVBUSSENS;

    /* Priority 6 is >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY (5) */
    HAL_NVIC_SetPriority(OTG_FS_IRQn, 6, 0);
    HAL_NVIC_EnableIRQ(OTG_FS_IRQn);
}

void p1_rng_init(void) {
    __HAL_RCC_RNG_CLK_ENABLE();
    s_hrng.Instance = RNG;
    s_rng_ready = (HAL_RNG_Init(&s_hrng) == HAL_OK);
}

void p1_heap_prime(void) {
    /* Force FreeRTOS heap_4 lazy init so xPortGetFreeHeapSize() reports accurate headroom */
    void* p = pvPortMalloc(1);
    if (p != NULL) {
        vPortFree(p);
    }
}

bool p1_rng_read32(uint32_t* out) {
    if (!s_rng_ready || out == NULL) {
        return false;
    }
    return HAL_RNG_GenerateRandomNumber(&s_hrng, out) == HAL_OK;
}

void p1_rgb_set_pwm(uint8_t r, uint8_t g, uint8_t b) {
    if (!s_pwm_ready) {
        return;
    }
    /* Common-anode active LOW: 0 = fully OFF (CCR=256 > ARR=255 -> 100% HIGH), 255 = fully ON (CCR=0 -> LOW) */
    __HAL_TIM_SET_COMPARE(&s_htim2, TIM_CHANNEL_2, (r == 0u) ? 256u : (uint32_t)(255u - r));
    __HAL_TIM_SET_COMPARE(&s_htim2, TIM_CHANNEL_3, (g == 0u) ? 256u : (uint32_t)(255u - g));
    __HAL_TIM_SET_COMPARE(&s_htim2, TIM_CHANNEL_4, (b == 0u) ? 256u : (uint32_t)(255u - b));
}

void p1_rgb_set(bool r, bool g, bool b) {
    p1_rgb_set_pwm(r ? 255u : 0u, g ? 255u : 0u, b ? 255u : 0u);
}

bool p1_button_pressed(void) {
    return HAL_GPIO_ReadPin(P1_BTN_PORT, P1_BTN_PIN) == GPIO_PIN_RESET;
}

static void write_bkp_dr1(uint16_t val) {
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
    RTC->BKP1R = val;
    HAL_PWR_DisableBkUpAccess();
}

void p1_clear_boot_retry_counter(void) {
    write_bkp_dr1(P1_BKP_BOOT_OK);
}

void p1_enter_dfu(void) {
    p1_relay_force_off();
    p1_laser_force_off();
    p1_rgb_set(true, true, false); /* Yellow cue */
    __disable_irq();
    write_bkp_dr1(P1_BKP_ENTER_DFU_REQUEST);
    NVIC_SystemReset();
    for (;;) {}
}

void p1_reboot(void) {
    p1_relay_force_off();
    p1_laser_force_off();
    __disable_irq();
    NVIC_SystemReset();
    for (;;) {}
}

void p1_unique_id_hex(char out[25]) {
    /* Lowercase hex matches Particle Device OS System.deviceID() byte-for-byte
     * so Home Assistant MQTT Discovery reuses the exact same device & entity IDs. */
    static const char kHex[] = "0123456789abcdef";
    const uint8_t* uid = (const uint8_t*)P1_STM32_UID_BASE;
    for (int i = 0; i < 12; ++i) {
        out[i * 2]     = kHex[(uid[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = kHex[uid[i] & 0x0Fu];
    }
    out[24] = '\0';
}

void p1_runtime_stats_init(void) {
    /* TIM5 is a 32-bit hardware up-counter on APB1 (60 MHz timer clock):
     * PSC = 5999 -> 10 kHz (100 us per tick, wraps every 4.97 days, 0% CPU overhead). */
    __HAL_RCC_TIM5_CLK_ENABLE();
    TIM5->CR1 = 0u;
    TIM5->PSC = 5999u;
    TIM5->ARR = 0xFFFFFFFFu;
    TIM5->CNT = 0u;
    TIM5->EGR = TIM_EGR_UG;
    TIM5->CR1 = TIM_CR1_CEN;
}

uint32_t p1_runtime_stats_counter(void) {
    return TIM5->CNT;
}

/* ============================================================================
 * Interrupt handlers & FreeRTOS safety / static allocation hooks
 * ============================================================================ */

void OTG_FS_IRQHandler(void) {
    tud_int_handler(0);
}

void p1_reset_reason_str(char* out, uint32_t cap) {
    if (!out || cap == 0u) return;
    const uint32_t tag = s_last_fault_code & P1_FAULT_TAG_MASK;
    if (tag == P1_FAULT_TAG_ASSERT) {
        snprintf(out, cap, "ASSERT (line=%lu)", (unsigned long)s_last_fault_info);
    } else if (tag == P1_FAULT_TAG_STACK) {
        snprintf(out, cap, "STACK_OVERFLOW (0x%08lX)", (unsigned long)s_last_fault_info);
    } else if (tag == P1_FAULT_TAG_HARDFAULT) {
        snprintf(out, cap, "HARDFAULT (CFSR=0x%08lX)", (unsigned long)s_last_fault_info);
    } else if (tag == P1_FAULT_TAG_MEMMANAGE) {
        snprintf(out, cap, "MEMMANAGE (CFSR=0x%08lX)", (unsigned long)s_last_fault_info);
    } else if (tag == P1_FAULT_TAG_BUSFAULT) {
        snprintf(out, cap, "BUSFAULT (CFSR=0x%08lX)", (unsigned long)s_last_fault_info);
    } else if (tag == P1_FAULT_TAG_USAGEFAULT) {
        snprintf(out, cap, "USAGEFAULT (CFSR=0x%08lX)", (unsigned long)s_last_fault_info);
    } else if (s_reset_csr & RCC_CSR_IWDGRSTF) {
        snprintf(out, cap, "IWDG_WATCHDOG");
    } else if (s_reset_csr & RCC_CSR_SFTRSTF) {
        snprintf(out, cap, "SW_RESET");
    } else if (s_reset_csr & RCC_CSR_PORRSTF) {
        snprintf(out, cap, "POWER_ON");
    } else if (s_reset_csr & RCC_CSR_BORRSTF) {
        snprintf(out, cap, "BROWNOUT");
    } else if (s_reset_csr & RCC_CSR_PINRSTF) {
        snprintf(out, cap, "PIN_RESET");
    } else {
        snprintf(out, cap, "OTHER (CSR=0x%08lX)", (unsigned long)s_reset_csr);
    }
}

static void record_fault_and_reset(uint32_t tag, uint32_t info) {
    p1_relay_force_off();
    p1_laser_force_off();
    p1_rgb_set(true, false, false); /* Solid red before reset */
    __disable_irq();
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
    RTC->BKP2R = tag;
    RTC->BKP3R = info;
    HAL_PWR_DisableBkUpAccess();
    NVIC_SystemReset();
    for (;;) {}
}

void p1_assert_failed(const char* file, int line) {
    (void)file;
    record_fault_and_reset(P1_FAULT_TAG_ASSERT, (uint32_t)line);
}

void HardFault_Handler(void) {
    record_fault_and_reset(P1_FAULT_TAG_HARDFAULT, SCB->CFSR);
}

void MemManage_Handler(void) { record_fault_and_reset(P1_FAULT_TAG_MEMMANAGE, SCB->CFSR); }
void BusFault_Handler(void)  { record_fault_and_reset(P1_FAULT_TAG_BUSFAULT, SCB->CFSR); }
void UsageFault_Handler(void){ record_fault_and_reset(P1_FAULT_TAG_USAGEFAULT, SCB->CFSR); }

void vApplicationStackOverflowHook(TaskHandle_t xTask, char* pcTaskName) {
    (void)xTask;
    uint32_t tag = 0;
    if (pcTaskName != NULL) {
        for (int i = 0; i < 4 && pcTaskName[i] != '\0'; ++i) {
            tag = (tag << 8) | (uint8_t)pcTaskName[i];
        }
    }
    record_fault_and_reset(P1_FAULT_TAG_STACK, tag);
}

/* FreeRTOS static memory for Idle & Timer tasks */
static StaticTask_t s_idle_tcb;
static StackType_t  s_idle_stack[configMINIMAL_STACK_SIZE];

void vApplicationGetIdleTaskMemory(StaticTask_t** ppxIdleTaskTCBBuffer,
                                   StackType_t**  ppxIdleTaskStackBuffer,
                                   configSTACK_DEPTH_TYPE* pulIdleTaskStackSize) {
    *ppxIdleTaskTCBBuffer   = &s_idle_tcb;
    *ppxIdleTaskStackBuffer = s_idle_stack;
    *pulIdleTaskStackSize   = configMINIMAL_STACK_SIZE;
}

static StaticTask_t s_timer_tcb;
static StackType_t  s_timer_stack[configTIMER_TASK_STACK_DEPTH];

void vApplicationGetTimerTaskMemory(StaticTask_t** ppxTimerTaskTCBBuffer,
                                    StackType_t**  ppxTimerTaskStackBuffer,
                                    configSTACK_DEPTH_TYPE* pulTimerTaskStackSize) {
    *ppxTimerTaskTCBBuffer   = &s_timer_tcb;
    *ppxTimerTaskStackBuffer = s_timer_stack;
    *pulTimerTaskStackSize   = configTIMER_TASK_STACK_DEPTH;
}
