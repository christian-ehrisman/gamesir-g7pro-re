/* Minimal BR23 / pi32v2 XIP layout for bring-up smoke builds.
 * Full SDK section placement (BT controller, .ram_code, VM/BTIF, ...)
 * will be added when the stock board map/drivers are ported. */
ENTRY(_start)

MEMORY
{
    code (rx)  : ORIGIN = 0x01E000C0, LENGTH = 0x00070000
    ram  (rwx) : ORIGIN = 0x00000000, LENGTH = 0x0002B000
}

SECTIONS
{
    .text : ALIGN(4)
    {
        KEEP(*(.startup.text))
        KEEP(*(.startup.text*))
        *(.text)
        *(.text.*)
        *(.rodata)
        *(.rodata.*)
        . = ALIGN(4);
    } > code

    .data : ALIGN(4)
    {
        _data_start = .;
        *(.data)
        *(.data.*)
        *(.sdata)
        *(.sdata.*)
        . = ALIGN(4);
        _data_end = .;
    } > ram AT > code

    .bss (NOLOAD) : ALIGN(4)
    {
        _bss_start = .;
        *(.bss)
        *(.bss.*)
        *(.sbss)
        *(.sbss.*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > ram

    _cpu0_sstack_end = ORIGIN(ram) + LENGTH(ram);
}
