ENTRY(_start)
SECTIONS
{
    . = 1M;
    .text ALIGN(4K) : { *(.multiboot) *(.text*) texte_fin = .; }
    .rodata ALIGN(4K) : { *(.rodata*) }
    .data ALIGN(4K) : { *(.data*) }
    .bss ALIGN(4K) : { *(COMMON) *(.bss*) }
    kernel_end = .;
}
