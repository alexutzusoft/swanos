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
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15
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

    ; Initialize Physical Memory Manager (4 KiB frame bitmap)
    mov     rcx, r12
    call    pmm_init
    test    eax, eax
    jnz     .pmm_ok
    lea     rcx, [msg_serial_pmm_fail]
    call    serial_write_str
    jmp     .pmm_done

.pmm_ok:
    lea     rcx, [msg_serial_pmm]
    call    serial_write_str
    mov     rcx, [pmm_bitmap_phys]
    call    serial_write_hex64
    lea     rcx, [msg_serial_pmm_total]
    call    serial_write_str
    call    pmm_get_total_pages
    mov     rcx, rax
    call    serial_write_hex64
    lea     rcx, [msg_serial_pmm_free]
    call    serial_write_str
    call    pmm_get_free_pages
    mov     rcx, rax
    call    serial_write_hex64
    lea     rcx, [msg_serial_pmm_used]
    call    serial_write_str
    call    pmm_get_used_pages
    mov     rcx, rax
    call    serial_write_hex64
    lea     rcx, [msg_serial_nl]
    call    serial_write_str

    ; Non-destructive PMM alloc/free self-test (no leaked frames)
    call    pmm_get_free_pages
    mov     r13, rax                    ; initial free count
    call    pmm_alloc_page
    mov     r14, rax                    ; page 1
    call    pmm_alloc_page
    mov     r15, rax                    ; page 2

    xor     ebx, ebx                    ; ebx = 1 when all checks pass
    test    r14, r14
    jz      .pmm_test_cleanup
    test    r15, r15
    jz      .pmm_test_cleanup
    cmp     r14, r15
    je      .pmm_test_cleanup
    test    r14, PMM_PAGE_SIZE - 1
    jnz     .pmm_test_cleanup
    test    r15, PMM_PAGE_SIZE - 1
    jnz     .pmm_test_cleanup
    call    pmm_get_free_pages
    lea     rcx, [r13 - 2]
    cmp     rax, rcx
    jne     .pmm_test_cleanup
    mov     ebx, 1

.pmm_test_cleanup:
    test    r14, r14
    jz      .pmm_free_p2
    mov     rcx, r14
    call    pmm_free_page
.pmm_free_p2:
    test    r15, r15
    jz      .pmm_test_verify
    mov     rcx, r15
    call    pmm_free_page
.pmm_test_verify:
    test    ebx, ebx
    jz      .pmm_test_failed
    call    pmm_get_free_pages
    cmp     rax, r13
    jne     .pmm_test_failed
    lea     rcx, [msg_serial_pmm_test_ok]
    call    serial_write_str
    jmp     .pmm_done

.pmm_test_failed:
    lea     rcx, [msg_serial_pmm_test_fail]
    call    serial_write_str

.pmm_done:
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
