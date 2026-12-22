.section .text.boot
.global _start
.extern user_main

_start:
    cld
    movq %rdi, %r12
    leaq __bss_start(%rip), %rdi
    leaq __bss_end(%rip), %rcx
    subq %rdi, %rcx
    xorl %eax, %eax
    rep stosb

    movq %r12, %rdi
    xorq %rbp, %rbp
    call user_main

1:
    jmp 1b

.section .note.GNU-stack,"",@progbits
