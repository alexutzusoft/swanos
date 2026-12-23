; ============================================================================
; SwanOS - COFF64 Assembly Entry & Module Aggregator (nasm -f win64)
; Assembles the SwanOS assembly kernel modules into a single COFF64 object
; linked by `lld-link` into a native PE32+ UEFI image (BOOTX64.EFI) with
; full base relocations (.reloc) and Microsoft x64 ABI compatibility.
; ============================================================================

BITS 64
default rel

%include "src/version.inc"
%include "src/boot/efi_defs.inc"

extern __ImageBase
extern kernel_c_init
extern kernel_c_poll
extern kernel_c_render
extern gui_is_active

global efi_main
global boot_get_acpi_rsdp
global image_get_bounds
global fb_get_width
global fb_get_height
global fb_get_front
global fb_get_backbuf
global fb_get_ppsl
global fb_get_pixel_format
global font_8x8
global serial_write_str
global serial_write_hex64
global pmm_get_total_pages
global pmm_get_free_pages
global pmm_get_used_pages
global pmm_alloc_page
global pmm_alloc_page_below
global pmm_free_page
global vmm_get_pml4
global vmm_get_pt_pages
global vmm_get_mapped_pages
global vmm_virt_to_phys
global vmm_map_page
global vmm_unmap_page
global io_outb
global io_inb
global io_outw
global io_inw
global io_outl
global io_inl
global io_wait
global irq_enable
global irq_disable
global irq_halt_once
global irq_install_stubs

; ----------------------------------------------------------------------------
; .text Section (efi_main MUST be the first symbol in .text)
; ----------------------------------------------------------------------------
section .text align=16
%include "src/boot/boot.asm"
%include "src/arch/gdt.asm"
%include "src/arch/idt.asm"
%include "src/arch/irq.asm"
%include "src/mm/pmm.asm"
%include "src/mm/vmm.asm"
%include "src/kernel/kernel.asm"
%include "src/drivers/framebuffer.asm"
%include "src/drivers/serial.asm"
%include "src/drivers/timer.asm"
%include "src/graphics/cube.asm"

; ----------------------------------------------------------------------------
; .data Section
; ----------------------------------------------------------------------------
section .data align=16
%include "src/lib/font.asm"
%include "src/lib/strings.asm"

    align 8, db 0
efi_gop_guid:
    dd 0x9042a9de
    dw 0x23dc, 0x4a38
    db 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a

    align 8, db 0
efi_acpi20_guid:
    dd 0x8868e871
    dw 0xe4f1, 0x11d3
    db 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81

    align 8, db 0
efi_acpi10_guid:
    dd 0xeb9d2d30
    dw 0x2d88, 0x11d3
    db 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d

    align 8, db 0
boot_info:
    times BOOT_INFO_SIZE db 0

; Framebuffer driver state
    align 8, db 0
fb_base:            dq 0
fb_front:           dq 0
fb_backbuf:         dq 0
fb_width:           dd 0
fb_height:          dd 0
fb_ppsl:            dd 0
fb_pixel_format:    dd 0
fb_cursor_x:        dd 0
fb_cursor_y:        dd 0
fb_margin_x:        dd 0

; Serial driver state
serial_ready:       db 0

; GDT, TSS, and IST1 #DF stack (runtime base patched in gdt_init)
    align 16, db 0
gdt_table:
    dq 0x0000000000000000               ; 0x00: Null descriptor
    dq 0x00AF9A000000FFFF               ; 0x08: Kernel Code 64-bit
    dq 0x00CF92000000FFFF               ; 0x10: Kernel Data 64-bit
    dq 0x00CFF2000000FFFF               ; 0x18: User Data 64-bit
    dq 0x00AFFA000000FFFF               ; 0x20: User Code 64-bit
    dq 0x0000000000000000               ; 0x28: TSS low qword
    dq 0x0000000000000000               ; 0x30: TSS high qword

    align 2, db 0
gdtr:
    dw 0
    dq 0

    align 16, db 0
tss64:
    times TSS_SIZE db 0

    align 16, db 0
ist1_stack:
    times IST1_STACK_SIZE db 0

; IDT and exception formatter scratch buffer
    align 16, db 0
idt_table:
    times IDT_SIZE db 0

    align 2, db 0
idtr:
    dw 0
    dq 0

exc_hex_buf:
    times 20 db 0

; Physical Memory Manager (PMM) state
    align 8, db 0
pmm_bitmap_phys:    dq 0
pmm_bitmap_size:    dq 0
pmm_total_pages:    dq 0
pmm_used_pages:     dq 0
pmm_free_pages:     dq 0
pmm_search_hint:    dq 0

; Virtual Memory Manager (VMM) state
    align 8, db 0
vmm_pml4_phys:      dq 0
vmm_pt_pages:       dq 0
vmm_mapped_pages:   dq 0
vmm_nx_supported:   db 0

; 3D cube geometry, constants, and animation state
    align 4, db 0
cube_verts:
    dd -1.0, -1.0, -1.0                 ; 0
    dd  1.0, -1.0, -1.0                 ; 1
    dd  1.0,  1.0, -1.0                 ; 2
    dd -1.0,  1.0, -1.0                 ; 3
    dd -1.0, -1.0,  1.0                 ; 4
    dd  1.0, -1.0,  1.0                 ; 5
    dd  1.0,  1.0,  1.0                 ; 6
    dd -1.0,  1.0,  1.0                 ; 7

cube_normals:
    dd  0.0,  0.0,  1.0                 ; Front  (+Z)
    dd  0.0,  0.0, -1.0                 ; Back   (-Z)
    dd  1.0,  0.0,  0.0                 ; Right  (+X)
    dd -1.0,  0.0,  0.0                 ; Left   (-X)
    dd  0.0,  1.0,  0.0                 ; Top    (+Y)
    dd  0.0, -1.0,  0.0                 ; Bottom (-Y)

cube_faces:
    db 4, 5, 6, 7                       ; Front  (+Z)
    db 1, 0, 3, 2                       ; Back   (-Z)
    db 5, 1, 2, 6                       ; Right  (+X)
    db 0, 4, 7, 3                       ; Left   (-X)
    db 7, 6, 2, 3                       ; Top    (+Y)
    db 0, 1, 5, 4                       ; Bottom (-Y)

    align 4, db 0
cube_focal_factor:      dd 0.56
cube_box_factor:        dd 0.275
cube_y_offset_factor:   dd 0.06
cube_text_gap_factor:   dd 0.045
cube_dist:              dd 4.2
cube_one:               dd 1.0

; Normalized directional light vector (upper-front-left)
cube_light_x:           dd -0.4511
cube_light_y:           dd  0.7018
cube_light_z:           dd  0.5514

; Material ramp: deep slate-blue (#1C3052) -> sky-blue (#62AEFA)
cube_base_r:            dd  28.0
cube_base_g:            dd  48.0
cube_base_b:            dd  82.0
cube_delta_r:           dd  70.0
cube_delta_g:           dd 126.0
cube_delta_b:           dd 168.0

; Initial 3/4 view angles and per-frame radian steps
cube_init_ax:           dd 0.52
cube_init_ay:           dd 0.68
cube_init_az:           dd 0.14
cube_step_ax:           dd 0.013
cube_step_ay:           dd 0.022
cube_step_az:           dd 0.006

; Runtime layout and rotation state
cube_min_dim:           dd 0
cube_focal:             dd 0
cube_box_half:          dd 0
cube_box_x:             dd 0
cube_box_y:             dd 0
cube_box_size:          dd 0
cube_cx:                dd 0
cube_cy:                dd 0
cube_text_y:            dd 0
cube_bg_encoded:        dd 0
cube_edge_encoded:      dd 0

cube_ax:                dd 0
cube_ay:                dd 0
cube_az:                dd 0
cube_sx_v:              dd 0
cube_cx_v:              dd 0
cube_sy_v:              dd 0
cube_cy_v:              dd 0
cube_sz_v:              dd 0
cube_cz_v:              dd 0
cube_tmp_angle:         dd 0
cube_tmp_sin:           dd 0
cube_tmp_cos:           dd 0
cube_tmp_vec:           times 3 dd 0
cube_px:                times 8 dd 0
cube_py:                times 8 dd 0
cube_face_color:        times 6 dd 0
cube_face_vis:          times 6 db 0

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
