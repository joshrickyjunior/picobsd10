/* Tiny freestanding libc for PatchworkOS userspace.
 *
 * Standard C names for memory, strings, formatting, malloc and common POSIX
 * file/process calls. System calls keep the FreeBSD 15 ABI and return
 * negative errno values on failure. printf/puts/putchar write to the xterm
 * named by PATCHWORK_TTY when that variable is set.
 */

#ifndef PATCHWORK_LIBC_H
#define PATCHWORK_LIBC_H

#include "../include/bootinfo.h"
#include "../include/fbsd.h"
#include "../include/xproto.h"

typedef UINTN size_t;
typedef INT64 ssize_t;
typedef INT64 off_t;
typedef UINT32 pid_t;
typedef UINT32 mode_t;

#ifndef NULL
#define NULL ((void *)0)
#endif

typedef __builtin_va_list va_list;
#define va_start(v, l) __builtin_va_start(v, l)
#define va_arg(v, t)   __builtin_va_arg(v, t)
#define va_end(v)      __builtin_va_end(v)

/* Program start information filled by start.S. */
extern int __libc_argc;
extern char **__libc_argv;
extern char **environ;

/* --- memory and strings ---------------------------------------------------- */
void *memset(void *dest, int value, size_t count);
void *memcpy(void *dest, const void *src, size_t count);
void *memmove(void *dest, const void *src, size_t count);
int memcmp(const void *a, const void *b, size_t count);

size_t strlen(const char *s);
size_t strnlen(const char *s, size_t max);
char *strcpy(char *dest, const char *src);
char *strncpy(char *dest, const char *src, size_t max);
char *strcat(char *dest, const char *src);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t max);
int strcasecmp(const char *a, const char *b);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
int atoi(const char *s);
char *getenv(const char *name);

/* --- formatting and console output ---------------------------------------- */
int vsnprintf(char *buf, size_t size, const char *fmt, va_list args);
int snprintf(char *buf, size_t size, const char *fmt, ...);
int printf(const char *fmt, ...);
int puts(const char *text);
int putchar(int c);
void exit(int status) __attribute__((noreturn));

/* --- heap ----------------------------------------------------------------- */
void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void free(void *ptr);

/* --- file and process calls (negative errno on error) -------------------- */
int open(const char *path, int flags, ...);
int close(int fd);
ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
off_t lseek(int fd, off_t offset, int whence);
int fork(void);
int execve(const char *path, char *const argv[], char *const envp[]);
int wait4(int pid, int *status, int options, void *rusage);
int getpid(void);
int getppid(void);
int kill(int pid, int sig);
int sched_yield(void);
int chdir(const char *path);
char *getcwd(char *buf, size_t size);
int mkdir(const char *path, int mode);
int rmdir(const char *path);
int unlink(const char *path);
int rename(const char *oldpath, const char *newpath);
int stat(const char *path, FBSD_STAT *st);
int fstat(int fd, FBSD_STAT *st);
ssize_t getdirentries(int fd, void *buf, size_t nbytes, INT64 *basep);
int proc_list(PROC_INFO *buf, int max_count);

/* --- terminal helpers for ps/top and console programs -------------------- */
void tty_set_peer(int pid);
int tty_write(const char *text, size_t len);
int tty_clear(void);
int tty_getchar(void);
int tty_getchar_nb(void);

/* --- raw FreeBSD 15 syscall instruction ---------------------------------- */
static inline INT64 __syscall6(UINT64 number, UINT64 a1, UINT64 a2, UINT64 a3,
                               UINT64 a4, UINT64 a5, UINT64 a6) {
    INT64 ret;
    UINT8 err = 0;
    register UINT64 r10 __asm__("r10") = a4;
    register UINT64 r8 __asm__("r8") = a5;
    register UINT64 r9 __asm__("r9") = a6;
    __asm__ __volatile__(
        "syscall"
        : "=a"(ret), "=@ccc"(err)
        : "a"(number), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
        : "rcx", "r11", "memory");
    if (err) return -(INT64)ret;
    return ret;
}

#endif
