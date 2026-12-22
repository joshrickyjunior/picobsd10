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
#include "../include/fbsd.h"
#include "vfs.h"
#include "qca6174.h"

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

void kernel_serial_write(const UINT8 *buf, UINT64 len) {
    for (UINT64 i = 0; i < len; i++) serial_putc((char)buf[i]);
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

/* Map an MMIO region that lies above the 4GB identity map into a fixed
 * virtual window (PML4 slot 1, starting at 0x0000008000000000). The region
 * must fit in one 2MB page. Returns the virtual base for phys, or 0 on error. */
static UINT64 high_pdpt_table[512] __attribute__((aligned(4096)));
static UINT64 high_pd_table[512] __attribute__((aligned(4096)));
#define MMIO_WINDOW_VIRT 0x0000008000000000ULL
UINT64 kernel_map_mmio(UINT64 phys, UINT64 size) {
    if (phys == 0 || size == 0 || size > PAGE_SIZE_2M) return 0;
    UINT64 offset = phys & (PAGE_SIZE_2M - 1);
    if (offset + size > PAGE_SIZE_2M) return 0;
    if (pml4_table[1] == 0) {
        memset(high_pdpt_table, 0, sizeof(high_pdpt_table));
        memset(high_pd_table, 0, sizeof(high_pd_table));
        high_pdpt_table[0] = (UINT64)high_pd_table | 0x03;
        pml4_table[1] = (UINT64)high_pdpt_table | 0x03;
    }
    /* Present, writable, page size 2MB, uncached (PCD). */
    high_pd_table[0] = (phys & ~(PAGE_SIZE_2M - 1)) | 0x93;
    __asm__ __volatile__("invlpg (%0)" : : "r"(MMIO_WINDOW_VIRT) : "memory");
    return MMIO_WINDOW_VIRT + offset;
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

extern void syscall_entry(void);

static void syscall_init(void) {
    /* Enable SYSCALL/SYSRET (EFER.SCE) and set STAR, LSTAR and SFMASK. */
    UINT64 efer = read_msr(0xC0000080);
    write_msr(0xC0000080, efer | 1ULL);
    write_msr(0xC0000081, ((UINT64)0x10 << 48) | ((UINT64)0x08 << 32));
    write_msr(0xC0000082, (UINT64)syscall_entry);
    write_msr(0xC0000084, 0x200); /* clear IF on entry */
}

static void gdt_init(void) {
    memset(&tss, 0, sizeof(tss));
    tss.rsp0 = (UINT64)kernel_stack_top;
    tss.iomap_base = sizeof(TSS);

    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFULL; /* kernel code, 64-bit (0x08) */
    gdt[2] = 0x00CF92000000FFFFULL; /* kernel data (0x10) */
    gdt[3] = 0x00CFF2000000FFFFULL; /* user data, DPL 3 (0x1B) */
    gdt[4] = 0x00AFFA000000FFFFULL; /* user code, 64-bit, DPL 3 (0x23) */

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
    if (!released && scan_code == 0x3A) { caps_lock = !caps_lock; return; }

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
    /* INPUT_EVENT.B is the key press flag for Type 0 events. */
    if (ch) queue_event(0, (UINT8)ch, released ? 0 : 1, 0);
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
 * Processes, FreeBSD syscalls and message queues
 * ---------------------------------------------------------------------------- */

#define MSG_BYTES 256
#define INBOX_SIZE 64
#define SYSCALL_BLOCKED ((INT64)(-0x7FFFFFFFFFFFFFFFLL))

typedef struct {
    UINT32 Len;
    UINT8  Data[MSG_BYTES];
} PMESSAGE;

typedef struct {
    int       Alive;
    int       Zombie;
    int       Waiting;
    UINT32    PPid;
    int       ExitStatus;
    REGISTERS Regs;
    PMESSAGE  Inbox[INBOX_SIZE];
    UINT32    Head, Tail, Count;
    VFILE     Fds[VFS_MAX_FDS];
    int       Cwd;
    UINT32    Umask;
    INT32     WaitPid;
    UINT64    WaitStatusPtr;
    UINT64    WaitRusagePtr;
    UINT64    Syscalls;
    char      Name[PROC_NAME_MAX];
} PROCESS;

static PROCESS g_Procs[MAX_PROCESSES];
static int g_Current;
static const UINT8 *g_Ramdisk;
static UINT64 g_RamdiskSize;
static UINT64 g_ClockTicks;

static UINT64 load_elf_pie(const UINT8 *elf, UINT64 size, UINT64 base);
static void process_set_name(PROCESS *p, const char *path);
static UINT64 slot_base(int slot);
static UINT64 slot_stack_top(int slot);
static int load_program_file(int slot, const char *path, UINT32 ppid, int open_stdio);
static INT64 spawn_program(const char *name);

/* --- user memory access ---------------------------------------------------- */

static int user_range_ok(UINT64 addr, UINT64 len) {
    if (addr < USER_WINDOW_BASE || addr >= USER_MEMORY_END) return 0;
    if (len > USER_MEMORY_END - addr) return 0;
    return 1;
}

static int copy_from_user(void *dst, UINT64 src, UINT64 len) {
    if (len == 0) return 0;
    if (!user_range_ok(src, len)) return -EFAULT;
    const UINT8 *s = (const UINT8 *)src;
    UINT8 *d = (UINT8 *)dst;
    for (UINT64 i = 0; i < len; i++) d[i] = s[i];
    return 0;
}

static int copy_to_user(UINT64 dst, const void *src, UINT64 len) {
    if (len == 0) return 0;
    if (!user_range_ok(dst, len)) return -EFAULT;
    const UINT8 *s = (const UINT8 *)src;
    UINT8 *d = (UINT8 *)dst;
    for (UINT64 i = 0; i < len; i++) d[i] = s[i];
    return 0;
}

static int copy_user_string(UINT64 addr, char *out, int max) {
    if (addr < USER_WINDOW_BASE || addr >= USER_MEMORY_END) return -EFAULT;
    for (int i = 0; i < max - 1; i++) {
        if (!user_range_ok(addr + (UINT64)i, 1)) return -EFAULT;
        char c = ((const char *)addr)[i];
        out[i] = c;
        if (c == 0) return 0;
    }
    out[max - 1] = 0;
    return -ENAMETOOLONG;
}

/* --- process table --------------------------------------------------------- */

static void process_close_fds(PROCESS *p) {
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        if (p->Fds[i].Used) vfs_close(p->Fds, i);
    }
}

static void process_open_stdio(PROCESS *p) {
    for (int i = 0; i < 3; i++) {
        if (vfs_open_console(p->Fds) < 0) break;
    }
}

/* Switch to the next live, runnable process. */
static void schedule_next(REGISTERS *regs) {
    g_Procs[g_Current].Regs = *regs;
    int next = g_Current;
    for (int i = 1; i <= MAX_PROCESSES; i++) {
        int index = (g_Current + i) % MAX_PROCESSES;
        if (g_Procs[index].Alive && !g_Procs[index].Zombie && !g_Procs[index].Waiting) {
            next = index;
            break;
        }
    }
    g_Current = next;
    *regs = g_Procs[next].Regs;
}

static void terminate_process(int index, int encoded_status, REGISTERS *regs) {
    PROCESS *self = &g_Procs[index];
    int self_pid = index + 1;
    process_close_fds(self);
    self->ExitStatus = encoded_status;
    self->Zombie = 1;
    self->Waiting = 0;
    for (int i = 0; i < MAX_PROCESSES; i++) {
        PROCESS *c = &g_Procs[i];
        if (i == index || !c->Alive) continue;
        if ((int)c->PPid == self_pid) {
            c->PPid = 0;
            if (c->Zombie) { c->Alive = 0; c->Zombie = 0; }
        }
    }
    int ppid = (int)self->PPid;
    if (ppid >= 1 && ppid <= MAX_PROCESSES && ppid - 1 != index) {
        PROCESS *parent = &g_Procs[ppid - 1];
        if (parent->Alive && !parent->Zombie && parent->Waiting &&
            (parent->WaitPid <= 0 || parent->WaitPid == self_pid)) {
            parent->Waiting = 0;
            parent->Regs.rax = (UINT64)self_pid;
            parent->Regs.rflags &= ~1ULL;
            if (parent->WaitStatusPtr) {
                copy_to_user(parent->WaitStatusPtr, &encoded_status, 4);
            }
            if (parent->WaitRusagePtr) {
                static const UINT8 zeros[144] = {0};
                copy_to_user(parent->WaitRusagePtr, zeros, sizeof(zeros));
            }
            parent->WaitStatusPtr = 0;
            parent->WaitRusagePtr = 0;
            self->Alive = 0;
            self->Zombie = 0;
        }
    } else {
        self->Alive = 0;
        self->Zombie = 0;
    }
    if (regs) schedule_next(regs);
}

static void do_exit(REGISTERS *regs, int code) {
    terminate_process(g_Current, (code & 0xff) << 8, regs);
}

static INT64 do_fork(REGISTERS *regs) {
    PROCESS *parent = &g_Procs[g_Current];
    int slot = -1;
    for (int i = 2; i < MAX_PROCESSES; i++) {
        if (!g_Procs[i].Alive) { slot = i; break; }
    }
    if (slot < 0) return -EAGAIN;

    UINT8 *dst = (UINT8 *)slot_base(slot);
    const UINT8 *src = (const UINT8 *)slot_base(g_Current);
    for (UINT64 i = 0; i < USER_WINDOW_SIZE; i++) dst[i] = src[i];
    UINT8 *dst_stack = (UINT8 *)(USER_STACK_BASE + (UINT64)slot * USER_STACK_SIZE);
    const UINT8 *src_stack =
        (const UINT8 *)(USER_STACK_BASE + (UINT64)g_Current * USER_STACK_SIZE);
    for (UINT64 i = 0; i < USER_STACK_SIZE; i++) dst_stack[i] = src_stack[i];

    PROCESS *child = &g_Procs[slot];
    memset(child, 0, sizeof(*child));
    child->Alive = 1;
    child->PPid = (UINT32)(g_Current + 1);
    memcpy(child->Name, parent->Name, sizeof(child->Name));
    child->Cwd = parent->Cwd;
    child->Umask = parent->Umask;
    vfs_fork_fds(child->Fds, parent->Fds);
    child->Regs = *regs;
    child->Regs.rax = 0;
    child->Regs.rflags &= ~1ULL;

    /* The child runs in the parent's code until execve replaces its window,
     * so move its stack pointers into the copied stack in its own slot. */
    INT64 stack_delta = ((INT64)slot - (INT64)g_Current) * (INT64)USER_STACK_SIZE;
    UINT64 stack_lo = USER_STACK_BASE + (UINT64)g_Current * USER_STACK_SIZE;
    UINT64 stack_hi = stack_lo + USER_STACK_SIZE;
#define RELOCATE_STACK_PTR(v) do { \
        UINT64 _v = (v); \
        if (_v >= stack_lo && _v < stack_hi) (v) = (UINT64)((INT64)_v + stack_delta); \
    } while (0)
    RELOCATE_STACK_PTR(child->Regs.rsp);
    RELOCATE_STACK_PTR(child->Regs.rbp);
    RELOCATE_STACK_PTR(child->Regs.rbx);
    RELOCATE_STACK_PTR(child->Regs.r12);
    RELOCATE_STACK_PTR(child->Regs.r13);
    RELOCATE_STACK_PTR(child->Regs.r14);
    RELOCATE_STACK_PTR(child->Regs.r15);
#undef RELOCATE_STACK_PTR
    return slot + 1;
}

static INT64 do_wait4(REGISTERS *regs, INT32 pid, UINT64 status_ptr, INT32 options,
                      UINT64 rusage_ptr) {
    PROCESS *self = &g_Procs[g_Current];
    int self_pid = g_Current + 1;
    if (status_ptr && !user_range_ok(status_ptr, 4)) return -EFAULT;
    if (rusage_ptr && !user_range_ok(rusage_ptr, 144)) return -EFAULT;
    int has_children = 0;
    for (int i = 0; i < MAX_PROCESSES; i++) {
        PROCESS *c = &g_Procs[i];
        if (!c->Alive || (int)c->PPid != self_pid) continue;
        if (pid > 0 && i + 1 != pid) continue;
        has_children = 1;
        if (c->Zombie) {
            int st = c->ExitStatus;
            int cpid = i + 1;
            if (status_ptr) copy_to_user(status_ptr, &st, 4);
            if (rusage_ptr) {
                static const UINT8 zeros[144] = {0};
                copy_to_user(rusage_ptr, zeros, sizeof(zeros));
            }
            c->Alive = 0;
            c->Zombie = 0;
            return cpid;
        }
    }
    if (!has_children) return -ECHILD;
    if (options & FBSD_WNOHANG) return 0;
    self->Waiting = 1;
    self->WaitPid = pid;
    self->WaitStatusPtr = status_ptr;
    self->WaitRusagePtr = rusage_ptr;
    regs->rax = 0;
    regs->rflags &= ~1ULL;
    schedule_next(regs);
    return SYSCALL_BLOCKED;
}

/* --- execve helpers -------------------------------------------------------- */

static char g_ExecPath[256];
static char g_ExecArgv[8][128];
static char g_ExecEnvp[8][128];

static UINT64 stack_push_string(UINT64 *sp, UINT64 limit, const char *s) {
    int len = 0;
    while (s[len] && len < 127) len++;
    UINT64 n = (UINT64)len + 1;
    if (*sp < limit + n) return 0;
    *sp -= n;
    char *dst = (char *)(*sp);
    for (int i = 0; i <= len; i++) dst[i] = s[i];
    return *sp;
}

static UINT64 setup_initial_stack(int slot, UINT64 entry, const char *path, int argc,
                                  char args[][128], int envc, char envs[][128]) {
    UINT64 top = slot_stack_top(slot);
    UINT64 limit = top - USER_STACK_SIZE + 32;
    UINT64 sp = top;
    UINT64 argp[8];
    UINT64 envp[8];
    for (int i = 0; i < 8; i++) { argp[i] = 0; envp[i] = 0; }
    UINT64 path_addr = stack_push_string(&sp, limit, path);
    if (!path_addr) return 0;
    for (int i = 0; i < argc; i++) {
        argp[i] = stack_push_string(&sp, limit, args[i]);
        if (!argp[i]) return 0;
    }
    for (int i = 0; i < envc; i++) {
        envp[i] = stack_push_string(&sp, limit, envs[i]);
        if (!envp[i]) return 0;
    }
    /* argc + argv[] + NULL + envp[] + NULL + 5 auxv pairs */
    UINT64 words = 1 + (UINT64)(argc + 1) + (UINT64)(envc + 1) + 10;
    if (sp < limit + words * 8) return 0;
    UINT64 frame = (sp - words * 8) & ~15ULL;
    UINT64 *w = (UINT64 *)frame;
    *w++ = (UINT64)argc;
    for (int i = 0; i < argc; i++) *w++ = argp[i];
    *w++ = 0;
    for (int i = 0; i < envc; i++) *w++ = envp[i];
    *w++ = 0;
    *w++ = FBSD_AT_PAGESZ; *w++ = 4096;
    *w++ = FBSD_AT_ENTRY; *w++ = entry;
    *w++ = FBSD_AT_EXECFN; *w++ = path_addr;
    *w++ = FBSD_AT_PATCHWORK_BOOTINFO; *w++ = USER_INFO_ADDRESS;
    *w++ = FBSD_AT_NULL; *w++ = 0;
    return frame;
}

static int copy_string_array(UINT64 arr_ptr, char flat[][128], int max_count, int *count_out) {
    *count_out = 0;
    if (!arr_ptr) return 0;
    for (int i = 0; i < max_count; i++) {
        UINT64 ptr = 0;
        int r = copy_from_user(&ptr, arr_ptr + (UINT64)i * 8, 8);
        if (r < 0) return r;
        if (ptr == 0) break;
        r = copy_user_string(ptr, flat[i], 128);
        if (r < 0) return r;
        (*count_out)++;
    }
    return 0;
}

static INT64 do_execve(REGISTERS *regs, UINT64 path_ptr, UINT64 argv_ptr, UINT64 envp_ptr) {
    PROCESS *self = &g_Procs[g_Current];
    int r = copy_user_string(path_ptr, g_ExecPath, sizeof(g_ExecPath));
    if (r < 0) return r;
    int argc = 0, envc = 0;
    r = copy_string_array(argv_ptr, g_ExecArgv, 8, &argc);
    if (r < 0) return r;
    r = copy_string_array(envp_ptr, g_ExecEnvp, 8, &envc);
    if (r < 0) return r;

    const UINT8 *data = 0;
    UINT64 size = 0;
    int writable = 0;
    int node = vfs_lookup_path(self->Cwd, g_ExecPath, &data, &size, &writable);
    if (node < 0) return node;
    if (!data || size < sizeof(ELF64_EHDR)) return -ENOEXEC;
    const ELF64_EHDR *hdr = (const ELF64_EHDR *)data;
    if (hdr->e_ident[0] != 0x7F || hdr->e_ident[1] != 'E' ||
        hdr->e_ident[2] != 'L' || hdr->e_ident[3] != 'F' ||
        hdr->e_type != 3 || hdr->e_machine != 62) return -ENOEXEC;

    for (int i = 0; i < VFS_MAX_FDS; i++) {
        if (self->Fds[i].Used && (self->Fds[i].FdFlags & FBSD_FD_CLOEXEC)) {
            vfs_close(self->Fds, i);
        }
    }
    UINT64 base = slot_base(g_Current);
    memset((void *)base, 0, USER_WINDOW_SIZE);
    memset((void *)(USER_STACK_BASE + (UINT64)g_Current * USER_STACK_SIZE), 0, USER_STACK_SIZE);
    UINT64 entry = load_elf_pie(data, size, base);
    if (!entry) return -ENOEXEC;
    UINT64 sp = setup_initial_stack(g_Current, entry, g_ExecPath, argc,
                                    g_ExecArgv, envc, g_ExecEnvp);
    if (!sp) return -E2BIG;
    process_set_name(self, g_ExecPath);

    memset(regs, 0, sizeof(*regs));
    regs->rip = entry;
    regs->rsp = sp;
    regs->cs = 0x23;
    regs->ss = 0x1B;
    regs->rflags = 0x202;
    regs->rax = 0;
    return 0;
}

/* --- message and input extension syscalls ---------------------------------- */

static INT64 sys_msg_send(INT32 target_pid, UINT64 data_ptr, UINT64 len) {
    if (target_pid < 1 || target_pid > MAX_PROCESSES) return -ESRCH;
    PROCESS *target = &g_Procs[target_pid - 1];
    if (!target->Alive || target->Zombie) return -ESRCH;
    if (len == 0 || len > MSG_BYTES) return -EINVAL;
    if (!user_range_ok(data_ptr, len)) return -EFAULT;
    if (target->Count >= INBOX_SIZE) return -EAGAIN;
    PMESSAGE *slot = &target->Inbox[target->Tail];
    slot->Len = (UINT32)len;
    copy_from_user(slot->Data, data_ptr, len);
    if (len >= 12) {
        UINT32 sender = (UINT32)(g_Current + 1);
        memcpy(slot->Data + 8, &sender, sizeof(sender));
    }
    target->Tail = (target->Tail + 1) & (INBOX_SIZE - 1);
    target->Count++;
    return 0;
}

static INT64 sys_msg_recv(UINT64 data_ptr, UINT64 maxlen) {
    PROCESS *self = &g_Procs[g_Current];
    if (self->Count == 0) return 0;
    if (maxlen > MSG_BYTES) maxlen = MSG_BYTES;
    if (!user_range_ok(data_ptr, maxlen)) return -EFAULT;
    PMESSAGE *slot = &self->Inbox[self->Head];
    UINT64 n = slot->Len < maxlen ? slot->Len : maxlen;
    copy_to_user(data_ptr, slot->Data, n);
    self->Head = (self->Head + 1) & (INBOX_SIZE - 1);
    self->Count--;
    return (INT64)n;
}

static void process_set_name(PROCESS *p, const char *path) {
    const char *base = path;
    for (const char *s = path; *s; s++) {
        if (*s == '/') base = s + 1;
    }
    int i = 0;
    while (i < PROC_NAME_MAX - 1 && base[i]) {
        p->Name[i] = base[i];
        i++;
    }
    p->Name[i] = 0;
}

static INT64 sys_proc_list(UINT64 out_ptr, UINT32 max_count) {
    if (max_count > MAX_PROCESSES) max_count = MAX_PROCESSES;
    if (max_count > 0 && !user_range_ok(out_ptr, (UINT64)max_count * sizeof(PROC_INFO))) {
        return -EFAULT;
    }
    UINT32 count = 0;
    for (int i = 0; i < MAX_PROCESSES && count < max_count; i++) {
        PROCESS *p = &g_Procs[i];
        if (!p->Alive) continue;
        PROC_INFO info;
        memset(&info, 0, sizeof(info));
        info.Pid = (UINT32)(i + 1);
        info.PPid = p->PPid;
        info.State = p->Zombie ? PROC_STATE_ZOMBIE :
                     (p->Waiting ? PROC_STATE_WAITING : PROC_STATE_RUNNABLE);
        info.Syscalls = p->Syscalls;
        info.MemBytes = USER_WINDOW_SIZE + USER_STACK_SIZE;
        memcpy(info.Name, p->Name, PROC_NAME_MAX);
        if (copy_to_user(out_ptr + (UINT64)count * sizeof(PROC_INFO), &info, sizeof(info)) < 0) {
            return -EFAULT;
        }
        count++;
    }
    return (INT64)count;
}

static INT64 sys_poll_input(UINT64 out_ptr, UINT32 max_events) {
    poll_ps2_bytes();
    if (max_events > 64) max_events = 64;
    if (max_events > 0 && !user_range_ok(out_ptr, (UINT64)max_events * sizeof(INPUT_EVENT))) {
        return -EFAULT;
    }
    UINT32 count = 0;
    while (count < max_events && g_EventCount > 0) {
        INPUT_EVENT ev = g_EventQueue[g_EventHead];
        copy_to_user(out_ptr + (UINT64)count * sizeof(INPUT_EVENT), &ev, sizeof(INPUT_EVENT));
        g_EventHead = (g_EventHead + 1) & (EVENT_QUEUE_SIZE - 1);
        g_EventCount--;
        count++;
    }
    return (INT64)count;
}

/* --- VFS syscall helpers --------------------------------------------------- */

static int start_node_for_at(PROCESS *self, INT32 dirfd) {
    if (dirfd == FBSD_AT_FDCWD) return self->Cwd;
    if (dirfd < 0 || dirfd >= VFS_MAX_FDS || !self->Fds[dirfd].Used) return -EBADF;
    if (self->Fds[dirfd].Type != VFD_NODE) return -ENOTDIR;
    int node = self->Fds[dirfd].Node;
    if (!vfs_node_is_dir(node)) return -ENOTDIR;
    return node;
}

static INT64 sys_read(INT32 fd, UINT64 buf, UINT64 len) {
    if (len == 0) return 0;
    if (!user_range_ok(buf, len)) return -EFAULT;
    PROCESS *self = &g_Procs[g_Current];
    return vfs_read(self->Fds, fd, (UINT8 *)buf, len);
}

static INT64 sys_write(INT32 fd, UINT64 buf, UINT64 len) {
    if (len == 0) return 0;
    if (!user_range_ok(buf, len)) return -EFAULT;
    PROCESS *self = &g_Procs[g_Current];
    return vfs_write(self->Fds, fd, (const UINT8 *)buf, len);
}

static INT64 sys_open_common(PROCESS *self, INT32 dirfd, UINT64 path_ptr, int flags, int mode) {
    char path[256];
    int r = copy_user_string(path_ptr, path, sizeof(path));
    if (r < 0) return r;
    int start = start_node_for_at(self, dirfd);
    if (start < 0) return start;
    return vfs_open(self->Fds, start, path, flags, mode, self->Umask);
}

static INT64 sys_fstat_common(PROCESS *self, INT32 dirfd, UINT64 path_ptr, UINT64 st_ptr) {
    char path[256];
    int r = copy_user_string(path_ptr, path, sizeof(path));
    if (r < 0) return r;
    int start = start_node_for_at(self, dirfd);
    if (start < 0) return start;
    if (!user_range_ok(st_ptr, sizeof(FBSD_STAT))) return -EFAULT;
    FBSD_STAT st;
    r = vfs_fstatat_node(start, path, &st);
    if (r < 0) return r;
    copy_to_user(st_ptr, &st, sizeof(st));
    return 0;
}

static INT64 sys_mkdir_common(PROCESS *self, INT32 dirfd, UINT64 path_ptr, int mode) {
    char path[256];
    int r = copy_user_string(path_ptr, path, sizeof(path));
    if (r < 0) return r;
    int start = start_node_for_at(self, dirfd);
    if (start < 0) return start;
    return vfs_mkdir(self->Fds, start, path, mode, self->Umask);
}

static INT64 sys_unlink_common(PROCESS *self, INT32 dirfd, UINT64 path_ptr) {
    char path[256];
    int r = copy_user_string(path_ptr, path, sizeof(path));
    if (r < 0) return r;
    int start = start_node_for_at(self, dirfd);
    if (start < 0) return start;
    return vfs_unlink(self->Fds, start, path);
}

static INT64 sys_rmdir_common(PROCESS *self, INT32 dirfd, UINT64 path_ptr) {
    char path[256];
    int r = copy_user_string(path_ptr, path, sizeof(path));
    if (r < 0) return r;
    int start = start_node_for_at(self, dirfd);
    if (start < 0) return start;
    return vfs_rmdir(self->Fds, start, path);
}

static INT64 sys_rename_common(PROCESS *self, INT32 olddirfd, UINT64 old_ptr,
                               INT32 newdirfd, UINT64 new_ptr) {
    char opath[256], npath[256];
    int r = copy_user_string(old_ptr, opath, sizeof(opath));
    if (r < 0) return r;
    r = copy_user_string(new_ptr, npath, sizeof(npath));
    if (r < 0) return r;
    int oldstart = start_node_for_at(self, olddirfd);
    if (oldstart < 0) return oldstart;
    int newstart = start_node_for_at(self, newdirfd);
    if (newstart < 0) return newstart;
    return vfs_rename(self->Fds, oldstart, opath, newstart, npath);
}

/* --- main syscall dispatch ------------------------------------------------- */

static INT64 syscall_dispatch(REGISTERS *regs) {
    UINT64 number = regs->rax;
    UINT64 a1 = regs->rdi, a2 = regs->rsi, a3 = regs->rdx;
    UINT64 a4 = regs->r10, a5 = regs->r8, a6 = regs->r9;
    (void)a5; (void)a6;
    PROCESS *self = &g_Procs[g_Current];
    self->Syscalls++;

    switch (number) {
        case FBSD_SYS_exit:
            do_exit(regs, (int)a1);
            return SYSCALL_BLOCKED;
        case FBSD_SYS_fork:
            return do_fork(regs);
        case FBSD_SYS_read:
            return sys_read((INT32)a1, a2, a3);
        case FBSD_SYS_write:
            return sys_write((INT32)a1, a2, a3);
        case FBSD_SYS_open:
            return sys_open_common(self, FBSD_AT_FDCWD, a1, (int)a2, (int)a3);
        case FBSD_SYS_openat:
            return sys_open_common(self, (INT32)a1, a2, (int)a3, (int)a4);
        case FBSD_SYS_close:
            return vfs_close(self->Fds, (int)a1);
        case FBSD_SYS_wait4:
            return do_wait4(regs, (INT32)a1, a2, (INT32)a3, a4);
        case FBSD_SYS_unlink:
            return sys_unlink_common(self, FBSD_AT_FDCWD, a1);
        case FBSD_SYS_chdir: {
            char path[256];
            int r = copy_user_string(a1, path, sizeof(path));
            if (r < 0) return r;
            int node = -1;
            r = vfs_chdir_node(self->Cwd, path, &node);
            if (r < 0) return r;
            self->Cwd = node;
            return 0;
        }
        case FBSD_SYS_fchdir: {
            INT32 fd = (INT32)a1;
            if (fd < 0 || fd >= VFS_MAX_FDS || !self->Fds[fd].Used) return -EBADF;
            if (self->Fds[fd].Type != VFD_NODE || !vfs_node_is_dir(self->Fds[fd].Node)) {
                return -ENOTDIR;
            }
            self->Cwd = self->Fds[fd].Node;
            return 0;
        }
        case FBSD_SYS_chmod: {
            char path[256];
            int r = copy_user_string(a1, path, sizeof(path));
            if (r < 0) return r;
            return vfs_chmod_node(self->Cwd, path, (int)a2);
        }
        case FBSD_SYS_fchmod:
            return vfs_fchmod(self->Fds, (int)a1, (int)a2);
        case FBSD_SYS_break:
            return 0;
        case FBSD_SYS_getpid:
            return g_Current + 1;
        case FBSD_SYS_getppid:
            return (INT64)self->PPid;
        case FBSD_SYS_getuid:
        case FBSD_SYS_geteuid:
        case FBSD_SYS_getgid:
        case FBSD_SYS_getegid:
            return 0;
        case FBSD_SYS_access: {
            char path[256];
            int r = copy_user_string(a1, path, sizeof(path));
            if (r < 0) return r;
            int node = vfs_lookup(self->Cwd, path);
            return node < 0 ? node : 0;
        }
        case FBSD_SYS_sync:
        case FBSD_SYS_fdatasync:
            return 0;
        case FBSD_SYS_kill: {
            INT32 pid = (INT32)a1;
            INT32 sig = (INT32)a2;
            if (pid < 1 || pid > MAX_PROCESSES) return -ESRCH;
            int index = pid - 1;
            PROCESS *t = &g_Procs[index];
            if (!t->Alive || t->Zombie) return -ESRCH;
            if (sig == 0) return 0;
            if (sig == 9 || sig == 15) {
                if (index == g_Current) {
                    terminate_process(index, sig & 0x7f, regs);
                    return SYSCALL_BLOCKED;
                }
                terminate_process(index, sig & 0x7f, 0);
            }
            return 0;
        }
        case FBSD_SYS_dup:
            return vfs_dup(self->Fds, (int)a1, 0);
        case FBSD_SYS_dup2:
            return vfs_dup2(self->Fds, (int)a1, (int)a2);
        case FBSD_SYS_fcntl: {
            INT32 fd = (INT32)a1;
            INT32 cmd = (INT32)a2;
            UINT64 arg = a3;
            if (fd < 0 || fd >= VFS_MAX_FDS || !self->Fds[fd].Used) return -EBADF;
            VFILE *f = &self->Fds[fd];
            if (cmd == FBSD_F_DUPFD) return vfs_dup(self->Fds, fd, (int)arg);
            if (cmd == FBSD_F_DUP2FD) return vfs_dup2(self->Fds, fd, (int)arg);
            if (cmd == FBSD_F_GETFD) return f->FdFlags & FBSD_FD_CLOEXEC;
            if (cmd == FBSD_F_SETFD) {
                if (arg & FBSD_FD_CLOEXEC) f->FdFlags |= FBSD_FD_CLOEXEC;
                else f->FdFlags &= ~FBSD_FD_CLOEXEC;
                return 0;
            }
            if (cmd == FBSD_F_GETFL) return (INT64)f->Flags;
            if (cmd == FBSD_F_SETFL) {
                f->Flags = (f->Flags & ~(UINT32)(FBSD_O_APPEND | FBSD_O_NONBLOCK)) |
                          ((UINT32)arg & (FBSD_O_APPEND | FBSD_O_NONBLOCK));
                return 0;
            }
            return -EINVAL;
        }
        case FBSD_SYS_ioctl: {
            INT32 fd = (INT32)a1;
            if (fd < 0 || fd >= VFS_MAX_FDS || !self->Fds[fd].Used) return -EBADF;
            if (a2 == FBSD_TIOCGWINSZ) {
                if (!user_range_ok(a3, sizeof(FBSD_WINSIZE))) return -EFAULT;
                FBSD_WINSIZE ws;
                memset(&ws, 0, sizeof(ws));
                ws.ws_row = 24;
                ws.ws_col = 80;
                copy_to_user(a3, &ws, sizeof(ws));
                return 0;
            }
            return -ENOTTY;
        }
        case FBSD_SYS_execve:
            return do_execve(regs, a1, a2, a3);
        case FBSD_SYS_umask: {
            UINT32 old = self->Umask;
            if (a1 <= 0777) self->Umask = (UINT32)a1;
            return (INT64)old;
        }
        case FBSD_SYS_getpgrp:
        case FBSD_SYS_setsid:
            return g_Current + 1;
        case FBSD_SYS_gettimeofday: {
            if (a1) {
                if (!user_range_ok(a1, sizeof(FBSD_TIMEVAL))) return -EFAULT;
                FBSD_TIMEVAL tv;
                tv.tv_sec = 1700000000LL + (INT64)(g_ClockTicks / 100);
                tv.tv_usec = (INT64)((g_ClockTicks % 100) * 10000);
                copy_to_user(a1, &tv, sizeof(tv));
            }
            if (a2) {
                if (!user_range_ok(a2, 8)) return -EFAULT;
                UINT64 z[1] = {0};
                copy_to_user(a2, z, 8);
            }
            return 0;
        }
        case FBSD_SYS_clock_gettime: {
            if (!user_range_ok(a2, sizeof(FBSD_TIMESPEC))) return -EFAULT;
            FBSD_TIMESPEC ts;
            ts.tv_sec = 1700000000LL + (INT64)(g_ClockTicks / 100);
            ts.tv_nsec = (INT64)((g_ClockTicks % 100) * 10000000ULL);
            copy_to_user(a2, &ts, sizeof(ts));
            return 0;
        }
        case FBSD_SYS_nanosleep:
            if (a1 && !user_range_ok(a1, sizeof(FBSD_TIMESPEC))) return -EFAULT;
            return 0;
        case FBSD_SYS_issetugid:
            return 0;
        case FBSD_SYS_rename: {
            char opath[256], npath[256];
            int r = copy_user_string(a1, opath, sizeof(opath));
            if (r < 0) return r;
            r = copy_user_string(a2, npath, sizeof(npath));
            if (r < 0) return r;
            return vfs_rename(self->Fds, self->Cwd, opath, self->Cwd, npath);
        }
        case FBSD_SYS_mkdir:
            return sys_mkdir_common(self, FBSD_AT_FDCWD, a1, (int)a2);
        case FBSD_SYS_rmdir:
            return sys_rmdir_common(self, FBSD_AT_FDCWD, a1);
        case FBSD_SYS___getcwd: {
            if (!user_range_ok(a1, a2)) return -EFAULT;
            char cwd[256];
            int r = vfs_getcwd_node(self->Cwd, cwd, sizeof(cwd));
            if (r < 0) return r;
            UINT64 len = 0;
            while (cwd[len]) len++;
            len++;
            if (len > a2) return -EINVAL;
            copy_to_user(a1, cwd, len);
            return 0;
        }
        case FBSD_SYS_sched_yield:
            poll_ps2_bytes();
            regs->rax = 0;
            regs->rflags &= ~1ULL;
            schedule_next(regs);
            return SYSCALL_BLOCKED;
        case FBSD_SYS_pread: {
            if (a3 && !user_range_ok(a2, a3)) return -EFAULT;
            return vfs_pread(self->Fds, (int)a1, (UINT8 *)a2, a3, (INT64)a4);
        }
        case FBSD_SYS_pwrite: {
            if (a3 && !user_range_ok(a2, a3)) return -EFAULT;
            return vfs_pwrite(self->Fds, (int)a1, (const UINT8 *)a2, a3, (INT64)a4);
        }
        case FBSD_SYS_mmap:
            return -ENOMEM;
        case FBSD_SYS_lseek:
            return vfs_lseek(self->Fds, (int)a1, (INT64)a2, (int)a3);
        case FBSD_SYS_truncate: {
            char path[256];
            int r = copy_user_string(a1, path, sizeof(path));
            if (r < 0) return r;
            return vfs_truncate_node(self->Cwd, path, (INT64)a2);
        }
        case FBSD_SYS_ftruncate:
            return vfs_ftruncate(self->Fds, (int)a1, (INT64)a2);
        case FBSD_SYS_pipe2: {
            if (!user_range_ok(a1, 8)) return -EFAULT;
            int out[2];
            int r = vfs_pipe(self->Fds, out, (int)a2);
            if (r < 0) return r;
            copy_to_user(a1, out, 8);
            return 0;
        }
        case FBSD_SYS_fstat: {
            if (!user_range_ok(a2, sizeof(FBSD_STAT))) return -EFAULT;
            FBSD_STAT st;
            int r = vfs_fstat(self->Fds, (int)a1, &st);
            if (r < 0) return r;
            copy_to_user(a2, &st, sizeof(st));
            return 0;
        }
        case FBSD_SYS_fstatat:
            return sys_fstat_common(self, (INT32)a1, a2, a3);
        case FBSD_SYS_getdirentries: {
            if (!user_range_ok(a2, a3)) return -EFAULT;
            INT64 base = 0;
            INT64 r = vfs_getdirentries(self->Fds, (int)a1, (UINT8 *)a2, a3, &base);
            if (r < 0) return r;
            if (a4) {
                if (!user_range_ok(a4, 8)) return -EFAULT;
                copy_to_user(a4, &base, 8);
            }
            return r;
        }
        case FBSD_SYS_getrandom: {
            if (!user_range_ok(a1, a2)) return -EFAULT;
            UINT32 x = (UINT32)(g_ClockTicks * 2654435761u) ^ 0xA341316Cu;
            UINT64 done = 0;
            while (done < a2) {
                UINT8 chunk[64];
                UINT64 n = a2 - done;
                if (n > sizeof(chunk)) n = sizeof(chunk);
                for (UINT64 i = 0; i < n; i++) {
                    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                    chunk[i] = (UINT8)x;
                }
                copy_to_user(a1 + done, chunk, n);
                done += n;
            }
            return (INT64)a2;
        }
        /* PatchworkOS GUI extension syscalls. */
        case SYS_PATCHWORK_MSG_SEND:
            return sys_msg_send((INT32)a1, a2, a3);
        case SYS_PATCHWORK_MSG_RECV:
            return sys_msg_recv(a1, a2);
        case SYS_PATCHWORK_POLL_INPUT:
            return sys_poll_input(a1, (UINT32)a2);
        case SYS_PATCHWORK_SPAWN: {
            char path[256];
            int r = copy_user_string(a1, path, sizeof(path));
            if (r < 0) return r;
            return spawn_program(path);
        }
        case SYS_PATCHWORK_PROC_LIST:
            return sys_proc_list(a1, (UINT32)a2);
        default:
            return -ENOSYS;
    }
}

void syscall_handler(REGISTERS *regs) {
    poll_ps2_bytes();
    g_ClockTicks++;
    INT64 ret = syscall_dispatch(regs);
    if (ret == SYSCALL_BLOCKED) return;
    if (ret < 0) {
        regs->rax = (UINT64)(-ret);
        regs->rflags |= 1ULL;
    } else {
        regs->rax = (UINT64)ret;
        regs->rflags &= ~1ULL;
    }
}

void interrupt_handler(REGISTERS *regs) {
    if (regs->vector == 0x80) {
        syscall_handler(regs);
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
        (header->e_ident[7] != 9 && header->e_ident[7] != 0) ||
        header->e_type != 3 || header->e_machine != 62 || header->e_phoff == 0) {
        return 0; /* FreeBSD ELFOSABI (9) or SysV (0), PIE x86_64 */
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

/* Load a program from the VFS into a process slot and mark it alive. */
static int load_program_file(int slot, const char *path, UINT32 ppid, int open_stdio) {
    if (!slot_stack_ok(slot)) return 0;
    const UINT8 *data = 0;
    UINT64 size = 0;
    int writable = 0;
    int node = vfs_lookup_path(0, path, &data, &size, &writable);
    if (node < 0 || !data || size == 0) return 0;
    g_Procs[slot].Alive = 0;
    UINT64 base = slot_base(slot);
    memset((void *)base, 0, USER_WINDOW_SIZE);
    memset((void *)(USER_STACK_BASE + (UINT64)slot * USER_STACK_SIZE), 0, USER_STACK_SIZE);
    UINT64 entry = load_elf_pie(data, size, base);
    if (!entry) return 0;

    PROCESS *p = &g_Procs[slot];
    memset(p, 0, sizeof(*p));
    p->Alive = 1;
    p->PPid = ppid;
    process_set_name(p, path);
    p->Cwd = 0;
    p->Umask = 022;
    p->Regs.cs = 0x23;
    p->Regs.ss = 0x1B;
    p->Regs.rflags = 0x202;

    static char args[1][128];
    int len = 0;
    while (path[len] && len < 127) { args[0][len] = path[len]; len++; }
    args[0][len] = 0;
    static char envs[4][128] = {
        "PATH=/bin:/sbin:/usr/bin",
        "HOME=/",
        "TERM=xterm",
        "USER=root"
    };
    UINT64 sp = setup_initial_stack(slot, entry, path, 1, args, 4, envs);
    if (!sp) return 0;
    p->Regs.rip = entry;
    p->Regs.rsp = sp;
    p->Regs.rdi = 0;
    p->Regs.rax = 0;
    if (open_stdio) process_open_stdio(p);
    return 1;
}

static int name_equal(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Put a new program into the first free slot (slots 0 and 1 are X and wm).
 * Only client programs can be spawned, not X, wm or the kernel. */
static INT64 spawn_program(const char *name) {
    static const char *const allowed[] = {
        "bin/xterm", "bin/sh", "bin/gears",
        "/bin/xterm", "/bin/sh", "/bin/gears"
    };
    int allowed_name = 0;
    for (UINTN i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (name_equal(name, allowed[i])) allowed_name = 1;
    }
    if (!allowed_name) return -EACCES;
    int slot = -1;
    for (int i = 2; i < MAX_PROCESSES; i++) {
        if (!g_Procs[i].Alive) { slot = i; break; }
    }
    if (slot < 0) return -EAGAIN;
    if (!load_program_file(slot, name, 0, 1)) return -ENOENT;
    return slot + 1;
}

static void enter_userspace(UINT64 entry, UINT64 info, UINT64 stack_top) {
    __asm__ __volatile__(
        "cli\n\t"
        "movw $0x1B, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        "pushq $0x1B\n\t"
        "pushq %0\n\t"
        "pushq $0x2\n\t"
        "pushq $0x23\n\t"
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
    syscall_init();
    serial_puts("kernel: gdt/idt/syscall ok\n");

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
    vfs_init(g_Ramdisk, g_RamdiskSize);
    serial_puts("kernel: vfs ok (/bin, /dev, /etc, /tmp, /home)\n");

    /* Bring up the QCA6174 PCIe wireless adapter: load firmware and board
     * data from the ramdisk, download them with BMI and boot the firmware. */
    {
        int qr = qca6174_init();
        if (qr == 0) {
            QCA6174_STATUS qs;
            qca6174_info(&qs);
            serial_puts("kernel: QCA6174 wireless found, bar0=");
            serial_hex(qs.Bar0);
            serial_puts(" chip id=");
            serial_hex(qs.ChipId);
            serial_puts(" cycles/ms=");
            serial_hex(qs.TimeBase);
            serial_puts("\n");
            if (qca6174_load_firmware() == 0) {
                qca6174_info(&qs);
                serial_puts("kernel: QCA6174 firmware loaded, size=");
                serial_hex(qs.FirmwareSize);
                serial_puts(qs.BoardLoaded ? " board loaded, size="
                                           : " board missing, size=");
                serial_hex(qs.BoardSize);
                serial_puts("\n");
                if (qca6174_iface_up() == 0) {
                    qca6174_info(&qs);
                    serial_puts("kernel: QCA6174 firmware booted, target=");
                    serial_hex(qs.TargetVersion);
                    serial_puts("\n");
                    serial_puts("kernel: QCA6174 wlan0 interface started\n");
                } else {
                    qca6174_info(&qs);
                    serial_puts("kernel: QCA6174 bring-up failed at stage ");
                    serial_hex(qs.BringUpStage);
                    serial_puts(", target=");
                    serial_hex(qs.TargetVersion);
                    serial_puts(", indicator=");
                    serial_hex(qs.Indicator);
                    serial_puts(", mid=");
                    serial_hex(qs.DiagMid);
                    serial_puts(", reset=");
                    serial_hex(qs.DiagReset);
                    serial_puts(", rtc=");
                    serial_hex(qs.DiagRtc);
                    serial_puts(", ind0=");
                    serial_hex(qs.DiagInitInd);
                    serial_puts(", rtcin=");
                    serial_hex(qs.DiagRtcIn);
                    serial_puts(", rtcout=");
                    serial_hex(qs.DiagRtcOut);
                    serial_puts("\n");
                }
            } else {
                serial_puts("kernel: QCA6174 firmware missing in ramdisk\n");
            }
        } else {
            serial_puts("kernel: QCA6174 wireless not found\n");
        }
    }

    /* Slot 0 is X, slot 1 is wm. Start X first, with wm and one xterm ready. */
    static const char *const boot_names[2] = { "/bin/X", "/bin/wm" };
    for (int slot = 0; slot < 2; slot++) {
        if (!load_program_file(slot, boot_names[slot], 0, 1)) {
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
    if (load_program_file(2, "/bin/xterm", 0, 1)) {
        serial_puts("kernel: loaded /bin/xterm at ");
        serial_hex(slot_base(2));
        serial_puts("\n");
    } else {
        serial_puts("kernel: cannot load initial /bin/xterm\n");
    }

    g_Current = 0;
    serial_puts("kernel: starting /bin/X\n");
    enter_userspace(g_Procs[0].Regs.rip, USER_INFO_ADDRESS, g_Procs[0].Regs.rsp);
}
