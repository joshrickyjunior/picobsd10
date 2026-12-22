/* QCA6174 802.11ac PCIe driver for PatchworkOS. */

#ifndef PATCHWORK_QCA6174_H
#define PATCHWORK_QCA6174_H

#include "../include/bootinfo.h"

/* Firmware files in the ramdisk, seen through the VFS after vfs_init(). */
#define QCA6174_FW_FIRMWARE_PATH "/lib/firmware/ath10k/QCA6174/hw3.0/firmware-6.bin"
#define QCA6174_FW_BOARD_PATH    "/lib/firmware/ath10k/QCA6174/hw3.0/board-2.bin"

/* Driver status, filled by qca6174_info(). */
typedef struct {
    UINT32 DevicePresent;    /* 1 when the PCI function was found. */
    UINT32 VendorDevice;     /* Vendor and device ID (168c:003e). */
    UINT32 Subsystem;        /* Subsystem vendor and device ID. */
    UINT64 Bar0;             /* BAR0 base address (kernel direct map). */
    UINT32 Irq;              /* PCI interrupt line. */
    UINT32 ChipId;           /* CHIP_ID register from BAR0 (offset 0xf0). */
    UINT32 Command;          /* PCI command register after enable. */
    UINT32 FirmwareLoaded;   /* 1 when the firmware image is accepted. */
    UINT32 FirmwareSize;     /* Size of the firmware image in bytes. */
    UINT32 FirmwareChecksum; /* FNV-1a checksum of the firmware image. */
    UINT32 BoardLoaded;      /* 1 when board data is accepted. */
    UINT32 BoardSize;        /* Size of the board data in bytes. */
    UINT32 TargetVersion;    /* BMI target version (0x05030000 = hw3.2). */
    UINT32 BringUpStage;     /* Last bring-up step reached (0xFF = booted). */
    UINT32 Indicator;        /* Last FW_INDICATOR value read. */
    UINT32 DiagMid;          /* FW_INDICATOR sample about 1 s into the wait. */
    UINT32 DiagReset;        /* SOC_GLOBAL_RESET value before cold reset. */
    UINT32 DiagRtc;          /* RTC_STATE value at wake. */
    UINT32 DiagInitInd;      /* FW_INDICATOR before reset. */
    UINT32 DiagRtcIn;        /* RTC_STATE while reset is asserted. */
    UINT32 DiagRtcOut;       /* RTC_STATE after reset release. */
    UINT32 TimeBase;         /* Calibrated TSC cycles per millisecond. */
    UINT32 InterfaceUp;      /* 1 when firmware boot was started. */
    UINT8  Mac[6];           /* MAC address of the wlan0 interface. */
    char   InterfaceName[8]; /* Interface name, "wlan0". */
} QCA6174_STATUS;

/* Kernel entry points. */
int qca6174_init(void);
int qca6174_load_firmware(void);
int qca6174_iface_up(void);
int qca6174_present(void);
int qca6174_firmware_loaded(void);
int qca6174_interface_up(void);
int qca6174_info(QCA6174_STATUS *out);

#endif
