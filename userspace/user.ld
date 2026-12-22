ENTRY(_start)

/* Position-independent userspace image. It is linked at address 0 and the
 * kernel loads it at the start of the process's 2MB window. */
SECTIONS {
    . = 0;

    .note.tag : {
        KEEP(*(.note.tag))
    }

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

    ASSERT(__bss_end <= 0x200000, "userspace image exceeds the 2MB user window")

    /DISCARD/ : {
        *(.comment)
        *(.note .note.gnu.*)
        *(.eh_frame .eh_frame.*)
    }
}
