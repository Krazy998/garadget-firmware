/* Linker script for Particle P1 (STM32F205RGY6) running standalone FreeRTOS
 * behind Particle's untouched 16 KB USB DFU Bootloader at 0x08000000.
 *
 * Flash Map:
 *   0x08000000 - 0x08003FFF ( 16 KB, Sector 0)    : Particle DFU Bootloader (UNTOUCHED)
 *   0x08004000 - 0x0800BFFF ( 32 KB, Sectors 1-2) : Particle DCT1/DCT2      (UNTOUCHED)
 *   0x0800C000 - 0x0801FFFF ( 80 KB, Sectors 3-4) : Emulated EEPROM         (UNTOUCHED)
 *   0x08020000 - 0x080FFFFF (896 KB, Sectors 5-11): FreeRTOS Firmware       (THIS IMAGE)
 */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x08020000, LENGTH = 896K
    RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 128K
}

/* Particle bootloader checks ((*(uint32_t*)0x08020000) & 0x2FF10000) == 0x20000000.
 * 0x20020000 & 0x2FF10000 == 0x20000000 (PASS). */
_estack = ORIGIN(RAM) + LENGTH(RAM);

_Min_Heap_Size  = 0x400;  /* 1 KB newlib heap (FreeRTOS uses its own static/heap_4 pool) */
_Min_Stack_Size = 0x800;  /* 2 KB MSP stack for startup + interrupts */

SECTIONS
{
    .isr_vector 0x08020000 :
    {
        _module_start = .;
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } >FLASH

    /* Particle P1 bootloader locates module_info_t at exact offset 0x184 after
     * the 97-entry STM32F205 vector table (97 * 4 == 0x184). */
    .module_info 0x08020184 :
    {
        KEEP(*(.module_info))
        . = ALIGN(4);
    } >FLASH

    ASSERT(ADDR(.module_info) == 0x08020184, "module_info must sit at exact offset 0x184")
    ASSERT(SIZEOF(.module_info) == 24, "module_info_t must be exactly 24 bytes")

    .text :
    {
        . = ALIGN(4);
        *(.text)
        *(.text*)
        *(.glue_7)
        *(.glue_7t)
        *(.eh_frame)

        KEEP(*(.init))
        KEEP(*(.fini))

        . = ALIGN(4);
        _etext = .;
    } >FLASH

    .rodata :
    {
        . = ALIGN(4);
        *(.rodata)
        *(.rodata*)
        . = ALIGN(4);
    } >FLASH

    .ARM.extab :
    {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } >FLASH

    .ARM :
    {
        __exidx_start = .;
        *(.ARM.exidx*)
        __exidx_end = .;
    } >FLASH

    .preinit_array :
    {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } >FLASH

    .init_array :
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        PROVIDE_HIDDEN(__init_array_end = .);
    } >FLASH

    .fini_array :
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array*))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } >FLASH

    _sidata = LOADADDR(.data);

    .data :
    {
        . = ALIGN(4);
        _sdata = .;
        *(.data)
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } >RAM AT> FLASH

    /* End of flash image payload (4-byte aligned); post-build script appends 4-byte CRC32 here. */
    _module_end = ALIGN(LOADADDR(.data) + SIZEOF(.data), 4);

    .bss :
    {
        . = ALIGN(4);
        _sbss = .;
        __bss_start__ = _sbss;
        *(.bss)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
        __bss_end__ = _ebss;
    } >RAM

    ._user_heap_stack :
    {
        . = ALIGN(8);
        PROVIDE(end = .);
        PROVIDE(_end = .);
        . = . + _Min_Heap_Size;
        . = . + _Min_Stack_Size;
        . = ALIGN(8);
    } >RAM

    /DISCARD/ :
    {
        libc.a(*)
        libm.a(*)
        libgcc.a(*)
    }

    .ARM.attributes 0 : { *(.ARM.attributes) }
}
