/* Linker script for Garadget Stage-2 OTA Swap Bootloader (Particle P1 / STM32F205RGY6)
 *
 * Lives in Internal Flash Sector 5 (0x08020000, 128 KB) directly behind Particle's
 * untouched 16 KB USB DFU bootloader at 0x08000000. Its Particle module_info_t and
 * CRC32 cover ONLY this Sector 5 bootloader so wireless OTA updates to Sectors 6..10
 * (0x08040000) never invalidate Particle's Sector 5 CRC check!
 */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x08020000, LENGTH = 128K
    RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 128K
}

_estack = ORIGIN(RAM) + LENGTH(RAM);

_Min_Heap_Size  = 0x200;
_Min_Stack_Size = 0x2000;

SECTIONS
{
    .isr_vector 0x08020000 :
    {
        _module_start = .;
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } >FLASH

    /* Particle P1 bootloader locates module_info_t at exact offset 0x184 */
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

    /* Particle CRC32 is appended immediately after bootloader image inside Sector 5 */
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
}
