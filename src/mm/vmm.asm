; ============================================================================
; SwanOS - Virtual Memory Manager (VMM)
; 4-level x86-64 paging (PML4 -> PDPT -> PD -> PT, 4 KiB pages).
; Replaces firmware CR3 with a SwanOS-owned PML4 that identity-maps RAM,
; runtime/boot/ACPI descriptors, the loaded image, stack, PMM bitmap, GOP
; framebuffer, and back buffer while leaving frame 0 unmapped as a null guard.
;
; Note: vmm_unmap_page clears the leaf PTE and retains empty intermediate
; page-table pages (allocated frames for tables are not reclaimed).
; ============================================================================

VMM_PAGE_SIZE       equ 0x1000              ; 4 KiB page size
VMM_PAGE_SHIFT      equ 12
VMM_ENTRY_COUNT     equ 512                 ; 512 qword entries per table
VMM_INDEX_MASK      equ 0x1FF               ; 9-bit page-table index mask
VMM_ADDR_MASK       equ 0x000FFFFFFFFFF000  ; bits [51:12] physical address
VMM_HUGE_1G_MASK    equ 0x000FFFFFC0000000  ; bits [51:30] 1 GiB page phys base
VMM_HUGE_2M_MASK    equ 0x000FFFFFFFE00000  ; bits [51:21] 2 MiB page phys base
VMM_CANON_LOW_LIMIT equ 0x0000800000000000  ; First non-canonical lower-half addr
VMM_MAX_DESC_PAGES  equ 0x00100000          ; 4 GiB cap per memory descriptor
VMM_STACK_PAD       equ 0x8000              ; +/- 32 KiB around rsp

; IA32_EFER MSR for NX (XD) bit support check
VMM_MSR_EFER        equ 0xC0000080
VMM_EFER_NXE        equ (1 << 11)

; Page-table entry flags
VMM_PTE_PRESENT     equ (1 << 0)
VMM_PTE_WRITABLE    equ (1 << 1)
VMM_PTE_USER        equ (1 << 2)
VMM_PTE_PWT         equ (1 << 3)
VMM_PTE_PCD         equ (1 << 4)
VMM_PTE_PS          equ (1 << 7)            ; Page Size (1 GiB PDPTE / 2 MiB PDE)
VMM_PTE_NX          equ (1 << 63)           ; No-Execute (valid only if EFER.NXE=1)

; Allowed leaf PTE flags mask (excludes reserved bits and PAT/PS)
VMM_LEAF_FLAG_MASK  equ (VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_USER | \
                         VMM_PTE_PWT | VMM_PTE_PCD | VMM_PTE_NX)

; Bitmask of UEFI memory descriptor types to identity-map:
;   1=LoaderCode, 2=LoaderData, 3=BootServicesCode, 4=BootServicesData,
;   5=RuntimeServicesCode, 6=RuntimeServicesData, 7=ConventionalMemory,
;   9=ACPIReclaimMemory, 10=ACPIMemoryNVS
VMM_MAP_TYPE_MASK   equ 0x000006FE
VMM_MAP_TYPE_MAX    equ 10

; Helper: _vmm_alloc_table() -> uint64 phys [rax]
; Allocates one 4 KiB page-table frame from PMM, zeros all 512 qwords, and
; increments vmm_pt_pages. Returns 0 on OOM.
_vmm_alloc_table:
    push    rdi
    sub     rsp, 0x20

    call    pmm_alloc_page
    test    rax, rax
    jz      .oom

    mov     rdx, rax                    ; preserve table physical address
    mov     rdi, rax
    xor     eax, eax
    mov     ecx, VMM_ENTRY_COUNT
    cld
    rep     stosq

    inc     qword [vmm_pt_pages]
    mov     rax, rdx
    jmp     .epilogue

.oom:
    xor     eax, eax

.epilogue:
    add     rsp, 0x20
    pop     rdi
    ret

; Helper: _vmm_ensure_table(table [rcx], index [rdx], user_flag [r8]) -> next [rax]
; Returns the physical base of the next-level table for table[index], allocating
; and zeroing a new table if not present. Propagates VMM_PTE_USER when requested.
; Returns 0 on allocation failure or if an unexpected PS huge-page entry exists.
_vmm_ensure_table:
    push    rbx
    push    r12
    sub     rsp, 0x28

    lea     rbx, [rcx + rdx * 8]        ; rbx = &table[index]
    mov     r12, r8                     ; r12 = VMM_PTE_USER or 0

    mov     rax, [rbx]
    test    rax, VMM_PTE_PRESENT
    jnz     .exists

    call    _vmm_alloc_table
    test    rax, rax
    jz      .fail

    mov     rcx, rax
    or      rcx, VMM_PTE_PRESENT | VMM_PTE_WRITABLE
    or      rcx, r12
    mov     [rbx], rcx
    jmp     .epilogue

.exists:
    test    rax, VMM_PTE_PS
    jnz     .fail                       ; refuse to descend into huge page
    test    r12, r12
    jz      .mask
    test    rax, VMM_PTE_USER
    jnz     .mask
    or      rax, VMM_PTE_USER
    mov     [rbx], rax

.mask:
    mov     rcx, VMM_ADDR_MASK
    and     rax, rcx
    jmp     .epilogue

.fail:
    xor     eax, eax

.epilogue:
    add     rsp, 0x28
    pop     r12
    pop     rbx
    ret

; vmm_map_page(uint64 virt [rcx], uint64 phys [rdx], uint64 flags [r8]) -> uint32 ok [eax]
; Maps one 4 KiB page virt -> phys in the SwanOS page tables.
; Rejects uninitialized VMM, non-canonical virt, or unaligned/out-of-range addrs.
; Automatically masks VMM_PTE_NX when IA32_EFER.NXE == 0.
vmm_map_page:
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0x20

    mov     r15, [vmm_pml4_phys]
    test    r15, r15
    jz      .fail

    ; Canonical 48-bit check on virt
    mov     rax, rcx
    shl     rax, 16
    sar     rax, 16
    cmp     rax, rcx
    jne     .fail

    ; virt must be 4 KiB-aligned
    test    rcx, VMM_PAGE_SIZE - 1
    jnz     .fail

    ; phys must be 4 KiB-aligned and fit within bits [51:12]
    mov     rax, ~VMM_ADDR_MASK
    test    rdx, rax
    jnz     .fail

    mov     r12, rcx                    ; r12 = virt
    mov     r13, rdx                    ; r13 = phys

    ; Sanitize leaf flags and mask NX if CPU/firmware disabled EFER.NXE
    mov     rax, VMM_LEAF_FLAG_MASK
    and     r8, rax
    cmp     byte [vmm_nx_supported], 0
    jne     .flags_ok
    mov     rax, ~VMM_PTE_NX
    and     r8, rax
.flags_ok:
    or      r8, VMM_PTE_PRESENT
    mov     r14, r8                     ; r14 = final leaf flags

    mov     rbx, r14
    and     rbx, VMM_PTE_USER           ; intermediate U/S bit if requested

    ; Walk/allocate PML4 -> PDPT -> PD -> PT
    mov     rcx, r15
    mov     rdx, r12
    shr     rdx, 39
    and     edx, VMM_INDEX_MASK
    mov     r8, rbx
    call    _vmm_ensure_table           ; rax = pdpt_phys
    test    rax, rax
    jz      .fail

    mov     rcx, rax
    mov     rdx, r12
    shr     rdx, 30
    and     edx, VMM_INDEX_MASK
    mov     r8, rbx
    call    _vmm_ensure_table           ; rax = pd_phys
    test    rax, rax
    jz      .fail

    mov     rcx, rax
    mov     rdx, r12
    shr     rdx, 21
    and     edx, VMM_INDEX_MASK
    mov     r8, rbx
    call    _vmm_ensure_table           ; rax = pt_phys
    test    rax, rax
    jz      .fail

    ; Write leaf PTE (count only not-present -> present transitions)
    mov     rdx, r12
    shr     rdx, VMM_PAGE_SHIFT
    and     edx, VMM_INDEX_MASK
    lea     rcx, [rax + rdx * 8]

    test    qword [rcx], VMM_PTE_PRESENT
    jnz     .write_pte
    inc     qword [vmm_mapped_pages]
.write_pte:
    mov     r8, r13
    or      r8, r14
    mov     [rcx], r8

    ; Invalidate TLB entry when our PML4 is active in CR3
    mov     rax, cr3
    mov     rcx, VMM_ADDR_MASK
    and     rax, rcx
    cmp     rax, r15
    jne     .done_ok
    invlpg  [r12]

.done_ok:
    mov     eax, 1
    jmp     .epilogue

.fail:
    xor     eax, eax

.epilogue:
    add     rsp, 0x20
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret

; vmm_unmap_page(uint64 virt [rcx]) -> uint32 ok [eax]
; Clears the 4 KiB leaf PTE for virt without allocating tables, decrements
; vmm_mapped_pages, and invalidates the TLB entry if our PML4 is active.
; Returns 1 if a present 4 KiB mapping was removed, 0 otherwise.
vmm_unmap_page:
    mov     r10, [vmm_pml4_phys]
    test    r10, r10
    jz      .fail

    ; Canonical 48-bit check on virt
    mov     rax, rcx
    shl     rax, 16
    sar     rax, 16
    cmp     rax, rcx
    jne     .fail

    ; virt must be 4 KiB-aligned
    test    rcx, VMM_PAGE_SIZE - 1
    jnz     .fail

    mov     r11, VMM_ADDR_MASK

    ; PML4E
    mov     rdx, rcx
    shr     rdx, 39
    and     edx, VMM_INDEX_MASK
    mov     rax, [r10 + rdx * 8]
    test    rax, VMM_PTE_PRESENT
    jz      .fail
    and     rax, r11

    ; PDPTE
    mov     rdx, rcx
    shr     rdx, 30
    and     edx, VMM_INDEX_MASK
    mov     rax, [rax + rdx * 8]
    test    rax, VMM_PTE_PRESENT
    jz      .fail
    test    rax, VMM_PTE_PS
    jnz     .fail
    and     rax, r11

    ; PDE
    mov     rdx, rcx
    shr     rdx, 21
    and     edx, VMM_INDEX_MASK
    mov     rax, [rax + rdx * 8]
    test    rax, VMM_PTE_PRESENT
    jz      .fail
    test    rax, VMM_PTE_PS
    jnz     .fail
    and     rax, r11

    ; PTE
    mov     rdx, rcx
    shr     rdx, VMM_PAGE_SHIFT
    and     edx, VMM_INDEX_MASK
    lea     r8, [rax + rdx * 8]
    test    qword [r8], VMM_PTE_PRESENT
    jz      .fail

    mov     qword [r8], 0
    dec     qword [vmm_mapped_pages]

    mov     rax, cr3
    and     rax, r11
    cmp     rax, r10
    jne     .ok
    invlpg  [rcx]

.ok:
    mov     eax, 1
    ret

.fail:
    xor     eax, eax
    ret

; vmm_virt_to_phys(uint64 virt [rcx]) -> uint64 phys [rax]
; Walks PML4 -> PDPT -> PD -> PT (also handles 1 GiB / 2 MiB PS entries).
; Returns translated physical address including page offset, or 0 if unmapped.
vmm_virt_to_phys:
    mov     r10, [vmm_pml4_phys]
    test    r10, r10
    jz      .unmapped

    ; Canonical 48-bit check on virt
    mov     rax, rcx
    shl     rax, 16
    sar     rax, 16
    cmp     rax, rcx
    jne     .unmapped

    mov     r11, VMM_ADDR_MASK

    ; PML4E
    mov     rdx, rcx
    shr     rdx, 39
    and     edx, VMM_INDEX_MASK
    mov     rax, [r10 + rdx * 8]
    test    rax, VMM_PTE_PRESENT
    jz      .unmapped
    and     rax, r11

    ; PDPTE
    mov     rdx, rcx
    shr     rdx, 30
    and     edx, VMM_INDEX_MASK
    mov     rax, [rax + rdx * 8]
    test    rax, VMM_PTE_PRESENT
    jz      .unmapped
    test    rax, VMM_PTE_PS
    jnz     .huge_1g
    and     rax, r11

    ; PDE
    mov     rdx, rcx
    shr     rdx, 21
    and     edx, VMM_INDEX_MASK
    mov     rax, [rax + rdx * 8]
    test    rax, VMM_PTE_PRESENT
    jz      .unmapped
    test    rax, VMM_PTE_PS
    jnz     .huge_2m
    and     rax, r11

    ; PTE
    mov     rdx, rcx
    shr     rdx, VMM_PAGE_SHIFT
    and     edx, VMM_INDEX_MASK
    mov     rax, [rax + rdx * 8]
    test    rax, VMM_PTE_PRESENT
    jz      .unmapped
    and     rax, r11
    mov     rdx, rcx
    and     edx, 0xFFF
    or      rax, rdx
    ret

.huge_1g:
    mov     r8, VMM_HUGE_1G_MASK
    and     rax, r8
    mov     rdx, rcx
    and     edx, 0x3FFFFFFF
    or      rax, rdx
    ret

.huge_2m:
    mov     r8, VMM_HUGE_2M_MASK
    and     rax, r8
    mov     rdx, rcx
    and     edx, 0x1FFFFF
    or      rax, rdx
    ret

.unmapped:
    xor     eax, eax
    ret

; Helper: _vmm_identity_map_range(base [rcx], size [rdx], flags [r8]) -> ok [eax]
; Identity-maps all 4 KiB pages overlapping [base, base + size), skipping
; frame 0 ([0x0, 0x1000)) and clamping to the lower-half canonical limit.
_vmm_identity_map_range:
    push    rbx
    push    r12
    push    r13
    sub     rsp, 0x20

    test    rdx, rdx
    jz      .ok

    mov     r9, VMM_CANON_LOW_LIMIT
    mov     rax, rcx
    add     rax, rdx
    jnc     .no_ovf
    mov     rax, r9
.no_ovf:
    cmp     rax, r9
    jbe     .end_clamped
    mov     rax, r9
.end_clamped:
    ; Align start DOWN, end UP (guarding end rounding against crossing limit)
    and     rcx, ~(VMM_PAGE_SIZE - 1)
    mov     rdx, r9
    sub     rdx, VMM_PAGE_SIZE
    cmp     rax, rdx
    ja      .end_at_limit
    add     rax, VMM_PAGE_SIZE - 1
    and     rax, ~(VMM_PAGE_SIZE - 1)
    jmp     .end_aligned
.end_at_limit:
    mov     rax, r9
.end_aligned:
    ; Skip frame 0 so null-pointer dereferences fault cleanly
    cmp     rcx, VMM_PAGE_SIZE
    jae     .start_ok
    mov     rcx, VMM_PAGE_SIZE
.start_ok:
    cmp     rcx, rax
    jae     .ok

    mov     rbx, rcx                    ; rbx = current page
    mov     r12, rax                    ; r12 = end address
    mov     r13, r8                     ; r13 = flags

.loop:
    mov     rcx, rbx
    mov     rdx, rbx
    mov     r8, r13
    call    vmm_map_page
    test    eax, eax
    jz      .fail

    add     rbx, VMM_PAGE_SIZE
    cmp     rbx, r12
    jb      .loop

.ok:
    mov     eax, 1
    jmp     .epilogue

.fail:
    xor     eax, eax

.epilogue:
    add     rsp, 0x20
    pop     r13
    pop     r12
    pop     rbx
    ret

; vmm_init(BootInfo *info [rcx]) -> uint32 ok [eax]
; Builds a 4-level SwanOS-owned PML4 identity-mapping UEFI RAM/runtime/boot/ACPI
; regions plus the image, stack, PMM bitmap, framebuffer, and back buffer
; (excluding frame 0), then switches CR3 to the new PML4.
; Returns 1 on success, 0 on failure (leaving old CR3 untouched on failure).
vmm_init:
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0x20

    ; Clear VMM state so failure leaves VMM cleanly uninitialized
    xor     eax, eax
    mov     [vmm_pml4_phys], rax
    mov     [vmm_pt_pages], rax
    mov     [vmm_mapped_pages], rax
    mov     byte [vmm_nx_supported], al

    ; Validate BootInfo and ensure PMM is initialized
    test    rcx, rcx
    jz      .fail
    mov     r12, rcx

    call    pmm_get_total_pages
    test    rax, rax
    jz      .fail

    ; Validate UEFI memory map fields
    mov     r13, [r12 + BI_MMAP_BASE]
    test    r13, r13
    jz      .fail
    mov     rcx, [r12 + BI_MMAP_SIZE]
    mov     r15, [r12 + BI_MMAP_DESC_SIZE]
    cmp     r15, EFI_MD_MIN_SIZE
    jb      .fail
    cmp     rcx, r15
    jb      .fail
    lea     r14, [r13 + rcx]
    cmp     r14, r13
    jb      .fail                       ; guard mmap_base + mmap_size overflow

    ; Detect IA32_EFER.NXE (bit 11) before building any PTEs
    mov     ecx, VMM_MSR_EFER
    rdmsr
    test    eax, VMM_EFER_NXE
    jz      .nx_done
    mov     byte [vmm_nx_supported], 1
.nx_done:

    ; Allocate zeroed PML4 page
    call    _vmm_alloc_table
    test    rax, rax
    jz      .fail
    mov     [vmm_pml4_phys], rax

    ; Pass 1: identity-map UEFI RAM, boot, runtime, and ACPI descriptors
    mov     rbx, r13
    mov     rsi, VMM_CANON_LOW_LIMIT
.desc_loop:
    mov     rax, r14
    sub     rax, rbx
    cmp     rax, r15
    jb      .map_explicit

    mov     eax, [rbx + EFI_MD_TYPE]
    cmp     eax, VMM_MAP_TYPE_MAX
    ja      .next_desc
    mov     edx, VMM_MAP_TYPE_MASK
    bt      edx, eax
    jnc     .next_desc

    mov     rcx, [rbx + EFI_MD_PHYS_START]
    mov     rdx, [rbx + EFI_MD_NUM_PAGES]
    test    rdx, rdx
    jz      .next_desc
    cmp     rcx, rsi
    jae     .next_desc

    ; Clamp huge/bogus descriptors to VMM_MAX_DESC_PAGES and canonical limit
    mov     rax, VMM_MAX_DESC_PAGES
    cmp     rdx, rax
    jbe     .desc_cap_ok
    mov     rdx, rax
.desc_cap_ok:
    mov     rax, rsi
    sub     rax, rcx
    shr     rax, VMM_PAGE_SHIFT
    cmp     rdx, rax
    jbe     .desc_canon_ok
    mov     rdx, rax
.desc_canon_ok:
    test    rdx, rdx
    jz      .next_desc

    shl     rdx, VMM_PAGE_SHIFT
    mov     r8, VMM_PTE_PRESENT | VMM_PTE_WRITABLE
    call    _vmm_identity_map_range
    test    eax, eax
    jz      .fail_cleanup

.next_desc:
    add     rbx, r15
    jmp     .desc_loop

.map_explicit:
    ; 2a. Loaded SwanOS image [__ImageBase, __ImageBase + SizeOfImage)
    call    image_get_bounds            ; rax = base, rdx = size
    mov     rcx, rax
    mov     r8, VMM_PTE_PRESENT | VMM_PTE_WRITABLE
    call    _vmm_identity_map_range
    test    eax, eax
    jz      .fail_cleanup

    ; 2b. Current stack region around rsp ([rsp - 32 KiB, rsp + 32 KiB))
    mov     rcx, rsp
    mov     rax, VMM_STACK_PAD
    cmp     rcx, rax
    ja      .stack_sub_ok
    xor     ecx, ecx
    jmp     .stack_map
.stack_sub_ok:
    sub     rcx, rax
.stack_map:
    mov     rdx, VMM_STACK_PAD * 2
    mov     r8, VMM_PTE_PRESENT | VMM_PTE_WRITABLE
    call    _vmm_identity_map_range
    test    eax, eax
    jz      .fail_cleanup

    ; 2c. PMM bitmap [pmm_bitmap_phys, pmm_bitmap_phys + pmm_bitmap_size)
    mov     rcx, [pmm_bitmap_phys]
    mov     rdx, [pmm_bitmap_size]
    test    rcx, rcx
    jz      .map_fb
    test    rdx, rdx
    jz      .map_fb
    mov     r8, VMM_PTE_PRESENT | VMM_PTE_WRITABLE
    call    _vmm_identity_map_range
    test    eax, eax
    jz      .fail_cleanup

.map_fb:
    ; 2d. GOP framebuffer [BI_FB_BASE, BI_FB_BASE + BI_FB_SIZE)
    mov     rcx, [r12 + BI_FB_BASE]
    mov     rdx, [r12 + BI_FB_SIZE]
    test    rcx, rcx
    jz      .map_backbuf
    test    rdx, rdx
    jz      .map_backbuf
    mov     r8, VMM_PTE_PRESENT | VMM_PTE_WRITABLE
    call    _vmm_identity_map_range
    test    eax, eax
    jz      .fail_cleanup

.map_backbuf:
    ; 2e. Allocated GOP back buffer [BI_BACKBUF_BASE, + PPSL * HEIGHT * 4)
    mov     rcx, [r12 + BI_BACKBUF_BASE]
    test    rcx, rcx
    jz      .switch_cr3
    mov     eax, [r12 + BI_PPSL]
    mov     edx, [r12 + BI_HEIGHT]
    imul    rax, rdx
    shl     rax, 2
    test    rax, rax
    jz      .switch_cr3
    mov     rdx, rax
    mov     r8, VMM_PTE_PRESENT | VMM_PTE_WRITABLE
    call    _vmm_identity_map_range
    test    eax, eax
    jz      .fail_cleanup

.switch_cr3:
    ; Activate SwanOS-owned 4-level page tables
    mov     rax, [vmm_pml4_phys]
    mov     cr3, rax
    mov     eax, 1
    jmp     .epilogue

.fail_cleanup:
    xor     eax, eax
    mov     [vmm_pml4_phys], rax
    mov     [vmm_pt_pages], rax
    mov     [vmm_mapped_pages], rax
    mov     byte [vmm_nx_supported], al

.fail:
    xor     eax, eax

.epilogue:
    add     rsp, 0x20
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    ret

; vmm_get_pml4() -> uint64 [rax]
vmm_get_pml4:
    mov     rax, [vmm_pml4_phys]
    ret

; vmm_get_mapped_pages() -> uint64 [rax]
vmm_get_mapped_pages:
    mov     rax, [vmm_mapped_pages]
    ret

; vmm_get_pt_pages() -> uint64 [rax]
vmm_get_pt_pages:
    mov     rax, [vmm_pt_pages]
    ret
