/* ============================================================================
 * KERNEL/KERNEL.C - PATCHWORKOS KERNEL
 *
 * The bootloader starts this kernel ELF from ramdisk.tar. The kernel owns
 * paging, GDT/TSS/IDT, the PS/2 driver, the syscall layer and a small
 * cooperative process table with message inboxes. It loads the five
 * userspace programs (bin/X, bin/wm, bin/xterm, bin/sh, bin/gears) from the
 * same ramdisk.tar into fixed 2MB user windows and starts bin/X first.
 * ============================================================================ */

#include "../include/bootinfo.h"

#define PAGE_SIZE_2M 0x200000ULL
#define IDENTITY_MAP_LIMIT 0x100000000ULL

/* ----------------------------------------------------------------------------
 * Port I/O and serial debug output
 * ---------------------------------------------------------------------------- */

static inline void outb(UINT16 port, UINT8 value) {
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline UINT8 inb(UINT16 port) {
    UINT8 value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static void serial_init(void) {
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x80);
    outb(0x3F8 + 0, 0x03);
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x03);
    outb(0x3F8 + 2, 0xC7);
    outb(0x3F8 + 4, 0x0B);
}

static void serial_putc(char c) {
    for (UINT32 attempt = 0; attempt < 100000; attempt++) {
        if (inb(0x3F8 + 5) & 0x20) break;
    }
    outb(0x3F8, (UINT8)c);
}

static void serial_puts(const char *text) {
    while (*text) serial_putc(*text++);
}

static void serial_hex(UINT64 value) {
    static const char digits[] = "0123456789ABCDEF";
    serial_puts("0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        serial_putc(digits[(value >> shift) & 0xF]);
    }
}

static void halt_forever(void) {
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

/* Compiler support routines (freestanding build). */
void *memset(void *dest, int value, UINTN count) {
    UINT8 *d = (UINT8 *)dest;
    while (count--) *d++ = (UINT8)value;
    return dest;
}

void *memcpy(void *dest, const void *src, UINTN count) {
    UINT8 *d = (UINT8 *)dest;
    const UINT8 *s = (const UINT8 *)src;
    while (count--) *d++ = *s++;
    return dest;
}

void *memmove(void *dest, const void *src, UINTN count) {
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

/* ----------------------------------------------------------------------------
 * Ramdisk helper
 * ---------------------------------------------------------------------------- */

/* Find a file in the RAMDISK_ENTRY table at the end of ramdisk.tar. */
static int find_in_ramdisk(const UINT8 *ramdisk, UINT64 ramdisk_size,
                           const char *wanted, UINT64 *offset_out, UINT64 *size_out) {
    if (!ramdisk || ramdisk_size < 17) return 0;
    /* Layout from the end: count (8 bytes), marker (9 bytes), entries. */
    const UINT8 *tail = ramdisk + (ramdisk_size - 17);
    UINT64 count = 0;
    for (UINTN i = 0; i < 8; i++) {
        count |= (UINT64)tail[i] << (i * 8);
    }
    UINT64 table_size = count * sizeof(RAMDISK_ENTRY) + 17;
    if (count == 0 || table_size > ramdisk_size) return 0;
    const UINT8 *marker = ramdisk + (ramdisk_size - 9);
    for (UINTN i = 0; i < 9; i++) {
        if (marker[i] != (UINT8)RAMDISK_MARKER[i]) return 0;
    }
    const RAMDISK_ENTRY *entries =
        (const RAMDISK_ENTRY *)(ramdisk + (ramdisk_size - table_size));
    for (UINT64 index = 0; index < count; index++) {
        if (entries[index].Magic != 0x7261646172ULL) return 0;
        const char *name = entries[index].Name;
        UINTN j = 0;
        while (name[j] && wanted[j] && name[j] == wanted[j]) j++;
        if (name[j] == 0 && wanted[j] == 0) {
            UINT64 file_offset = entries[index].Offset;
            UINT64 file_size = entries[index].Size;
            if (file_offset > ramdisk_size || file_size > ramdisk_size - file_offset) return 0;
            *offset_out = file_offset;
            *size_out = file_size;
            return 1;
        }
    }
    return 0;
}

/* ----------------------------------------------------------------------------
 * Paging
 * ---------------------------------------------------------------------------- */

__attribute__((aligned(4096))) static UINT64 pml4_table[512];
__attribute__((aligned(4096))) static UINT64 pdpt_table[512];
__attribute__((aligned(4096))) static UINT64 identity_pd_tables[4][512];

static inline UINT64 read_msr(UINT32 msr) {
    UINT32 low, high;
    __asm__ __volatile__("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((UINT64)high << 32) | low;
}

static inline void write_msr(UINT32 msr, UINT64 value) {
    UINT32 low = (UINT32)(value & 0xFFFFFFFF);
    UINT32 high = (UINT32)(value >> 32);
    __asm__ __volatile__("wrmsr" : : "c"(msr), "a"(low), "d"(high));
}

static int enable_framebuffer_write_combining(void) {
    UINT32 eax = 1, ebx, ecx, edx;
    __asm__ __volatile__("cpuid"
                         : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if ((edx & (1U << 16)) == 0) return 0;

    UINT64 pat = read_msr(0x277);
    pat = (pat & ~(0xFFULL << 8)) | (0x01ULL << 8);
    __asm__ __volatile__("wbinvd" ::: "memory");
    write_msr(0x277, pat);
    __asm__ __volatile__("wbinvd" ::: "memory");
    return 1;
}

static int setup_paging(const BOOT_INFO *info) {
    UINT64 framebuffer_base = info->FramebufferBase;
    UINT64 framebuffer_size = info->FramebufferSize;
    UINT64 backbuffer_base = info->BackbufferBase;
    UINT64 backbuffer_size = (UINT64)info->Pitch * info->Height * sizeof(UINT32);
    UINT64 ramdisk_base = info->RamdiskBase;
    UINT64 ramdisk_size = info->RamdiskSize;

    if (framebuffer_size == 0 || framebuffer_base + framebuffer_size < framebuffer_base ||
        framebuffer_base + framebuffer_size > IDENTITY_MAP_LIMIT) {
        return 0;
    }
    if (backbuffer_base + backbuffer_size < backbuffer_base ||
        backbuffer_base + backbuffer_size > IDENTITY_MAP_LIMIT) {
        return 0;
    }
    if (ramdisk_base == 0 || ramdisk_base + ramdisk_size < ramdisk_base ||
        ramdisk_base + ramdisk_size > IDENTITY_MAP_LIMIT) {
        return 0;
    }

    UINT64 framebuffer_aligned = framebuffer_base & ~(PAGE_SIZE_2M - 1);
    UINT64 framebuffer_pages =
        (framebuffer_size + (framebuffer_base - framebuffer_aligned) + PAGE_SIZE_2M - 1) /
        PAGE_SIZE_2M;
    UINT64 framebuffer_end = framebuffer_aligned + framebuffer_pages * PAGE_SIZE_2M;

    UINT64 backbuffer_aligned = backbuffer_base & ~(PAGE_SIZE_2M - 1);
    UINT64 backbuffer_pages =
        (backbuffer_size + (backbuffer_base - backbuffer_aligned) + PAGE_SIZE_2M - 1) /
        PAGE_SIZE_2M;
    UINT64 backbuffer_end = backbuffer_aligned + backbuffer_pages * PAGE_SIZE_2M;

    int framebuffer_wc = enable_framebuffer_write_combining();

    memset(pml4_table, 0, sizeof(pml4_table));
    memset(pdpt_table, 0, sizeof(pdpt_table));
    memset(identity_pd_tables, 0, sizeof(identity_pd_tables));

    pml4_table[0] = (UINT64)pdpt_table | 0x07;
    for (UINTN pdpt_index = 0; pdpt_index < 4; pdpt_index++) {
        pdpt_table[pdpt_index] = (UINT64)identity_pd_tables[pdpt_index] | 0x07;
        for (UINTN pd_index = 0; pd_index < 512; pd_index++) {
            UINT64 physical = ((UINT64)pdpt_index * 512 + pd_index) * PAGE_SIZE_2M;
            int is_framebuffer = physical >= framebuffer_aligned && physical < framebuffer_end;
            int is_backbuffer = physical >= backbuffer_aligned && physical < backbuffer_end;
            /* User pages: programs, stacks and boot info (0x400000..0x1FFFFFF). */
            int is_program_page = physical >= USER_WINDOW_BASE && physical < USER_MEMORY_END;
            int is_user = is_framebuffer || is_backbuffer || is_program_page;

            /* Present, writable, 2MB page. Kernel pages stay supervisor only. */
            UINT64 flags = 0x83;
            if (is_user) flags |= 0x04;
            if (is_framebuffer) flags |= framebuffer_wc ? 0x08 : 0x10;
            identity_pd_tables[pdpt_index][pd_index] = physical | flags;
        }
    }

    __asm__ __volatile__("cli" ::: "memory");
    __asm__ __volatile__("movq %0, %%cr3" : : "r"((UINT64)pml4_table) : "memory");
    return 1;
}

/* ----------------------------------------------------------------------------
 * GDT, TSS and IDT
 * ---------------------------------------------------------------------------- */

typedef struct __attribute__((packed)) {
    UINT16 limit;
    UINT64 base;
} DESCRIPTOR_POINTER;

typedef struct __attribute__((packed)) {
    UINT32 reserved0;
    UINT64 rsp0;
    UINT64 rsp1;
    UINT64 rsp2;
    UINT64 reserved1;
    UINT64 ist1;
    UINT64 ist2;
    UINT64 ist3;
    UINT64 ist4;
    UINT64 ist5;
    UINT64 ist6;
    UINT64 ist7;
    UINT64 reserved2;
    UINT16 reserved3;
    UINT16 iomap_base;
} TSS;

typedef struct __attribute__((packed)) {
    UINT16 offset_low;
    UINT16 selector;
    UINT8  ist;
    UINT8  type_attr;
    UINT16 offset_mid;
    UINT32 offset_high;
    UINT32 zero;
} IDT_ENTRY;

extern UINT8 kernel_stack_top[];

static UINT64 gdt[7];
static TSS tss;
static IDT_ENTRY idt[256];

static void gdt_init(void) {
    memset(&tss, 0, sizeof(tss));
    tss.rsp0 = (UINT64)kernel_stack_top;
    tss.iomap_base = sizeof(TSS);

    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFULL; /* kernel code, 64-bit */
    gdt[2] = 0x00CF92000000FFFFULL; /* kernel data */
    gdt[3] = 0x00AFFA000000FFFFULL; /* user code, 64-bit, DPL 3 */
    gdt[4] = 0x00CFF2000000FFFFULL; /* user data, DPL 3 */

    UINT64 tss_base = (UINT64)&tss;
    UINT64 tss_limit = sizeof(TSS) - 1;
    gdt[5] = (tss_limit & 0xFFFF) |
             ((tss_base & 0xFFFFFF) << 16) |
             (0x89ULL << 40) |
             (((tss_base >> 24) & 0xFF) << 56);
    gdt[6] = (tss_base >> 32) & 0xFFFFFFFF;

    DESCRIPTOR_POINTER gdtr;
    gdtr.limit = sizeof(gdt) - 1;
    gdtr.base = (UINT64)gdt;

    __asm__ __volatile__(
        "lgdt %0\n\t"
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "movw $0x10, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        :
        : "m"(gdtr)
        : "rax", "memory");

    UINT16 tss_selector = 0x28;
    __asm__ __volatile__("ltr %0" : : "rm"(tss_selector));
}

extern void isr0(void);
extern void isr1(void);
extern void isr2(void);
extern void isr3(void);
extern void isr4(void);
extern void isr5(void);
extern void isr6(void);
extern void isr7(void);
extern void isr8(void);
extern void isr9(void);
extern void isr10(void);
extern void isr11(void);
extern void isr12(void);
extern void isr13(void);
extern void isr14(void);
extern void isr15(void);
extern void isr16(void);
extern void isr17(void);
extern void isr18(void);
extern void isr19(void);
extern void isr20(void);
extern void isr21(void);
extern void isr22(void);
extern void isr23(void);
extern void isr24(void);
extern void isr25(void);
extern void isr26(void);
extern void isr27(void);
extern void isr28(void);
extern void isr29(void);
extern void isr30(void);
extern void isr128(void);
extern void isr_default(void);

static void idt_set_gate(UINT8 vector, void (*handler)(void), UINT8 dpl) {
    UINT64 address = (UINT64)handler;
    idt[vector].offset_low = (UINT16)(address & 0xFFFF);
    idt[vector].selector = 0x08;
    idt[vector].ist = 0;
    idt[vector].type_attr = (UINT8)(0x8E | (dpl << 5));
    idt[vector].offset_mid = (UINT16)((address >> 16) & 0xFFFF);
    idt[vector].offset_high = (UINT32)((address >> 32) & 0xFFFFFFFF);
    idt[vector].zero = 0;
}

static void idt_init(void) {
    static void (*const exception_stubs[31])(void) = {
        isr0, isr1, isr2, isr3, isr4, isr5, isr6, isr7, isr8, isr9,
        isr10, isr11, isr12, isr13, isr14, isr15, isr16, isr17, isr18, isr19,
        isr20, isr21, isr22, isr23, isr24, isr25, isr26, isr27, isr28, isr29,
        isr30
    };

    for (UINTN vector = 0; vector < 256; vector++) {
        idt_set_gate((UINT8)vector, isr_default, 0);
    }
    for (UINTN vector = 0; vector <= 30; vector++) {
        idt_set_gate((UINT8)vector, exception_stubs[vector], 0);
    }
    idt_set_gate(128, isr128, 3);

    DESCRIPTOR_POINTER idtr;
    idtr.limit = sizeof(idt) - 1;
    idtr.base = (UINT64)idt;
    __asm__ __volatile__("lidt %0" : : "m"(idtr));
}

/* ----------------------------------------------------------------------------
 * PS/2 keyboard and mouse driver (kernel only)
 * ---------------------------------------------------------------------------- */

#define EVENT_QUEUE_SIZE 64

static INPUT_EVENT g_EventQueue[EVENT_QUEUE_SIZE];
static UINT32 g_EventHead;
static UINT32 g_EventTail;
static UINT32 g_EventCount;
static int g_Ps2Ready;
static int g_MouseAvailable;
static UINT8 g_MousePacket[3];
static UINT8 g_MousePacketIndex;

static void queue_event(UINT32 type, INT32 a, INT32 b, UINT32 buttons) {
    if (g_EventCount >= EVENT_QUEUE_SIZE) return;
    g_EventQueue[g_EventTail].Type = type;
    g_EventQueue[g_EventTail].A = a;
    g_EventQueue[g_EventTail].B = b;
    g_EventQueue[g_EventTail].Buttons = buttons;
    g_EventTail = (g_EventTail + 1) & (EVENT_QUEUE_SIZE - 1);
    g_EventCount++;
}

static UINT8 ps2_read_status(void) { return inb(0x64); }
static UINT8 ps2_read_data(void) { return inb(0x60); }
static void ps2_write_command(UINT8 value) { outb(0x64, value); }
static void ps2_write_data(UINT8 value) { outb(0x60, value); }

static int ps2_wait_input_empty(void) {
    for (UINT32 attempt = 0; attempt < 100000; attempt++) {
        if ((ps2_read_status() & 0x02) == 0) return 1;
    }
    return 0;
}

static int ps2_wait_output_full(void) {
    for (UINT32 attempt = 0; attempt < 100000; attempt++) {
        if (ps2_read_status() & 0x01) return 1;
    }
    return 0;
}

static int ps2_mouse_command(UINT8 command) {
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_command(0xD4);
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_data(command);
    if (!ps2_wait_output_full()) return 0;
    return ps2_read_data() == 0xFA;
}

static int ps2_initialize(void) {
    if (ps2_read_status() == 0xFF || !ps2_wait_input_empty()) return 0;
    ps2_write_command(0xAE);
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_command(0xA8);
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_command(0x20);
    if (!ps2_wait_output_full()) return 0;
    UINT8 config = ps2_read_data();
    config = (UINT8)((config | 0x40) & ~0x33);
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_command(0x60);
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_data(config);
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_command(0xAE);
    if (!ps2_wait_input_empty()) return 0;
    ps2_write_command(0xA8);
    g_Ps2Ready = 1;
    if (ps2_mouse_command(0xF6)) g_MouseAvailable = ps2_mouse_command(0xF4);
    return g_Ps2Ready;
}

static void ps2_keyboard_byte(UINT8 byte) {
    static UINT8 left_shift;
    static UINT8 right_shift;
    static UINT8 caps_lock;
    static UINT8 extended;
    static const char scan_codes[128] = {
        [0x01] = 0x1B,
        [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
        [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8',
        [0x0A] = '9', [0x0B] = '0', [0x0C] = '-', [0x0D] = '=',
        [0x0E] = '\b', [0x0F] = '\t', [0x10] = 'q', [0x11] = 'w',
        [0x12] = 'e', [0x13] = 'r', [0x14] = 't', [0x15] = 'y',
        [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
        [0x1A] = '[', [0x1B] = ']', [0x1C] = '\r', [0x1E] = 'a',
        [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
        [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l',
        [0x27] = ';', [0x28] = '\'', [0x29] = '`', [0x2B] = '\\',
        [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v',
        [0x30] = 'b', [0x31] = 'n', [0x32] = 'm', [0x33] = ',',
        [0x34] = '.', [0x35] = '/', [0x39] = ' '
    };

    if (byte == 0xE0) {
        extended = 1;
        return;
    }
    if (extended) {
        extended = 0;
        return;
    }

    UINT8 released = byte & 0x80;
    UINT8 scan_code = byte & 0x7F;
    if (scan_code == 0x2A) { left_shift = !released; return; }
    if (scan_code == 0x36) { right_shift = !released; return; }
    if (released) return;
    if (scan_code == 0x3A) { caps_lock = !caps_lock; return; }

    char ch = scan_codes[scan_code];
    if (ch >= 'a' && ch <= 'z') {
        if ((left_shift || right_shift) != caps_lock) ch = (char)(ch - 'a' + 'A');
    } else if (left_shift || right_shift) {
        switch (ch) {
            case '1': ch = '!'; break; case '2': ch = '@'; break;
            case '3': ch = '#'; break; case '4': ch = '$'; break;
            case '5': ch = '%'; break; case '6': ch = '^'; break;
            case '7': ch = '&'; break; case '8': ch = '*'; break;
            case '9': ch = '('; break; case '0': ch = ')'; break;
            case '-': ch = '_'; break; case '=': ch = '+'; break;
            case '[': ch = '{'; break; case ']': ch = '}'; break;
            case ';': ch = ':'; break; case '\'': ch = '"'; break;
            case '`': ch = '~'; break; case '\\': ch = '|'; break;
            case ',': ch = '<'; break; case '.': ch = '>'; break;
            case '/': ch = '?'; break;
        }
    }
    if (ch) queue_event(0, (UINT8)ch, 0, 0);
}

static void ps2_mouse_byte(UINT8 byte) {
    if (g_MousePacketIndex == 0 && (byte & 0x08) == 0) return;
    g_MousePacket[g_MousePacketIndex++] = byte;
    if (g_MousePacketIndex < 3) return;
    g_MousePacketIndex = 0;
    if (g_MousePacket[0] & 0xC0) return;
    queue_event(1, (INT8)g_MousePacket[1], -(INT8)g_MousePacket[2],
                g_MousePacket[0] & 0x01);
}

static void poll_ps2_bytes(void) {
    if (!g_Ps2Ready) return;
    for (UINT32 attempt = 0; attempt < 64; attempt++) {
        UINT8 status = ps2_read_status();
        if ((status & 0x01) == 0) break;
        UINT8 byte = ps2_read_data();
        if (status & 0x20) {
            if (g_MouseAvailable) ps2_mouse_byte(byte);
        } else {
            ps2_keyboard_byte(byte);
        }
    }
}


typedef struct {
    UINT64 r15, r14, r13, r12, r11, r10, r9, r8;
    UINT64 rdi, rsi, rbp, rbx, rdx, rcx, rax;
    UINT64 vector, error;
    UINT64 rip, cs, rflags, rsp, ss;
} REGISTERS;

/* ----------------------------------------------------------------------------
 * Processes and message queues
 * ---------------------------------------------------------------------------- */

#define MSG_BYTES 256
#define INBOX_SIZE 64

typedef struct {
    UINT32 Len;
    UINT8  Data[MSG_BYTES];
} PMESSAGE;

typedef struct {
    int       Alive;
    REGISTERS Regs;
    PMESSAGE  Inbox[INBOX_SIZE];
    UINT32    Head, Tail, Count;
} PROCESS;

static PROCESS g_Procs[MAX_PROCESSES];
static int g_Current;
static const UINT8 *g_Ramdisk;
static UINT64 g_RamdiskSize;

/* Switch to the next live process. Called from the syscall handler. */
static void schedule_next(REGISTERS *regs) {
    g_Procs[g_Current].Regs = *regs;
    int next = g_Current;
    for (int i = 1; i <= MAX_PROCESSES; i++) {
        int index = (g_Current + i) % MAX_PROCESSES;
        if (g_Procs[index].Alive) { next = index; break; }
    }
    g_Current = next;
    *regs = g_Procs[next].Regs;
}

/* Returns 0 on success, -1 if the target inbox is full, -2 on a bad call. */
static INT64 sys_msg_send(INT32 target_pid, const UINT8 *data, UINT64 len) {
    if (target_pid < 1 || target_pid > MAX_PROCESSES) return -2;
    PROCESS *target = &g_Procs[target_pid - 1];
    if (!target->Alive || !data || len == 0 || len > MSG_BYTES) return -2;
    if (target->Count >= INBOX_SIZE) return -1;
    PMESSAGE *slot = &target->Inbox[target->Tail];
    slot->Len = (UINT32)len;
    memcpy(slot->Data, data, (UINTN)len);
    /* XMSG layout: Type, Win, Sender. Store the sender pid in Sender. */
    if (len >= 12) {
        UINT32 sender = (UINT32)(g_Current + 1);
        memcpy(slot->Data + 8, &sender, sizeof(sender));
    }
    target->Tail = (target->Tail + 1) & (INBOX_SIZE - 1);
    target->Count++;
    return 0;
}

static INT64 sys_msg_recv(UINT8 *data, UINT64 maxlen) {
    PROCESS *self = &g_Procs[g_Current];
    if (self->Count == 0) return 0;
    PMESSAGE *slot = &self->Inbox[self->Head];
    UINT64 n = slot->Len < maxlen ? slot->Len : maxlen;
    if (data) {
        memcpy(data, slot->Data, (UINTN)n);
    }
    self->Head = (self->Head + 1) & (INBOX_SIZE - 1);
    self->Count--;
    return (INT64)n;
}

static INT64 sys_poll_input(INPUT_EVENT *out, UINT32 max_events) {
    poll_ps2_bytes();
    UINT32 count = 0;
    while (count < max_events && g_EventCount > 0) {
        out[count++] = g_EventQueue[g_EventHead];
        g_EventHead = (g_EventHead + 1) & (EVENT_QUEUE_SIZE - 1);
        g_EventCount--;
    }
    return (INT64)count;
}

static INT64 spawn_program(const char *name);

static INT64 syscall_dispatch(REGISTERS *regs) {
    UINT64 number = regs->rax;
    switch (number) {
        case SYS_POLL_INPUT:
            return sys_poll_input((INPUT_EVENT *)regs->rdi, (UINT32)regs->rsi);
        case SYS_SLEEP:
            poll_ps2_bytes();
            return 0; /* the interrupt handler switches to the next process */
        case SYS_MSG_SEND:
            return sys_msg_send((INT32)regs->rdi, (const UINT8 *)regs->rsi, regs->rdx);
        case SYS_MSG_RECV:
            return sys_msg_recv((UINT8 *)regs->rdi, regs->rsi);
        case SYS_GETPID:
            return g_Current + 1;
        case SYS_SPAWN: {
            const char *name = (const char *)regs->rdi;
            if ((UINT64)name < USER_WINDOW_BASE || (UINT64)name >= USER_MEMORY_END) return -2;
            char buf[64];
            UINTN i = 0;
            while (i + 1 < sizeof(buf) && name[i]) {
                if ((UINT64)(name + i) >= USER_MEMORY_END) return -2;
                buf[i] = name[i];
                i++;
            }
            buf[i] = 0;
            return spawn_program(buf);
        }
        default:
            return -1;
    }
}

void interrupt_handler(REGISTERS *regs) {
    if (regs->vector == 0x80) {
        UINT64 number = regs->rax;
        if (number == SYS_EXIT) {
            PROCESS *self = &g_Procs[g_Current];
            self->Alive = 0;
            self->Head = self->Tail = self->Count = 0;
            schedule_next(regs);
            return;
        }
        regs->rax = (UINT64)syscall_dispatch(regs);
        if (number == SYS_SLEEP) schedule_next(regs);
        return;
    }

    serial_puts("\nkernel: exception vector=");
    serial_hex(regs->vector);
    serial_puts(" error=");
    serial_hex(regs->error);
    serial_puts(" rip=");
    serial_hex(regs->rip);
    if (regs->vector == 14) {
        UINT64 cr2;
        __asm__ __volatile__("movq %%cr2, %0" : "=r"(cr2));
        serial_puts(" cr2=");
        serial_hex(cr2);
    }
    serial_puts("\n");
    halt_forever();
}

/* ----------------------------------------------------------------------------
 * Load the userspace ELF from the ramdisk and enter ring 3
 * ---------------------------------------------------------------------------- */

/* Dynamic section and relocation entries of a position-independent ELF. */
typedef struct {
    INT64  tag;
    UINT64 value;
} ELF64_DYN;

typedef struct {
    UINT64 offset;
    UINT64 info;
    INT64  addend;
} ELF64_RELA;

#define PT_LOAD          1
#define PT_DYNAMIC       2
#define DT_NULL          0
#define DT_RELA          7
#define DT_RELASZ        8
#define DT_RELAENT       9
#define R_X86_64_RELATIVE 8

/* Load a position-independent ELF into the 2MB window at base and apply its
 * relative relocations. Returns the entry address, or 0 on failure. */
static UINT64 load_elf_pie(const UINT8 *elf, UINT64 size, UINT64 base) {
    if (!elf || size < sizeof(ELF64_EHDR)) return 0;
    const ELF64_EHDR *header = (const ELF64_EHDR *)elf;
    if (header->e_ident[0] != 0x7F || header->e_ident[1] != 'E' ||
        header->e_ident[2] != 'L' || header->e_ident[3] != 'F' ||
        header->e_type != 3 || header->e_machine != 62 || header->e_phoff == 0) {
        return 0;
    }
    if (header->e_phoff > size || header->e_phentsize != sizeof(ELF64_PHDR) ||
        (UINT64)header->e_phnum > (size - header->e_phoff) / sizeof(ELF64_PHDR)) {
        return 0;
    }

    const ELF64_PHDR *phdrs = (const ELF64_PHDR *)(elf + header->e_phoff);
    for (UINT16 index = 0; index < header->e_phnum; index++) {
        if (phdrs[index].p_type != PT_LOAD) continue;
        UINT64 memsz = phdrs[index].p_memsz;
        UINT64 filesz = phdrs[index].p_filesz;
        UINT64 offset = phdrs[index].p_offset;
        UINT64 vaddr = phdrs[index].p_vaddr;
        if (offset > size || filesz > size - offset || memsz < filesz) return 0;
        if (vaddr > USER_WINDOW_SIZE || memsz > USER_WINDOW_SIZE - vaddr) return 0;
        UINT8 *dest = (UINT8 *)(base + vaddr);
        for (UINT64 i = 0; i < filesz; i++) dest[i] = elf[offset + i];
        for (UINT64 i = filesz; i < memsz; i++) dest[i] = 0;
    }

    /* Find the relocation table in PT_DYNAMIC and apply relative relocations. */
    UINT64 rela = 0, rela_size = 0, rela_ent = sizeof(ELF64_RELA);
    for (UINT16 index = 0; index < header->e_phnum; index++) {
        if (phdrs[index].p_type != PT_DYNAMIC) continue;
        UINT64 vaddr = phdrs[index].p_vaddr;
        UINT64 count = phdrs[index].p_memsz / sizeof(ELF64_DYN);
        if (vaddr > USER_WINDOW_SIZE || count * sizeof(ELF64_DYN) > USER_WINDOW_SIZE - vaddr) return 0;
        const ELF64_DYN *dyn = (const ELF64_DYN *)(base + vaddr);
        for (UINT64 i = 0; i < count; i++) {
            if (dyn[i].tag == DT_NULL) break;
            if (dyn[i].tag == DT_RELA) rela = dyn[i].value;
            else if (dyn[i].tag == DT_RELASZ) rela_size = dyn[i].value;
            else if (dyn[i].tag == DT_RELAENT) rela_ent = dyn[i].value;
        }
    }
    if (rela_size > 0) {
        if (rela_ent != sizeof(ELF64_RELA) || rela_size % rela_ent) return 0;
        if (rela > USER_WINDOW_SIZE || rela_size > USER_WINDOW_SIZE - rela) return 0;
        UINT64 count = rela_size / rela_ent;
        const ELF64_RELA *rels = (const ELF64_RELA *)(base + rela);
        for (UINT64 i = 0; i < count; i++) {
            UINT32 type = (UINT32)(rels[i].info & 0xFFFFFFFFULL);
            if (type != R_X86_64_RELATIVE) return 0;
            if (rels[i].offset > USER_WINDOW_SIZE - sizeof(UINT64)) return 0;
            *(UINT64 *)(base + rels[i].offset) = base + (UINT64)rels[i].addend;
        }
    }

    if (header->e_entry >= USER_WINDOW_SIZE) return 0;
    return base + header->e_entry;
}

static UINT64 slot_base(int slot) {
    return USER_WINDOW_BASE + (UINT64)slot * USER_WINDOW_SIZE;
}

static UINT64 slot_stack_top(int slot) {
    return USER_STACK_BASE + (UINT64)(slot + 1) * USER_STACK_SIZE;
}

static int slot_stack_ok(int slot) {
    return slot >= 0 && slot < MAX_PROCESSES;
}

/* Load a program from ramdisk.tar into process slot and mark it alive. */
static int load_program(int slot, const char *name) {
    if (!slot_stack_ok(slot)) return 0;
    g_Procs[slot].Alive = 0;
    UINT64 offset = 0, size = 0;
    if (!find_in_ramdisk(g_Ramdisk, g_RamdiskSize, name, &offset, &size)) return 0;
    UINT64 base = slot_base(slot);
    memset((void *)base, 0, USER_WINDOW_SIZE);
    memset((void *)(USER_STACK_BASE + (UINT64)slot * USER_STACK_SIZE), 0, USER_STACK_SIZE);
    UINT64 entry = load_elf_pie(g_Ramdisk + offset, size, base);
    if (!entry) return 0;

    PROCESS *p = &g_Procs[slot];
    memset(p, 0, sizeof(*p));
    p->Alive = 1;
    p->Regs.rip = entry;
    p->Regs.cs = 0x1B;
    p->Regs.rflags = 0x202;
    p->Regs.rsp = slot_stack_top(slot);
    p->Regs.ss = 0x23;
    p->Regs.rdi = USER_INFO_ADDRESS;
    return 1;
}

static int name_equal(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Put a new program into the first free slot (slots 0 and 1 are X and wm).
 * Only client programs can be spawned, not X, wm or the kernel.
 * Returns the new pid, or a negative value if no slot or load failed. */
static INT64 spawn_program(const char *name) {
    static const char *const allowed[] = { "bin/xterm", "bin/sh", "bin/gears" };
    int allowed_name = 0;
    for (UINTN i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (name_equal(name, allowed[i])) allowed_name = 1;
    }
    if (!allowed_name) return -2;
    int slot = -1;
    for (int i = 2; i < MAX_PROCESSES; i++) {
        if (!g_Procs[i].Alive) { slot = i; break; }
    }
    if (slot < 0) return -3;
    if (!load_program(slot, name)) return -2;
    return slot + 1;
}

static void enter_userspace(UINT64 entry, UINT64 info, UINT64 stack_top) {
    __asm__ __volatile__(
        "cli\n\t"
        "movw $0x23, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        "pushq $0x23\n\t"
        "pushq %0\n\t"
        "pushq $0x2\n\t"
        "pushq $0x1B\n\t"
        "pushq %1\n\t"
        "movq %2, %%rdi\n\t"
        "xorq %%rbp, %%rbp\n\t"
        "iretq\n\t"
        :
        : "r"(stack_top), "r"(entry), "r"(info)
        : "rax", "memory");
    halt_forever();
}

/* ----------------------------------------------------------------------------
 * Kernel entry
 * ---------------------------------------------------------------------------- */

void kernel_main(const BOOT_INFO *boot_info) {
    serial_init();
    serial_puts("kernel: start\n");

    if (!boot_info || boot_info->Magic != BOOTINFO_MAGIC) {
        serial_puts("kernel: bad boot info\n");
        halt_forever();
    }

    BOOT_INFO info;
    memcpy(&info, boot_info, sizeof(info));

    /* Find ramdisk.tar through the marker the bootloader put at a fixed address. */
    const RAMDISK_INFO *ramdisk_info = (const RAMDISK_INFO *)RAMDISK_INFO_ADDRESS;
    if (ramdisk_info->Magic != RAMDISK_INFO_MAGIC || !ramdisk_info->Address) {
        serial_puts("kernel: ramdisk info missing\n");
        halt_forever();
    }
    info.RamdiskBase = ramdisk_info->Address;
    info.RamdiskSize = ramdisk_info->Size;

    serial_puts("kernel: ramdisk at ");
    serial_hex(info.RamdiskBase);
    serial_puts(" size ");
    serial_hex(info.RamdiskSize);
    serial_puts("\n");

    if (!setup_paging(&info)) {
        serial_puts("kernel: paging setup failed\n");
        halt_forever();
    }
    serial_puts("kernel: paging ok\n");

    gdt_init();
    idt_init();
    serial_puts("kernel: gdt/idt ok\n");

    /* Clear all user program windows, stacks and the boot info page. */
    memset((void *)USER_WINDOW_BASE, 0, USER_MEMORY_END - USER_WINDOW_BASE);

    ps2_initialize();
    serial_puts(g_MouseAvailable ? "kernel: mouse available\n"
                                 : "kernel: mouse not available\n");

    BOOT_INFO *user_info = (BOOT_INFO *)USER_INFO_ADDRESS;
    memset(user_info, 0, sizeof(BOOT_INFO));
    user_info->Magic = BOOTINFO_MAGIC;
    user_info->FramebufferBase = info.FramebufferBase;
    user_info->FramebufferSize = info.FramebufferSize;
    user_info->FramebufferVirtual = info.FramebufferBase;
    user_info->BackbufferBase = info.BackbufferBase;
    user_info->KernelBase = info.KernelBase;
    user_info->KernelSize = info.KernelSize;
    user_info->Width = info.Width;
    user_info->Height = info.Height;
    user_info->Pitch = info.Pitch;
    user_info->Ps2Ready = g_Ps2Ready ? 1 : 0;
    user_info->MouseAvailable = g_MouseAvailable ? 1 : 0;

    g_Ramdisk = (const UINT8 *)info.RamdiskBase;
    g_RamdiskSize = info.RamdiskSize;

    /* Slot 0 is X, slot 1 is wm. Start X first, with wm and one xterm ready. */
    static const char *const boot_names[2] = { "bin/X", "bin/wm" };
    for (int slot = 0; slot < 2; slot++) {
        if (!load_program(slot, boot_names[slot])) {
            serial_puts("kernel: cannot load ");
            serial_puts(boot_names[slot]);
            serial_puts("\n");
            halt_forever();
        }
        serial_puts("kernel: loaded ");
        serial_puts(boot_names[slot]);
        serial_puts(" at ");
        serial_hex(slot_base(slot));
        serial_puts("\n");
    }
    if (load_program(2, "bin/xterm")) {
        serial_puts("kernel: loaded bin/xterm at ");
        serial_hex(slot_base(2));
        serial_puts("\n");
    } else {
        serial_puts("kernel: cannot load initial bin/xterm\n");
    }

    g_Current = 0;
    serial_puts("kernel: starting bin/X\n");
    enter_userspace(g_Procs[0].Regs.rip, USER_INFO_ADDRESS, g_Procs[0].Regs.rsp);
}
