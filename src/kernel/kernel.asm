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
    sub     rsp, 0x28

    ; Initialize framebuffer driver and 3D cube layout
    call    fb_init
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
