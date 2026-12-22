/* Tiny freestanding libc implementation for PatchworkOS userspace. */

#include "libc.h"

int __libc_argc;
char **__libc_argv;
char **environ;

/* ----------------------------------------------------------------------------
 * Memory and strings
 * ------------------------------------------------------------------------- */

void *memset(void *dest, int value, size_t count) {
    UINT8 *d = (UINT8 *)dest;
    while (count--) *d++ = (UINT8)value;
    return dest;
}

void *memcpy(void *dest, const void *src, size_t count) {
    UINT8 *d = (UINT8 *)dest;
    const UINT8 *s = (const UINT8 *)src;
    while (count--) *d++ = *s++;
    return dest;
}

void *memmove(void *dest, const void *src, size_t count) {
    UINT8 *d = (UINT8 *)dest;
    const UINT8 *s = (const UINT8 *)src;
    if (d < s) {
        while (count--) *d++ = *s++;
    } else {
        d += count;
        s += count;
        while (count--) *--d = *--s;
    }
    return dest;
}

int memcmp(const void *a, const void *b, size_t count) {
    const UINT8 *x = (const UINT8 *)a;
    const UINT8 *y = (const UINT8 *)b;
    while (count--) {
        if (*x != *y) return (int)*x - (int)*y;
        x++;
        y++;
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

size_t strnlen(const char *s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) n++;
    return n;
}

char *strcpy(char *dest, const char *src) {
    char *d = dest;
    while ((*d++ = *src++) != 0) {}
    return dest;
}

char *strncpy(char *dest, const char *src, size_t max) {
    size_t i = 0;
    while (i < max && src[i]) {
        dest[i] = src[i];
        i++;
    }
    while (i < max) dest[i++] = 0;
    return dest;
}

char *strcat(char *dest, const char *src) {
    char *d = dest + strlen(dest);
    while ((*d++ = *src++) != 0) {}
    return dest;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (int)(UINT8)*a - (int)(UINT8)*b;
}

int strncmp(const char *a, const char *b, size_t max) {
    while (max && *a && *a == *b) { a++; b++; max--; }
    if (max == 0) return 0;
    return (int)(UINT8)*a - (int)(UINT8)*b;
}

int strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return (int)(UINT8)ca - (int)(UINT8)cb;
        a++;
        b++;
    }
    char ca = *a, cb = *b;
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    return (int)(UINT8)ca - (int)(UINT8)cb;
}

char *strchr(const char *s, int c) {
    char ch = (char)c;
    for (;;) {
        if (*s == ch) return (char *)s;
        if (*s == 0) return NULL;
        s++;
    }
}

char *strrchr(const char *s, int c) {
    char ch = (char)c;
    const char *last = NULL;
    for (;;) {
        if (*s == ch) last = s;
        if (*s == 0) return (char *)last;
        s++;
    }
}

int atoi(const char *s) {
    int sign = 1, value = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') {
        value = value * 10 + (*s - '0');
        s++;
    }
    return sign * value;
}

char *getenv(const char *name) {
    if (!environ || !name) return NULL;
    size_t n = strlen(name);
    for (int i = 0; environ[i]; i++) {
        if (strncmp(environ[i], name, n) == 0 && environ[i][n] == '=') {
            return environ[i] + n + 1;
        }
    }
    return NULL;
}

/* ----------------------------------------------------------------------------
 * Heap (bump allocator, free is a no-op)
 * ------------------------------------------------------------------------- */

static UINT8 g_Heap[64 * 1024] __attribute__((aligned(16)));
static size_t g_HeapUsed;

void *malloc(size_t size) {
    if (size == 0) size = 1;
    size = (size + 15) & ~(size_t)15;
    if (size > sizeof(g_Heap) || g_HeapUsed > sizeof(g_Heap) - size) return NULL;
    void *p = &g_Heap[g_HeapUsed];
    g_HeapUsed += size;
    return p;
}

void *calloc(size_t count, size_t size) {
    if (count != 0 && size > (size_t)-1 / count) return NULL;
    size_t total = count * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void free(void *ptr) {
    (void)ptr;
}

/* ----------------------------------------------------------------------------
 * printf family
 * ------------------------------------------------------------------------- */

typedef struct {
    char  *buf;
    size_t cap;
    size_t count;
} OUTBUF;

static void out_char(OUTBUF *o, char c) {
    if (o->buf && o->count + 1 < o->cap) o->buf[o->count] = c;
    o->count++;
}

static void out_repeat(OUTBUF *o, char c, int n) {
    while (n-- > 0) out_char(o, c);
}

static void out_number(OUTBUF *o, UINT64 value, int base, int upper,
                       int negative, int width, int zero_pad, int left) {
    static const char lower_digits[] = "0123456789abcdef";
    static const char upper_digits[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_digits : lower_digits;
    char tmp[32];
    int n = 0;
    if (value == 0) tmp[n++] = '0';
    while (value > 0) {
        tmp[n++] = digits[value % (UINT64)base];
        value /= (UINT64)base;
    }
    int total = n + (negative ? 1 : 0);
    int pad = width > total ? width - total : 0;
    if (!left && !zero_pad) out_repeat(o, ' ', pad);
    if (negative) out_char(o, '-');
    if (!left && zero_pad) out_repeat(o, '0', pad);
    while (n > 0) out_char(o, tmp[--n]);
    if (left) out_repeat(o, ' ', pad);
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list args) {
    OUTBUF o;
    o.buf = (size > 0) ? buf : NULL;
    o.cap = size;
    o.count = 0;
    while (*fmt) {
        if (*fmt != '%') {
            out_char(&o, *fmt++);
            continue;
        }
        fmt++;
        int left = 0, zero_pad = 0, width = 0, lng = 0;
        for (;;) {
            if (*fmt == '-') { left = 1; fmt++; }
            else if (*fmt == '0') { zero_pad = 1; fmt++; }
            else if (*fmt == '+' || *fmt == ' ' || *fmt == '#') { fmt++; }
            else break;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (*fmt == 'l') {
            lng = 1;
            fmt++;
            if (*fmt == 'l') fmt++;
        } else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') {
            lng = 1;
            fmt++;
        } else if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') fmt++;
        }
        char spec = *fmt ? *fmt++ : 0;
        switch (spec) {
            case '%':
                out_char(&o, '%');
                break;
            case 'c': {
                char c = (char)va_arg(args, int);
                int pad = width > 1 ? width - 1 : 0;
                if (!left) out_repeat(&o, ' ', pad);
                out_char(&o, c);
                if (left) out_repeat(&o, ' ', pad);
                break;
            }
            case 's': {
                const char *s = va_arg(args, const char *);
                if (!s) s = "(null)";
                int len = (int)strnlen(s, 1024);
                int pad = width > len ? width - len : 0;
                if (!left) out_repeat(&o, ' ', pad);
                for (int i = 0; i < len; i++) out_char(&o, s[i]);
                if (left) out_repeat(&o, ' ', pad);
                break;
            }
            case 'd':
            case 'i': {
                INT64 v = lng ? va_arg(args, INT64) : (INT64)va_arg(args, int);
                int neg = v < 0;
                UINT64 mag = neg ? (UINT64)(-(v + 1)) + 1 : (UINT64)v;
                out_number(&o, mag, 10, 0, neg, width, zero_pad, left);
                break;
            }
            case 'u': {
                UINT64 v = lng ? va_arg(args, UINT64) : (UINT64)va_arg(args, unsigned int);
                out_number(&o, v, 10, 0, 0, width, zero_pad, left);
                break;
            }
            case 'x':
            case 'X': {
                UINT64 v = lng ? va_arg(args, UINT64) : (UINT64)va_arg(args, unsigned int);
                out_number(&o, v, 16, spec == 'X', 0, width, zero_pad, left);
                break;
            }
            case 'o': {
                UINT64 v = lng ? va_arg(args, UINT64) : (UINT64)va_arg(args, unsigned int);
                out_number(&o, v, 8, 0, 0, width, zero_pad, left);
                break;
            }
            case 'p': {
                UINT64 v = (UINT64)(UINTN)va_arg(args, void *);
                out_char(&o, '0');
                out_char(&o, 'x');
                out_number(&o, v, 16, 0, 0, 0, 0, 0);
                break;
            }
            default:
                if (spec) out_char(&o, spec);
                break;
        }
    }
    if (o.buf && o.cap > 0) {
        size_t at = o.count < o.cap ? o.count : o.cap - 1;
        o.buf[at] = 0;
    }
    return (int)o.count;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int r = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return r;
}

/* ----------------------------------------------------------------------------
 * Terminal and console output
 * ------------------------------------------------------------------------- */

static int g_TtyPeer = -2;

void tty_set_peer(int pid) {
    g_TtyPeer = pid;
}

static int tty_peer(void) {
    if (g_TtyPeer == -2) {
        g_TtyPeer = 0;
        const char *s = getenv("PATCHWORK_TTY");
        if (s) {
            int value = 0;
            while (*s >= '0' && *s <= '9') {
                value = value * 10 + (*s - '0');
                s++;
            }
            g_TtyPeer = value;
        }
    }
    return g_TtyPeer;
}

static int tty_send(XMSG *m) {
    int peer = tty_peer();
    if (peer <= 0) return -1;
    for (;;) {
        INT64 r = __syscall6(SYS_PATCHWORK_MSG_SEND, (UINT64)peer, (UINT64)m,
                             sizeof(XMSG), 0, 0, 0);
        if (r != -EAGAIN) return (int)r;
        (void)__syscall6(FBSD_SYS_sched_yield, 0, 0, 0, 0, 0, 0);
    }
}

int tty_write(const char *text, size_t len) {
    int peer = tty_peer();
    if (peer <= 0) {
        return (int)write(1, text, len);
    }
    size_t off = 0;
    while (off < len) {
        XMSG m;
        memset(&m, 0, sizeof(m));
        m.Type = XSH_OUTPUT;
        size_t n = 0;
        while (off < len && n + 1 < X_TEXT_MAX) m.Text[n++] = text[off++];
        m.Text[n] = 0;
        int r = tty_send(&m);
        if (r < 0) return r;
    }
    return (int)len;
}

int tty_clear(void) {
    if (tty_peer() > 0) {
        XMSG m;
        memset(&m, 0, sizeof(m));
        m.Type = XSH_CLEAR;
        return tty_send(&m);
    }
    return (int)write(1, "\x1b[2J\x1b[H", 7);
}

int tty_getchar_nb(void) {
    if (tty_peer() <= 0) {
        char c;
        if (read(0, &c, 1) == 1) return (UINT8)c;
        return -1;
    }
    for (int attempt = 0; attempt < 8; attempt++) {
        XMSG m;
        INT64 n = __syscall6(SYS_PATCHWORK_MSG_RECV, (UINT64)&m, sizeof(m), 0, 0, 0, 0);
        if (n <= 0) return -1;
        if (m.Type == XSH_INPUT) return (int)(INT8)(m.Param1 & 0xFF);
    }
    return -1;
}

int tty_getchar(void) {
    for (;;) {
        int c = tty_getchar_nb();
        if (c >= 0) return c;
        (void)__syscall6(FBSD_SYS_sched_yield, 0, 0, 0, 0, 0, 0);
    }
}

int putchar(int c) {
    char ch = (char)c;
    if (tty_write(&ch, 1) < 0) return -1;
    return (unsigned char)ch;
}

int puts(const char *text) {
    size_t len = strlen(text);
    if (tty_write(text, len) < 0) return -1;
    if (tty_write("\n", 1) < 0) return -1;
    return 0;
}

int printf(const char *fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    size_t len = strnlen(buf, sizeof(buf));
    (void)tty_write(buf, len);
    return n;
}

void exit(int status) {
    (void)__syscall6(FBSD_SYS_exit, (UINT64)status, 0, 0, 0, 0, 0);
    for (;;) {}
}

/* ----------------------------------------------------------------------------
 * Syscall wrappers
 * ------------------------------------------------------------------------- */

int open(const char *path, int flags, ...) {
    int mode = 0;
    if (flags & (FBSD_O_CREAT | 0x0200)) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    return (int)__syscall6(FBSD_SYS_open, (UINT64)path, (UINT64)flags,
                           (UINT64)mode, 0, 0, 0);
}

int close(int fd) {
    return (int)__syscall6(FBSD_SYS_close, (UINT64)fd, 0, 0, 0, 0, 0);
}

ssize_t read(int fd, void *buf, size_t count) {
    return __syscall6(FBSD_SYS_read, (UINT64)fd, (UINT64)buf, count, 0, 0, 0);
}

ssize_t write(int fd, const void *buf, size_t count) {
    return __syscall6(FBSD_SYS_write, (UINT64)fd, (UINT64)buf, count, 0, 0, 0);
}

off_t lseek(int fd, off_t offset, int whence) {
    return __syscall6(FBSD_SYS_lseek, (UINT64)fd, (UINT64)offset, (UINT64)whence, 0, 0, 0);
}

int fork(void) {
    return (int)__syscall6(FBSD_SYS_fork, 0, 0, 0, 0, 0, 0);
}

int execve(const char *path, char *const argv[], char *const envp[]) {
    return (int)__syscall6(FBSD_SYS_execve, (UINT64)path, (UINT64)argv,
                           (UINT64)envp, 0, 0, 0);
}

int wait4(int pid, int *status, int options, void *rusage) {
    return (int)__syscall6(FBSD_SYS_wait4, (UINT64)pid, (UINT64)status,
                           (UINT64)options, (UINT64)rusage, 0, 0);
}

int getpid(void) {
    return (int)__syscall6(FBSD_SYS_getpid, 0, 0, 0, 0, 0, 0);
}

int getppid(void) {
    return (int)__syscall6(FBSD_SYS_getppid, 0, 0, 0, 0, 0, 0);
}

int kill(int pid, int sig) {
    return (int)__syscall6(FBSD_SYS_kill, (UINT64)pid, (UINT64)sig, 0, 0, 0, 0);
}

int sched_yield(void) {
    return (int)__syscall6(FBSD_SYS_sched_yield, 0, 0, 0, 0, 0, 0);
}

int chdir(const char *path) {
    return (int)__syscall6(FBSD_SYS_chdir, (UINT64)path, 0, 0, 0, 0, 0);
}

char *getcwd(char *buf, size_t size) {
    INT64 r = __syscall6(FBSD_SYS___getcwd, (UINT64)buf, size, 0, 0, 0, 0);
    return r < 0 ? NULL : buf;
}

int mkdir(const char *path, int mode) {
    return (int)__syscall6(FBSD_SYS_mkdir, (UINT64)path, (UINT64)mode, 0, 0, 0, 0);
}

int rmdir(const char *path) {
    return (int)__syscall6(FBSD_SYS_rmdir, (UINT64)path, 0, 0, 0, 0, 0);
}

int unlink(const char *path) {
    return (int)__syscall6(FBSD_SYS_unlink, (UINT64)path, 0, 0, 0, 0, 0);
}

int rename(const char *oldpath, const char *newpath) {
    return (int)__syscall6(FBSD_SYS_rename, (UINT64)oldpath, (UINT64)newpath,
                           0, 0, 0, 0);
}

int stat(const char *path, FBSD_STAT *st) {
    return (int)__syscall6(FBSD_SYS_fstatat, (UINT64)FBSD_AT_FDCWD,
                           (UINT64)path, (UINT64)st, 0, 0, 0);
}

int fstat(int fd, FBSD_STAT *st) {
    return (int)__syscall6(FBSD_SYS_fstat, (UINT64)fd, (UINT64)st, 0, 0, 0, 0);
}

ssize_t getdirentries(int fd, void *buf, size_t nbytes, INT64 *basep) {
    return __syscall6(FBSD_SYS_getdirentries, (UINT64)fd, (UINT64)buf, nbytes,
                      (UINT64)basep, 0, 0);
}

int proc_list(PROC_INFO *buf, int max_count) {
    return (int)__syscall6(SYS_PATCHWORK_PROC_LIST, (UINT64)buf, (UINT64)max_count,
                           0, 0, 0, 0);
}
