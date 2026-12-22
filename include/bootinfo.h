/* Shared definitions between bootloader, kernel and userspace. */

#ifndef PATCHWORK_BOOTINFO_H
#define PATCHWORK_BOOTINFO_H

typedef unsigned long long UINT64;
typedef unsigned int       UINT32;
typedef unsigned short     UINT16;
typedef unsigned char      UINT8;
typedef signed long long   INT64;
typedef signed int         INT32;
typedef signed short       INT16;
typedef signed char        INT8;

typedef UINT64 UINTN;
typedef UINT64 EFI_STATUS;
typedef UINT64 EFI_PHYSICAL_ADDRESS;

#define BOOTINFO_MAGIC   0x5041544348574F53ULL
#define TAR_MAGIC        0x7261646172ULL /* "radar", see tools/mkramdisk.c */

/* Ramdisk metadata, found at a fixed address so it needs no pointer. */
#define RAMDISK_INFO_ADDRESS 0x15000ULL
typedef struct {
    UINT64 Magic;
    UINT64 Address;
    UINT64 Size;
} RAMDISK_INFO;
#define RAMDISK_INFO_MAGIC 0x52414D4449534B31ULL /* "RAMDISK1" */
#define RAMDISK_MARKER     "PATCHWORK"           /* last 9 bytes of ramdisk.tar */

/* User memory layout (all identity mapped, user accessible):
 *   0x400000 .. 0x1C00000  twelve 2MB program windows (slot i at base + i*2MB)
 *   0x1C00000 .. 0x1E00000 twelve stacks, 0x20000 bytes each
 *   0x1E00000 .. 0x2000000 boot info page
 * Slot 0 is /bin/X and slot 1 is /bin/wm. Other slots hold spawned programs. */
#define KERNEL_LOAD_ADDRESS 0x200000ULL
#define USER_WINDOW_BASE    0x400000ULL
#define USER_WINDOW_SIZE    0x200000ULL
#define MAX_PROCESSES       12
#define X_BASE              (USER_WINDOW_BASE)
#define WM_BASE             (USER_WINDOW_BASE + USER_WINDOW_SIZE)
#define USER_STACK_BASE     0x1C00000ULL
#define USER_STACK_SIZE     0x20000ULL
#define USER_INFO_ADDRESS   0x1E00000ULL
#define USER_MEMORY_END     0x2000000ULL

/* Process IDs: X is pid 1, wm is pid 2, all other pids are spawned. */
#define X_PID     1
#define WM_PID    2

/* Syscall numbers (int 0x80, rax = number). */
#define SYS_POLL_INPUT 0
#define SYS_EXIT       1
#define SYS_SLEEP      3
#define SYS_MSG_SEND   20
#define SYS_MSG_RECV   21
#define SYS_GETPID     22
#define SYS_SPAWN      23 /* rdi = pointer to path, e.g. "bin/gears" */

typedef struct {
    UINT32 Type;     /* 0 = key, 1 = mouse */
    INT32  A;        /* key: character, mouse: dx */
    INT32  B;        /* mouse: dy */
    UINT32 Buttons;  /* mouse: buttons */
} INPUT_EVENT;

/* Process table snapshot for /bin/ps and /bin/top. */
#define PROC_NAME_MAX 24
#define PROC_STATE_RUNNABLE 1
#define PROC_STATE_WAITING  2
#define PROC_STATE_ZOMBIE   3
typedef struct {
    UINT32 Pid;
    UINT32 PPid;
    UINT32 State;
    UINT32 Reserved;
    UINT64 Syscalls;
    UINT64 MemBytes;
    char   Name[PROC_NAME_MAX];
} PROC_INFO;

typedef struct {
    UINT64 Magic;
    UINT64 FramebufferBase;
    UINT64 FramebufferSize;
    UINT64 FramebufferVirtual;
    UINT64 BackbufferBase;
    UINT64 KernelBase;
    UINT64 KernelSize;
    UINT64 RamdiskBase;
    UINT64 RamdiskSize;
    UINT32 Width;
    UINT32 Height;
    UINT32 Pitch;
    UINT32 Ps2Ready;
    UINT32 MouseAvailable;
    UINT32 Reserved;
} BOOT_INFO;

/* One entry of the table at the end of ramdisk.tar. */
typedef struct __attribute__((packed)) {
    UINT64 Magic;
    char   Name[56];
    UINT64 Offset;   /* offset in ramdisk.tar, from the start of the file */
    UINT64 Size;
} RAMDISK_ENTRY;

/* ELF64 header types, shared by bootloader and kernel. */
typedef struct {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} ELF64_EHDR;

typedef struct {
    UINT32 p_type;
    UINT32 p_flags;
    UINT64 p_offset;
    UINT64 p_vaddr;
    UINT64 p_paddr;
    UINT64 p_filesz;
    UINT64 p_memsz;
    UINT64 p_align;
} ELF64_PHDR;

#endif
