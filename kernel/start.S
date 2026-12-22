.section .text.boot
.global _start
.extern kernel_main

_start:
    cli
    cld
    movq %rdi, %r12

    leaq __bss_start(%rip), %rdi
    leaq __bss_end(%rip), %rcx
    subq %rdi, %rcx
    xorl %eax, %eax
    rep stosb

    leaq kernel_stack_top(%rip), %rsp
    xorq %rbp, %rbp
    movq %r12, %rdi
    call kernel_main

1:
    cli
    hlt
    jmp 1b

.section .bss
.align 16
.global kernel_stack_top
kernel_stack_bottom:
    .skip 16384
kernel_stack_top:

.align 16
syscall_user_rsp:
    .quad 0
syscall_kernel_stack_bottom:
    .skip 16384
syscall_kernel_stack_top:

.section .text

/* FreeBSD x86_64 syscall entry: SYSCALL saves RIP in RCX and RFLAGS in R11
 * and does not switch stacks. Copy the user context into a REGISTERS frame
 * on the kernel stack, call syscall_handler, then return with IRETQ. */
.global syscall_entry
.extern syscall_handler
syscall_entry:
    movq %rsp, syscall_user_rsp(%rip)
    leaq syscall_kernel_stack_top(%rip), %rsp
    pushq $0x1B
    pushq syscall_user_rsp(%rip)
    pushq %r11
    pushq $0x23
    pushq %rcx
    pushq $128
    pushq $0
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %rbx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %rdi
    call syscall_handler

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
    addq $16, %rsp
    iretq

.macro ISR_NOERR vector
.global isr\vector
isr\vector:
    pushq $0
    pushq $\vector
    jmp isr_common
.endm

.macro ISR_ERR vector
.global isr\vector
isr\vector:
    pushq $\vector
    jmp isr_common
.endm

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30

ISR_NOERR 128

.global isr_default
isr_default:
    pushq $0
    pushq $0xFF
    jmp isr_common

.extern interrupt_handler
isr_common:
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %rbx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, %rdi
    call interrupt_handler

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
    addq $16, %rsp
    iretq

.section .note.GNU-stack,"",@progbits
