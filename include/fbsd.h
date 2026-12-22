/* FreeBSD 15 x86_64 ABI definitions shared by kernel and userspace.
 *
 * Numbers and structures match FreeBSD 15 (releng/15.0):
 *   sys/sys/syscall.h, sys/sys/errno.h, sys/sys/fcntl.h,
 *   sys/sys/stat.h, sys/sys/dirent.h.
 * The FreeBSD x86_64 syscall ABI uses the "syscall" instruction:
 *   rax = number, rdi, rsi, rdx, r10, r8, r9 = arguments.
 * On error the kernel returns errno in rax and sets the carry flag.
 */

#ifndef PATCHWORK_FBSD_H
#define PATCHWORK_FBSD_H

#include "bootinfo.h"

/* --- FreeBSD 15 syscall numbers ------------------------------------------- */
#define FBSD_SYS_exit            1
#define FBSD_SYS_fork            2
#define FBSD_SYS_read            3
#define FBSD_SYS_write           4
#define FBSD_SYS_open            5
#define FBSD_SYS_close           6
#define FBSD_SYS_wait4           7
#define FBSD_SYS_link            9
#define FBSD_SYS_unlink          10
#define FBSD_SYS_chdir           12
#define FBSD_SYS_fchdir          13
#define FBSD_SYS_chmod           15
#define FBSD_SYS_break           17
#define FBSD_SYS_getpid          20
#define FBSD_SYS_getuid          24
#define FBSD_SYS_geteuid         25
#define FBSD_SYS_access          33
#define FBSD_SYS_sync            36
#define FBSD_SYS_kill            37
#define FBSD_SYS_getppid         39
#define FBSD_SYS_dup             41
#define FBSD_SYS_getegid         43
#define FBSD_SYS_getgid          47
#define FBSD_SYS_ioctl           54
#define FBSD_SYS_execve          59
#define FBSD_SYS_umask           60
#define FBSD_SYS_getpgrp         81
#define FBSD_SYS_dup2            90
#define FBSD_SYS_fcntl           92
#define FBSD_SYS_gettimeofday    116
#define FBSD_SYS_fchmod          124
#define FBSD_SYS_rename          128
#define FBSD_SYS_mkdir           136
#define FBSD_SYS_rmdir           137
#define FBSD_SYS_setsid          147
#define FBSD_SYS_clock_gettime   232
#define FBSD_SYS_nanosleep       240
#define FBSD_SYS_issetugid       253
#define FBSD_SYS___getcwd        326
#define FBSD_SYS_sched_yield     331
#define FBSD_SYS_pread           475
#define FBSD_SYS_pwrite          476
#define FBSD_SYS_mmap            477
#define FBSD_SYS_lseek           478
#define FBSD_SYS_truncate        479
#define FBSD_SYS_ftruncate       480
#define FBSD_SYS_openat          499
#define FBSD_SYS_pipe2           542
#define FBSD_SYS_fdatasync       550
#define FBSD_SYS_fstat           551
#define FBSD_SYS_fstatat         552
#define FBSD_SYS_getdirentries   554
#define FBSD_SYS_getrandom       563

/* PatchworkOS extensions for the X11-style GUI (not FreeBSD syscalls). */
#define SYS_PATCHWORK_MSG_SEND   1000
#define SYS_PATCHWORK_MSG_RECV   1001
#define SYS_PATCHWORK_POLL_INPUT 1002
#define SYS_PATCHWORK_SPAWN      1003
#define SYS_PATCHWORK_PROC_LIST  1004

/* --- FreeBSD 15 errno values ---------------------------------------------- */
#define EPERM        1
#define ENOENT       2
#define ESRCH        3
#define EINTR        4
#define EIO          5
#define ENXIO        6
#define E2BIG        7
#define ENOEXEC      8
#define EBADF        9
#define ECHILD       10
#define ENOMEM       12
#define EACCES       13
#define EFAULT       14
#define EBUSY        16
#define EEXIST       17
#define ENODEV       19
#define ENOTDIR      20
#define EISDIR       21
#define EINVAL       22
#define ENFILE       23
#define EMFILE       24
#define ENOTTY       25
#define EFBIG        27
#define ENOSPC       28
#define ESPIPE       29
#define EROFS        30
#define EPIPE        32
#define EAGAIN       35
#define ENOSYS       78
#define ENAMETOOLONG 63
#define ENOTEMPTY    66
#define ELOOP        62
#define EOVERFLOW    84

/* --- open(2), fcntl(2) flags (FreeBSD 15) --------------------------------- */
#define FBSD_O_RDONLY    0x0000
#define FBSD_O_WRONLY    0x0001
#define FBSD_O_RDWR      0x0002
#define FBSD_O_ACCMODE   0x0003
#define FBSD_O_NONBLOCK  0x0004
#define FBSD_O_APPEND    0x0008
#define FBSD_O_CREAT     0x0200
#define FBSD_O_TRUNC     0x0400
#define FBSD_O_EXCL      0x0800
#define FBSD_O_DIRECTORY 0x00020000
#define FBSD_O_CLOEXEC   0x00100000

#define FBSD_AT_FDCWD            (-100)
#define FBSD_AT_SYMLINK_NOFOLLOW 0x0200

#define FBSD_F_DUPFD      0
#define FBSD_F_GETFD      1
#define FBSD_F_SETFD      2
#define FBSD_F_GETFL      3
#define FBSD_F_SETFL      4
#define FBSD_F_DUP2FD     10
#define FBSD_FD_CLOEXEC   1

#define FBSD_TIOCGWINSZ   0x40087468U

/* --- file mode and directory entry types (FreeBSD 15) ---------------------- */
#define FBSD_S_IFMT   0170000
#define FBSD_S_IFIFO  0010000
#define FBSD_S_IFCHR  0020000
#define FBSD_S_IFDIR  0040000
#define FBSD_S_IFREG  0100000
#define FBSD_S_IFLNK  0120000
#define FBSD_S_ISUID  0004000
#define FBSD_S_ISGID  0002000
#define FBSD_S_ISVTX  0001000
#define FBSD_S_IRWXU  0000700
#define FBSD_S_IRUSR  0000400
#define FBSD_S_IWUSR  0000200
#define FBSD_S_IXUSR  0000100
#define FBSD_S_IRWXG  0000070
#define FBSD_S_IRGRP  0000040
#define FBSD_S_IWGRP  0000020
#define FBSD_S_IXGRP  0000010
#define FBSD_S_IRWXO  0000007
#define FBSD_S_IROTH  0000004
#define FBSD_S_IWOTH  0000002
#define FBSD_S_IXOTH  0000001

#define FBSD_DT_UNKNOWN 0
#define FBSD_DT_FIFO    1
#define FBSD_DT_CHR     2
#define FBSD_DT_DIR     4
#define FBSD_DT_BLK     6
#define FBSD_DT_REG     8
#define FBSD_DT_LNK     10
#define FBSD_DT_SOCK    12

/* wait4 options and status macros (sys/wait.h) */
#define FBSD_WNOHANG   1
#define FBSD_WEXITSTATUS(s) (((s) & 0xff00) >> 8)
#define FBSD_WTERMSIG(s)    ((s) & 0x7f)
#define FBSD_WIFEXITED(s)   (FBSD_WTERMSIG(s) == 0)
#define FBSD_WIFSIGNALED(s) (((s) & 0x7f) != 0 && ((s) & 0x7f) != 0x7f)

/* clock ids (time.h) */
#define FBSD_CLOCK_REALTIME  0
#define FBSD_CLOCK_MONOTONIC 4

/* --- FreeBSD 15 data structures ------------------------------------------- */
typedef struct {
    INT64 tv_sec;
    INT64 tv_nsec;
} FBSD_TIMESPEC;

typedef struct {
    INT64 tv_sec;
    INT64 tv_usec;
} FBSD_TIMEVAL;

typedef struct {
    UINT64 st_dev;
    UINT64 st_ino;
    UINT64 st_nlink;
    UINT32 st_mode;
    INT16  st_bsdflags;
    UINT32 st_uid;
    UINT32 st_gid;
    INT32  st_padding1;
    UINT64 st_rdev;
    FBSD_TIMESPEC st_atim;
    FBSD_TIMESPEC st_mtim;
    FBSD_TIMESPEC st_ctim;
    FBSD_TIMESPEC st_birthtim;
    INT64  st_size;
    INT64  st_blocks;
    INT64  st_blksize;
    UINT32 st_flags;
    UINT64 st_gen;
    UINT64 st_filerev;
    UINT64 st_spare[9];
} FBSD_STAT;

typedef struct {
    UINT64 d_fileno;
    INT64  d_off;
    UINT16 d_reclen;
    UINT8  d_type;
    UINT8  d_pad0;
    UINT16 d_namlen;
    UINT16 d_pad1;
    char   d_name[256];
} FBSD_DIRENT;

typedef struct {
    UINT16 ws_row;
    UINT16 ws_col;
    UINT16 ws_xpixel;
    UINT16 ws_ypixel;
} FBSD_WINSIZE;

/* Auxiliary vector type used to pass BOOT_INFO to userspace. */
#define FBSD_AT_NULL              0
#define FBSD_AT_PAGESZ            6
#define FBSD_AT_ENTRY             9
#define FBSD_AT_EXECFN            31
#define FBSD_AT_PATCHWORK_BOOTINFO 0x5042

#endif
