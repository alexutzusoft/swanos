; ============================================================================
; SwanOS - UEFI x86-64 Bootloader Entry
; Locates the GOP framebuffer, exits UEFI Boot Services, and jumps to the
; bare-metal kernel with rcx = &boot_info.
; ============================================================================

; efi_main(EFI_HANDLE ImageHandle [rcx], EFI_SYSTEM_TABLE *SystemTable [rdx])
efi_main:
    sub     rsp, 0x38                   ; 32B shadow + 8B 5th arg + 16B align

    mov     [efi_image_handle], rcx
    mov     rax, [rdx + ST_BOOT_SERVICES]
    mov     [efi_boot_services], rax

    ; 0. Capture ACPI RSDP pointer from UEFI ConfigurationTable (prefer 2.0)
    mov     qword [boot_info + BI_ACPI_RSDP], 0
    mov     rcx, [rdx + ST_NUM_TABLES]
    mov     r8, [rdx + ST_CONFIG_TABLE]
    test    rcx, rcx
    jz      .acpi_done
    test    r8, r8
    jz      .acpi_done
    xor     r11d, r11d                  ; ACPI 1.0 fallback candidate
    lea     r9, [efi_acpi20_guid]
    lea     r10, [efi_acpi10_guid]
.acpi_scan:
    mov     rax, [r8]
    cmp     rax, [r9]
    jne     .acpi_chk_v1
    mov     rax, [r8 + 8]
    cmp     rax, [r9 + 8]
    jne     .acpi_chk_v1
    mov     rax, [r8 + 16]
    mov     [boot_info + BI_ACPI_RSDP], rax
    jmp     .acpi_done
.acpi_chk_v1:
    mov     rax, [r8]
    cmp     rax, [r10]
    jne     .acpi_next
    mov     rax, [r8 + 8]
    cmp     rax, [r10 + 8]
    jne     .acpi_next
    mov     r11, [r8 + 16]
.acpi_next:
    add     r8, 24                      ; sizeof(EFI_CONFIGURATION_TABLE)
    dec     rcx
    jnz     .acpi_scan
    mov     [boot_info + BI_ACPI_RSDP], r11
.acpi_done:

    mov     rax, [efi_boot_services]

    ; 1. Locate EFI_GRAPHICS_OUTPUT_PROTOCOL
    lea     rcx, [efi_gop_guid]
    xor     rdx, rdx                    ; Registration = NULL
    lea     r8, [efi_gop_ptr]
    call    qword [rax + BS_LOCATE_PROTOCOL]
    test    rax, rax
    jnz     .halt_error

    ; 2. Populate BootInfo from GOP mode info
    mov     rax, [efi_gop_ptr]
    mov     rbx, [rax + GOP_MODE]
    mov     rcx, [rbx + GOP_MODE_FB_BASE]
    mov     [boot_info + BI_FB_BASE], rcx
    mov     rcx, [rbx + GOP_MODE_FB_SIZE]
    mov     [boot_info + BI_FB_SIZE], rcx

    mov     rdx, [rbx + GOP_MODE_INFO]
    mov     ecx, [rdx + GOP_INFO_WIDTH]
    mov     [boot_info + BI_WIDTH], ecx
    mov     ecx, [rdx + GOP_INFO_HEIGHT]
    mov     [boot_info + BI_HEIGHT], ecx
    mov     ecx, [rdx + GOP_INFO_PPSL]
    mov     [boot_info + BI_PPSL], ecx
    mov     ecx, [rdx + GOP_INFO_PIXEL_FORMAT]
    mov     [boot_info + BI_PIXEL_FORMAT], ecx

    ; 2b. Allocate double-buffer pages (EfiLoaderData) for flicker-free drawing
    mov     qword [boot_info + BI_BACKBUF_BASE], 0
    mov     eax, [boot_info + BI_PPSL]
    mov     ecx, [boot_info + BI_HEIGHT]
    imul    rax, rcx
    shl     rax, 2                      ; bytes = ppsl * height * 4
    add     rax, 4095
    shr     rax, 12                     ; pages = ceil(bytes / 4096)
    mov     r8, rax                     ; Pages
    mov     rcx, EFI_ALLOCATE_ANY_PAGES ; Type
    mov     rdx, EFI_LOADER_DATA        ; MemoryType
    lea     r9, [boot_info + BI_BACKBUF_BASE]
    mov     rax, [efi_boot_services]
    call    qword [rax + BS_ALLOCATE_PAGES]
    test    rax, rax
    jz      .alloc_ok
    mov     qword [boot_info + BI_BACKBUF_BASE], 0
.alloc_ok:

    ; 3. Get memory map and exit UEFI Boot Services (with retry for stale MapKey)
    mov     r12d, MMAP_MAX_RETRIES
.exit_bs_loop:
    mov     qword [efi_mmap_size], MMAP_BUFFER_SIZE
    mov     rax, [efi_boot_services]
    lea     rcx, [efi_mmap_size]
    lea     rdx, [efi_mmap_buffer]
    lea     r8, [efi_map_key]
    lea     r9, [efi_desc_size]
    lea     r10, [efi_desc_version]
    mov     [rsp + 0x20], r10
    call    qword [rax + BS_GET_MEMORY_MAP]
    test    rax, rax
    jnz     .halt_error

    mov     rax, [efi_boot_services]
    mov     rcx, [efi_image_handle]
    mov     rdx, [efi_map_key]
    call    qword [rax + BS_EXIT_BOOT_SERVICES]
    test    rax, rax
    jz      .handoff

    dec     r12d
    jnz     .exit_bs_loop
    jmp     .halt_error

    ; 4. Firmware no longer owns the machine; jump into kernel_main
.handoff:
    cli
    lea     rax, [efi_mmap_buffer]
    mov     [boot_info + BI_MMAP_BASE], rax
    mov     rax, [efi_mmap_size]
    mov     [boot_info + BI_MMAP_SIZE], rax
    mov     rax, [efi_desc_size]
    mov     [boot_info + BI_MMAP_DESC_SIZE], rax
    mov     eax, [efi_desc_version]
    mov     [boot_info + BI_MMAP_DESC_VERSION], eax
    lea     rcx, [boot_info]
    call    kernel_main

.halt_error:
    cli
    hlt
    jmp     .halt_error

; uint64_t boot_get_acpi_rsdp(void)
boot_get_acpi_rsdp:
    mov     rax, [boot_info + BI_ACPI_RSDP]
    ret
