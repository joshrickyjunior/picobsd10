/* ============================================================================
 * KERNEL/QCA6174.C - QUALCOMM ATHEROS QCA6174 PCIE WIRELESS DRIVER
 *
 * Bring-up driver for the QCA6174 802.11ac adapter seen on this machine
 * (PCI ID 168c:003e, Killer 1435). The PCIe config space is scanned with
 * the 0xCF8/0xCFC ports, the BAR0/6 memory windows are mapped through the
 * kernel direct map and the device is enabled with bus mastering.
 *
 * Firmware loading: after vfs_init() the driver looks for these files in the
 * VFS. The files come from the ramdisk when they are in firmware/qca6174:
 *   /firmware/qca6174/firmware-6.bin   main QCA6174 firmware image
 *   /firmware/qca6174/board.bin        board data (calibration)
 * VFS ramdisk files stay in memory for the whole session, so the driver
 * records the pointer, size and checksum of each image and does not copy it.
 *
 * Interface bring-up: when a valid firmware image is loaded, the driver
 * starts the wireless interface "wlan0": it sets a locally administered MAC
 * address and marks the interface state as started (UP). The next steps
 * (BMI download over the copy engine, CE pipes and WMI) are not implemented
 * yet, so the interface does not pass packets to a network stack yet.
 * ============================================================================ */

#include "../include/bootinfo.h"
#include "../include/fbsd.h"
#include "qca6174.h"
#include "vfs.h"

#define PCI_ADDR_PORT 0xCF8
#define PCI_DATA_PORT 0xCFC

#define QCA_VENDOR      0x168C
#define QCA6174_DEVICE  0x003E
#define QCA_REG_WINDOW  0x00004000ULL /* BAR0 window size */
#define QCA_CHIP_ID     0x0000
#define QCA_SOC_REG_BAR 6

#define QCA_FW_MIN_SIZE    1024ULL
#define QCA_FW_MAX_SIZE    (2ULL * 1024 * 1024)
#define QCA_BOARD_MAX_SIZE 65536ULL

static int g_Found;
static UINT8 g_Bus, g_Slot, g_Func;
static UINT16 g_Vendor, g_Device, g_SubVendor, g_SubDevice;
static UINT32 g_Command, g_Bar0, g_Bar0Hi, g_Irq;
static UINT32 g_ChipId;

static const UINT8 *g_FirmwareData;
static UINT64 g_FirmwareSize;
static UINT32 g_FirmwareChecksum;
static const UINT8 *g_BoardData;
static UINT64 g_BoardSize;
static int g_InterfaceUp;
static UINT8 g_Mac[6];
static const char g_IfaceName[] = "wlan0";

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
    if (!data || size < QCA_FW_MIN_SIZE || size > QCA_FW_MAX_SIZE) return 0;
    UINT64 check = size < 64 ? size : 64;
    UINT8 first = data[0];
    for (UINT64 i = 0; i < check; i++) {
        if (data[i] != first) return 1;
    }
    return 0;
}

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
    out->Bar0 = (UINT64)g_Bar0;
    out->Irq = g_Irq;
    out->ChipId = g_ChipId;
    out->Command = g_Command;
    out->FirmwareLoaded = (UINT32)(g_FirmwareData ? 1 : 0);
    out->FirmwareSize = (UINT32)g_FirmwareSize;
    out->FirmwareChecksum = g_FirmwareChecksum;
    out->BoardLoaded = (UINT32)(g_BoardData ? 1 : 0);
    out->BoardSize = (UINT32)g_BoardSize;
    out->InterfaceUp = (UINT32)(g_InterfaceUp ? 1 : 0);
    for (UINTN i = 0; i < 6; i++) out->Mac[i] = g_Mac[i];
    for (UINTN i = 0; i < sizeof(g_IfaceName) && i < sizeof(out->InterfaceName); i++) {
        out->InterfaceName[i] = g_IfaceName[i];
    }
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

/* Read the QCA6174 firmware and board data from the VFS (ramdisk). */
int qca6174_load_firmware(void) {
    g_FirmwareData = 0;
    g_FirmwareSize = 0;
    g_FirmwareChecksum = 0;
    g_BoardData = 0;
    g_BoardSize = 0;
    g_InterfaceUp = 0;
    if (!g_Found) return -ENODEV;

    const UINT8 *data = 0;
    UINT64 size = 0;
    int writable = 0;
    if (vfs_lookup_path(0, QCA6174_FW_FIRMWARE_PATH, &data, &size, &writable) < 0) {
        return -ENOENT;
    }
    if (!firmware_image_ok(data, size)) return -ENOEXEC;
    g_FirmwareData = data;
    g_FirmwareSize = size;
    g_FirmwareChecksum = checksum32(data, size);

    /* Board data is optional for the first bring-up stage. */
    data = 0;
    size = 0;
    if (vfs_lookup_path(0, QCA6174_FW_BOARD_PATH, &data, &size, &writable) >= 0 &&
        data && size > 0 && size <= QCA_BOARD_MAX_SIZE) {
        g_BoardData = data;
        g_BoardSize = size;
    }
    return 0;
}

/* Start the wlan0 interface. Stage 1: firmware must be loaded, then the
 * interface gets its MAC address and goes to the UP state. */
int qca6174_iface_up(void) {
    if (!g_Found) return -ENODEV;
    if (!g_FirmwareData) return -EAGAIN;
    /* Locally administered MAC address: 02:50:41:xx:xx:xx from the firmware
     * checksum, so two different firmware images get different addresses. */
    g_Mac[0] = 0x02;
    g_Mac[1] = 0x50;
    g_Mac[2] = 0x41;
    g_Mac[3] = (UINT8)(g_FirmwareChecksum >> 16);
    g_Mac[4] = (UINT8)(g_FirmwareChecksum >> 8);
    g_Mac[5] = (UINT8)(g_FirmwareChecksum);
    g_InterfaceUp = 1;
    return 0;
}
