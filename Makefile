BOOT_CC = x86_64-w64-mingw32-gcc
KERNEL_CC = gcc
HOST_CC = gcc
LD = ld

# Bootloader: UEFI application built with mingw64. It embeds build/ramdisk.tar
# with .incbin, so it must be compiled with -fPIE.
BOOT_CFLAGS = -ffreestanding -fno-stack-protector -fno-builtin -mno-red-zone \
              -mno-sse -mno-mmx -mno-avx -fshort-wchar -fPIE -Wall -Wextra -O2
BOOT_LDFLAGS = -nostdlib -shared -Wl,--subsystem,10 -e efi_main -Wl,--image-base=0x10000000

# Kernel: freestanding x86_64, no libc
KERNEL_CFLAGS = -ffreestanding -fno-stack-protector -fno-builtin -mno-red-zone \
                -mno-sse -mno-mmx -mno-avx -fno-pic -fno-pie -Wall -Wextra -O2
KERNEL_LDFLAGS = -nostdlib -no-pie -T kernel/kernel.ld --build-id=none

# Userspace: freestanding position-independent ELF, loaded at any 2MB window.
USER_CFLAGS = -ffreestanding -fno-stack-protector -fno-builtin -mno-red-zone \
              -mno-sse -mno-mmx -mno-avx -fPIE -Wall -Wextra -O2
USER_LDFLAGS = -pie --no-dynamic-linker -nostdlib -T userspace/user.ld --build-id=none

TARGET = BOOTX64.EFI
BUILD_DIR = build
BOOT_EFI = $(BUILD_DIR)/$(TARGET)
KERNEL_ELF = $(BUILD_DIR)/KERNEL.ELF
RAMDISK_TAR = $(BUILD_DIR)/ramdisk.tar
MKRAMDISK = $(BUILD_DIR)/mkramdisk
OVMF_CODE ?= /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS ?= /usr/share/OVMF/OVMF_VARS_4M.fd

USER_ELFS = $(BUILD_DIR)/X.ELF $(BUILD_DIR)/wm.ELF $(BUILD_DIR)/xterm.ELF \
            $(BUILD_DIR)/sh.ELF $(BUILD_DIR)/gears.ELF \
            $(BUILD_DIR)/ps.ELF $(BUILD_DIR)/top.ELF

USER_HDRS = include/bootinfo.h include/fbsd.h include/xproto.h \
            userspace/lib.h userspace/libc.h userspace/libX11.h userspace/user.ld
KERNEL_OBJS = $(BUILD_DIR)/kernel_start.o $(BUILD_DIR)/kernel.o $(BUILD_DIR)/vfs.o
ELFBRAND = $(BUILD_DIR)/elfbrand

all: $(BOOT_EFI)

$(BUILD_DIR):
	@mkdir -p $@

# --- Userspace ---------------------------------------------------------------
$(BUILD_DIR)/user_start.o: userspace/start.S
	@mkdir -p $(BUILD_DIR)
	$(KERNEL_CC) -c -nostdlib $< -o $@

$(BUILD_DIR)/%.o: userspace/%.c $(USER_HDRS) | $(BUILD_DIR)
	$(KERNEL_CC) $(USER_CFLAGS) -c $< -o $@

# /bin/X is built from userspace/x.c into build/X.o.
$(BUILD_DIR)/X.o: userspace/x.c userspace/font.h $(USER_HDRS) | $(BUILD_DIR)
	$(KERNEL_CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.ELF: $(BUILD_DIR)/user_start.o $(BUILD_DIR)/%.o $(BUILD_DIR)/libc.o userspace/user.ld $(ELFBRAND)
	$(LD) $(USER_LDFLAGS) $(BUILD_DIR)/user_start.o $(BUILD_DIR)/$*.o $(BUILD_DIR)/libc.o -o $@
	$(ELFBRAND) $@
	@echo "✅ Userspace (FreeBSD 15 ELF): $@"

# GUI clients also link the tiny libX11.
$(BUILD_DIR)/wm.ELF: $(BUILD_DIR)/user_start.o $(BUILD_DIR)/wm.o $(BUILD_DIR)/libX11.o $(BUILD_DIR)/libc.o userspace/user.ld $(ELFBRAND)
	$(LD) $(USER_LDFLAGS) $(BUILD_DIR)/user_start.o $(BUILD_DIR)/wm.o $(BUILD_DIR)/libX11.o $(BUILD_DIR)/libc.o -o $@
	$(ELFBRAND) $@
	@echo "✅ Userspace (FreeBSD 15 ELF): $@"

$(BUILD_DIR)/xterm.ELF: $(BUILD_DIR)/user_start.o $(BUILD_DIR)/xterm.o $(BUILD_DIR)/libX11.o $(BUILD_DIR)/libc.o userspace/user.ld $(ELFBRAND)
	$(LD) $(USER_LDFLAGS) $(BUILD_DIR)/user_start.o $(BUILD_DIR)/xterm.o $(BUILD_DIR)/libX11.o $(BUILD_DIR)/libc.o -o $@
	$(ELFBRAND) $@
	@echo "✅ Userspace (FreeBSD 15 ELF): $@"

$(BUILD_DIR)/gears.ELF: $(BUILD_DIR)/user_start.o $(BUILD_DIR)/gears.o $(BUILD_DIR)/libX11.o $(BUILD_DIR)/libc.o userspace/user.ld $(ELFBRAND)
	$(LD) $(USER_LDFLAGS) $(BUILD_DIR)/user_start.o $(BUILD_DIR)/gears.o $(BUILD_DIR)/libX11.o $(BUILD_DIR)/libc.o -o $@
	$(ELFBRAND) $@
	@echo "✅ Userspace (FreeBSD 15 ELF): $@"

# --- Kernel ------------------------------------------------------------------
$(BUILD_DIR)/kernel_start.o: kernel/start.S
	@mkdir -p $(BUILD_DIR)
	$(KERNEL_CC) -c -nostdlib $< -o $@

$(BUILD_DIR)/kernel.o: kernel/kernel.c include/bootinfo.h include/fbsd.h kernel/vfs.h
	@mkdir -p $(BUILD_DIR)
	$(KERNEL_CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/vfs.o: kernel/vfs.c kernel/vfs.h include/bootinfo.h include/fbsd.h
	@mkdir -p $(BUILD_DIR)
	$(KERNEL_CC) $(KERNEL_CFLAGS) -c $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJS) kernel/kernel.ld
	$(LD) $(KERNEL_LDFLAGS) -o $@ $(KERNEL_OBJS)
	@echo "✅ Kernel: $(KERNEL_ELF)"

# --- Host tools --------------------------------------------------------------
$(MKRAMDISK): tools/mkramdisk.c
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -O2 -Wall -Wextra $< -o $@

$(ELFBRAND): tools/elfbrand.c
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -O2 -Wall -Wextra $< -o $@

# --- Ramdisk -----------------------------------------------------------------
$(RAMDISK_TAR): $(KERNEL_ELF) $(USER_ELFS) $(MKRAMDISK)
	$(MKRAMDISK) $@ KERNEL.ELF=$(KERNEL_ELF) \
		bin/X=$(BUILD_DIR)/X.ELF bin/wm=$(BUILD_DIR)/wm.ELF \
		bin/xterm=$(BUILD_DIR)/xterm.ELF bin/sh=$(BUILD_DIR)/sh.ELF \
		bin/gears=$(BUILD_DIR)/gears.ELF bin/ps=$(BUILD_DIR)/ps.ELF \
		bin/top=$(BUILD_DIR)/top.ELF
	@echo "✅ Ramdisk: $@"

# --- Bootloader (mingw64) ----------------------------------------------------
# ramdisk.tar is included with .incbin in bootloader/bootx64.c.
$(BUILD_DIR)/bootx64.o: bootloader/bootx64.c include/bootinfo.h $(RAMDISK_TAR)
	@mkdir -p $(BUILD_DIR)
	$(BOOT_CC) $(BOOT_CFLAGS) -c $< -o $@

$(BOOT_EFI): $(BUILD_DIR)/bootx64.o
	$(BOOT_CC) $(BOOT_CFLAGS) $(BOOT_LDFLAGS) $< -o $@
	@echo "✅ Bootloader: $(BOOT_EFI)"

# --- Run in QEMU -------------------------------------------------------------
# QEMU's vvfat driver shows build/efi as the EFI system disk.
run: $(BOOT_EFI)
	mkdir -p $(BUILD_DIR)/efi/EFI/BOOT
	cp $(BOOT_EFI) $(BUILD_DIR)/efi/EFI/BOOT/BOOTX64.EFI
	cp $(OVMF_VARS) $(BUILD_DIR)/OVMF_VARS.fd
	qemu-system-x86_64 \
		-m 512M \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(BUILD_DIR)/OVMF_VARS.fd \
		-drive file=fat:rw:$(BUILD_DIR)/efi,format=raw,if=ide \
		-net none

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all run clean
