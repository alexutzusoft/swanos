; ============================================================================
; SwanOS - Kernel Entry
; Runs in 64-bit long mode after ExitBootServices with zero UEFI dependency.
; ============================================================================

COLOR_BG        equ 0x0010141C          ; Deep slate background
COLOR_FG        equ 0x00F2F5F9          ; Crisp off-white text
START_CURSOR_X  equ 32
START_CURSOR_Y  equ 32

; kernel_main(BootInfo *info [rcx])
kernel_main:
    sub     rsp, 0x28

    ; Initialize framebuffer driver from bootloader handoff struct
    call    fb_init

    ; Clear screen to background color
    mov     ecx, COLOR_BG
    call    fb_clear

    ; Position cursor and print greeting
    mov     ecx, START_CURSOR_X
    mov     edx, START_CURSOR_Y
    call    fb_set_cursor

    lea     rcx, [msg_hello]
    mov     edx, COLOR_FG
    call    fb_print

.halt:
    cli
    hlt
    jmp     .halt
