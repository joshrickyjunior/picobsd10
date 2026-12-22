ENTRY(_start)

SECTIONS {
    . = 0x200000;

    .text : {
        *(.text.boot)
        *(.text .text.*)
    }

    .rodata : {
        *(.rodata .rodata.*)
    }

    .data : {
        *(.data .data.*)
    }

    __bss_start = .;
    .bss : {
        *(COMMON)
        *(.bss .bss.*)
    }
    __bss_end = .;

    ASSERT(__bss_end <= 0x400000, "kernel image exceeds the 2MB kernel window")

    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame.*)
    }
}
