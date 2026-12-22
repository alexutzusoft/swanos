; ============================================================================
; SwanOS - Pure NASM PE32+ EFI Application Header (BOOTX64.EFI)
; Emits a valid x86-64 UEFI PE32+ image directly with `nasm -f bin`.
;
; FileAlignment == SectionAlignment == 0x1000 ensures file offsets equal
; virtual RVAs, so RIP-relative references match identically on disk and
; in memory with zero manual relocations.
; ============================================================================

BITS 64
default rel

IMAGE_BASE      equ 0x0000000000400000
SECT_ALIGN      equ 0x1000
FILE_ALIGN      equ 0x1000
HEADER_SIZE     equ 0x1000
TEXT_RVA        equ 0x1000

%include "src/version.inc"
%include "src/boot/efi_defs.inc"

; ----------------------------------------------------------------------------
; DOS MZ Header (64 bytes)
; ----------------------------------------------------------------------------
dos_header:
    db "MZ"
    times 58 db 0
    dd pe_header                        ; e_lfanew = 0x40

; ----------------------------------------------------------------------------
; PE Signature + COFF File Header (24 bytes)
; ----------------------------------------------------------------------------
pe_header:
    db "PE", 0, 0
    dw 0x8664                           ; Machine: AMD64
    dw 2                                ; NumberOfSections: .text, .data
    dd 0                                ; TimeDateStamp
    dd 0                                ; PointerToSymbolTable
    dd 0                                ; NumberOfSymbols
    dw opt_header_end - opt_header      ; SizeOfOptionalHeader (0xF0)
    dw 0x0022                           ; EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE

; ----------------------------------------------------------------------------
; PE32+ Optional Header (240 bytes)
; ----------------------------------------------------------------------------
opt_header:
    dw 0x020B                           ; Magic: PE32+
    db 0, 0                             ; Linker version
    dd text_aligned_size                ; SizeOfCode
    dd data_aligned_size                ; SizeOfInitializedData
    dd 0                                ; SizeOfUninitializedData
    dd TEXT_RVA                         ; AddressOfEntryPoint (efi_main)
    dd TEXT_RVA                         ; BaseOfCode
    dq IMAGE_BASE                       ; ImageBase
    dd SECT_ALIGN                       ; SectionAlignment
    dd FILE_ALIGN                       ; FileAlignment
    dw 0, 0                             ; OS version
    dw SWANOS_VERSION_MAJOR, SWANOS_VERSION_MINOR ; Image version
    dw 0, 0                             ; Subsystem version
    dd 0                                ; Win32VersionValue
    dd image_end                        ; SizeOfImage
    dd HEADER_SIZE                      ; SizeOfHeaders
    dd 0                                ; CheckSum
    dw 10                               ; Subsystem: EFI Application
    dw 0                                ; DllCharacteristics
    dq 0x100000                         ; SizeOfStackReserve (1 MiB)
    dq 0x1000                           ; SizeOfStackCommit (4 KiB)
    dq 0x100000                         ; SizeOfHeapReserve (1 MiB)
    dq 0x1000                           ; SizeOfHeapCommit (4 KiB)
    dd 0                                ; LoaderFlags
    dd 16                               ; NumberOfRvaAndSizes
    times 16 dq 0                       ; Data directories (empty)
opt_header_end:

; ----------------------------------------------------------------------------
; Section Headers (2 x 40 bytes)
; ----------------------------------------------------------------------------
section_headers:
    ; .text (code: readable + executable)
    db ".text", 0, 0, 0
    dd text_raw_size                    ; VirtualSize
    dd TEXT_RVA                         ; VirtualAddress
    dd text_aligned_size                ; SizeOfRawData
    dd TEXT_RVA                         ; PointerToRawData
    dd 0, 0
    dw 0, 0
    dd 0x60000020                       ; CNT_CODE | MEM_EXECUTE | MEM_READ

    ; .data (initialized data: readable + writable)
    db ".data", 0, 0, 0
    dd data_raw_size                    ; VirtualSize
    dd data_start                       ; VirtualAddress
    dd data_aligned_size                ; SizeOfRawData
    dd data_start                       ; PointerToRawData
    dd 0, 0
    dw 0, 0
    dd 0xC0000040                       ; CNT_INITIALIZED_DATA | MEM_READ | MEM_WRITE

    align HEADER_SIZE, db 0

; ----------------------------------------------------------------------------
; .text Section
; ----------------------------------------------------------------------------
text_start:
%include "src/boot/boot.asm"
%include "src/kernel/kernel.asm"
%include "src/drivers/framebuffer.asm"
text_end:

    align SECT_ALIGN, db 0
text_aligned_end:

text_raw_size       equ text_end - text_start
text_aligned_size   equ text_aligned_end - text_start

; ----------------------------------------------------------------------------
; .data Section
; ----------------------------------------------------------------------------
data_start:
%include "src/lib/font.asm"
%include "src/lib/strings.asm"

    align 8, db 0
efi_gop_guid:
    dd 0x9042a9de
    dw 0x23dc, 0x4a38
    db 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a

    align 8, db 0
boot_info:
    times BOOT_INFO_SIZE db 0

; Framebuffer driver state
    align 8, db 0
fb_base:            dq 0
fb_width:           dd 0
fb_height:          dd 0
fb_ppsl:            dd 0
fb_pixel_format:    dd 0
fb_cursor_x:        dd 0
fb_cursor_y:        dd 0
fb_margin_x:        dd 0

    align 8, db 0
efi_image_handle:   dq 0
efi_boot_services:  dq 0
efi_gop_ptr:        dq 0
efi_mmap_size:      dq 0
efi_map_key:        dq 0
efi_desc_size:      dq 0
efi_desc_version:   dd 0

    align 8, db 0
efi_mmap_buffer:
    times MMAP_BUFFER_SIZE db 0
data_end:

    align SECT_ALIGN, db 0
image_end:

data_raw_size       equ data_end - data_start
data_aligned_size   equ image_end - data_start
