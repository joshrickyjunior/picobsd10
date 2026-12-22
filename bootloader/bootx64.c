/* ============================================================================
 * BOOTLOADER/BOOTX64.C - PATCHWORKOS UEFI BOOTLOADER (built with mingw64)
 *
 * The kernel ELF and the userspace ELF are packed into ramdisk.tar.
 * This bootloader has a copy of that archive inside it with .incbin
 * (symbols _binary_build_ramdisk_tar_start, _binary_build_ramdisk_tar_end).
 * It copies the archive to RAM, checks the table at its front, and starts
 * the kernel ELF from the archive.
 * ============================================================================ */

#include "../include/bootinfo.h"

#define NULL ((void *)0)

#ifndef EFIAPI
#define EFIAPI __attribute__((ms_abi))
#endif

typedef void*  EFI_HANDLE;
typedef void*  EFI_EVENT;
typedef UINT64 EFI_VIRTUAL_ADDRESS;

#define EFI_SUCCESS 0x0000000000000000ULL
#define EFI_ERROR(status) (((INT64)(status)) < 0)

typedef struct {
    UINT32 Data1;
    UINT16 Data2;
    UINT16 Data3;
    UINT8  Data4[8];
} EFI_GUID;

typedef struct {
    UINT64 Signature;
    UINT32 Revision;
    UINT32 HeaderSize;
    UINT32 CRC32;
    UINT32 Reserved;
} EFI_TABLE_HEADER;

typedef enum {
    PixelRedGreenBlueReserved8BitPerColor,
    PixelBlueGreenRedReserved8BitPerColor,
    PixelBitMask,
    PixelBltOnly,
    PixelFormatMax
} EFI_GRAPHICS_PIXEL_FORMAT;

typedef struct {
    UINT32 RedMask;
    UINT32 GreenMask;
    UINT32 BlueMask;
    UINT32 ReservedMask;
} EFI_PIXEL_BITMASK;

typedef struct {
    UINT32 Version;
    UINT32 HorizontalResolution;
    UINT32 VerticalResolution;
    EFI_GRAPHICS_PIXEL_FORMAT PixelFormat;
    EFI_PIXEL_BITMASK PixelInformation;
    UINT32 PixelsPerScanLine;
} EFI_GRAPHICS_OUTPUT_MODE_INFORMATION;

typedef struct {
    UINT32 MaxMode;
    UINT32 Mode;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;
    UINTN SizeOfInfo;
    EFI_PHYSICAL_ADDRESS FrameBufferBase;
    UINTN FrameBufferSize;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE;

typedef struct EFI_GRAPHICS_OUTPUT_PROTOCOL EFI_GRAPHICS_OUTPUT_PROTOCOL;

struct EFI_GRAPHICS_OUTPUT_PROTOCOL {
    EFI_STATUS (EFIAPI *QueryMode)(EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
                                   UINT32 ModeNumber, UINTN *SizeOfInfo,
                                   EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info);
    EFI_STATUS (EFIAPI *SetMode)(EFI_GRAPHICS_OUTPUT_PROTOCOL *This, UINT32 ModeNumber);
    void *Blt;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *Mode;
};

typedef enum {
    AllocateAnyPages,
    AllocateMaxAddress,
    AllocateAddress,
    MaxAllocateType
} EFI_ALLOCATE_TYPE;

typedef enum {
    EfiReservedMemoryType,
    EfiLoaderCode,
    EfiLoaderData,
    EfiBootServicesCode,
    EfiBootServicesData,
    EfiRuntimeServicesCode,
    EfiRuntimeServicesData,
    EfiConventionalMemory,
    EfiUnusableMemory,
    EfiACPIReclaimMemory,
    EfiACPIMemoryNVS,
    EfiMemoryMappedIO,
    EfiMemoryMappedIOPortSpace,
    EfiPalCode,
    EfiPersistentMemory,
    EfiMaxMemoryType
} EFI_MEMORY_TYPE;

typedef struct {
    UINT32 Type;
    EFI_PHYSICAL_ADDRESS PhysicalStart;
    EFI_VIRTUAL_ADDRESS VirtualStart;
    UINT64 NumberOfPages;
    UINT64 Attribute;
} EFI_MEMORY_DESCRIPTOR;

typedef struct EFI_BOOT_SERVICES EFI_BOOT_SERVICES;

struct EFI_BOOT_SERVICES {
    EFI_TABLE_HEADER Hdr;
    void *RaiseTPL;
    void *RestoreTPL;
    EFI_STATUS (EFIAPI *AllocatePages)(EFI_ALLOCATE_TYPE Type, EFI_MEMORY_TYPE MemoryType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Memory);
    EFI_STATUS (EFIAPI *FreePages)(EFI_PHYSICAL_ADDRESS Memory, UINTN Pages);
    EFI_STATUS (EFIAPI *GetMemoryMap)(UINTN *MemoryMapSize, EFI_MEMORY_DESCRIPTOR *MemoryMap, UINTN *MapKey, UINTN *DescriptorSize, UINT32 *DescriptorVersion);
    EFI_STATUS (EFIAPI *AllocatePool)(EFI_MEMORY_TYPE PoolType, UINTN Size, void **Buffer);
    EFI_STATUS (EFIAPI *FreePool)(void *Buffer);
    void *CreateEvent;
    void *SetTimer;
    void *WaitForEvent;
    void *SignalEvent;
    void *CloseEvent;
    void *CheckEvent;
    void *InstallProtocolInterface;
    void *ReinstallProtocolInterface;
    void *UninstallProtocolInterface;
    EFI_STATUS (EFIAPI *HandleProtocol)(EFI_HANDLE Handle, EFI_GUID *Protocol, void **Interface);
    void *Reserved;
    void *RegisterProtocolNotify;
    void *LocateHandle;
    void *LocateDevicePath;
    void *InstallConfigurationTable;
    void *LoadImage;
    void *StartImage;
    void *Exit;
    void *UnloadImage;
    EFI_STATUS (EFIAPI *ExitBootServices)(EFI_HANDLE ImageHandle, UINTN MapKey);
    void *GetNextMonotonicCount;
    EFI_STATUS (EFIAPI *Stall)(UINTN Microseconds);
    void *SetWatchdogTimer;
    void *ConnectController;
    void *DisconnectController;
    void *OpenProtocol;
    void *CloseProtocol;
    void *OpenProtocolInformation;
    void *ProtocolsPerHandle;
    void *LocateHandleBuffer;
    EFI_STATUS (EFIAPI *LocateProtocol)(EFI_GUID *Protocol, void *Registration, void **Interface);
};

typedef struct {
    void *Reset;
    EFI_STATUS (EFIAPI *OutputString)(void *This, UINT16 *String);
    void *TestString;
    void *QueryMode;
    void *SetMode;
    void *SetAttribute;
    void *ClearScreen;
    void *SetCursorPosition;
    void *EnableCursor;
    void *Mode;
} SIMPLE_TEXT_OUTPUT_INTERFACE;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    UINT16 *FirmwareVendor;
    UINT32 FirmwareRevision;
    EFI_HANDLE ConsoleInHandle;
    void *ConIn;
    EFI_HANDLE ConsoleOutHandle;
    SIMPLE_TEXT_OUTPUT_INTERFACE *ConOut;
    EFI_HANDLE StandardErrorHandle;
    SIMPLE_TEXT_OUTPUT_INTERFACE *StdErr;
    void *RuntimeServices;
    EFI_BOOT_SERVICES *BootServices;
    UINTN NumberOfTableEntries;
    void *ConfigurationTable;
} EFI_SYSTEM_TABLE;

typedef struct {
    UINT32 Revision;
    EFI_HANDLE ParentHandle;
    EFI_SYSTEM_TABLE *SystemTable;
    EFI_HANDLE DeviceHandle;
    void *FilePath;
    void *Reserved;
    UINT32 LoadOptionsSize;
    void *LoadOptions;
    void *ImageBase;
    UINTN ImageSize;
    EFI_MEMORY_TYPE ImageCodeType;
    EFI_MEMORY_TYPE ImageDataType;
    EFI_STATUS (EFIAPI *Unload)(EFI_HANDLE ImageHandle);
} EFI_LOADED_IMAGE_PROTOCOL;

static const EFI_GUID gEfiGraphicsOutputProtocolGuid =
    { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
static const EFI_GUID gEfiLoadedImageProtocolGuid =
    { 0x5B1B31A1, 0x9562, 0x11D2, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };

/* The ramdisk archive, packed into this EFI file by the linker. */
__asm__(
    ".section .rdata, \"dr\"\n"
    ".balign 16\n"
    ".globl _binary_build_ramdisk_tar_start\n"
    "_binary_build_ramdisk_tar_start:\n"
    ".incbin \"build/ramdisk.tar\"\n"
    ".globl _binary_build_ramdisk_tar_end\n"
    "_binary_build_ramdisk_tar_end:\n"
    ".text\n");

extern const UINT8 _binary_build_ramdisk_tar_start[];
extern const UINT8 _binary_build_ramdisk_tar_end[];

static BOOT_INFO g_BootInfo;
static UINT8 g_BootStack[16384] __attribute__((aligned(16)));

static void halt(EFI_SYSTEM_TABLE *SystemTable, const char *message) {
    UINT16 wide[128];
    UINTN i = 0;
    while (message[i] && i < 126) {
        wide[i] = (UINT16)(UINT8)message[i];
        i++;
    }
    wide[i++] = '\r';
    wide[i++] = '\n';
    wide[i] = 0;
    SystemTable->ConOut->OutputString(SystemTable->ConOut, wide);
    for (;;) SystemTable->BootServices->Stall(1000000);
}

/* Start an ELF image that is already in memory. */
static EFI_STATUS start_elf(UINT64 base, UINT64 size) {
    if (size < sizeof(ELF64_EHDR)) return (EFI_STATUS)-1;
    const ELF64_EHDR *header = (const ELF64_EHDR *)base;
    if (header->e_ident[0] != 0x7F || header->e_ident[1] != 'E' ||
        header->e_ident[2] != 'L' || header->e_ident[3] != 'F' ||
        header->e_type != 2 || header->e_machine != 62 || header->e_phoff == 0) {
        return (EFI_STATUS)-1;
    }

    const ELF64_PHDR *phdrs = (const ELF64_PHDR *)(base + header->e_phoff);
    if (header->e_phoff > size || header->e_phentsize != sizeof(ELF64_PHDR) ||
        (UINT64)header->e_phnum > (size - header->e_phoff) / sizeof(ELF64_PHDR)) {
        return (EFI_STATUS)-1;
    }
    for (UINT16 index = 0; index < header->e_phnum; index++) {
        if (phdrs[index].p_type != 1) continue; /* PT_LOAD only */
        UINT64 filesz = phdrs[index].p_filesz;
        UINT64 memsz = phdrs[index].p_memsz;
        UINT64 offset = phdrs[index].p_offset;
        if (offset > size || filesz > size - offset || memsz < filesz ||
            phdrs[index].p_paddr < 0x100000ULL ||
            phdrs[index].p_paddr + memsz < phdrs[index].p_paddr) {
            return (EFI_STATUS)-1;
        }
        /* Copy with rep movsb: no SSE registers, and it works when source
           and destination overlap (the kernel sections overlay this EFI image). */
        UINT8 *dest = (UINT8 *)phdrs[index].p_paddr;
        const UINT8 *src = (const UINT8 *)(base + offset);
        if (filesz > 0) {
            UINT64 count = filesz;
            __asm__ __volatile__("rep movsb"
                                 : "+D"(dest), "+S"(src), "+c"(count)
                                 :
                                 : "memory");
        }
        if (memsz > filesz) {
            UINT8 *zero_dest = (UINT8 *)phdrs[index].p_paddr + filesz;
            UINT64 count = memsz - filesz;
            UINT8 zero = 0;
            __asm__ __volatile__("rep stosb"
                                 : "+D"(zero_dest), "+c"(count)
                                 : "a"(zero)
                                 : "memory");
        }
    }
    __asm__ __volatile__("cli" ::: "memory");
    UINT64 entry = header->e_entry;
    UINT64 info = (UINT64)&g_BootInfo;
    UINT64 stack_top = (UINT64)(g_BootStack + sizeof(g_BootStack));
    __asm__ __volatile__(
        "movq %0, %%rax\n\t"
        "movq %1, %%rdi\n\t"
        "movq %2, %%rsp\n\t"
        "xorq %%rbp, %%rbp\n\t"
        "jmp *%%rax\n\t"
        :
        : "r"(entry), "r"(info), "r"(stack_top)
        : "rax", "rdi", "memory");
    return EFI_SUCCESS;
}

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

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    EFI_BOOT_SERVICES *bs = SystemTable->BootServices;
    EFI_STATUS status;
    EFI_LOADED_IMAGE_PROTOCOL *loaded_image = NULL;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;

    status = bs->HandleProtocol(ImageHandle, (EFI_GUID *)&gEfiLoadedImageProtocolGuid,
                                (void **)&loaded_image);
    if (EFI_ERROR(status) || !loaded_image) {
        halt(SystemTable, "PatchworkOS: loaded image unavailable");
    }

    UINT64 ramdisk_size = (UINT64)(_binary_build_ramdisk_tar_end - _binary_build_ramdisk_tar_start);
    if (ramdisk_size < 8) {
        halt(SystemTable, "PatchworkOS: ramdisk.tar is empty");
    }

    status = bs->LocateProtocol((EFI_GUID *)&gEfiGraphicsOutputProtocolGuid, NULL,
                                (void **)&gop);
    if (EFI_ERROR(status) || !gop) {
        halt(SystemTable, "PatchworkOS: GOP unavailable");
    }

    UINT32 width = gop->Mode->Info->HorizontalResolution;
    UINT32 height = gop->Mode->Info->VerticalResolution;
    UINT32 pitch = gop->Mode->Info->PixelsPerScanLine;
    if (width == 0 || height == 0 || pitch < width) {
        halt(SystemTable, "PatchworkOS: invalid graphics mode");
    }

    UINT64 framebuffer_pixels = (UINT64)pitch * height;
    if (framebuffer_pixels > (~0ULL / sizeof(UINT32))) {
        halt(SystemTable, "PatchworkOS: graphics mode too large");
    }
    UINT64 backbuffer_bytes = framebuffer_pixels * sizeof(UINT32);
    if (backbuffer_bytes > gop->Mode->FrameBufferSize || backbuffer_bytes > ~0ULL - 4095) {
        halt(SystemTable, "PatchworkOS: invalid framebuffer size");
    }

    /* Copy ramdisk.tar from this EFI file to RAM and make it easy to find.
       The low memory area below 0x200000 is never touched by UEFI loader
       images and is identity mapped by the kernel. */
    UINTN ramdisk_pages = (UINTN)((ramdisk_size + 4095) / 4096);
    EFI_PHYSICAL_ADDRESS ramdisk_address = 0;
    status = bs->AllocatePages(AllocateAnyPages, EfiLoaderData, ramdisk_pages, &ramdisk_address);
    if (EFI_ERROR(status) || !ramdisk_address) {
        halt(SystemTable, "PatchworkOS: ramdisk allocation failed");
    }
    UINT8 *ramdisk = (UINT8 *)ramdisk_address;
    for (UINT64 i = 0; i < ramdisk_size; i++) {
        ramdisk[i] = _binary_build_ramdisk_tar_start[i];
    }
    /* Check that the kernel ELF is in ramdisk.tar. */
    UINT64 kernel_offset = 0, kernel_size = 0;
    if (!find_in_ramdisk(_binary_build_ramdisk_tar_start, ramdisk_size, "KERNEL.ELF", &kernel_offset, &kernel_size)) {
        halt(SystemTable, "PatchworkOS: KERNEL.ELF not in ramdisk.tar");
    }

    EFI_PHYSICAL_ADDRESS backbuffer = 0xFFFFFFFFULL;
    UINTN backbuffer_pages = (UINTN)((backbuffer_bytes + 4095) / 4096);
    status = bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, backbuffer_pages, &backbuffer);
    if (EFI_ERROR(status)) {
        halt(SystemTable, "PatchworkOS: backbuffer allocation failed");
    }

    g_BootInfo.Magic = BOOTINFO_MAGIC;
    g_BootInfo.FramebufferBase = gop->Mode->FrameBufferBase;
    g_BootInfo.FramebufferSize = gop->Mode->FrameBufferSize;
    g_BootInfo.FramebufferVirtual = gop->Mode->FrameBufferBase;
    g_BootInfo.BackbufferBase = backbuffer;
    g_BootInfo.KernelBase = (UINT64)ramdisk + kernel_offset; /* ELF header of the kernel */
    g_BootInfo.KernelSize = kernel_size;
    g_BootInfo.Width = width;
    g_BootInfo.Height = height;
    g_BootInfo.Pitch = pitch;
    g_BootInfo.RamdiskBase = (UINT64)ramdisk;
    g_BootInfo.RamdiskSize = ramdisk_size;
    g_BootInfo.Ps2Ready = 0;
    g_BootInfo.MouseAvailable = 0;
    {
        RAMDISK_INFO *ramdisk_info = (RAMDISK_INFO *)RAMDISK_INFO_ADDRESS;
        ramdisk_info->Magic = RAMDISK_INFO_MAGIC;
        ramdisk_info->Address = (UINT64)ramdisk;
        ramdisk_info->Size = ramdisk_size;
    }

    /* Exit boot services and start the kernel ELF from ramdisk.tar. */
    UINTN map_size = 0, map_key = 0, descriptor_size = 0;
    UINT32 descriptor_version = 0;
    EFI_MEMORY_DESCRIPTOR *memory_map = NULL;

    status = bs->GetMemoryMap(&map_size, NULL, &map_key, &descriptor_size, &descriptor_version);
    map_size += descriptor_size * 8 + 4096;
    status = bs->AllocatePool(EfiLoaderData, map_size, (void **)&memory_map);
    if (EFI_ERROR(status)) {
        halt(SystemTable, "PatchworkOS: memory map allocation failed");
    }
    for (;;) {
        status = bs->GetMemoryMap(&map_size, memory_map, &map_key, &descriptor_size,
                                  &descriptor_version);
        if (EFI_ERROR(status)) {
            halt(SystemTable, "PatchworkOS: memory map failed");
        }
        status = bs->ExitBootServices(ImageHandle, map_key);
        if (!EFI_ERROR(status)) break;
    }

    start_elf((UINT64)_binary_build_ramdisk_tar_start + kernel_offset, kernel_size);
    for (;;) __asm__ __volatile__("cli; hlt");
    return EFI_SUCCESS;
}
