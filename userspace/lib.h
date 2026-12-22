/* PatchworkOS userspace compatibility layer.
 *
 * Standard C functions come from the tiny libc (libc.h/libc.c). This header
 * adds the PatchworkOS GUI/IPC syscall wrappers and a few small helpers kept
 * for the existing system programs.
 */

#ifndef PATCHWORK_USER_LIB_H
#define PATCHWORK_USER_LIB_H

#include "libc.h"

static inline UINTN str_len(const char *s) { return (UINTN)strlen(s); }

static inline void str_copy(char *dest, const char *src, UINTN max) {
    if (max == 0) return;
    UINTN n = (UINTN)strlen(src);
    if (n >= max) n = max - 1;
    memcpy(dest, src, n);
    dest[n] = 0;
}

static inline int str_equal_ci(const char *a, const char *b) {
    return strcasecmp(a, b) == 0;
}

static inline int str_equal(const char *a, const char *b) {
    return strcmp(a, b) == 0;
}

static inline char char_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static inline char char_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static inline int starts_with_ci(const char *text, const char *prefix) {
    while (*prefix) {
        if (char_upper(*text) != char_upper(*prefix)) return 0;
        text++;
        prefix++;
    }
    return 1;
}

static inline UINTN append_str(char *buf, UINTN pos, UINTN max, const char *s) {
    while (*s && pos + 1 < max) buf[pos++] = *s++;
    buf[pos] = 0;
    return pos;
}

static inline UINTN append_char(char *buf, UINTN pos, UINTN max, char c) {
    if (pos + 1 < max) {
        buf[pos++] = c;
        buf[pos] = 0;
    }
    return pos;
}

static inline UINTN append_u64(char *buf, UINTN pos, UINTN max, UINT64 value) {
    char tmp[24];
    int n = 0;
    if (value == 0) tmp[n++] = '0';
    while (value > 0) {
        tmp[n++] = (char)('0' + (value % 10));
        value /= 10;
    }
    while (n > 0 && pos + 1 < max) buf[pos++] = tmp[--n];
    buf[pos] = 0;
    return pos;
}

static inline INT64 syscall3(UINT64 number, UINT64 a, UINT64 b, UINT64 c) {
    return __syscall6(number, a, b, c, 0, 0, 0);
}

static inline INT64 syscall4(UINT64 number, UINT64 a, UINT64 b, UINT64 c, UINT64 d) {
    return __syscall6(number, a, b, c, d, 0, 0);
}

/* --- process syscalls ------------------------------------------------------ */

static inline void sys_exit(int code) {
    (void)__syscall6(FBSD_SYS_exit, (UINT64)code, 0, 0, 0, 0, 0);
    for (;;) {}
}

static inline UINT32 sys_getpid(void) {
    return (UINT32)__syscall6(FBSD_SYS_getpid, 0, 0, 0, 0, 0, 0);
}

static inline UINT32 sys_getppid(void) {
    return (UINT32)__syscall6(FBSD_SYS_getppid, 0, 0, 0, 0, 0, 0);
}

static inline void sys_yield(void) {
    (void)__syscall6(FBSD_SYS_sched_yield, 0, 0, 0, 0, 0, 0);
}

static inline INT64 sys_fork(void) {
    return __syscall6(FBSD_SYS_fork, 0, 0, 0, 0, 0, 0);
}

static inline INT64 sys_execve(const char *path, char *const argv[], char *const envp[]) {
    return __syscall6(FBSD_SYS_execve, (UINT64)path, (UINT64)argv, (UINT64)envp, 0, 0, 0);
}

static inline INT64 sys_wait4(INT32 pid, INT32 *status, int options, void *rusage) {
    return __syscall6(FBSD_SYS_wait4, (UINT64)pid, (UINT64)status, (UINT64)options,
                      (UINT64)rusage, 0, 0);
}

static inline INT64 sys_kill(INT32 pid, int sig) {
    return __syscall6(FBSD_SYS_kill, (UINT64)pid, (UINT64)sig, 0, 0, 0, 0);
}

static inline UINT32 sys_umask(UINT32 mask) {
    return (UINT32)__syscall6(FBSD_SYS_umask, mask, 0, 0, 0, 0, 0);
}

/* --- file and directory syscalls ------------------------------------------ */

static inline INT64 sys_open(const char *path, int flags, int mode) {
    return __syscall6(FBSD_SYS_open, (UINT64)path, (UINT64)flags, (UINT64)mode, 0, 0, 0);
}

static inline INT64 sys_openat(int dirfd, const char *path, int flags, int mode) {
    return __syscall6(FBSD_SYS_openat, (UINT64)dirfd, (UINT64)path, (UINT64)flags,
                      (UINT64)mode, 0, 0);
}

static inline INT64 sys_close(int fd) {
    return __syscall6(FBSD_SYS_close, (UINT64)fd, 0, 0, 0, 0, 0);
}

static inline INT64 sys_read(int fd, void *buf, UINTN count) {
    return __syscall6(FBSD_SYS_read, (UINT64)fd, (UINT64)buf, count, 0, 0, 0);
}

static inline INT64 sys_write(int fd, const void *buf, UINTN count) {
    return __syscall6(FBSD_SYS_write, (UINT64)fd, (UINT64)buf, count, 0, 0, 0);
}

static inline INT64 sys_pread(int fd, void *buf, UINTN count, INT64 offset) {
    return __syscall6(FBSD_SYS_pread, (UINT64)fd, (UINT64)buf, count, (UINT64)offset, 0, 0);
}

static inline INT64 sys_pwrite(int fd, const void *buf, UINTN count, INT64 offset) {
    return __syscall6(FBSD_SYS_pwrite, (UINT64)fd, (UINT64)buf, count, (UINT64)offset, 0, 0);
}

static inline INT64 sys_lseek(int fd, INT64 offset, int whence) {
    return __syscall6(FBSD_SYS_lseek, (UINT64)fd, (UINT64)offset, (UINT64)whence, 0, 0, 0);
}

static inline INT64 sys_fstat(int fd, FBSD_STAT *st) {
    return __syscall6(FBSD_SYS_fstat, (UINT64)fd, (UINT64)st, 0, 0, 0, 0);
}

static inline INT64 sys_fstatat(int dirfd, const char *path, FBSD_STAT *st, int flags) {
    return __syscall6(FBSD_SYS_fstatat, (UINT64)dirfd, (UINT64)path, (UINT64)st,
                      (UINT64)flags, 0, 0);
}

static inline INT64 sys_stat(const char *path, FBSD_STAT *st) {
    return sys_fstatat(FBSD_AT_FDCWD, path, st, 0);
}

static inline INT64 sys_getdirentries(int fd, void *buf, UINTN nbytes, INT64 *basep) {
    return __syscall6(FBSD_SYS_getdirentries, (UINT64)fd, (UINT64)buf, nbytes,
                      (UINT64)basep, 0, 0);
}

static inline INT64 sys_mkdir(const char *path, int mode) {
    return __syscall6(FBSD_SYS_mkdir, (UINT64)path, (UINT64)mode, 0, 0, 0, 0);
}

static inline INT64 sys_rmdir(const char *path) {
    return __syscall6(FBSD_SYS_rmdir, (UINT64)path, 0, 0, 0, 0, 0);
}

static inline INT64 sys_unlink(const char *path) {
    return __syscall6(FBSD_SYS_unlink, (UINT64)path, 0, 0, 0, 0, 0);
}

static inline INT64 sys_rename(const char *oldpath, const char *newpath) {
    return __syscall6(FBSD_SYS_rename, (UINT64)oldpath, (UINT64)newpath, 0, 0, 0, 0);
}

static inline INT64 sys_chdir(const char *path) {
    return __syscall6(FBSD_SYS_chdir, (UINT64)path, 0, 0, 0, 0, 0);
}

static inline INT64 sys_fchdir(int fd) {
    return __syscall6(FBSD_SYS_fchdir, (UINT64)fd, 0, 0, 0, 0, 0);
}

static inline INT64 sys_getcwd(char *buf, UINTN size) {
    return __syscall6(FBSD_SYS___getcwd, (UINT64)buf, size, 0, 0, 0, 0);
}

static inline INT64 sys_dup(int fd) {
    return __syscall6(FBSD_SYS_dup, (UINT64)fd, 0, 0, 0, 0, 0);
}

static inline INT64 sys_dup2(int oldfd, int newfd) {
    return __syscall6(FBSD_SYS_dup2, (UINT64)oldfd, (UINT64)newfd, 0, 0, 0, 0);
}

static inline INT64 sys_pipe(int fds[2]) {
    return __syscall6(FBSD_SYS_pipe2, (UINT64)fds, 0, 0, 0, 0, 0);
}

static inline INT64 sys_fcntl(int fd, int cmd, INT64 arg) {
    return __syscall6(FBSD_SYS_fcntl, (UINT64)fd, (UINT64)cmd, (UINT64)arg, 0, 0, 0);
}

static inline INT64 sys_ioctl(int fd, UINT64 request, void *arg) {
    return __syscall6(FBSD_SYS_ioctl, (UINT64)fd, request, (UINT64)arg, 0, 0, 0);
}

static inline INT64 sys_chmod(const char *path, int mode) {
    return __syscall6(FBSD_SYS_chmod, (UINT64)path, (UINT64)mode, 0, 0, 0, 0);
}

static inline INT64 sys_fchmod(int fd, int mode) {
    return __syscall6(FBSD_SYS_fchmod, (UINT64)fd, (UINT64)mode, 0, 0, 0, 0);
}

static inline INT64 sys_truncate(const char *path, INT64 length) {
    return __syscall6(FBSD_SYS_truncate, (UINT64)path, (UINT64)length, 0, 0, 0, 0);
}

static inline INT64 sys_ftruncate(int fd, INT64 length) {
    return __syscall6(FBSD_SYS_ftruncate, (UINT64)fd, (UINT64)length, 0, 0, 0, 0);
}

static inline INT64 sys_access(const char *path, int mode) {
    return __syscall6(FBSD_SYS_access, (UINT64)path, (UINT64)mode, 0, 0, 0, 0);
}

static inline INT64 sys_gettimeofday(FBSD_TIMEVAL *tv, void *tz) {
    return __syscall6(FBSD_SYS_gettimeofday, (UINT64)tv, (UINT64)tz, 0, 0, 0, 0);
}

static inline INT64 sys_clock_gettime(int clk, FBSD_TIMESPEC *ts) {
    return __syscall6(FBSD_SYS_clock_gettime, (UINT64)clk, (UINT64)ts, 0, 0, 0, 0);
}

static inline INT64 sys_nanosleep(const FBSD_TIMESPEC *req, FBSD_TIMESPEC *rem) {
    return __syscall6(FBSD_SYS_nanosleep, (UINT64)req, (UINT64)rem, 0, 0, 0, 0);
}

static inline INT64 sys_getrandom(void *buf, UINTN len, UINT32 flags) {
    return __syscall6(FBSD_SYS_getrandom, (UINT64)buf, len, (UINT64)flags, 0, 0, 0);
}

/* --- PatchworkOS GUI extension syscalls ----------------------------------- */

static inline INT64 sys_poll_input(INPUT_EVENT *events, UINT32 max_events) {
    return __syscall6(SYS_PATCHWORK_POLL_INPUT, (UINT64)events, max_events, 0, 0, 0, 0);
}

static inline INT64 msg_post(UINT32 target_pid, const XMSG *message) {
    for (;;) {
        INT64 result = __syscall6(SYS_PATCHWORK_MSG_SEND, target_pid,
                                  (UINT64)message, sizeof(XMSG), 0, 0, 0);
        if (result != -EAGAIN) return result;
        sys_yield();
    }
}

static inline void msg_send(UINT32 target_pid, const XMSG *message) {
    (void)msg_post(target_pid, message);
}

static inline INT64 msg_recv(XMSG *message) {
    return __syscall6(SYS_PATCHWORK_MSG_RECV, (UINT64)message, sizeof(XMSG), 0, 0, 0, 0);
}

/* Start a program from the ramdisk (kept for compatibility). */
static inline INT64 sys_spawn(const char *path) {
    return __syscall6(SYS_PATCHWORK_SPAWN, (UINT64)path, 0, 0, 0, 0, 0);
}

#endif
