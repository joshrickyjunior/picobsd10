/* Small userspace runtime shared by all PatchworkOS programs. */

#ifndef PATCHWORK_USER_LIB_H
#define PATCHWORK_USER_LIB_H

#include "../include/bootinfo.h"
#include "../include/xproto.h"

#define NULL ((void *)0)

static void *memset(void *dest, int value, UINTN count) {
    UINT8 *d = (UINT8 *)dest;
    while (count--) *d++ = (UINT8)value;
    return dest;
}

static inline void str_copy(char *dest, const char *src, UINTN max) {
    UINTN i = 0;
    while (i + 1 < max && src[i]) {
        dest[i] = src[i];
        i++;
    }
    dest[i] = 0;
}

static inline int str_equal_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 'a' + 'A');
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static inline char char_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static inline INT64 syscall3(UINT64 number, UINT64 a, UINT64 b, UINT64 c) {
    INT64 result;
    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(number), "D"(a), "S"(b), "d"(c)
                         : "memory");
    return result;
}

/* Yield to the next process. The kernel also polls PS/2 input here. */
static inline void sys_yield(void) { syscall3(SYS_SLEEP, 1, 0, 0); }

static inline UINT32 sys_getpid(void) { return (UINT32)syscall3(SYS_GETPID, 0, 0, 0); }

static inline void sys_exit(int code) {
    for (;;) syscall3(SYS_EXIT, (UINT64)code, 0, 0);
}

/* Start a program from ramdisk.tar (e.g. "bin/gears"). Returns the new pid,
 * or a negative value on error (-3 = no free process slot). */
static inline INT64 sys_spawn(const char *path) {
    return syscall3(SYS_SPAWN, (UINT64)path, 0, 0);
}

/* Returns 0 on success, -1 if the target inbox is full, -2 on a bad target. */
static inline INT64 msg_post(UINT32 target_pid, const XMSG *message) {
    for (;;) {
        INT64 result = syscall3(SYS_MSG_SEND, target_pid, (UINT64)message, sizeof(XMSG));
        if (result != -1) return result;
        sys_yield(); /* inbox full: let the target run and try again */
    }
}

static inline void msg_send(UINT32 target_pid, const XMSG *message) {
    (void)msg_post(target_pid, message);
}

static inline INT64 msg_recv(XMSG *message) {
    return syscall3(SYS_MSG_RECV, (UINT64)message, sizeof(XMSG), 0);
}

#endif
