ASM         := nasm
QEMU        := qemu-system-x86_64
OVMF_CODE   := /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS   := /usr/share/OVMF/OVMF_VARS_4M.fd

BUILD_DIR   := build
IMAGE       := $(BUILD_DIR)/swanos.img
IMAGE_MB    := 16

TMP_DIR     := /tmp/swanos-build
EFI_OUT     := $(TMP_DIR)/BOOTX64.EFI
VARS_TMP    := $(TMP_DIR)/OVMF_VARS.fd

ENTRY       := src/boot/efi_header.asm
SOURCES     := $(shell find src -type f \( -name '*.asm' -o -name '*.inc' \))

QEMU_FLAGS  := -machine q35 \
               -m 256M \
               -net none \
               -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
               -drive if=pflash,format=raw,file=$(VARS_TMP) \
               -drive format=raw,file=$(IMAGE)

.PHONY: all run run-headless clean

all: $(IMAGE)

$(IMAGE): $(SOURCES)
	@mkdir -p $(BUILD_DIR) $(TMP_DIR)
	$(ASM) -f bin -I. $(ENTRY) -o $(EFI_OUT)
	@dd if=/dev/zero of=$(IMAGE) bs=1M count=$(IMAGE_MB) status=none
	@mformat -i $(IMAGE) -v SWANOS ::
	@mmd -i $(IMAGE) ::/EFI ::/EFI/BOOT
	@mcopy -i $(IMAGE) $(EFI_OUT) ::/EFI/BOOT/BOOTX64.EFI
	@rm -rf $(TMP_DIR)
	@echo "Built $(IMAGE)"

run: $(IMAGE)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_FLAGS)

run-headless: $(IMAGE)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_FLAGS) -display none -serial stdio

clean:
	@rm -rf $(BUILD_DIR) $(TMP_DIR)
