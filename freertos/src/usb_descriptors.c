#include "tusb.h"
#include "p1_board.h"

#include <string.h>

/* Particle P1 USB CDC VID/PID (same family as Device OS so host udev rules match) */
#define USB_VID  0x2B04
#define USB_PID  0xC008
#define USB_BCD  0x0200

static const tusb_desc_device_t s_desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = USB_BCD,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = USB_PID,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01
};

uint8_t const* tud_descriptor_device_cb(void) {
    return (uint8_t const*)&s_desc_device;
}

enum {
    ITF_NUM_CDC = 0,
    ITF_NUM_CDC_DATA,
    ITF_NUM_TOTAL
};

#define EPNUM_CDC_NOTIF   0x81
#define EPNUM_CDC_OUT     0x02
#define EPNUM_CDC_IN      0x82
#define CONFIG_TOTAL_LEN  (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)

static uint8_t const s_desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
};

uint8_t const* tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return s_desc_configuration;
}

enum {
    STRID_LANGID = 0,
    STRID_MANUFACTURER,
    STRID_PRODUCT,
    STRID_SERIAL,
    STRID_CDC_ITF,
};

static char const* const s_string_desc[] = {
    (const char[]){ 0x09, 0x04 }, /* English (US) */
    "Garadget Local",
    "Garadget P1 (FreeRTOS)",
    NULL,                         /* Populated dynamically from STM32 96-bit UID */
    "Garadget Serial Console",
};

static uint16_t s_desc_str[33];

uint16_t const* tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    size_t chr_count = 0;

    if (index == STRID_LANGID) {
        memcpy(&s_desc_str[1], s_string_desc[0], 2);
        chr_count = 1;
    } else if (index == STRID_SERIAL) {
        char uid[25];
        p1_unique_id_hex(uid);
        chr_count = 24;
        for (size_t i = 0; i < chr_count; ++i) {
            s_desc_str[1 + i] = (uint16_t)uid[i];
        }
    } else {
        if (index >= (sizeof(s_string_desc) / sizeof(s_string_desc[0])) || s_string_desc[index] == NULL) {
            return NULL;
        }
        const char* str = s_string_desc[index];
        chr_count = strlen(str);
        if (chr_count > 31) {
            chr_count = 31;
        }
        for (size_t i = 0; i < chr_count; ++i) {
            s_desc_str[1 + i] = (uint16_t)str[i];
        }
    }

    s_desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2u * chr_count + 2u));
    return s_desc_str;
}

/* 1200-baud touch-to-DFU: matches Particle CLI / stty -F /dev/ttyACM0 1200 */
void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const* p_line_coding) {
    (void)itf;
    if (p_line_coding && p_line_coding->bit_rate == 1200u) {
        p1_enter_dfu();
    }
}
