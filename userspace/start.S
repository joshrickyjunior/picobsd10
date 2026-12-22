/* PatchworkOS userspace entry for FreeBSD 15 PID/ELF binaries.
 * The kernel enters _start with the FreeBSD stack layout:
 *   argc, argv[], NULL, envp[], NULL, auxv[] (type,value pairs, AT_NULL end)
 * The BOOT_INFO pointer is passed in the auxv entry with type 0x5042.
 */

.section .note.tag,"a",@note
.p2align 2
.long 8              /* namesz: "FreeBSD\0" */
.long 4              /* descsz: __FreeBSD_version */
.long 1              /* NT_FREEBSD_ABI_TAG */
.asciz "FreeBSD"
.p2align 2
.long 1500000        /* FreeBSD 15.0 ABI */

.section .text.boot
.global _start
.extern user_main
.extern __libc_argc
.extern __libc_argv
.extern environ

_start:
    cld
    movq %rsp, %rbx
    xorq %rdi, %rdi

    movq (%rbx), %rax                  /* argc */
    movl %eax, __libc_argc(%rip)
    leaq 8(%rbx), %rcx                 /* argv */
    movq %rcx, __libc_argv(%rip)
    leaq 8(%rcx,%rax,8), %rcx          /* envp after argv[argc] == NULL */
    movq %rcx, environ(%rip)

1:
    movq (%rcx), %rax
    testq %rax, %rax
    jz 2f
    addq $8, %rcx
    jmp 1b
2:
    addq $8, %rcx                      /* auxv */

3:
    movq (%rcx), %rax
    testq %rax, %rax
    jz 4f
    movq 8(%rcx), %rdx
    cmpq $0x5042, %rax
    jne 5f
    movq %rdx, %rdi
5:
    addq $16, %rcx
    jmp 3b
4:
    andq $-16, %rsp
    xorq %rbp, %rbp
    call user_main

6:
    jmp 6b

.section .note.GNU-stack,"",@progbits
