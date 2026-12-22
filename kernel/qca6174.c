/* ============================================================================
 * KERNEL/QCA6174.C - QUALCOMM ATHEROS QCA6174 PCIE WIRELESS BRING-UP DRIVER
 *
 * Bring-up driver for the QCA6174 802.11ac adapter (PCI 168c:003e, hw3.2).
 * It follows the sequence of the Linux ath10k_pci driver:
 *
 *   1. PCI scan (0xCF8/0xCFC), enable memory space and bus mastering.
 *   2. Load firmware-6.bin and board-2.bin from the ramdisk through the VFS
 *      (/lib/firmware/ath10k/QCA6174/hw3.0/).
 *   3. Cold reset, wait for the target, warm reset (CE pipes reset).
 *   4. Copy engine setup for CE0 (BMI send), CE1 (BMI receive) and CE7
 *      (host/target diagnostic access, used to write the target config).
 *   5. Configure the target: CE pipe config, service-to-pipe map, early
 *      allocation hint and option flags through diagnostic registers.
 *   6. BMI (Bootloader Messaging Interface) over CE0/CE1: enable PLL clocks,
 *      write host interest items, write board data, run the OTP image with
 *      BMI_EXECUTE, download the main firmware with BMI LZ fast download and
 *      send BMI_DONE.
 *   7. Wait until the firmware sets FW_IND_INITIALIZED in scratch-3.
 *
 * Not included: HTC connect, WMI service, scan, association, packets.
 *
 * The kernel identity maps the low 4GB and the static DMA buffers below live
 * in .bss, so a buffer address is also its physical address (32-bit).
 * ============================================================================ */

#include "../include/bootinfo.h"
#include "../include/fbsd.h"
#include "qca6174.h"
#include "vfs.h"

void *memset(void *dest, int value, UINTN count);
void *memcpy(void *dest, const void *src, UINTN count);

/* ----------------------------------------------------------------------------
 * PCI config space
 * ------------------------------------------------------------------------- */

#define PCI_ADDR_PORT 0xCF8
#define PCI_DATA_PORT 0xCFC

#define QCA_VENDOR      0x168C
#define QCA6174_DEVICE  0x003E

/* ----------------------------------------------------------------------------
 * QCA6174 BAR0 register map (offsets from hw.c qca6174_regs)
 * ------------------------------------------------------------------------- */

#define RTC_SOC_BASE          0x00000800U
#define RTC_WMAC_BASE         0x00001000U
#define SOC_CORE_BASE         0x0003A000U
#define PCIE_LOCAL_BASE       0x00080000U
#define CE_BASE(n)            (0x00034400U + (n) * 0x400U)
#define FW_INDICATOR_ADDR     0x0003A028U
#define SOC_CHIP_ID_ADDR      (RTC_SOC_BASE + 0x000000F0U)
#define CORE_CTRL_ADDR        (SOC_CORE_BASE + 0x0000U)
#define SOC_GLOBAL_RESET_ADDR (PCIE_LOCAL_BASE + 0x0008U)
#define SOC_WAKE_ADDR         (PCIE_LOCAL_BASE + 0x0004U)
#define RTC_STATE_ADDR        (PCIE_LOCAL_BASE + 0x0000U)
#define SOC_RESET_CONTROL     (RTC_SOC_BASE + 0x0000U)
#define SOC_LF_TIMER0_ADDR    (RTC_SOC_BASE + 0x0050U)
#define EFUSE_ADDR            (RTC_SOC_BASE + 0x032CU)
#define BB_PLL_CONFIG_ADDR    (RTC_SOC_BASE + 0x02F4U)
#define WLAN_PLL_SETTLE_ADDR  (RTC_WMAC_BASE + 0x0018U)
#define WLAN_PLL_CONTROL_ADDR (RTC_WMAC_BASE + 0x0014U)
#define RTC_SYNC_STATUS_ADDR  (RTC_WMAC_BASE + 0x0244U)

#define RTC_STATE_V_ON        3U
#define SOC_CPU_WARM_RST_MASK 0x00000040U
#define CORE_CTRL_CPU_INTR    0x00002000U
#define FW_IND_EVENT_PENDING  0x00000001U
#define FW_IND_INITIALIZED    0x00000002U

#define TARGET_WAIT_MS        3000U
#define BMI_TIMEOUT_MS        3000U
#define DIAG_TIMEOUT_MS       500U

/* qcax copy engine registers (offsets from CE_BASE(n)) */
#define CE_SR_BASE_LO    0x00U
#define CE_SR_SIZE       0x04U
#define CE_DR_BASE_LO    0x08U
#define CE_DR_SIZE       0x0CU
#define CE_CTRL1         0x10U
#define CE_SR_WR_INDEX   0x3CU
#define CE_DR_WR_INDEX   0x40U
#define CE_CURRENT_SRRI  0x44U
#define CE_CURRENT_DRRI  0x48U
#define CE_WM_SRC        0x4CU
#define CE_WM_DST        0x50U

#define CE_CTRL1_SRC_SWAP (1U << 16)
#define CE_CTRL1_DST_SWAP (1U << 17)

/* Host interest block (target memory, written with BMI or diagnostic I/O) */
#define HI_BASE                 0x00400800U
#define HI_APP_HOST_INTEREST    0x00U
#define HI_OPTION_FLAG          0x10U
#define HI_SERIAL_ENABLE        0x14U
#define HI_BE                   0x44U
#define HI_BOARD_DATA           0x54U
#define HI_BOARD_DATA_INIT      0x58U
#define HI_BOARD_EXT_DATA       0xACU
#define HI_HCI_UART_PWR_EXT     0xBCU
#define HI_OPTION_FLAG2         0xCCU
#define HI_INTERCONNECT_STATE   0xF8U
#define HI_EARLY_ALLOC          0x100U
#define HI_FW_SWAP              0x104U

#define HI_ADDR(off)            (HI_BASE + (off))
#define HTC_PROTOCOL_VERSION    2U
#define HI_OPTION_FLAG_VALUE    ((1U << 9) | (2U << 12) | (1U << 3))
#define HI_OPTION_FLAG2_EARLY   0x10U
#define HI_EARLY_ALLOC_MAGIC    0x6D8AU
#define HI_EARLY_ALLOC_BANKS    0xFU

/* struct ath10k_pci_pcie_state offsets in target memory */
#define PCIE_STATE_PIPE_CFG     0x00U
#define PCIE_STATE_SVC_MAP      0x04U
#define PCIE_STATE_CONFIG_FLAGS 0x20U
#define PCIE_CONFIG_FLAG_L1     (1U << 0)

/* Target memory addresses used by the BMI download */
#define BMI_PATCH_LOAD_ADDR     0x00001234U
/* CE0 max transfer is 256 bytes on QCA6174 PCI; 8 bytes are the LZ header. */
#define BMI_MAX_DATA_SIZE       256U
#define BMI_LZ_HDR_SIZE         8U
#define BMI_LZ_PAYLOAD_MAX      (BMI_MAX_DATA_SIZE - BMI_LZ_HDR_SIZE)

/* Firmware file layout */
#define FW_MAGIC                "QCA-ATH10K"
#define FW_MAGIC_SIZE           11
#define BOARD_MAGIC             "QCA-ATH10K-BOARD"
#define BOARD_MAGIC_SIZE        17

/* Board data size for QCA6174 (hw_params.board_size) */
#define QCA6174_BOARD_SIZE      8192U
#define QCA6174_BOARD_NAME_MAX  128U
#define QCA6174_FROM_OTP_OPT    0U

/* ----------------------------------------------------------------------------
 * State
 * ------------------------------------------------------------------------- */

static int g_Found;
static UINT8 g_Bus, g_Slot, g_Func;
static UINT16 g_Vendor, g_Device, g_SubVendor, g_SubDevice;
static UINT32 g_Command, g_Bar0, g_Bar0Hi, g_Irq;
static UINT64 g_MmioBase;

UINT64 kernel_map_mmio(UINT64 phys, UINT64 size);
static UINT32 g_ChipId;
static UINT32 g_TargetVersion;
static UINT32 g_Stage;
static UINT32 g_LastIndicator;
static UINT32 g_DiagMid;
static UINT32 g_DiagReset;
static UINT32 g_DiagRtc;
static UINT32 g_DiagInitInd;
static UINT32 g_DiagRtcInReset;
static UINT32 g_DiagRtcOutReset;
static int g_Awake;

static const UINT8 *g_FirmwareData;
static UINT64 g_FirmwareSize;
static UINT32 g_FirmwareChecksum;
static const UINT8 *g_BoardData;
static UINT64 g_BoardSize;
static int g_InterfaceUp;
static UINT8 g_Mac[6];
static const char g_IfaceName[] = "wlan0";

/* Parsed firmware and board images. */
static const UINT8 *g_FwImage;
static UINT32 g_FwImageLen;
static const UINT8 *g_OtpImage;
static UINT32 g_OtpImageLen;
static UINT8 g_FeatureBits[32];
static const UINT8 *g_BoardImage;
static UINT32 g_BoardImageLen;
static UINT32 g_Banks;

/* ----------------------------------------------------------------------------
 * CPU helpers: port I/O, TSC time base
 * ------------------------------------------------------------------------- */

static inline void qca_outb(UINT16 port, UINT8 value) {
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline UINT8 qca_inb(UINT16 port) {
    UINT8 value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void qca_outl(UINT16 port, UINT32 value) {
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline UINT32 qca_inl(UINT16 port) {
    UINT32 value;
    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline UINT64 qca_rdtsc(void) {
    UINT32 lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((UINT64)hi << 32) | lo;
}

static UINT64 g_CycPerMs;

/* Read a CMOS RTC register, then return the RTC seconds (BCD or binary). */
static UINT8 cmos_read(UINT8 reg) {
    qca_outb(0x70, reg);
    return qca_inb(0x71);
}

static UINT32 rtc_seconds(void) {
    UINT8 s = cmos_read(0x00);
    UINT8 b = cmos_read(0x0B);
    if (b & 0x04U) return (UINT32)s; /* binary mode */
    return (UINT32)(s & 0x0FU) + 10U * (UINT32)(s >> 4);
}

/* Calibrate the TSC against two RTC second edges (about one second). */
static void qca_time_init(void) {
    if (g_CycPerMs) return;
    UINT32 s0 = rtc_seconds();
    UINT64 start = qca_rdtsc();
    UINT64 limit = start + 20000000000ULL;
    while (rtc_seconds() == s0 && qca_rdtsc() < limit) __asm__ __volatile__("pause");
    UINT64 t0 = qca_rdtsc();
    UINT32 s1 = rtc_seconds();
    while (rtc_seconds() == s1 && qca_rdtsc() < limit) __asm__ __volatile__("pause");
    UINT64 t1 = qca_rdtsc();
    if (t1 > t0 && rtc_seconds() != s1) {
        g_CycPerMs = (t1 - t0) / 1000U;
    }
    if (g_CycPerMs == 0) g_CycPerMs = 2000000U; /* fallback: 2 GHz guess */
}

static void qca_msleep(UINT32 ms) {
    UINT64 end = qca_rdtsc() + g_CycPerMs * ms;
    while (qca_rdtsc() < end) __asm__ __volatile__("pause");
}

static UINT64 qca_deadline(UINT32 ms) {
    return qca_rdtsc() + g_CycPerMs * ms;
}

static void qca_pause(void) {
    __asm__ __volatile__("pause");
}

/* ----------------------------------------------------------------------------
 * PCI config access
 * ------------------------------------------------------------------------- */

static UINT32 pci_read32(UINT8 bus, UINT8 slot, UINT8 func, UINT8 offset) {
    UINT32 addr = 0x80000000U | ((UINT32)bus << 16) | ((UINT32)slot << 11) |
                  ((UINT32)func << 8) | (offset & 0xFCU);
    qca_outl(PCI_ADDR_PORT, addr);
    return qca_inl(PCI_DATA_PORT);
}

static void pci_write32(UINT8 bus, UINT8 slot, UINT8 func, UINT8 offset, UINT32 value) {
    UINT32 addr = 0x80000000U | ((UINT32)bus << 16) | ((UINT32)slot << 11) |
                  ((UINT32)func << 8) | (offset & 0xFCU);
    qca_outl(PCI_ADDR_PORT, addr);
    qca_outl(PCI_DATA_PORT, value);
}

/* Clear the ASPM control bits in the PCIe Link Control register, as
 * ath10k_pci_hif_power_up() does. With ASPM on, the QCA6174 target does
 * not signal FW_IND_INITIALIZED after a reset. */
static void pci_disable_aspm(UINT8 bus, UINT8 slot, UINT8 func) {
    UINT8 ptr = (UINT8)(pci_read32(bus, slot, func, 0x34) & 0xFCU);
    for (int i = 0; i < 48 && ptr >= 0x40; i++) {
        UINT32 cap = pci_read32(bus, slot, func, ptr);
        UINT8 cap_id = (UINT8)(cap & 0xFFU);
        UINT8 next = (UINT8)((cap >> 8) & 0xFCU);
        if (cap_id == 0x10U) { /* PCI Express capability */
            UINT8 lnkctl = (UINT8)(ptr + 0x10U);
            UINT8 off = (UINT8)(lnkctl & 0xFCU);
            UINT32 shift = (UINT32)(lnkctl & 3U) * 8U;
            UINT32 val = pci_read32(bus, slot, func, off);
            val &= ~(0x3U << shift); /* ASPM L0s and L1 control = off */
            pci_write32(bus, slot, func, off, val);
            return;
        }
        if (next == 0 || next <= ptr) break;
        ptr = next;
    }
}

/* ----------------------------------------------------------------------------
 * Device register access with power save wake/sleep (QCA6174 pci_ps = true)
 * ------------------------------------------------------------------------- */

static inline UINT32 qca_mmio_read(UINT32 offset) {
    if (g_MmioBase == 0) return 0xFFFFFFFFU;
    return *(volatile UINT32 *)(UINT64)(g_MmioBase + offset);
}

static inline void qca_mmio_write(UINT32 offset, UINT32 value) {
    if (g_MmioBase == 0) return;
    *(volatile UINT32 *)(UINT64)(g_MmioBase + offset) = value;
}

/* Wake the target once and keep it awake (ath10k keeps it awake with a
 * sleep-grace timer; there is no timer here, so never write wake = 0). */
static int qca_wake(void) {
    if (g_Awake) return 0;
    qca_mmio_write(SOC_WAKE_ADDR, 1U);
    UINT64 end = qca_deadline(100);
    while (qca_rdtsc() < end) {
        UINT32 rtc = qca_mmio_read(RTC_STATE_ADDR);
        g_DiagRtc = rtc;
        if ((rtc & 7U) == RTC_STATE_V_ON) {
            g_Awake = 1;
            return 0;
        }
        qca_pause();
    }
    return -EIO;
}

static void qca_sleep(void) {
    /* Keep the target awake between register accesses. */
}

static UINT32 qca_read32(UINT32 offset) {
    if (qca_wake() != 0) return 0xFFFFFFFFU;
    UINT32 value = qca_mmio_read(offset);
    qca_sleep();
    return value;
}

static void qca_write32(UINT32 offset, UINT32 value) {
    if (qca_wake() != 0) return;
    qca_mmio_write(offset, value);
    qca_sleep();
}

/* ----------------------------------------------------------------------------
 * Small utilities
 * ------------------------------------------------------------------------- */

static inline UINT32 rd_le32(const UINT8 *p) {
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) |
           ((UINT32)p[3] << 24);
}

static inline void wr_le32(UINT8 *p, UINT32 v) {
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
    p[2] = (UINT8)(v >> 16);
    p[3] = (UINT8)(v >> 24);
}

static UINT32 qca_strlen(const char *s) {
    UINT32 n = 0;
    while (s[n]) n++;
    return n;
}

static int qca_memeq(const char *a, const char *b, UINT32 n) {
    for (UINT32 i = 0; i < n; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static char *qca_stpcpy(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    return dst;
}

/* FNV-1a 32-bit checksum, used to identify the firmware image. */
static UINT32 checksum32(const UINT8 *data, UINT64 size) {
    UINT32 hash = 2166136261u;
    for (UINT64 i = 0; i < size; i++) {
        hash ^= (UINT32)data[i];
        hash *= 16777619u;
    }
    return hash;
}

/* A firmware image must have a sane size and not be all 0xFF or all 0x00
 * at the start (that is a failed or empty ramdisk entry). */
static int firmware_image_ok(const UINT8 *data, UINT64 size) {
    if (!data || size < 1024ULL || size > (2ULL * 1024 * 1024)) return 0;
    UINT64 check = size < 64 ? size : 64;
    UINT8 first = data[0];
    for (UINT64 i = 0; i < check; i++) {
        if (data[i] != first) return 1;
    }
    return 0;
}

/* ----------------------------------------------------------------------------
 * Copy engine rings (shared with the target through DMA)
 * ------------------------------------------------------------------------- */

typedef struct __attribute__((packed)) {
    UINT32 Addr;
    UINT16 Nbytes;
    UINT16 Flags;
} CE_DESC;

typedef struct {
    UINT32 Base;
    CE_DESC *Src;
    UINT32 SrcCount, SrcMask, SrcWrite, SrcSw;
    CE_DESC *Dst;
    UINT32 DstCount, DstMask, DstWrite, DstSw;
} CE_PIPE;

#define DMA_BUF __attribute__((aligned(4096)))

static CE_DESC g_Ce0SrcRing[16] DMA_BUF;
static UINT8 g_Ce0TxBuf[2048] DMA_BUF;
static CE_DESC g_Ce1DstRing[8] DMA_BUF;
static UINT8 g_Ce1RxBuf[8][2048] DMA_BUF;
static CE_DESC g_Ce7SrcRing[8] DMA_BUF;
static CE_DESC g_Ce7DstRing[8] DMA_BUF;
static UINT8 g_DiagBuf[4096] DMA_BUF;

static CE_PIPE g_Ce0, g_Ce1, g_Ce7;

static UINT32 qca_phys(const void *p) {
    return (UINT32)(UINT64)p;
}

static void ce_init_pipe(CE_PIPE *p, UINT32 ce_id, CE_DESC *src, UINT32 src_n,
                         UINT32 src_max, CE_DESC *dst, UINT32 dst_n) {
    p->Base = CE_BASE(ce_id);
    UINT32 ctrl1 = qca_read32(p->Base + CE_CTRL1);

    if (src && src_n) {
        memset(src, 0, (UINTN)src_n * sizeof(CE_DESC));
        p->Src = src;
        p->SrcCount = src_n;
        p->SrcMask = src_n - 1;
        p->SrcSw = qca_read32(p->Base + CE_CURRENT_SRRI) & p->SrcMask;
        p->SrcWrite = qca_read32(p->Base + CE_SR_WR_INDEX) & p->SrcMask;
        qca_write32(p->Base + CE_SR_BASE_LO, qca_phys(src));
        qca_write32(p->Base + CE_SR_SIZE, src_n);
        ctrl1 = (ctrl1 & ~0xFFFFU) | (src_max & 0xFFFFU);
        ctrl1 &= ~CE_CTRL1_SRC_SWAP;
        qca_write32(p->Base + CE_CTRL1, ctrl1);
        /* Watermark: high (bits 15:0) = nentries, low (bits 31:16) = 0. */
        qca_write32(p->Base + CE_WM_SRC, src_n & 0xFFFFU);
    }
    if (dst && dst_n) {
        memset(dst, 0, (UINTN)dst_n * sizeof(CE_DESC));
        p->Dst = dst;
        p->DstCount = dst_n;
        p->DstMask = dst_n - 1;
        p->DstSw = qca_read32(p->Base + CE_CURRENT_DRRI) & p->DstMask;
        p->DstWrite = qca_read32(p->Base + CE_DR_WR_INDEX) & p->DstMask;
        qca_write32(p->Base + CE_DR_BASE_LO, qca_phys(dst));
        qca_write32(p->Base + CE_DR_SIZE, dst_n);
        ctrl1 &= ~CE_CTRL1_DST_SWAP;
        qca_write32(p->Base + CE_CTRL1, ctrl1);
        qca_write32(p->Base + CE_WM_DST, dst_n & 0xFFFFU);
    }
}

static int qca_init_pipes(void) {
    ce_init_pipe(&g_Ce0, 0, g_Ce0SrcRing, 16, 256, 0, 0);
    ce_init_pipe(&g_Ce1, 1, 0, 0, 0, g_Ce1DstRing, 8);
    ce_init_pipe(&g_Ce7, 7, g_Ce7SrcRing, 8, 0x1000, g_Ce7DstRing, 8);
    return 0;
}

/* Post one source descriptor. transfer_id 0xFFFFFFFF gives 0xFFFC flags. */
static void ce_send(CE_PIPE *p, UINT32 addr, UINT32 nbytes, UINT32 transfer_id) {
    UINT32 idx = p->SrcWrite;
    CE_DESC *d = &p->Src[idx];
    d->Addr = addr;
    d->Nbytes = (UINT16)nbytes;
    d->Flags = (UINT16)((transfer_id << 2) & 0xFFFCU);
    p->SrcWrite = (idx + 1) & p->SrcMask;
    qca_write32(p->Base + CE_SR_WR_INDEX, p->SrcWrite);
}

/* 0 = target has not consumed it yet, 1 = done, negative = device error. */
static int ce_send_done(CE_PIPE *p) {
    UINT32 srri = qca_read32(p->Base + CE_CURRENT_SRRI);
    if (srri == 0xFFFFFFFFU) return -EIO;
    if ((srri & p->SrcMask) == p->SrcSw) return 0;
    p->Src[p->SrcSw].Nbytes = 0;
    p->SrcSw = (p->SrcSw + 1) & p->SrcMask;
    return 1;
}

static void ce_post_rx(CE_PIPE *p, UINT32 addr) {
    UINT32 idx = p->DstWrite;
    CE_DESC *d = &p->Dst[idx];
    d->Addr = addr;
    d->Nbytes = 0;
    d->Flags = 0;
    p->DstWrite = (idx + 1) & p->DstMask;
    qca_write32(p->Base + CE_DR_WR_INDEX, p->DstWrite);
}

/* 0 = no receive completion yet, 1 = done with *out_bytes, negative = error. */
static int ce_recv_done(CE_PIPE *p, UINT32 *out_bytes) {
    CE_DESC *d = &p->Dst[p->DstSw];
    UINT16 nbytes = d->Nbytes;
    if (nbytes == 0) return 0;
    d->Nbytes = 0;
    *out_bytes = nbytes;
    p->DstSw = (p->DstSw + 1) & p->DstMask;
    return 1;
}

/* ----------------------------------------------------------------------------
 * Diagnostic host/target memory access through CE7
 * ------------------------------------------------------------------------- */

static UINT32 targ_to_ce_addr(UINT32 addr) {
    UINT32 core = qca_read32(CORE_CTRL_ADDR);
    UINT32 val = (core & 0x7FFU) << 21;
    val |= (addr >= 0x100000U) ? 0x100000U : 0U;
    val |= addr & 0xFFFFFU;
    return val;
}

static int diag_wait(int *tx, UINT32 *got) {
    UINT64 end = qca_deadline(DIAG_TIMEOUT_MS);
    int rx = 0;
    *tx = 0;
    while (qca_rdtsc() < end) {
        if (!*tx) {
            int r = ce_send_done(&g_Ce7);
            if (r < 0) return -EIO;
            if (r > 0) *tx = 1;
        }
        if (!rx) {
            UINT32 n;
            int r = ce_recv_done(&g_Ce7, &n);
            if (r < 0) return -EIO;
            if (r > 0) {
                rx = 1;
                *got = n;
            }
        }
        if (*tx && rx) return 0;
        qca_pause();
    }
    return -EIO;
}

/* Read len bytes from the target address space into dst. */
static int diag_read(UINT32 taddr, void *dst, UINT32 len) {
    if (len == 0 || len > sizeof(g_DiagBuf)) return -EINVAL;
    UINT32 ce_addr = targ_to_ce_addr(taddr);
    ce_post_rx(&g_Ce7, qca_phys(g_DiagBuf));
    ce_send(&g_Ce7, ce_addr, len, 0);
    int tx = 0;
    UINT32 got = 0;
    if (diag_wait(&tx, &got) != 0) return -EIO;
    if (got != len) return -EIO;
    memcpy(dst, g_DiagBuf, len);
    return 0;
}

/* Write len bytes from src to the target address space. */
static int diag_write(UINT32 taddr, const void *src, UINT32 len) {
    if (len == 0 || len > sizeof(g_DiagBuf)) return -EINVAL;
    memcpy(g_DiagBuf, src, len);
    UINT32 ce_addr = targ_to_ce_addr(taddr);
    ce_post_rx(&g_Ce7, ce_addr);
    ce_send(&g_Ce7, qca_phys(g_DiagBuf), len, 0);
    int tx = 0;
    UINT32 got = 0;
    if (diag_wait(&tx, &got) != 0) return -EIO;
    if (got != len) return -EIO;
    return 0;
}

static int diag_read32(UINT32 taddr, UINT32 *value) {
    UINT32 v = 0;
    int r = diag_read(taddr, &v, 4);
    if (r == 0) *value = v;
    return r;
}

static int diag_write32(UINT32 taddr, UINT32 value) {
    return diag_write(taddr, &value, 4);
}

/* ----------------------------------------------------------------------------
 * BMI (Bootloader Messaging Interface) over CE0 (send) and CE1 (receive)
 * ------------------------------------------------------------------------- */

static int bmi_wait(int wait_resp, UINT32 *got) {
    UINT64 end = qca_deadline(BMI_TIMEOUT_MS);
    int tx_done = 0, rx_done = 0;
    *got = 0;
    while (qca_rdtsc() < end) {
        if (!tx_done) {
            int r = ce_send_done(&g_Ce0);
            if (r < 0) return -EIO;
            if (r > 0) tx_done = 1;
        }
        if (wait_resp && !rx_done) {
            UINT32 n = 0;
            int r = ce_recv_done(&g_Ce1, &n);
            if (r < 0) return -EIO;
            if (r > 0) {
                rx_done = 1;
                *got = n;
            }
        }
        if (tx_done && (!wait_resp || rx_done)) return 0;
        qca_pause();
    }
    return -EIO;
}

static int bmi_exchange(const UINT8 *req, UINT32 req_len, UINT8 *resp,
                        UINT32 *resp_len) {
    if (req_len == 0 || req_len > sizeof(g_Ce0TxBuf)) return -EINVAL;
    int want_resp = (resp != 0 && resp_len != 0);
    UINT32 want = 0;
    UINT32 slot = g_Ce1.DstWrite;
    if (want_resp) {
        want = *resp_len;
        if (want == 0 || want > sizeof(g_Ce1RxBuf[0])) return -EINVAL;
        ce_post_rx(&g_Ce1, qca_phys(g_Ce1RxBuf[slot]));
    }
    memcpy(g_Ce0TxBuf, req, req_len);
    ce_send(&g_Ce0, qca_phys(g_Ce0TxBuf), req_len, 0xFFFFFFFFU);
    UINT32 got = 0;
    if (bmi_wait(want_resp, &got) != 0) return -EIO;
    if (want_resp) {
        if (got > want) got = want;
        memcpy(resp, g_Ce1RxBuf[slot], got);
        *resp_len = got;
    }
    return 0;
}

#define BMI_DONE                1U
#define BMI_READ_MEMORY         2U
#define BMI_WRITE_MEMORY        3U
#define BMI_EXECUTE             4U
#define BMI_READ_SOC_REGISTER   6U
#define BMI_WRITE_SOC_REGISTER  7U
#define BMI_GET_TARGET_INFO     8U
#define BMI_LZ_STREAM_START     13U
#define BMI_LZ_DATA             14U

static int bmi_get_target_info(UINT32 *version, UINT32 *type) {
    UINT8 cmd[4];
    UINT8 resp[12];
    UINT32 len = sizeof(resp);
    wr_le32(cmd, BMI_GET_TARGET_INFO);
    if (bmi_exchange(cmd, sizeof(cmd), resp, &len) != 0) return -EIO;
    if (len < sizeof(resp)) return -EIO;
    /* resp: length, version, type */
    *version = rd_le32(resp + 4);
    *type = rd_le32(resp + 8);
    return 0;
}

static int bmi_read_soc_reg(UINT32 addr, UINT32 *value) {
    UINT8 cmd[8];
    UINT8 resp[4];
    UINT32 len = sizeof(resp);
    wr_le32(cmd, BMI_READ_SOC_REGISTER);
    wr_le32(cmd + 4, addr);
    if (bmi_exchange(cmd, sizeof(cmd), resp, &len) != 0) return -EIO;
    if (len < sizeof(resp)) return -EIO;
    *value = rd_le32(resp);
    return 0;
}

static int bmi_write_soc_reg(UINT32 addr, UINT32 value) {
    UINT8 cmd[12];
    wr_le32(cmd, BMI_WRITE_SOC_REGISTER);
    wr_le32(cmd + 4, addr);
    wr_le32(cmd + 8, value);
    return bmi_exchange(cmd, sizeof(cmd), 0, 0);
}

static int bmi_read_memory(UINT32 addr, void *dst, UINT32 len) {
    UINT8 cmd[12];
    UINT8 resp[256];
    UINT32 done = 0;
    while (done < len) {
        UINT32 n = len - done;
        if (n > sizeof(resp)) n = sizeof(resp);
        UINT32 rl = n;
        wr_le32(cmd, BMI_READ_MEMORY);
        wr_le32(cmd + 4, addr + done);
        wr_le32(cmd + 8, n);
        if (bmi_exchange(cmd, sizeof(cmd), resp, &rl) != 0) return -EIO;
        if (rl < n) return -EIO;
        memcpy((UINT8 *)dst + done, resp, n);
        done += n;
    }
    return 0;
}

static int bmi_write_memory(UINT32 addr, const void *src, UINT32 len) {
    UINT8 cmd[256];
    const UINT8 *s = (const UINT8 *)src;
    UINT32 done = 0;
    while (done < len) {
        UINT32 n = len - done;
        if (n > 244U) n = 244U;
        UINT32 tx = (n + 3U) & ~3U;
        memset(cmd + 12 + n, 0, tx - n);
        wr_le32(cmd, BMI_WRITE_MEMORY);
        wr_le32(cmd + 4, addr + done);
        wr_le32(cmd + 8, tx);
        memcpy(cmd + 12, s + done, n);
        if (bmi_exchange(cmd, 12 + tx, 0, 0) != 0) return -EIO;
        done += n;
    }
    return 0;
}

static int bmi_read32(UINT32 addr, UINT32 *value) {
    UINT32 v = 0;
    int r = bmi_read_memory(addr, &v, 4);
    if (r == 0) *value = v;
    return r;
}

static int bmi_write32(UINT32 addr, UINT32 value) {
    return bmi_write_memory(addr, &value, 4);
}

static int bmi_lz_stream_start(UINT32 addr) {
    UINT8 cmd[8];
    wr_le32(cmd, BMI_LZ_STREAM_START);
    wr_le32(cmd + 4, addr);
    return bmi_exchange(cmd, sizeof(cmd), 0, 0);
}

static int bmi_lz_data(const UINT8 *buf, UINT32 len) {
    UINT8 cmd[BMI_MAX_DATA_SIZE];
    UINT32 off = 0;
    while (off < len) {
        UINT32 n = len - off;
        if (n > BMI_LZ_PAYLOAD_MAX) n = BMI_LZ_PAYLOAD_MAX;
        wr_le32(cmd, BMI_LZ_DATA);
        wr_le32(cmd + 4, n);
        memcpy(cmd + 8, buf + off, n);
        if (bmi_exchange(cmd, 8 + n, 0, 0) != 0) return -EIO;
        off += n;
    }
    return 0;
}

static int bmi_fast_download(UINT32 addr, const UINT8 *buf, UINT32 len) {
    if (bmi_lz_stream_start(addr) != 0) return -EIO;
    UINT32 head = len & ~3U;
    if (head) {
        if (bmi_lz_data(buf, head) != 0) return -EIO;
    }
    UINT32 tail = len - head;
    if (tail) {
        UINT8 t[4] = {0, 0, 0, 0};
        memcpy(t, buf + head, tail);
        if (bmi_lz_data(t, 4) != 0) return -EIO;
    }
    return bmi_lz_stream_start(0);
}

static int bmi_execute(UINT32 addr, UINT32 param, UINT32 *result) {
    UINT8 cmd[12];
    UINT8 resp[4];
    UINT32 len = sizeof(resp);
    wr_le32(cmd, BMI_EXECUTE);
    wr_le32(cmd + 4, addr);
    wr_le32(cmd + 8, param);
    if (bmi_exchange(cmd, sizeof(cmd), resp, &len) != 0) return -EIO;
    if (len < sizeof(resp)) return -EIO;
    *result = rd_le32(resp);
    return 0;
}

static int bmi_done(void) {
    UINT8 cmd[4];
    wr_le32(cmd, BMI_DONE);
    return bmi_exchange(cmd, sizeof(cmd), 0, 0);
}

/* ----------------------------------------------------------------------------
 * Target reset and startup
 * ------------------------------------------------------------------------- */

static int qca_wait_target(UINT32 timeout_ms, UINT32 *out_val) {
    UINT64 end = qca_deadline(timeout_ms);
    UINT32 val = 0;
    int got_mid = 0;
    for (;;) {
        val = qca_read32(FW_INDICATOR_ADDR);
        g_LastIndicator = val;
        if (!got_mid && timeout_ms >= 3000U && qca_rdtsc() + g_CycPerMs * 1000U >= end) {
            g_DiagMid = val;
            got_mid = 1;
        }
        /* 0xffffffff means a failed read; keep polling like ath10k does. */
        if (val != 0xFFFFFFFFU &&
            ((val & FW_IND_EVENT_PENDING) || (val & FW_IND_INITIALIZED))) {
            break;
        }
        if (qca_rdtsc() >= end) break;
        qca_msleep(1);
    }
    if (out_val) *out_val = val;
    if (val == 0xFFFFFFFFU || (val & FW_IND_EVENT_PENDING) || !(val & FW_IND_INITIALIZED)) {
        return -EIO;
    }
    return 0;
}

static void qca_cold_reset(void) {
    /* Put the target into reset, wait, then release reset. */
    UINT32 val = qca_read32(SOC_GLOBAL_RESET_ADDR);
    g_DiagReset = val;
    qca_write32(SOC_GLOBAL_RESET_ADDR, val | 1U);
    qca_msleep(20);
    g_DiagRtcInReset = qca_mmio_read(RTC_STATE_ADDR);
    qca_write32(SOC_GLOBAL_RESET_ADDR, val & ~1U);
    qca_msleep(20);
    g_DiagRtcOutReset = qca_mmio_read(RTC_STATE_ADDR);
}

static void qca_warm_reset(void) {
    UINT32 val;
    UINT32 dummy;

    /* si0 reset mask is 0 on QCA6174, so this only touches the register. */
    val = qca_read32(SOC_RESET_CONTROL);
    qca_write32(SOC_RESET_CONTROL, val);

    /* Reset the target CPU (warm reset). */
    qca_write32(FW_INDICATOR_ADDR, 0);
    val = qca_read32(SOC_RESET_CONTROL);
    qca_write32(SOC_RESET_CONTROL, val | SOC_CPU_WARM_RST_MASK);
    qca_init_pipes();
    (void)qca_wait_target(TARGET_WAIT_MS, &dummy);

    /* Clear the low-frequency timer enable. */
    val = qca_read32(SOC_LF_TIMER0_ADDR);
    qca_write32(SOC_LF_TIMER0_ADDR, val & ~4U);

    /* Reset the copy engines. */
    val = qca_read32(SOC_RESET_CONTROL);
    qca_write32(SOC_RESET_CONTROL, val | 1U);
    qca_msleep(10);
    qca_write32(SOC_RESET_CONTROL, val & ~1U);

    /* Reset the target CPU again. */
    qca_write32(FW_INDICATOR_ADDR, 0);
    val = qca_read32(SOC_RESET_CONTROL);
    qca_write32(SOC_RESET_CONTROL, val | SOC_CPU_WARM_RST_MASK);
    qca_init_pipes();
}

/* ----------------------------------------------------------------------------
 * Target configuration through diagnostic I/O
 * ------------------------------------------------------------------------- */

typedef struct {
    UINT32 Pipenum;
    UINT32 Pipedir;
    UINT32 Nentries;
    UINT32 NbytesMax;
    UINT32 Flags;
    UINT32 Reserved;
} CE_PIPE_CONFIG;

typedef struct {
    UINT32 ServiceId;
    UINT32 Pipedir;
    UINT32 Pipenum;
} CE_SVC_TO_PIPE;

#define PIPEDIR_IN    1U
#define PIPEDIR_OUT   2U
#define PIPEDIR_INOUT 3U

/* pci_target_ce_config_wlan for QCA6174 with the hw3.x CE5 override. */
static const CE_PIPE_CONFIG g_TargetCeConfig[7] = {
    {0, PIPEDIR_OUT,   32,  256, 0, 0},
    {1, PIPEDIR_IN,    32, 2048, 0, 0},
    {2, PIPEDIR_IN,    64, 2048, 0, 0},
    {3, PIPEDIR_OUT,   32, 2048, 0, 0},
    {4, PIPEDIR_OUT,  256,  256, 0, 0},
    {5, PIPEDIR_OUT,   32, 2048, 0, 0},
    {6, PIPEDIR_INOUT, 32, 4096, 0, 0},
};

/* pci_target_service_to_ce_map_wlan with the HTT_DATA_MSG IN override (1). */
static const CE_SVC_TO_PIPE g_ServToPipe[17] = {
    {0x0104, PIPEDIR_OUT, 3}, /* WMI_DATA_VO out */
    {0x0104, PIPEDIR_IN,  2}, /* WMI_DATA_VO in */
    {0x0102, PIPEDIR_OUT, 3}, /* WMI_DATA_BK out */
    {0x0102, PIPEDIR_IN,  2}, /* WMI_DATA_BK in */
    {0x0101, PIPEDIR_OUT, 3}, /* WMI_DATA_BE out */
    {0x0101, PIPEDIR_IN,  2}, /* WMI_DATA_BE in */
    {0x0103, PIPEDIR_OUT, 3}, /* WMI_DATA_VI out */
    {0x0103, PIPEDIR_IN,  2}, /* WMI_DATA_VI in */
    {0x0100, PIPEDIR_OUT, 3}, /* WMI_CONTROL out */
    {0x0100, PIPEDIR_IN,  2}, /* WMI_CONTROL in */
    {0x0001, PIPEDIR_OUT, 0}, /* RSVD_CTRL out */
    {0x0001, PIPEDIR_IN,  1}, /* RSVD_CTRL in */
    {0xFE00, PIPEDIR_OUT, 0}, /* TEST_RAW_STREAMS out */
    {0xFE00, PIPEDIR_IN,  1}, /* TEST_RAW_STREAMS in */
    {0x0300, PIPEDIR_OUT, 4}, /* HTT_DATA_MSG out */
    {0x0300, PIPEDIR_IN,  1}, /* HTT_DATA_MSG in (override) */
    {0, 0, 0},
};

static int qca_init_config(void) {
    UINT32 pcie_state = 0, pipe_cfg = 0, svc_map = 0, val = 0;

    if (diag_read32(HI_ADDR(HI_INTERCONNECT_STATE), &pcie_state) != 0) return -EIO;
    if (pcie_state == 0) return -EIO;
    if (diag_read32(pcie_state + PCIE_STATE_PIPE_CFG, &pipe_cfg) != 0) return -EIO;
    if (pipe_cfg == 0) return -EIO;
    if (diag_write(pipe_cfg, g_TargetCeConfig, sizeof(g_TargetCeConfig)) != 0) return -EIO;
    if (diag_read32(pcie_state + PCIE_STATE_SVC_MAP, &svc_map) != 0) return -EIO;
    if (svc_map == 0) return -EIO;
    if (diag_write(svc_map, g_ServToPipe, sizeof(g_ServToPipe)) != 0) return -EIO;

    /* Disable PCIe L1 (config_flags bit 0). */
    if (diag_read32(pcie_state + PCIE_STATE_CONFIG_FLAGS, &val) != 0) return -EIO;
    val &= ~PCIE_CONFIG_FLAG_L1;
    if (diag_write32(pcie_state + PCIE_STATE_CONFIG_FLAGS, val) != 0) return -EIO;

    /* Tell the target that the host can keep extra early allocations. */
    if (diag_read32(HI_ADDR(HI_EARLY_ALLOC), &val) != 0) return -EIO;
    val |= (HI_EARLY_ALLOC_MAGIC << 16) | (g_Banks & HI_EARLY_ALLOC_BANKS);
    if (diag_write32(HI_ADDR(HI_EARLY_ALLOC), val) != 0) return -EIO;

    /* Early configuration is done. */
    if (diag_read32(HI_ADDR(HI_OPTION_FLAG2), &val) != 0) return -EIO;
    val |= HI_OPTION_FLAG2_EARLY;
    if (diag_write32(HI_ADDR(HI_OPTION_FLAG2), val) != 0) return -EIO;
    return 0;
}

static void qca_wake_target_cpu(void) {
    UINT32 val = qca_read32(CORE_CTRL_ADDR);
    qca_write32(CORE_CTRL_ADDR, val | CORE_CTRL_CPU_INTR);
}

/* ----------------------------------------------------------------------------
 * BMI clock setup (target_cpu_freq = 176 MHz for QCA6174 hw3.x)
 * ------------------------------------------------------------------------- */

typedef struct {
    UINT32 Div;
    UINT32 Rnfrac;
    UINT32 Settle;
    UINT32 Refdiv;
    UINT32 Outdiv;
} CLK_PARAM;

/* qca6174_clk, indexed by EFUSE crystal select (refclk 48/19.2/24/26/37.4/38.4/40/52 MHz) */
static const CLK_PARAM g_Qca6174Clk[8] = {
    {0x0E, 0x2AAA8, 2400, 0, 1}, /* 48000000 */
    {0x24, 0x2AAA8,  960, 0, 1}, /* 19200000 */
    {0x1D, 0x15551, 1200, 0, 1}, /* 24000000 */
    {0x1B, 0x04EC4, 1300, 0, 1}, /* 26000000 */
    {0x12, 0x34B49, 1870, 0, 1}, /* 37400000 */
    {0x12, 0x15551, 1920, 0, 1}, /* 38400000 */
    {0x12, 0x26665, 2000, 0, 1}, /* 40000000 */
    {0x1B, 0x04EC4, 2600, 0, 1}, /* 52000000 */
};

static int qca_pll_wait_ready(void) {
    /* Poll for up to 1 second (ath10k waits 100000 * 10 us). */
    UINT64 end = qca_deadline(1000);
    for (;;) {
        UINT32 val = 0;
        if (bmi_read_soc_reg(RTC_SYNC_STATUS_ADDR, &val) != 0) return -EIO;
        if ((val & 0x20U) == 0) return 0;
        if (qca_rdtsc() >= end) return -EIO;
        qca_pause();
    }
}

static int qca_enable_pll(void) {
    UINT32 val = 0;

    /* Pick the clock parameters from the EFUSE crystal select. */
    if (bmi_read_soc_reg(EFUSE_ADDR, &val) != 0) return -EIO;
    UINT32 idx = (val & 0x700U) >> 8;
    if (idx >= 8U) return -EINVAL;
    const CLK_PARAM *clk = &g_Qca6174Clk[idx];

    /* BB_PLL_CONFIG: fractional divider and output divider. */
    if (bmi_read_soc_reg(BB_PLL_CONFIG_ADDR, &val) != 0) return -EIO;
    val &= ~(0x3FFFFU | 0x1C0000U);
    val |= (clk->Rnfrac & 0x3FFFFU) | ((clk->Outdiv << 18) & 0x1C0000U);
    if (bmi_write_soc_reg(BB_PLL_CONFIG_ADDR, val) != 0) return -EIO;

    /* WLAN_PLL_SETTLE: settle time. */
    if (bmi_read_soc_reg(WLAN_PLL_SETTLE_ADDR, &val) != 0) return -EIO;
    val = (val & ~0x7FFU) | (clk->Settle & 0x7FFU);
    if (bmi_write_soc_reg(WLAN_PLL_SETTLE_ADDR, val) != 0) return -EIO;

    /* SOC_CORE_CLK_CTRL: divider = 1. */
    if (bmi_read_soc_reg(RTC_SOC_BASE | 0x114U, &val) != 0) return -EIO;
    val = (val & ~0x7U) | 1U;
    if (bmi_write_soc_reg(RTC_SOC_BASE | 0x114U, val) != 0) return -EIO;

    /* CPU PLL clock divider (target memory). */
    val = 1U;
    if (bmi_write_memory(0x404028U, &val, 4) != 0) return -EIO;

    /* WLAN_PLL_CONTROL: refdiv, div, keep power on (NOPWD). */
    if (bmi_read_soc_reg(WLAN_PLL_CONTROL_ADDR, &val) != 0) return -EIO;
    val |= ((clk->Refdiv << 10) & 0x3C00U) | (clk->Div & 0x3FFU) | (1U << 18);
    if (bmi_write_soc_reg(WLAN_PLL_CONTROL_ADDR, val) != 0) return -EIO;
    if (qca_pll_wait_ready() != 0) return -EIO;

    /* Clear bypass and wait again. */
    if (bmi_read_soc_reg(WLAN_PLL_CONTROL_ADDR, &val) != 0) return -EIO;
    val &= ~(1U << 16);
    if (bmi_write_soc_reg(WLAN_PLL_CONTROL_ADDR, val) != 0) return -EIO;
    if (qca_pll_wait_ready() != 0) return -EIO;

    /* SOC_CPU_CLOCK: standard = 1. */
    if (bmi_read_soc_reg(RTC_SOC_BASE | 0x20U, &val) != 0) return -EIO;
    val = (val & ~0x3U) | 1U;
    if (bmi_write_soc_reg(RTC_SOC_BASE | 0x20U, val) != 0) return -EIO;

    /* Drop NOPWD. */
    if (bmi_read_soc_reg(WLAN_PLL_CONTROL_ADDR, &val) != 0) return -EIO;
    val &= ~(1U << 18);
    if (bmi_write_soc_reg(WLAN_PLL_CONTROL_ADDR, val) != 0) return -EIO;

    /* Release the CPU PLL and set the CPU speed: 176 MHz. */
    val = 1U;
    if (bmi_write_memory(0x404020U, &val, 4) != 0) return -EIO;
    val = 176000000U;
    if (bmi_write_memory(0x404024U, &val, 4) != 0) return -EIO;
    return 0;
}

/* ----------------------------------------------------------------------------
 * Target host-interest setup, board data, OTP and firmware download
 * ------------------------------------------------------------------------- */

static int qca_configure_target(void) {
    UINT32 val = 0;

    /* HTC protocol version. */
    if (bmi_write32(HI_ADDR(HI_APP_HOST_INTEREST), HTC_PROTOCOL_VERSION) != 0) return -EIO;

    /* Host options: number of devices, firmware mode AP, MAC address method. */
    if (bmi_read32(HI_ADDR(HI_OPTION_FLAG), &val) != 0) return -EIO;
    val |= HI_OPTION_FLAG_VALUE;
    if (bmi_write32(HI_ADDR(HI_OPTION_FLAG), val) != 0) return -EIO;

    /* Host uses little-endian CPU, no firmware swap. */
    if (bmi_write32(HI_ADDR(HI_BE), 0) != 0) return -EIO;
    if (bmi_write32(HI_ADDR(HI_FW_SWAP), 0) != 0) return -EIO;

    /* Device ID for the UART power management extension. */
    if (bmi_write32(HI_ADDR(HI_HCI_UART_PWR_EXT), QCA6174_DEVICE) != 0) return -EIO;
    return 0;
}

static int qca_download_board(void) {
    UINT32 addr = 0;
    UINT32 ext = 0;

    if (bmi_read32(HI_ADDR(HI_BOARD_DATA), &addr) != 0) return -EIO;
    if (addr == 0) return -EIO;
    UINT32 n = g_BoardImageLen < QCA6174_BOARD_SIZE ? g_BoardImageLen : QCA6174_BOARD_SIZE;
    if (bmi_write_memory(addr, g_BoardImage, n) != 0) return -EIO;

    /* Non-zero value: board data is initialized (value 1 = unknown size). */
    if (bmi_write32(HI_ADDR(HI_BOARD_DATA_INIT), 1U) != 0) return -EIO;

    /* Board extension data is not used on this hardware (size 0). */
    if (bmi_read32(HI_ADDR(HI_BOARD_EXT_DATA), &ext) != 0) return -EIO;
    return 0;
}

static int qca_run_otp(UINT32 *result) {
    *result = 0;
    if (!g_OtpImage || g_OtpImageLen == 0) return 0;
    if (bmi_fast_download(BMI_PATCH_LOAD_ADDR, g_OtpImage, g_OtpImageLen) != 0) return -EIO;
    UINT32 res = 0;
    if (bmi_execute(BMI_PATCH_LOAD_ADDR, QCA6174_FROM_OTP_OPT, &res) != 0) return -EIO;
    *result = res;
    /* Firmware with the "ignore-otp" feature accepts any OTP result. */
    if (res != 0 && (g_FeatureBits[0] & 0x80U) == 0) return -EIO;
    return 0;
}

/* ----------------------------------------------------------------------------
 * Firmware and board file parsing
 * ------------------------------------------------------------------------- */

static int qca_parse_firmware(const UINT8 *data, UINT64 size) {
    if (size < 12 || !qca_memeq((const char *)data, FW_MAGIC, FW_MAGIC_SIZE)) {
        return -ENOEXEC;
    }
    UINT64 off = 12;
    while (off + 8 <= size) {
        UINT32 id = rd_le32(data + off);
        UINT32 len = rd_le32(data + off + 4);
        UINT64 dstart = off + 8;
        if ((UINT64)len > size - dstart) return -ENOEXEC;
        const UINT8 *p = data + dstart;
        if (id == 2) { /* ATH10K_FW_IE_FEATURES */
            UINT32 n = len < sizeof(g_FeatureBits) ? len : (UINT32)sizeof(g_FeatureBits);
            memset(g_FeatureBits, 0, sizeof(g_FeatureBits));
            memcpy(g_FeatureBits, p, n);
        } else if (id == 3) { /* ATH10K_FW_IE_FW_IMAGE */
            g_FwImage = p;
            g_FwImageLen = len;
        } else if (id == 4) { /* ATH10K_FW_IE_OTP_IMAGE */
            g_OtpImage = p;
            g_OtpImageLen = len;
        }
        off = dstart + ((len + 3U) & ~3U);
    }
    if (!g_FwImage || g_FwImageLen == 0) return -ENOEXEC;
    return 0;
}

static void qca_append_hex4(char **p, UINT16 v) {
    static const char digits[] = "0123456789abcdef";
    for (int shift = 12; shift >= 0; shift -= 4) {
        *(*p)++ = digits[(v >> shift) & 0xFU];
    }
}

static void qca_build_board_name(char *buf, UINT16 vendor, UINT16 device,
                                 UINT16 subven, UINT16 subdev) {
    char *p = buf;
    p = qca_stpcpy(p, "bus=pci,vendor=");
    qca_append_hex4(&p, vendor);
    p = qca_stpcpy(p, ",device=");
    qca_append_hex4(&p, device);
    p = qca_stpcpy(p, ",subsystem-vendor=");
    qca_append_hex4(&p, subven);
    p = qca_stpcpy(p, ",subsystem-device=");
    qca_append_hex4(&p, subdev);
    *p = 0;
}

/* Select board data for the device name from board-2.bin. */
static int qca_select_board(const UINT8 *data, UINT64 size, const char *name,
                            const UINT8 **out, UINT32 *out_len) {
    if (size < 20 || !qca_memeq((const char *)data, BOARD_MAGIC, BOARD_MAGIC_SIZE)) {
        return -ENOEXEC;
    }
    UINT32 name_len = qca_strlen(name);
    UINT64 off = 20;
    while (off + 8 <= size) {
        UINT32 id = rd_le32(data + off);
        UINT32 len = rd_le32(data + off + 4);
        UINT64 dstart = off + 8;
        if ((UINT64)len > size - dstart) break;
        if (id == 0) { /* ATH10K_BD_IE_BOARD: inner IEs */
            UINT64 ioff = 0;
            int matched = 0;
            const UINT8 *inner = data + dstart;
            while (ioff + 8 <= len) {
                UINT32 iid = rd_le32(inner + ioff);
                UINT32 ilen = rd_le32(inner + ioff + 4);
                UINT64 idata = ioff + 8;
                if ((UINT64)ilen > (UINT64)len - idata) break;
                const UINT8 *ip = inner + idata;
                if (iid == 0) { /* name */
                    matched = (ilen == name_len &&
                               qca_memeq((const char *)ip, name, name_len));
                } else if (iid == 1 && matched) { /* board data */
                    *out = ip;
                    *out_len = ilen;
                    return 0;
                }
                ioff = idata + ((ilen + 3U) & ~3U);
            }
        }
        off = dstart + ((len + 3U) & ~3U);
    }
    return -ENOENT;
}

/* ----------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

int qca6174_present(void) {
    return g_Found;
}

int qca6174_firmware_loaded(void) {
    return g_FirmwareData != 0;
}

int qca6174_interface_up(void) {
    return g_InterfaceUp;
}

int qca6174_info(QCA6174_STATUS *out) {
    if (!out) return -EINVAL;
    UINT8 *raw = (UINT8 *)out;
    for (UINTN i = 0; i < sizeof(*out); i++) raw[i] = 0;
    out->DevicePresent = (UINT32)(g_Found ? 1 : 0);
    out->VendorDevice = ((UINT32)g_Vendor << 16) | g_Device;
    out->Subsystem = ((UINT32)g_SubVendor << 16) | g_SubDevice;
    out->Bar0 = ((UINT64)g_Bar0Hi << 32) | g_Bar0;
    out->Irq = g_Irq;
    out->ChipId = g_ChipId;
    out->Command = g_Command;
    out->FirmwareLoaded = (UINT32)(g_FirmwareData ? 1 : 0);
    out->FirmwareSize = (UINT32)g_FirmwareSize;
    out->FirmwareChecksum = g_FirmwareChecksum;
    out->BoardLoaded = (UINT32)(g_BoardData ? 1 : 0);
    out->BoardSize = (UINT32)g_BoardSize;
    out->TargetVersion = g_TargetVersion;
    out->BringUpStage = g_Stage;
    out->Indicator = g_LastIndicator;
    out->DiagMid = g_DiagMid;
    out->DiagReset = g_DiagReset;
    out->DiagRtc = g_DiagRtc;
    out->DiagInitInd = g_DiagInitInd;
    out->DiagRtcIn = g_DiagRtcInReset;
    out->DiagRtcOut = g_DiagRtcOutReset;
    out->TimeBase = (UINT32)g_CycPerMs;
    out->InterfaceUp = (UINT32)(g_InterfaceUp ? 1 : 0);
    for (UINTN i = 0; i < 6; i++) out->Mac[i] = g_Mac[i];
    for (UINTN i = 0; i < sizeof(g_IfaceName) && i < sizeof(out->InterfaceName); i++) {
        out->InterfaceName[i] = g_IfaceName[i];
    }
    return 0;
}

int qca6174_init(void) {
    UINT8 slot, func;
    g_Found = 0;
    g_ChipId = 0;
    g_TargetVersion = 0;
    g_Stage = 0;

    for (int bus = 0; bus < 256; bus++) {
        for (slot = 0; slot < 32; slot++) {
            for (func = 0; func < 8; func++) {
                UINT32 id = pci_read32((UINT8)bus, slot, func, 0x00);
                if (id == 0xFFFFFFFFU) continue;
                if ((id & 0xFFFFU) != QCA_VENDOR) continue;
                if (((id >> 16) & 0xFFFFU) != QCA6174_DEVICE) continue;

                g_Bus = (UINT8)bus;
                g_Slot = slot;
                g_Func = func;
                g_Vendor = (UINT16)(id & 0xFFFFU);
                g_Device = (UINT16)((id >> 16) & 0xFFFFU);
                g_Found = 1;
                break;
            }
            if (g_Found) break;
        }
        if (g_Found) break;
    }
    if (!g_Found) return -ENODEV;

    g_Command = pci_read32(g_Bus, g_Slot, g_Func, 0x04);
    g_SubVendor = (UINT16)(pci_read32(g_Bus, g_Slot, g_Func, 0x2C) & 0xFFFFU);
    g_SubDevice = (UINT16)((pci_read32(g_Bus, g_Slot, g_Func, 0x2C) >> 16) & 0xFFFFU);
    g_Irq = pci_read32(g_Bus, g_Slot, g_Func, 0x3C) & 0xFFU;

    /* Enable memory space and bus mastering, then turn PCIe ASPM off. */
    g_Command |= 0x00000006U;
    pci_write32(g_Bus, g_Slot, g_Func, 0x04, g_Command);
    pci_disable_aspm(g_Bus, g_Slot, g_Func);

    /* BAR0 is a 64-bit memory BAR: low half in 0x10, high half in 0x14. */
    UINT32 bar_raw = pci_read32(g_Bus, g_Slot, g_Func, 0x10);
    g_Bar0 = bar_raw & ~0xFU;
    g_Bar0Hi = ((bar_raw & 0x6U) == 0x4U) ? pci_read32(g_Bus, g_Slot, g_Func, 0x14) : 0;
    g_MmioBase = ((UINT64)g_Bar0Hi << 32) | g_Bar0;
    if (g_MmioBase >= 0x100000000ULL) {
        /* Above the 4GB identity map: map it into the high MMIO window. */
        g_MmioBase = kernel_map_mmio(g_MmioBase, 0x200000ULL);
    }

    /* Time base and the chip ID register (RTC_SOC base + 0xf0). */
    qca_time_init();
    g_Awake = 0;
    if (g_MmioBase != 0) {
        g_ChipId = qca_read32(SOC_CHIP_ID_ADDR);
        g_DiagInitInd = qca_read32(FW_INDICATOR_ADDR);
    }
    /* Memory banks hint for hi_early_alloc (QCA6174 chip revisions). */
    UINT32 rev = (g_ChipId & 0xF00U) >> 8;
    if (rev >= 8U) g_Banks = 9U;       /* hw3.0 / hw3.1 / hw3.2 */
    else if (rev == 6U) g_Banks = 2U;  /* hw1.3 */
    else g_Banks = 3U;                 /* hw1.0 / hw1.1 / hw2.1 / hw2.2 */
    return 0;
}

/* Read the QCA6174 firmware and board data from the VFS (ramdisk) and
 * parse the images. */
int qca6174_load_firmware(void) {
    g_FirmwareData = 0;
    g_FirmwareSize = 0;
    g_FirmwareChecksum = 0;
    g_BoardData = 0;
    g_BoardSize = 0;
    g_FwImage = 0;
    g_FwImageLen = 0;
    g_OtpImage = 0;
    g_OtpImageLen = 0;
    g_BoardImage = 0;
    g_BoardImageLen = 0;
    g_InterfaceUp = 0;
    if (!g_Found) return -ENODEV;

    const UINT8 *data = 0;
    UINT64 size = 0;
    int writable = 0;
    if (vfs_lookup_path(0, QCA6174_FW_FIRMWARE_PATH, &data, &size, &writable) < 0) {
        return -ENOENT;
    }
    if (!firmware_image_ok(data, size)) return -ENOEXEC;
    if (qca_parse_firmware(data, size) != 0) return -ENOEXEC;
    g_FirmwareData = data;
    g_FirmwareSize = size;
    g_FirmwareChecksum = checksum32(data, size);

    /* Board data: select the entry that matches this PCI device. */
    data = 0;
    size = 0;
    if (vfs_lookup_path(0, QCA6174_FW_BOARD_PATH, &data, &size, &writable) < 0) {
        return -ENOENT;
    }
    char name[QCA6174_BOARD_NAME_MAX];
    qca_build_board_name(name, g_Vendor, g_Device, g_SubVendor, g_SubDevice);
    const UINT8 *board = 0;
    UINT32 blen = 0;
    if (qca_select_board(data, size, name, &board, &blen) != 0) return -ENOEXEC;
    g_BoardData = data;
    g_BoardSize = size;
    g_BoardImage = board;
    g_BoardImageLen = blen;
    return 0;
}

/* Start the target: reset, configure, download board/OTP/firmware with BMI
 * and wait until the firmware signals FW_IND_INITIALIZED. */
int qca6174_iface_up(void) {
    if (!g_Found) return -ENODEV;
    if (!g_FirmwareData) return -EAGAIN;
    if (!g_BoardImage) return -EAGAIN;
    g_InterfaceUp = 0;
    g_Awake = 0;

    /* Locally administered MAC address from the firmware checksum. */
    g_Mac[0] = 0x02;
    g_Mac[1] = 0x50;
    g_Mac[2] = 0x41;
    g_Mac[3] = (UINT8)(g_FirmwareChecksum >> 16);
    g_Mac[4] = (UINT8)(g_FirmwareChecksum >> 8);
    g_Mac[5] = (UINT8)(g_FirmwareChecksum);

    /* 1: cold reset, then wait for the target boot ROM. */
    g_Stage = 1;
    qca_cold_reset();
    g_Stage = 2;
    if (qca_wait_target(TARGET_WAIT_MS, 0) != 0) return -EIO;

    /* 3: warm reset, CE reset and CPU reset. */
    g_Stage = 3;
    qca_warm_reset();
    if (qca_wait_target(TARGET_WAIT_MS, 0) != 0) return -EIO;

    /* 4: CE pipes, target config, then let the target CPU run. */
    g_Stage = 4;
    qca_init_pipes();
    if (qca_init_config() != 0) return -EIO;
    qca_wake_target_cpu();

    /* 5: target info: expects the QCA6174 hw3.x target (0x050x0000). */
    g_Stage = 5;
    {
        UINT32 version = 0, type = 0;
        if (bmi_get_target_info(&version, &type) != 0) return -EIO;
        g_TargetVersion = version;
        if ((version & 0xFFFF0000U) != 0x05000000U) return -EIO;
        (void)type;
    }

    /* 6: PLL and CPU clock. */
    g_Stage = 6;
    if (qca_enable_pll() != 0) return -EIO;

    /* 7: host interest items for the firmware. */
    g_Stage = 7;
    if (qca_configure_target() != 0) return -EIO;

    /* 8: board data to the target buffer. */
    g_Stage = 8;
    if (qca_download_board() != 0) return -EIO;

    /* 9: OTP image (calibration / board id) at patch load address. */
    g_Stage = 9;
    {
        UINT32 otp_result = 0;
        if (qca_run_otp(&otp_result) != 0) return -EIO;
    }

    /* 10: UART off, then main firmware downloaded to the patch address. */
    g_Stage = 10;
    if (bmi_write32(HI_ADDR(HI_SERIAL_ENABLE), 0) != 0) return -EIO;
    if (bmi_fast_download(BMI_PATCH_LOAD_ADDR, g_FwImage, g_FwImageLen) != 0) return -EIO;

    /* 11: BMI done: the target boot ROM runs the firmware. */
    g_Stage = 11;
    if (bmi_done() != 0) return -EIO;

    /* 12: wait for FW_IND_INITIALIZED from the running firmware. */
    g_Stage = 12;
    g_Awake = 0;
    if (qca_wait_target(TARGET_WAIT_MS, 0) != 0) return -EIO;

    g_Stage = 0xFF;
    g_InterfaceUp = 1;
    return 0;
}
