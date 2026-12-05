#pragma once

/* TinyUSB 0.21.0 configuration for Particle P1 (STM32F205 USB_OTG_FS + FreeRTOS) */

#define CFG_TUSB_MCU                 OPT_MCU_STM32F2
#define CFG_TUSB_OS                  OPT_OS_FREERTOS
#define CFG_TUSB_DEBUG               0

/* Use OTG_FS (rhport 0) in Full-Speed Device mode */
#define CFG_TUD_ENABLED              1
#define CFG_TUSB_RHPORT0_MODE        (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif
#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN           __attribute__((aligned(4)))
#endif

#define CFG_TUD_ENDPOINT0_SIZE       64

/* Enabled USB classes: CDC-ACM (USB Serial Console + 1200-baud DFU touch) */
#define CFG_TUD_CDC                  1
#define CFG_TUD_MSC                  0
#define CFG_TUD_HID                  0
#define CFG_TUD_MIDI                 0
#define CFG_TUD_VENDOR               0

#define CFG_TUD_CDC_RX_BUFSIZE       256
#define CFG_TUD_CDC_TX_BUFSIZE       512
#define CFG_TUD_CDC_EP_BUFSIZE       64
