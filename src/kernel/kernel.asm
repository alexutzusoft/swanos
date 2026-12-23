; ============================================================================
; SwanOS - Kernel Entry
; Runs in 64-bit long mode after ExitBootServices with zero UEFI dependency.
; Renders a smooth 60 FPS double-buffered spinning 3D cube with "SwanOS".
; ============================================================================

COLOR_BG        equ 0x0010141C          ; Deep slate background
COLOR_FG        equ 0x00F2F5F9          ; Crisp off-white text
TEXT_SCALE      equ 4                   ; 32px tall crisp bitmap title

; kernel_main(BootInfo *info [rcx])
kernel_main:
    push    r12
    sub     rsp, 0x20
    mov     r12, rcx                    ; Preserve BootInfo pointer

    ; Initialize framebuffer driver, COM1 serial logging, and 3D cube layout
    call    fb_init
    call    serial_init
    lea     rcx, [msg_serial_banner]
    call    serial_write_str
    lea     rcx, [msg_serial_ready]
    call    serial_write_str
    lea     rcx, [msg_serial_fb]
    call    serial_write_str
    mov     rcx, [fb_front]
    call    serial_write_hex64
    lea     rcx, [msg_serial_backbuf]
    call    serial_write_str
    mov     rcx, [fb_backbuf]
    call    serial_write_hex64
    lea     rcx, [msg_serial_nl]
    call    serial_write_str
    lea     rcx, [msg_serial_mmap]
    call    serial_write_str
    mov     rcx, [r12 + BI_MMAP_BASE]
    call    serial_write_hex64
    lea     rcx, [msg_serial_mmap_size]
    call    serial_write_str
    mov     rcx, [r12 + BI_MMAP_SIZE]
    call    serial_write_hex64
    lea     rcx, [msg_serial_mmap_desc]
    call    serial_write_str
    mov     rcx, [r12 + BI_MMAP_DESC_SIZE]
    call    serial_write_hex64
    lea     rcx, [msg_serial_mmap_ver]
    call    serial_write_str
    mov     ecx, [r12 + BI_MMAP_DESC_VERSION]
    call    serial_write_hex64
    lea     rcx, [msg_serial_nl]
    call    serial_write_str

    ; Replace firmware GDT/IDT with SwanOS-owned tables and exception handlers
    call    gdt_init
    lea     rcx, [msg_serial_gdt_ok]
    call    serial_write_str
    call    idt_init
    lea     rcx, [msg_serial_idt_ok]
    call    serial_write_str

    call    cube_init

    ; Draw static background and centered "SwanOS" title once
    mov     ecx, COLOR_BG
    call    fb_clear

    lea     rcx, [msg_swanos]
    mov     edx, [cube_text_y]
    mov     r8d, COLOR_FG
    mov     r9d, TEXT_SCALE
    call    fb_print_centered

    call    fb_present

    ; Main animation loop (~60 FPS paced by PIT Channel 2)
.frame_loop:
    mov     ecx, PIT_FRAME_TICKS
    call    pit_start_frame

    call    cube_step_and_draw

    call    pit_wait_frame
    jmp     .frame_loop
