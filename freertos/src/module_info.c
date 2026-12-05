#include <stdint.h>
#include "p1_board.h"

/* Particle P1 bootloader module header (exact 24-byte layout from dynalib/inc/module_info.h).
 * Placed at 0x08020184 immediately after the 97-entry STM32F205 vector table so Particle's
 * untouched DFU bootloader accepts and boots this monolithic FreeRTOS image cleanly. */

typedef struct __attribute__((packed)) {
    uint8_t  module_function;
    uint8_t  module_index;
    uint16_t module_version;
} p1_module_dep_t;

typedef struct __attribute__((packed)) {
    const void*     module_start_address;
    const void*     module_end_address;
    uint8_t         reserved;
    uint8_t         flags;
    uint16_t        module_version;
    uint16_t        platform_id;
    uint8_t         module_function;
    uint8_t         module_index;
    p1_module_dep_t dependency;
    p1_module_dep_t dependency2;
} p1_module_info_t;

_Static_assert(sizeof(p1_module_info_t) == 24, "p1_module_info_t must be exactly 24 bytes");

extern const uint8_t _module_start[];
extern const uint8_t _module_end[];

__attribute__((section(".module_info"), used))
const p1_module_info_t g_p1_module_info = {
    .module_start_address = _module_start,
    .module_end_address   = _module_end,
    .reserved             = 0,
    .flags                = 0,
    .module_version       =
#ifdef GARADGET_BOOTLOADER
        1002,                                /* >= 1002: Stage-2 boot v2 (A/B ctrl sectors + 2 trial boots) */
#else
        1000,                                /* >= 0.7.0 so bootloader 5s IWDG safety stays active */
#endif
    .platform_id          = P1_PLATFORM_ID,  /* 8 = Particle P1 */
    .module_function      = 3,               /* MODULE_FUNCTION_MONO_FIRMWARE */
    .module_index         = 0,
    .dependency           = { 0, 0, 0 },
    .dependency2          = { 0, 0, 0 },
};
