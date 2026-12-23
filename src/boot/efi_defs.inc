; ============================================================================
; SwanOS - UEFI x86-64 ABI definitions and BootInfo structure
; ============================================================================

; EFI status codes
EFI_SUCCESS             equ 0
EFI_BUFFER_TOO_SMALL    equ 0x8000000000000005

; EFI_SYSTEM_TABLE offsets (x86-64)
ST_CON_OUT              equ 0x40
ST_BOOT_SERVICES        equ 0x60
ST_NUM_TABLES           equ 0x68
ST_CONFIG_TABLE         equ 0x70

; EFI_BOOT_SERVICES offsets (x86-64)
BS_ALLOCATE_PAGES       equ 0x28
BS_GET_MEMORY_MAP       equ 0x38
BS_EXIT_BOOT_SERVICES   equ 0xE8
BS_LOCATE_PROTOCOL      equ 0x140

; EFI allocation / memory type enums
EFI_ALLOCATE_ANY_PAGES  equ 0
EFI_LOADER_DATA         equ 2
EFI_CONVENTIONAL_MEMORY equ 7

; EFI_MEMORY_DESCRIPTOR offsets (minimum 40 bytes per descriptor)
EFI_MD_TYPE             equ 0x00    ; dword: memory region type
EFI_MD_PHYS_START       equ 0x08    ; qword: physical start address
EFI_MD_VIRT_START       equ 0x10    ; qword: virtual start address
EFI_MD_NUM_PAGES        equ 0x18    ; qword: number of 4 KiB pages
EFI_MD_ATTRIBUTE        equ 0x20    ; qword: memory attributes
EFI_MD_MIN_SIZE         equ 40

; EFI_GRAPHICS_OUTPUT_PROTOCOL offsets
GOP_MODE                equ 0x18

; EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE offsets
GOP_MODE_MAX_MODE       equ 0x00
GOP_MODE_CURRENT        equ 0x04
GOP_MODE_INFO           equ 0x08
GOP_MODE_INFO_SIZE      equ 0x10
GOP_MODE_FB_BASE        equ 0x18
GOP_MODE_FB_SIZE        equ 0x20

; EFI_GRAPHICS_OUTPUT_MODE_INFORMATION offsets
GOP_INFO_VERSION        equ 0x00
GOP_INFO_WIDTH          equ 0x04
GOP_INFO_HEIGHT         equ 0x08
GOP_INFO_PIXEL_FORMAT   equ 0x0C
GOP_INFO_PPSL           equ 0x20

; GOP pixel format enum values
GOP_FMT_RGBX_8BIT       equ 0
GOP_FMT_BGRX_8BIT       equ 1

; BootInfo struct offsets (passed from bootloader to kernel_main in rcx)
BI_FB_BASE              equ 0x00    ; qword: linear framebuffer physical address
BI_FB_SIZE              equ 0x08    ; qword: framebuffer byte size
BI_WIDTH                equ 0x10    ; dword: horizontal resolution in pixels
BI_HEIGHT               equ 0x14    ; dword: vertical resolution in pixels
BI_PPSL                 equ 0x18    ; dword: pixels per scanline
BI_PIXEL_FORMAT         equ 0x1C    ; dword: GOP_FMT_*
BI_BACKBUF_BASE         equ 0x20    ; qword: back buffer physical address (0 = none)
BI_MMAP_BASE            equ 0x28    ; qword: UEFI memory map buffer address
BI_MMAP_SIZE            equ 0x30    ; qword: UEFI memory map byte size
BI_MMAP_DESC_SIZE       equ 0x38    ; qword: memory descriptor stride in bytes
BI_MMAP_DESC_VERSION    equ 0x40    ; dword: memory descriptor format version
BI_ACPI_RSDP            equ 0x48    ; qword: ACPI RSDP physical address (0 = none)
BOOT_INFO_SIZE          equ 0x50

; Memory map buffer size for ExitBootServices
MMAP_BUFFER_SIZE        equ 0x8000  ; 32 KiB
MMAP_MAX_RETRIES        equ 4
