ASM         := nasm
QEMU        := qemu-system-x86_64
XORRISO     := xorriso
OVMF_CODE   := /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS   := /usr/share/OVMF/OVMF_VARS_4M.fd

BUILD_DIR   := build
IMAGE       := $(BUILD_DIR)/swanos.img
ISO         := $(BUILD_DIR)/swanos.iso
IMAGE_MB    := 16

TMP_DIR     := /tmp/swanos-build
EFI_OUT     := $(TMP_DIR)/BOOTX64.EFI
ISO_DIR     := $(TMP_DIR)/iso
VARS_TMP    := $(TMP_DIR)/OVMF_VARS.fd

ENTRY       := src/boot/efi_header.asm
SOURCES     := $(shell find src -type f \( -name '*.asm' -o -name '*.inc' \))

QEMU_BASE_FLAGS := -machine q35 \
                   -m 256M \
                   -net none \
                   -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
                   -drive if=pflash,format=raw,file=$(VARS_TMP)

QEMU_FLAGS      := $(QEMU_BASE_FLAGS) \
                   -drive format=raw,file=$(IMAGE)

QEMU_ISO_FLAGS  := $(QEMU_BASE_FLAGS) \
                   -drive format=raw,media=cdrom,readonly=on,file=$(ISO)

.PHONY: all iso run run-iso run-headless clean

all: $(IMAGE) $(ISO)

iso: $(ISO)

$(IMAGE): $(SOURCES)
	@mkdir -p $(BUILD_DIR) $(TMP_DIR)
	$(ASM) -f bin -I. $(ENTRY) -o $(EFI_OUT)
	@dd if=/dev/zero of=$(IMAGE) bs=1M count=$(IMAGE_MB) status=none
	@mformat -i $(IMAGE) -v SWANOS ::
	@mmd -i $(IMAGE) ::/EFI ::/EFI/BOOT
	@mcopy -i $(IMAGE) $(EFI_OUT) ::/EFI/BOOT/BOOTX64.EFI
	@rm -rf $(TMP_DIR)
	@echo "Built $(IMAGE)"

$(ISO): $(IMAGE)
	@mkdir -p $(BUILD_DIR) $(ISO_DIR)/EFI/BOOT
	@mcopy -o -i $(IMAGE) ::/EFI/BOOT/BOOTX64.EFI $(ISO_DIR)/EFI/BOOT/BOOTX64.EFI
	@rm -f $(ISO)
	$(XORRISO) -as mkisofs \
		-R -J -volid SWANOS \
		-appended_part_as_gpt \
		-iso_mbr_part_type 0x00 \
		-append_partition 2 0xef $(IMAGE) \
		-e --interval:appended_partition_2:all:: \
		-no-emul-boot \
		-partition_offset 16 \
		-o $(ISO) $(ISO_DIR)
	@rm -rf $(TMP_DIR)
	@echo "Built $(ISO)"

run: $(IMAGE)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_FLAGS)

run-iso: $(ISO)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_ISO_FLAGS)

run-headless: $(IMAGE)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_FLAGS) -display none -serial stdio

clean:
	@rm -rf $(BUILD_DIR) $(TMP_DIR)
