; ============================================================================
; SwanOS - Physical Memory Manager (PMM)
; 4 KiB page frame bitmap allocator (bit 1 = used, bit 0 = free).
; Consumes only EfiConventionalMemory from the UEFI memory map; boot services
; regions remain reserved because the kernel still runs on the firmware stack.
;
; Maximum managed physical address is capped at 64 GiB (PMM_MAX_PHYS_ADDR),
; bounding the bitmap size to at most 2 MiB while guarding against overflowing
; or absurd firmware memory map descriptors.
; ============================================================================

PMM_PAGE_SIZE       equ 0x1000              ; 4 KiB frame size
PMM_PAGE_SHIFT      equ 12
PMM_LOW_MEM_END     equ 0x0000000000100000  ; Keep low 1 MiB reserved
PMM_MAX_PHYS_ADDR   equ 0x0000001000000000  ; 64 GiB hard cap (<= 2 MiB bitmap)

; Helper: image_get_bounds() -> rax = ImageBase, rdx = SizeOfImage
; Reads the PE32+ OptionalHeader.SizeOfImage from __ImageBase so callers
; cover all linked sections (.text, .rdata, .data, .bss, .reloc).
image_get_bounds:
    lea     rax, [__ImageBase]
    mov     ecx, [rax + 0x3C]           ; DOS header e_lfanew
    mov     edx, [rax + rcx + 24 + 56]  ; PE32+ OptionalHeader.SizeOfImage (offset 0x38)
    ret

; Helper: _pmm_clamp_conv_range(EFI_MEMORY_DESCRIPTOR *desc [rbx])
; Validates EfiConventionalMemory descriptor, clamps to [0, PMM_MAX_PHYS_ADDR),
; aligns start UP and end DOWN to 4 KiB.
; Returns rax = start, rdx = end (rdx = 0 if skipped/empty).
; Clobbers: rax, rcx, rdx, r8.
_pmm_clamp_conv_range:
    cmp     dword [rbx + EFI_MD_TYPE], EFI_CONVENTIONAL_MEMORY
    jne     .empty

    mov     rcx, [rbx + EFI_MD_NUM_PAGES]
    test    rcx, rcx
    jz      .empty

    mov     rax, [rbx + EFI_MD_PHYS_START]
    mov     r8, PMM_MAX_PHYS_ADDR
    cmp     rax, r8
    jae     .empty

    ; Clamp page count so phys_start + (num_pages << 12) <= PMM_MAX_PHYS_ADDR
    mov     rdx, r8
    sub     rdx, rax
    shr     rdx, PMM_PAGE_SHIFT
    cmp     rcx, rdx
    jbe     .pages_ok
    mov     rcx, rdx
.pages_ok:
    test    rcx, rcx
    jz      .empty

    shl     rcx, PMM_PAGE_SHIFT
    lea     rdx, [rax + rcx]

    ; Round start UP and end DOWN to 4 KiB so partial pages are never freed
    add     rax, PMM_PAGE_SIZE - 1
    and     rax, ~(PMM_PAGE_SIZE - 1)
    and     rdx, ~(PMM_PAGE_SIZE - 1)
    cmp     rdx, rax
    jbe     .empty
    ret

.empty:
    xor     eax, eax
    xor     edx, edx
    ret

; Helper: _pmm_calc_backbuf_size(BootInfo *info [r12]) -> uint64 bytes [rax]
_pmm_calc_backbuf_size:
    mov     eax, [r12 + BI_PPSL]
    mov     ecx, [r12 + BI_HEIGHT]
    imul    rax, rcx
    shl     rax, 2
    ret

; Helper: _pmm_range_end_sat(uint64 base [rax], uint64 size [rcx]) -> uint64 [rdx]
_pmm_range_end_sat:
    mov     rdx, rax
    add     rdx, rcx
    jnc     .ok
    mov     rdx, -1
.ok:
    ret

; Helper: _pmm_check_overlap(cand_s [rax], cand_e [rcx], res_s [r8], res_e [r9])
; Returns rdx = res_e if intervals overlap, 0 otherwise.
_pmm_check_overlap:
    cmp     rax, r9
    jae     .no
    cmp     r8, rcx
    jae     .no
    mov     rdx, r9
    ret
.no:
    xor     edx, edx
    ret

; Helper: _pmm_find_bitmap_slot(min_addr [rcx], bitmap_size [r8]) -> phys [rax]
; Scans descriptors in [r13, r14) with stride r15 for a 4 KiB-aligned
; EfiConventionalMemory span >= bitmap_size starting at >= min_addr that does
; not overlap the loaded image, GOP framebuffer, or back buffer.
; Uses r12 (BootInfo *). Returns 0 if no suitable region is found.
_pmm_find_bitmap_slot:
    push    rbx
    push    rsi
    push    rdi
    push    rbp
    sub     rsp, 0x28

    mov     rsi, rcx                    ; rsi = min_addr
    mov     rdi, r8                     ; rdi = bitmap_size
    mov     rbx, r13                    ; rbx = descriptor cursor

.desc_loop:
    mov     rax, r14
    sub     rax, rbx
    cmp     rax, r15
    jb      .not_found

    call    _pmm_clamp_conv_range       ; rax = start, rdx = end
    test    rdx, rdx
    jz      .next_desc

    cmp     rax, rsi
    jae     .start_ok
    mov     rax, rsi
.start_ok:
    mov     rbp, rdx                    ; rbp = region end

.try_cand:
    cmp     rbp, rax
    jbe     .next_desc
    mov     rcx, rbp
    sub     rcx, rax
    cmp     rcx, rdi
    jb      .next_desc                  ; remaining space < bitmap_size

    ; cand = [rax, rax + bitmap_size)
    lea     r10, [rax + rdi]            ; r10 = cand_end
    mov     r11, rax                    ; r11 = cand_start

    ; Check 1: loaded SwanOS image [__ImageBase, __ImageBase + SizeOfImage)
    call    image_get_bounds            ; rax = base, rdx = size
    mov     r8, rax
    lea     r9, [rax + rdx]
    and     r8, ~(PMM_PAGE_SIZE - 1)
    add     r9, PMM_PAGE_SIZE - 1
    and     r9, ~(PMM_PAGE_SIZE - 1)
    mov     rax, r11
    mov     rcx, r10
    call    _pmm_check_overlap
    test    rdx, rdx
    jnz     .advance_past

    ; Check 2: GOP framebuffer
    mov     r8, [r12 + BI_FB_BASE]
    mov     rcx, [r12 + BI_FB_SIZE]
    test    r8, r8
    jz      .check_backbuf
    test    rcx, rcx
    jz      .check_backbuf
    mov     rax, r8
    call    _pmm_range_end_sat          ; rdx = fb_end
    mov     r9, rdx
    and     r8, ~(PMM_PAGE_SIZE - 1)
    mov     rax, r9
    cmp     rax, -PMM_PAGE_SIZE
    ja      .fb_end_ok
    add     rax, PMM_PAGE_SIZE - 1
    and     rax, ~(PMM_PAGE_SIZE - 1)
.fb_end_ok:
    mov     r9, rax
    mov     rax, r11
    mov     rcx, r10
    call    _pmm_check_overlap
    test    rdx, rdx
    jnz     .advance_past

.check_backbuf:
    ; Check 3: allocated GOP back buffer
    mov     r8, [r12 + BI_BACKBUF_BASE]
    test    r8, r8
    jz      .found
    call    _pmm_calc_backbuf_size      ; rax = backbuf_size
    test    rax, rax
    jz      .found
    mov     rcx, rax
    mov     rax, r8
    call    _pmm_range_end_sat          ; rdx = backbuf_end
    mov     r9, rdx
    and     r8, ~(PMM_PAGE_SIZE - 1)
    mov     rax, r9
    cmp     rax, -PMM_PAGE_SIZE
    ja      .bb_end_ok
    add     rax, PMM_PAGE_SIZE - 1
    and     rax, ~(PMM_PAGE_SIZE - 1)
.bb_end_ok:
    mov     r9, rax
    mov     rax, r11
    mov     rcx, r10
    call    _pmm_check_overlap
    test    rdx, rdx
    jnz     .advance_past

.found:
    mov     rax, r11
    jmp     .epilogue

.advance_past:
    ; rdx = aligned end of overlapping reserved region
    mov     rax, rdx
    cmp     rax, r11
    jbe     .next_desc                  ; safety guard against non-progress
    jmp     .try_cand

.next_desc:
    add     rbx, r15
    jmp     .desc_loop

.not_found:
    xor     eax, eax

.epilogue:
    add     rsp, 0x28
    pop     rbp
    pop     rdi
    pop     rsi
    pop     rbx
    ret

; pmm_mark_range_free(uint64 base [rcx], uint64 size [rdx])
; Marks full 4 KiB frames completely contained in [base, base + size) as free.
; Updates pmm_free_pages and pmm_used_pages only on 1 -> 0 bit transitions.
pmm_mark_range_free:
    mov     r8, [pmm_bitmap_phys]
    test    r8, r8
    jz      .done
    test    rdx, rdx
    jz      .done

    mov     r9, [pmm_total_pages]
    mov     r10, r9
    shl     r10, PMM_PAGE_SHIFT         ; r10 = max_managed byte addr

    cmp     rcx, r10
    jae     .done

    ; end = min(sat_add(base, size), max_managed)
    mov     rax, rcx
    add     rax, rdx
    jnc     .no_ovf
    mov     rax, r10
.no_ovf:
    cmp     rax, r10
    jbe     .end_ok
    mov     rax, r10
.end_ok:
    ; Round start UP and end DOWN to page boundaries
    add     rcx, PMM_PAGE_SIZE - 1
    shr     rcx, PMM_PAGE_SHIFT         ; rcx = start_pfn
    shr     rax, PMM_PAGE_SHIFT         ; rax = end_pfn
    cmp     rcx, rax
    jae     .done
    cmp     rax, r9
    jbe     .loop
    mov     rax, r9

.loop:
    mov     r10, rcx
    shr     r10, 6                      ; qword index
    mov     r11d, ecx
    and     r11d, 63                    ; bit index
    btr     qword [r8 + r10 * 8], r11
    jnc     .next                       ; already free
    dec     qword [pmm_used_pages]
    inc     qword [pmm_free_pages]
.next:
    inc     rcx
    cmp     rcx, rax
    jb      .loop

.done:
    ret

; pmm_mark_range_used(uint64 base [rcx], uint64 size [rdx])
; Marks all 4 KiB frames overlapping [base, base + size) as used.
; Updates pmm_free_pages and pmm_used_pages only on 0 -> 1 bit transitions.
pmm_mark_range_used:
    mov     r8, [pmm_bitmap_phys]
    test    r8, r8
    jz      .done
    test    rdx, rdx
    jz      .done

    mov     r9, [pmm_total_pages]
    mov     r10, r9
    shl     r10, PMM_PAGE_SHIFT         ; r10 = max_managed byte addr

    cmp     rcx, r10
    jae     .done

    ; end = min(sat_add(base, size), max_managed)
    mov     rax, rcx
    add     rax, rdx
    jnc     .no_ovf
    mov     rax, r10
.no_ovf:
    cmp     rax, r10
    jbe     .end_ok
    mov     rax, r10
.end_ok:
    ; Round start DOWN and end UP to page boundaries
    shr     rcx, PMM_PAGE_SHIFT         ; rcx = start_pfn
    add     rax, PMM_PAGE_SIZE - 1
    shr     rax, PMM_PAGE_SHIFT         ; rax = end_pfn
    cmp     rcx, rax
    jae     .done
    cmp     rax, r9
    jbe     .loop
    mov     rax, r9

.loop:
    mov     r10, rcx
    shr     r10, 6                      ; qword index
    mov     r11d, ecx
    and     r11d, 63                    ; bit index
    bts     qword [r8 + r10 * 8], r11
    jc      .next                       ; already used
    inc     qword [pmm_used_pages]
    dec     qword [pmm_free_pages]
.next:
    inc     rcx
    cmp     rcx, rax
    jb      .loop

.done:
    ret

; pmm_init(BootInfo *info [rcx]) -> uint32 ok [eax]
; Builds the 4 KiB frame bitmap inside EfiConventionalMemory and reserves low
; memory, the loaded kernel image, framebuffer, back buffer, and bitmap itself.
; Returns 1 on success, 0 on failure.
pmm_init:
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0x20

    ; Clear PMM state so failure leaves it cleanly uninitialized
    xor     eax, eax
    mov     [pmm_bitmap_phys], rax
    mov     [pmm_bitmap_size], rax
    mov     [pmm_total_pages], rax
    mov     [pmm_used_pages], rax
    mov     [pmm_free_pages], rax
    mov     [pmm_search_hint], rax

    ; Validate BootInfo and memory map fields
    test    rcx, rcx
    jz      .fail
    mov     r12, rcx

    mov     rax, [r12 + BI_MMAP_BASE]
    test    rax, rax
    jz      .fail
    mov     rcx, [r12 + BI_MMAP_SIZE]
    mov     rdx, [r12 + BI_MMAP_DESC_SIZE]
    cmp     rdx, EFI_MD_MIN_SIZE
    jb      .fail
    cmp     rcx, rdx
    jb      .fail

    mov     r13, rax                    ; r13 = mmap_base
    add     rax, rcx
    jc      .fail                       ; guard mmap_base + mmap_size overflow
    mov     r14, rax                    ; r14 = mmap_end
    mov     r15, rdx                    ; r15 = desc_size

    ; Pass 1: find highest managed physical address across EfiConventionalMemory
    xor     rsi, rsi                    ; rsi = max_phys
    mov     rbx, r13
.pass1_loop:
    mov     rax, r14
    sub     rax, rbx
    cmp     rax, r15
    jb      .pass1_done

    call    _pmm_clamp_conv_range       ; rax = start, rdx = end
    cmp     rdx, rsi
    jbe     .pass1_next
    mov     rsi, rdx
.pass1_next:
    add     rbx, r15
    jmp     .pass1_loop

.pass1_done:
    shr     rsi, PMM_PAGE_SHIFT         ; rsi = total_pages
    test    rsi, rsi
    jz      .fail

    ; Compute page-aligned bitmap size: align_up(ceil(total_pages / 8), 4096)
    mov     rdi, rsi
    add     rdi, 7
    shr     rdi, 3                      ; raw bytes
    add     rdi, PMM_PAGE_SIZE - 1
    and     rdi, ~(PMM_PAGE_SIZE - 1)   ; rdi = bitmap_size (bytes, page-aligned)

    ; Pass 2: place bitmap in EfiConventionalMemory (prefer >= 1 MiB)
    mov     rcx, PMM_LOW_MEM_END
    mov     r8, rdi
    call    _pmm_find_bitmap_slot
    test    rax, rax
    jnz     .bitmap_placed

    ; Fallback: allow placement above page 0 if no >= 1 MiB region fits
    mov     rcx, PMM_PAGE_SIZE
    mov     r8, rdi
    call    _pmm_find_bitmap_slot
    test    rax, rax
    jz      .fail

.bitmap_placed:
    mov     [pmm_bitmap_phys], rax
    mov     [pmm_bitmap_size], rdi
    mov     [pmm_total_pages], rsi
    mov     [pmm_used_pages], rsi
    mov     qword [pmm_free_pages], 0

    ; Pass 3: fill entire bitmap with 0xFF (all frames initially used)
    push    rdi
    mov     rcx, rdi
    mov     rdi, rax
    shr     rcx, 3                      ; qword count (bitmap_size is 4 KiB aligned)
    mov     rax, -1
    cld
    rep     stosq
    pop     rdi

    ; Pass 4: mark EfiConventionalMemory regions free
    mov     rbx, r13
.pass4_loop:
    mov     rax, r14
    sub     rax, rbx
    cmp     rax, r15
    jb      .pass4_done

    call    _pmm_clamp_conv_range       ; rax = start, rdx = end
    test    rdx, rdx
    jz      .pass4_next

    mov     rcx, rax
    sub     rdx, rax                    ; size = end - start
    call    pmm_mark_range_free

.pass4_next:
    add     rbx, r15
    jmp     .pass4_loop

.pass4_done:
    ; Pass 5: explicitly re-mark critical regions as used
    ; 5a. Low memory [0x0, 0x100000) (frame 0, IVT, BDA, EBDA, legacy areas)
    xor     ecx, ecx
    mov     rdx, PMM_LOW_MEM_END
    call    pmm_mark_range_used

    ; 5b. Loaded SwanOS image [__ImageBase, __ImageBase + SizeOfImage)
    call    image_get_bounds            ; rax = base, rdx = size
    mov     rcx, rax
    call    pmm_mark_range_used

    ; 5c. GOP framebuffer
    mov     rcx, [r12 + BI_FB_BASE]
    mov     rdx, [r12 + BI_FB_SIZE]
    test    rcx, rcx
    jz      .reserve_backbuf
    test    rdx, rdx
    jz      .reserve_backbuf
    call    pmm_mark_range_used

.reserve_backbuf:
    ; 5d. Allocated GOP back buffer
    mov     rcx, [r12 + BI_BACKBUF_BASE]
    test    rcx, rcx
    jz      .reserve_bitmap
    call    _pmm_calc_backbuf_size
    test    rax, rax
    jz      .reserve_bitmap
    mov     rdx, rax
    call    pmm_mark_range_used

.reserve_bitmap:
    ; 5e. PMM bitmap pages themselves
    mov     rcx, [pmm_bitmap_phys]
    mov     rdx, [pmm_bitmap_size]
    call    pmm_mark_range_used

    ; Start allocations above low memory when within managed range
    mov     rax, PMM_LOW_MEM_END >> PMM_PAGE_SHIFT
    cmp     rax, [pmm_total_pages]
    jb      .set_hint
    xor     eax, eax
.set_hint:
    mov     [pmm_search_hint], rax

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
    pop     rdi
    pop     rsi
    pop     rbx
    ret

; pmm_alloc_page() -> uint64 phys_addr [rax]
; Allocates one free 4 KiB physical page frame and returns its aligned address,
; or 0 if out of memory / uninitialized.
pmm_alloc_page:
    mov     r8, [pmm_bitmap_phys]
    test    r8, r8
    jz      .oom
    cmp     qword [pmm_free_pages], 0
    je      .oom

    mov     r9, [pmm_total_pages]
    lea     r10, [r9 + 63]
    shr     r10, 6                      ; r10 = total qwords covering total_pages

    mov     r11, [pmm_search_hint]
    shr     r11, 6                      ; r11 = starting qword index
    cmp     r11, r10
    jb      .hint_ok
    xor     r11d, r11d
.hint_ok:
    mov     rcx, r11                    ; First pass: [hint_qword, qword_count)
.scan_tail:
    cmp     rcx, r10
    jae     .wrap
    mov     rax, [r8 + rcx * 8]
    cmp     rax, -1
    jne     .found_qword
    inc     rcx
    jmp     .scan_tail

.wrap:
    xor     ecx, ecx                    ; Second pass: [0, hint_qword)
.scan_head:
    cmp     rcx, r11
    jae     .oom
    mov     rax, [r8 + rcx * 8]
    cmp     rax, -1
    jne     .found_qword
    inc     rcx
    jmp     .scan_head

.found_qword:
    not     rax                         ; invert so free bits become 1
    bsf     rdx, rax                    ; lowest free bit in [0, 63]
    mov     rax, rcx
    shl     rax, 6
    add     rax, rdx                    ; rax = pfn
    cmp     rax, r9
    jae     .oom                        ; safety guard on trailing padding bits

    bts     qword [r8 + rcx * 8], rdx
    dec     qword [pmm_free_pages]
    inc     qword [pmm_used_pages]

    lea     rcx, [rax + 1]
    cmp     rcx, r9
    jb      .hint_save
    xor     ecx, ecx
.hint_save:
    mov     [pmm_search_hint], rcx

    shl     rax, PMM_PAGE_SHIFT
    ret

.oom:
    xor     eax, eax
    ret

; pmm_alloc_page_below(uint64 max_phys_exclusive [rcx]) -> uint64 phys_addr [rax]
; Allocates one free 4 KiB physical page strictly below max_phys_exclusive.
; Returns 0 if no free page exists below the limit.
pmm_alloc_page_below:
    mov     r8, [pmm_bitmap_phys]
    test    r8, r8
    jz      .oom_low
    cmp     qword [pmm_free_pages], 0
    je      .oom_low

    mov     r9, rcx
    shr     r9, PMM_PAGE_SHIFT          ; r9 = limit_pfn (exclusive)
    mov     rax, [pmm_total_pages]
    cmp     r9, rax
    jbe     .lim_ok
    mov     r9, rax
.lim_ok:
    test    r9, r9
    jz      .oom_low

    lea     r10, [r9 + 63]
    shr     r10, 6                      ; r10 = qword count covering [0, r9)
    xor     ecx, ecx
.scan_low:
    cmp     rcx, r10
    jae     .oom_low
    mov     rax, [r8 + rcx * 8]
    cmp     rax, -1
    jne     .found_low
    inc     rcx
    jmp     .scan_low

.found_low:
    not     rax
    bsf     rdx, rax
    mov     rax, rcx
    shl     rax, 6
    add     rax, rdx
    cmp     rax, r9
    jae     .oom_low

    bts     qword [r8 + rcx * 8], rdx
    dec     qword [pmm_free_pages]
    inc     qword [pmm_used_pages]

    shl     rax, PMM_PAGE_SHIFT
    ret

.oom_low:
    xor     eax, eax
    ret

; pmm_free_page(uint64 phys_addr [rcx])
; Frees a previously allocated 4 KiB physical page frame. Ignores null,
; misaligned, out-of-range, or already-free addresses (guards double-free).
pmm_free_page:
    mov     r8, [pmm_bitmap_phys]
    test    r8, r8
    jz      .done
    test    rcx, rcx
    jz      .done
    test    rcx, PMM_PAGE_SIZE - 1
    jnz     .done

    shr     rcx, PMM_PAGE_SHIFT         ; rcx = pfn
    cmp     rcx, [pmm_total_pages]
    jae     .done

    mov     rax, rcx
    shr     rax, 6                      ; qword index
    mov     edx, ecx
    and     edx, 63                     ; bit index
    btr     qword [r8 + rax * 8], rdx
    jnc     .done                       ; already free (ignore double-free)

    inc     qword [pmm_free_pages]
    dec     qword [pmm_used_pages]

    cmp     rcx, [pmm_search_hint]
    jae     .done
    mov     [pmm_search_hint], rcx

.done:
    ret

; pmm_get_total_pages() -> uint64 [rax]
pmm_get_total_pages:
    mov     rax, [pmm_total_pages]
    ret

; pmm_get_free_pages() -> uint64 [rax]
pmm_get_free_pages:
    mov     rax, [pmm_free_pages]
    ret

; pmm_get_used_pages() -> uint64 [rax]
pmm_get_used_pages:
    mov     rax, [pmm_used_pages]
    ret
