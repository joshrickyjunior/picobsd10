/* ============================================================================
 * KERNEL/QCA6174.C - QUALCOMM ATHEROS QCA6174 PCIE WIRELESS DRIVER
 *
 * Bring-up driver for the QCA6174 802.11ac adapter seen on this machine
 * (PCI ID 168c:003e, Killer 1435). The PCIe config space is scanned with
 * the 0xCF8/0xCFC ports, the BAR0/6 memory windows are mapped through the
 * kernel direct map and the device is enabled with bus mastering.
 *
 * The QCA6174 firmware is not in the ramdisk, and the PCI device sits
 * behind an IOMMU here, so the driver stops at the PCIe level: it reports
 * the ID, BARs, IRQ line and the CHIP_ID register. It does not start an
 * association or bring up a network interface yet.
 * ============================================================================ */

#include "../include/bootinfo.h"
#include "../include/fbsd.h"
#include "qca6174.h"

#define PCI_ADDR_PORT 0xCF8
#define PCI_DATA_PORT 0xCFC

#define QCA_VENDOR      0x168C
#define QCA6174_DEVICE  0x003E
#define QCA_REG_WINDOW  0x00004000ULL /* BAR0 window size */
#define QCA_CHIP_ID     0x0000
#define QCA_SOC_REG_BAR 6

static int g_Found;
static UINT8 g_Bus, g_Slot, g_Func;
static UINT16 g_Vendor, g_Device, g_SubVendor, g_SubDevice;
static UINT32 g_Command, g_Bar0, g_Bar0Hi, g_Irq;
static UINT32 g_ChipId;

static inline void qca_outl(UINT16 port, UINT32 value) {
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline UINT32 qca_inl(UINT16 port) {
    UINT32 value;
    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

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

static UINT32 qca_read_mmio(UINT32 offset) {
    volatile UINT32 *reg = (volatile UINT32 *)(UINT64)(g_Bar0 + offset);
    return *reg;
}

int qca6174_present(void) {
    return g_Found;
}

int qca6174_info(UINT64 *out) {
    if (!out || !g_Found) return -ENODEV;
    out[0] = ((UINT64)g_Vendor << 16) | g_Device;
    out[1] = ((UINT64)g_SubVendor << 16) | g_SubDevice;
    out[2] = ((UINT64)g_Bar0Hi << 32) | g_Bar0;
    out[3] = g_Irq;
    out[4] = g_ChipId;
    out[5] = g_Command;
    return 0;
}

int qca6174_init(void) {
    UINT8 bus, slot, func;
    g_Found = 0;

    for (bus = 0; bus < 256; bus++) {
        for (slot = 0; slot < 32; slot++) {
            for (func = 0; func < 8; func++) {
                UINT32 id = pci_read32(bus, slot, func, 0x00);
                if (id == 0xFFFFFFFFU) continue;
                if ((id & 0xFFFFU) != QCA_VENDOR) continue;
                if (((id >> 16) & 0xFFFFU) != QCA6174_DEVICE) continue;

                g_Bus = bus;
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

    /* Enable memory space and bus mastering. */
    g_Command |= 0x00000006U;
    pci_write32(g_Bus, g_Slot, g_Func, 0x04, g_Command);

    g_Bar0 = pci_read32(g_Bus, g_Slot, g_Func, 0x10) & ~0xFU;
    g_Bar0Hi = pci_read32(g_Bus, g_Slot, g_Func, 0x14);

    /* The kernel direct maps the low 4GB, so the BAR is readable as is. */
    if (g_Bar0 != 0 && (UINT64)g_Bar0 < 0x100000000ULL) {
        g_ChipId = qca_read_mmio(QCA_CHIP_ID);
    }
    return 0;
}
