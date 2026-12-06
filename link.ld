ENTRY(_start)

SECTIONS
{
    . = 0x80000;

    .text.boot : { *(.text.boot) }
    .text.vectors : { *(.text.vectors) }
    .text      : { *(.text) }
    .rodata    : { *(.rodata) }
    .data      : { *(.data) }

    .bss :
    {
        __bss_start = .;
        *(.bss)
        *(COMMON)
        __bss_end = .;
    }

    /* ヒープ（kmalloc 用の領域）は BSS の直後から始まる */
    . = ALIGN(0x1000);
    __heap_start = .;
}
