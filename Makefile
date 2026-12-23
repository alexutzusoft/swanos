ASM         := nasm
CLANG       := clang
LLD_LINK    := lld-link
QEMU        := qemu-system-x86_64
XORRISO     := xorriso
OVMF_CODE   := /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS   := /usr/share/OVMF/OVMF_VARS_4M.fd

BUILD_DIR   := build
IMAGE       := $(BUILD_DIR)/swanos.img
ISO         := $(BUILD_DIR)/swanos.iso
DATA_IMAGE  := $(BUILD_DIR)/data.img
IMAGE_MB    := 16
DATA_MB     := 64

TMP_DIR     := /tmp/swanos-build
OBJ_DIR     := $(TMP_DIR)/obj
EFI_OUT     := $(TMP_DIR)/BOOTX64.EFI
ISO_DIR     := $(TMP_DIR)/iso
VARS_TMP    := $(TMP_DIR)/OVMF_VARS.fd

VERSION_MAJOR := $(shell awk '/^%define[ \t]+SWANOS_VERSION_MAJOR[ \t]+/{print $$3}' src/version.inc | tr -d '\r')
VERSION_MINOR := $(shell awk '/^%define[ \t]+SWANOS_VERSION_MINOR[ \t]+/{print $$3}' src/version.inc | tr -d '\r')
VERSION_PATCH := $(shell awk '/^%define[ \t]+SWANOS_VERSION_PATCH[ \t]+/{print $$3}' src/version.inc | tr -d '\r')
VERSION       := $(VERSION_MAJOR).$(VERSION_MINOR).$(VERSION_PATCH)

ENTRY       := src/boot/efi_header.asm
ASM_SOURCES := $(shell find src -type f \( -name '*.asm' -o -name '*.inc' \))
C_SOURCES   := $(shell find src -type f -name '*.c' | sort)
CXX_SOURCES := $(shell find src -type f -name '*.cpp' | sort)
HEADERS     := $(shell find src -type f \( -name '*.h' -o -name '*.hpp' \))
SOURCES     := $(ASM_SOURCES) $(C_SOURCES) $(CXX_SOURCES) $(HEADERS)

ENTRY_OBJ   := $(TMP_DIR)/efi_header.obj
C_OBJS      := $(patsubst src/%.c,$(OBJ_DIR)/%.c.obj,$(C_SOURCES))
CXX_OBJS    := $(patsubst src/%.cpp,$(OBJ_DIR)/%.cpp.obj,$(CXX_SOURCES))
OBJS        := $(ENTRY_OBJ) $(C_OBJS) $(CXX_OBJS)

ASM_FLAGS       := -f win64 -I.
COMMON_CC_FLAGS := -target x86_64-unknown-windows -ffreestanding \
                   -fno-stack-protector -mno-stack-arg-probe -mno-red-zone \
                   -fno-builtin -O2 -Wall -Wextra -Isrc \
                   -DSWANOS_VERSION=\"$(VERSION)\"
CFLAGS          := $(COMMON_CC_FLAGS) -std=c11
CXXFLAGS        := $(COMMON_CC_FLAGS) -std=c++20 -fno-exceptions -fno-rtti \
                   -fno-threadsafe-statics -fno-use-cxa-atexit
LDFLAGS         := /subsystem:efi_application /entry:efi_main /base:0x400000 \
                   /version:$(VERSION_MAJOR).$(VERSION_MINOR) /nodefaultlib

QEMU_AUDIO_GUI      ?= pa,in.voices=0
QEMU_AUDIO_HEADLESS ?= none
QEMU_USB_FLAGS      := -device qemu-xhci,id=xhci \
                       -device usb-kbd,bus=xhci.0 \
                       -device usb-mouse,bus=xhci.0

QEMU_BASE_FLAGS := -machine q35 \
                   -m 256M \
                   -net none \
                   -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
                   -drive if=pflash,format=raw,file=$(VARS_TMP)

QEMU_FLAGS      := $(QEMU_BASE_FLAGS) \
                   -drive format=raw,file=$(IMAGE) \
                   -drive format=raw,file=$(DATA_IMAGE)

QEMU_ISO_FLAGS  := $(QEMU_BASE_FLAGS) \
                   -drive format=raw,media=cdrom,readonly=on,file=$(ISO) \
                   -drive format=raw,file=$(DATA_IMAGE)

.PHONY: all iso data run run-iso run-headless test test-fast clean

all: $(IMAGE) $(ISO) $(DATA_IMAGE)

iso: $(ISO)

data: $(DATA_IMAGE)

$(DATA_IMAGE): tools/mkswanfs.py
	@mkdir -p $(BUILD_DIR)
	python3 tools/mkswanfs.py -o $(DATA_IMAGE) --size-mb $(DATA_MB) --label SWANOS

$(IMAGE): $(SOURCES)
	@mkdir -p $(BUILD_DIR) $(TMP_DIR) $(OBJ_DIR)
	$(ASM) $(ASM_FLAGS) $(ENTRY) -o $(ENTRY_OBJ)
	@for src in $(C_SOURCES); do \
		out="$(OBJ_DIR)/$${src#src/}.obj"; \
		mkdir -p "$$(dirname "$$out")"; \
		echo "$(CLANG) $(CFLAGS) -c $$src -o $$out"; \
		$(CLANG) $(CFLAGS) -c "$$src" -o "$$out" || exit 1; \
	done
	@for src in $(CXX_SOURCES); do \
		out="$(OBJ_DIR)/$${src#src/}.obj"; \
		mkdir -p "$$(dirname "$$out")"; \
		echo "$(CLANG) $(CXXFLAGS) -c $$src -o $$out"; \
		$(CLANG) $(CXXFLAGS) -c "$$src" -o "$$out" || exit 1; \
	done
	$(LLD_LINK) $(LDFLAGS) /out:$(EFI_OUT) $(OBJS)
	@dd if=/dev/zero of=$(IMAGE) bs=1M count=$(IMAGE_MB) status=none
	@mformat -i $(IMAGE) -v SWANOS ::
	@mmd -i $(IMAGE) ::/EFI ::/EFI/BOOT
	@mcopy -i $(IMAGE) $(EFI_OUT) ::/EFI/BOOT/BOOTX64.EFI
	@rm -rf $(TMP_DIR)
	@echo "Built $(IMAGE) (SwanOS v$(VERSION))"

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

run: $(IMAGE) $(DATA_IMAGE)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_FLAGS) $(QEMU_USB_FLAGS) -audiodev $(QEMU_AUDIO_GUI),id=snd0 -device AC97,audiodev=snd0

run-iso: $(ISO) $(DATA_IMAGE)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_ISO_FLAGS) $(QEMU_USB_FLAGS) -audiodev $(QEMU_AUDIO_GUI),id=snd0 -device AC97,audiodev=snd0

run-headless: $(IMAGE) $(DATA_IMAGE)
	@mkdir -p $(TMP_DIR)
	@cp $(OVMF_VARS) $(VARS_TMP)
	$(QEMU) $(QEMU_FLAGS) $(QEMU_USB_FLAGS) -audiodev $(QEMU_AUDIO_HEADLESS),id=snd0 -device AC97,audiodev=snd0 -display none -serial stdio

test: $(IMAGE) $(ISO) $(DATA_IMAGE)
	python3 tests/run_tests.py \
		$(if $(filter command line environment,$(origin OVMF_CODE)),--ovmf-code $(OVMF_CODE)) \
		$(if $(filter command line environment,$(origin OVMF_VARS)),--ovmf-vars $(OVMF_VARS))

test-fast: $(IMAGE) $(ISO) $(DATA_IMAGE)
	python3 tests/run_tests.py --skip-qemu

clean:
	@rm -rf $(BUILD_DIR) $(TMP_DIR)
