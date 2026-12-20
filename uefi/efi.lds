ENTRY(_start)

SECTIONS
{
    . = 0x0;
    .header 0x0 : {
        *(.header)
    }

    . = 0x1000;
    .text 0x1000 : {
        *(.text.start)
        *(.text .text.*)
        . = ALIGN(0x1000);
    }

    . = ALIGN(0x1000);
    .rodata : {
        *(.rodata .rodata.*)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
    }
    .rela.dyn : {
        __rela_start = .;
        *(.rela.dyn)
        *(.rela.*)
        __rela_end = .;
    }

    . = ALIGN(0x1000);
    .reloc : {
        *(.reloc)
        . = ALIGN(0x1000);
    }

    . = ALIGN(0x1000);
    .data : {
        *(.data.rel.ro .data.rel.ro.*)
        *(.data .data.*)
        *(.got .got.plt)
        . = ALIGN(0x1000);
    }

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(0x1000);
        __bss_end = .;
    }

    /DISCARD/ : {
        *(.eh_frame*)
        *(.comment)
        *(.note.*)
        *(.interp)
        *(.gnu.version*)
    }
}
