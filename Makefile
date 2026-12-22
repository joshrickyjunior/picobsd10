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

# QCA6174 firmware for the ramdisk (host package ships it zstd-compressed).
FW_SRC_DIR ?= /lib/firmware/ath10k/QCA6174/hw3.0
FW_DIR = $(BUILD_DIR)/firmware
FW_FILES = $(FW_DIR)/firmware-6.bin $(FW_DIR)/board-2.bin

# QCA6174 passthrough: PCI address, IOMMU group and VFIO group device.
QCA_PCI ?= 02:00.0
QCA_GROUP ?= 11
QCA_SYSFS = /sys/bus/pci/devices/0000:$(QCA_PCI)
QCA_VFIO = /dev/vfio/$(QCA_GROUP)

USER_ELFS = $(BUILD_DIR)/X.ELF $(BUILD_DIR)/wm.ELF $(BUILD_DIR)/xterm.ELF \
            $(BUILD_DIR)/sh.ELF $(BUILD_DIR)/gears.ELF \
            $(BUILD_DIR)/ps.ELF $(BUILD_DIR)/top.ELF

USER_HDRS = include/bootinfo.h include/fbsd.h include/xproto.h \
            userspace/lib.h userspace/libc.h userspace/libX11.h userspace/user.ld
KERNEL_OBJS = $(BUILD_DIR)/kernel_start.o $(BUILD_DIR)/kernel.o $(BUILD_DIR)/vfs.o \
              $(BUILD_DIR)/qca6174.o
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

$(BUILD_DIR)/kernel.o: kernel/kernel.c include/bootinfo.h include/fbsd.h kernel/vfs.h kernel/qca6174.h
	@mkdir -p $(BUILD_DIR)
	$(KERNEL_CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/vfs.o: kernel/vfs.c kernel/vfs.h include/bootinfo.h include/fbsd.h
	@mkdir -p $(BUILD_DIR)
	$(KERNEL_CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/qca6174.o: kernel/qca6174.c kernel/qca6174.h include/bootinfo.h include/fbsd.h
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

# --- QCA6174 firmware --------------------------------------------------------
# Decompress the host's zstd firmware into the ramdisk layout the kernel reads:
#   /lib/firmware/ath10k/QCA6174/hw3.0/firmware-6.bin
#   /lib/firmware/ath10k/QCA6174/hw3.0/board-2.bin
FW_SRC_DIR ?= /lib/firmware/ath10k/QCA6174/hw3.0
FW_DIR = $(BUILD_DIR)/firmware
QCA_FW = $(FW_DIR)/firmware-6.bin
QCA_BOARD = $(FW_DIR)/board-2.bin
QCA_RAMDISK_ARGS = \
	lib/firmware/ath10k/QCA6174/hw3.0/firmware-6.bin=$(QCA_FW) \
	lib/firmware/ath10k/QCA6174/hw3.0/board-2.bin=$(QCA_BOARD)

$(FW_DIR):
	@mkdir -p $@

$(QCA_FW): $(FW_SRC_DIR)/firmware-6.bin.zst | $(FW_DIR)
	zstd -d -c $< > $@

$(QCA_BOARD): $(FW_SRC_DIR)/board-2.bin.zst | $(FW_DIR)
	zstd -d -c $< > $@

# --- Ramdisk -----------------------------------------------------------------
$(RAMDISK_TAR): $(KERNEL_ELF) $(USER_ELFS) $(MKRAMDISK) $(QCA_FW) $(QCA_BOARD)
	$(MKRAMDISK) $@ KERNEL.ELF=$(KERNEL_ELF) \
		bin/X=$(BUILD_DIR)/X.ELF bin/wm=$(BUILD_DIR)/wm.ELF \
		bin/xterm=$(BUILD_DIR)/xterm.ELF bin/sh=$(BUILD_DIR)/sh.ELF \
		bin/gears=$(BUILD_DIR)/gears.ELF bin/ps=$(BUILD_DIR)/ps.ELF \
		bin/top=$(BUILD_DIR)/top.ELF $(QCA_RAMDISK_ARGS)
	@echo "✅ Ramdisk: $@"

# --- Bootloader (mingw64) ----------------------------------------------------
# ramdisk.tar is included with .incbin in bootloader/bootx64.c.
$(BUILD_DIR)/bootx64.o: bootloader/bootx64.c include/bootinfo.h $(RAMDISK_TAR)
	@mkdir -p $(BUILD_DIR)
	$(BOOT_CC) $(BOOT_CFLAGS) -c $< -o $@

$(BOOT_EFI): $(BUILD_DIR)/bootx64.o
	$(BOOT_CC) $(BOOT_CFLAGS) $(BOOT_LDFLAGS) $< -o $@
	@echo "✅ Bootloader: $(BOOT_EFI)"

# --- QCA6174 passthrough (needs root) ---------------------------------------
# Detach the QCA6174 from ath10k_pci and bind it to vfio-pci so QEMU can
# forward the real card to PatchworkOS.
vfio-bind:
	@test -d $(QCA_SYSFS) || { echo "❌ QCA6174 at 0000:$(QCA_PCI) not found"; exit 1; }
	@modprobe vfio-pci 2>/dev/null || true
	@drv=$$(basename $$(readlink -f $(QCA_SYSFS)/driver 2>/dev/null) 2>/dev/null); \
	if [ "$$drv" != "vfio-pci" ]; then \
		if [ -n "$$drv" ]; then echo 0000:$(QCA_PCI) > $(QCA_SYSFS)/driver/unbind; fi; \
		echo vfio-pci > $(QCA_SYSFS)/driver_override; \
		echo 0000:$(QCA_PCI) > /sys/bus/pci/drivers/vfio-pci/bind; \
	fi
	@chmod 666 $(QCA_VFIO)
	@echo "✅ QCA6174 at 0000:$(QCA_PCI) bound to vfio-pci (group $(QCA_GROUP))"

vfio-unbind:
	@modprobe ath10k_pci 2>/dev/null || true
	@if [ -e /sys/bus/pci/drivers/vfio-pci/0000:$(QCA_PCI) ]; then \
		echo 0000:$(QCA_PCI) > /sys/bus/pci/drivers/vfio-pci/unbind; \
	fi
	@if [ -e $(QCA_SYSFS)/driver_override ]; then echo > $(QCA_SYSFS)/driver_override; fi
	@echo 0000:$(QCA_PCI) > /sys/bus/pci/drivers_probe
	@echo "✅ QCA6174 at 0000:$(QCA_PCI) returned to ath10k_pci"

# --- udev rule for /dev/vfio (needs root) ------------------------------------
# Make every /dev/vfio device readable and writable for all users, also after
# a reboot, so QEMU can use vfio-pci without root and without chmod by hand.
VFIO_UDEV_RULE = /etc/udev/rules.d/50-vfio.rules

vfio-udev:
	@test -d /etc/udev/rules.d || { echo "❌ /etc/udev/rules.d not found"; exit 1; }
	@echo 'SUBSYSTEM=="vfio", MODE="0666"' > $(VFIO_UDEV_RULE)
	@chmod 644 $(VFIO_UDEV_RULE)
	@udevadm control --reload-rules 2>/dev/null || true
	@udevadm trigger --subsystem-match=vfio 2>/dev/null || true
	@echo "✅ udev rule installed: $(VFIO_UDEV_RULE)"

# --- Run in QEMU -------------------------------------------------------------
# QEMU's vvfat driver shows build/efi as the EFI system disk.
# The QCA6174 is passed through with vfio-pci only when its VFIO group exists
# (run 'make vfio-bind' once as root). Without it, QEMU boots without the card.
comma := ,
QCA_VFIO_OPT = $(if $(wildcard $(QCA_VFIO)),-device vfio-pci$(comma)host=$(QCA_PCI))
run: $(BOOT_EFI)
	mkdir -p $(BUILD_DIR)/efi/EFI/BOOT
	cp $(BOOT_EFI) $(BUILD_DIR)/efi/EFI/BOOT/BOOTX64.EFI
	cp $(OVMF_VARS) $(BUILD_DIR)/OVMF_VARS.fd
	@if [ -e $(QCA_VFIO) ]; then echo "QEMU: passing through QCA6174 at $(QCA_PCI)"; \
	else echo "QEMU: $(QCA_VFIO) missing, booting without QCA6174"; fi
	qemu-system-x86_64 \
		-m 512M \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(BUILD_DIR)/OVMF_VARS.fd \
		-drive file=fat:rw:$(BUILD_DIR)/efi,format=raw,if=ide \
		$(QCA_VFIO_OPT) \
		-net none
	@if [ -e $(QCA_VFIO) ]; then echo "card stays on vfio-pci: run make vfio-unbind as root to return it to ath10k_pci"; fi

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all run clean vfio-bind vfio-unbind vfio-udev
