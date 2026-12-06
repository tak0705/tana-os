/* link.ld ― ユーザープログラム用の配置図
   ユーザー領域（0x20000000）に置く約束でリンクする。 */
ENTRY(_start)
SECTIONS {
    . = 0x20000000;
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
}
