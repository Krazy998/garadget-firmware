/* Linker script for Garadget FreeRTOS Application (Particle P1 / STM32F205RGY6)
 *
 * Chain-booted at 0x08040000 by Garadget's Stage-2 OTA Swap Bootloader in Sector 5
 * (0x08020000), which itself sits behind Particle's untouched USB DFU Bootloader at
 * 0x08000000.
 *
 * Internal Flash Map (1 MB):
 *   0x08000000 - 0x08003FFF ( 16 KB, Sector 0)     : Particle DFU Bootloader (UNTOUCHED)
 *   0x08004000 - 0x0800BFFF ( 32 KB, Sectors 1-2)  : Particle DCT1/DCT2      (UNTOUCHED)
 *   0x0800C000 - 0x0801FFFF ( 80 KB, Sectors 3-4)  : Legacy EEPROM           (UNTOUCHED)
 *   0x08020000 - 0x0803FFFF (128 KB, Sector 5)     : Stage-2 OTA Bootloader  (garadget-boot)
 *   0x08040000 - 0x080DFFFF (640 KB, Sectors 6-10) : FreeRTOS Application    (THIS IMAGE)
 *   0x080E0000 - 0x080FFFFF (128 KB, Sector 11)    : OTA Swap Scratch Sector
 */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x08040000, LENGTH = 640K
    RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 128K
}

_estack = ORIGIN(RAM) + LENGTH(RAM);

_Min_Heap_Size  = 0x400;  /* 1 KB newlib heap (FreeRTOS uses its own static/heap_4 pool) */
_Min_Stack_Size = 0x800;  /* 2 KB MSP stack for startup + interrupts */

SECTIONS
{
    .isr_vector 0x08040000 :
    {
        _app_start = .;
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } >FLASH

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

    _app_end = ALIGN(LOADADDR(.data) + SIZEOF(.data), 4);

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
