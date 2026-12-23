; ============================================================================
; SwanOS - Linear Framebuffer Driver (GOP)
; Double-buffered pixel, line, span, rect, and scaled bitmap text drawing.
; ============================================================================

FONT_W          equ 8
FONT_H          equ 8
FONT_SCALE      equ 2
CHAR_ADVANCE_X  equ (FONT_W * FONT_SCALE + 2)
CHAR_ADVANCE_Y  equ (FONT_H * FONT_SCALE + 6)

; fb_init(BootInfo *info [rcx])
fb_init:
    mov     rax, [rcx + BI_FB_BASE]
    mov     [fb_front], rax
    mov     rdx, [rcx + BI_BACKBUF_BASE]
    mov     [fb_backbuf], rdx
    test    rdx, rdx
    cmovnz  rax, rdx                    ; Render into back buffer when available
    mov     [fb_base], rax

    mov     eax, [rcx + BI_WIDTH]
    mov     [fb_width], eax
    mov     eax, [rcx + BI_HEIGHT]
    mov     [fb_height], eax
    mov     eax, [rcx + BI_PPSL]
    mov     [fb_ppsl], eax
    mov     eax, [rcx + BI_PIXEL_FORMAT]
    mov     [fb_pixel_format], eax
    mov     dword [fb_cursor_x], 0
    mov     dword [fb_cursor_y], 0
    mov     dword [fb_margin_x], 0
    ret

; fb_set_cursor(uint32 x [ecx], uint32 y [edx])
fb_set_cursor:
    mov     [fb_cursor_x], ecx
    mov     [fb_cursor_y], edx
    mov     [fb_margin_x], ecx
    ret

; fb_get_width() -> uint32 [eax]
fb_get_width:
    mov     eax, [fb_width]
    ret

; fb_get_height() -> uint32 [eax]
fb_get_height:
    mov     eax, [fb_height]
    ret

; fb_get_front() -> uint64 [rax]
fb_get_front:
    mov     rax, [fb_front]
    ret

; fb_get_backbuf() -> uint64 [rax]
fb_get_backbuf:
    mov     rax, [fb_backbuf]
    ret

; fb_get_ppsl() -> uint32 [eax]
fb_get_ppsl:
    mov     eax, [fb_ppsl]
    ret

; fb_get_pixel_format() -> uint32 [eax]
fb_get_pixel_format:
    mov     eax, [fb_pixel_format]
    ret

; fb_encode_color(uint32 rgb [eax]) -> uint32 encoded [eax]
; Converts 0x00RRGGBB into the active GOP framebuffer pixel layout.
fb_encode_color:
    cmp     dword [fb_pixel_format], GOP_FMT_RGBX_8BIT
    jne     .done                       ; BGRX (1) matches 0x00RRGGBB in LE
    ; RGBX (0): swap red (bits 16..23) and blue (bits 0..7)
    mov     r11d, eax
    shr     r11d, 16
    and     r11d, 0xFF                  ; R -> low byte
    mov     r10d, eax
    and     r10d, 0xFF
    shl     r10d, 16                    ; B -> byte 2
    and     eax, 0x0000FF00             ; keep G
    or      eax, r11d
    or      eax, r10d
.done:
    ret

; fb_clear(uint32 rgb [ecx])
fb_clear:
    push    rbx
    push    rdi

    mov     eax, ecx
    call    fb_encode_color
    mov     ebx, eax

    mov     rdi, [fb_base]
    mov     eax, [fb_ppsl]
    mov     ecx, [fb_height]
    imul    rax, rcx                    ; total pixels (ppsl * height)
    mov     rcx, rax
    mov     eax, ebx
    cld
    rep     stosd

    pop     rdi
    pop     rbx
    ret

; fb_present()
; Copies the entire back buffer to the visible GOP framebuffer.
fb_present:
    push    rsi
    push    rdi

    mov     rsi, [fb_backbuf]
    test    rsi, rsi
    jz      .done

    mov     rdi, [fb_front]
    mov     eax, [fb_ppsl]
    mov     ecx, [fb_height]
    imul    rax, rcx                    ; total dwords
    mov     rcx, rax
    shr     rcx, 1                      ; copy qwords for speed
    cld
    rep     movsq
    test    al, 1
    jz      .done
    movsd
.done:
    pop     rdi
    pop     rsi
    ret

; fb_blit_rect(int32 x [ecx], int32 y [edx], int32 w [r8d], int32 h [r9d])
; Copies a clipped rectangle from back buffer to the visible GOP framebuffer.
fb_blit_rect:
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13

    mov     rax, [fb_backbuf]
    test    rax, rax
    jz      .done

    ; Compute clipped [x0..x1) and [y0..y1)
    mov     r10d, ecx                   ; x0
    add     r8d, ecx                    ; x1
    mov     r11d, edx                   ; y0
    add     r9d, edx                    ; y1

    test    r10d, r10d
    jns     .x0_ok
    xor     r10d, r10d
.x0_ok:
    test    r11d, r11d
    jns     .y0_ok
    xor     r11d, r11d
.y0_ok:
    mov     eax, [fb_width]
    cmp     r8d, eax
    cmovg   r8d, eax
    mov     eax, [fb_height]
    cmp     r9d, eax
    cmovg   r9d, eax

    sub     r8d, r10d                   ; clipped width
    jle     .done
    sub     r9d, r11d                   ; clipped height
    jle     .done

    mov     ebx, [fb_ppsl]              ; stride in pixels
    mov     eax, ebx
    imul    rax, r11
    add     rax, r10
    shl     rax, 2                      ; starting byte offset

    mov     rsi, [fb_backbuf]
    add     rsi, rax
    mov     rdi, [fb_front]
    add     rdi, rax

    mov     r12d, r8d                   ; row width in dwords
    mov     r13d, ebx
    shl     r13, 2                      ; row stride in bytes
    cld
.row:
    push    rsi
    push    rdi
    mov     ecx, r12d
    rep     movsd
    pop     rdi
    pop     rsi
    add     rsi, r13
    add     rdi, r13
    dec     r9d
    jnz     .row

.done:
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    ret

; fb_put_pixel(uint32 x [ecx], uint32 y [edx], uint32 encoded_color [r8d])
fb_put_pixel:
    cmp     ecx, [fb_width]
    jae     .out
    cmp     edx, [fb_height]
    jae     .out

    mov     eax, [fb_ppsl]
    imul    rax, rdx
    add     rax, rcx
    mov     r9, [fb_base]
    mov     [r9 + rax * 4], r8d
.out:
    ret

; fb_fill_hline(int32 x0 [ecx], int32 x1 [edx], int32 y [r8d], uint32 encoded [r9d])
; Fills inclusive horizontal span [x0..x1] at scanline y in active buffer.
fb_fill_hline:
    push    rdi

    cmp     r8d, 0
    jl      .done
    cmp     r8d, [fb_height]
    jge     .done

    ; Ensure x0 <= x1
    cmp     ecx, edx
    jle     .ordered
    xchg    ecx, edx
.ordered:
    ; Clip to [0, fb_width - 1]
    cmp     edx, 0
    jl      .done
    mov     eax, [fb_width]
    dec     eax
    cmp     ecx, eax
    jg      .done

    test    ecx, ecx
    jns     .x0_ok
    xor     ecx, ecx
.x0_ok:
    cmp     edx, eax
    cmovg   edx, eax

    ; count = x1 - x0 + 1
    sub     edx, ecx
    inc     edx

    mov     eax, [fb_ppsl]
    movsxd  r8, r8d
    imul    rax, r8
    movsxd  rcx, ecx
    add     rax, rcx
    mov     rdi, [fb_base]
    lea     rdi, [rdi + rax * 4]

    mov     ecx, edx
    mov     eax, r9d
    cld
    rep     stosd

.done:
    pop     rdi
    ret

; fb_fill_rect(int32 x [ecx], int32 y [edx], int32 w [r8d], int32 h [r9d], uint32 encoded [[rsp+0x28]])
fb_fill_rect:
    mov     r10d, [rsp + 0x28]          ; encoded color (5th Win64 arg)

    push    rbx
    push    rdi
    push    r12
    push    r13

    mov     eax, ecx                    ; x0
    add     r8d, ecx                    ; x1
    mov     r11d, edx                   ; y0
    add     r9d, edx                    ; y1

    test    eax, eax
    jns     .x0_ok
    xor     eax, eax
.x0_ok:
    test    r11d, r11d
    jns     .y0_ok
    xor     r11d, r11d
.y0_ok:
    mov     ebx, [fb_width]
    cmp     r8d, ebx
    cmovg   r8d, ebx
    mov     ebx, [fb_height]
    cmp     r9d, ebx
    cmovg   r9d, ebx

    sub     r8d, eax                    ; clipped width
    jle     .done
    sub     r9d, r11d                   ; clipped height
    jle     .done

    mov     r12d, r8d                   ; row width
    mov     r13d, [fb_ppsl]
    mov     ebx, r13d
    imul    rbx, r11
    add     rbx, rax
    mov     rdi, [fb_base]
    lea     rdi, [rdi + rbx * 4]
    shl     r13, 2                      ; stride in bytes
    mov     eax, r10d                   ; encoded color
    cld
.row:
    push    rdi
    mov     ecx, r12d
    rep     stosd
    pop     rdi
    add     rdi, r13
    dec     r9d
    jnz     .row

.done:
    pop     r13
    pop     r12
    pop     rdi
    pop     rbx
    ret

; fb_draw_line(int32 x0 [ecx], int32 y0 [edx], int32 x1 [r8d], int32 y1 [r9d], uint32 encoded [[rsp+0x28]])
; Integer Bresenham line rasterizer.
fb_draw_line:
    mov     r10d, [rsp + 0x28]          ; encoded color (5th Win64 arg)

    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15

    mov     r12d, ecx                   ; x
    mov     r13d, edx                   ; y
    mov     r14d, r8d                   ; x1
    mov     r15d, r9d                   ; y1
    mov     ebx, r10d                   ; encoded color

    ; dx = abs(x1 - x0), sx = (x0 < x1) ? 1 : -1
    mov     eax, r14d
    sub     eax, r12d
    mov     esi, 1
    jge     .dx_pos
    neg     eax
    mov     esi, -1
.dx_pos:
    mov     r8d, eax                    ; dx

    ; dy = -abs(y1 - y0), sy = (y0 < y1) ? 1 : -1
    mov     eax, r15d
    sub     eax, r13d
    mov     edi, 1
    jge     .dy_pos
    neg     eax
    mov     edi, -1
.dy_pos:
    neg     eax
    mov     r9d, eax                    ; dy (negative)

    ; err = dx + dy
    mov     r11d, r8d
    add     r11d, r9d

    ; Keep copies of color/dx/dy across plot helper
.loop:
    ; Inline clipped pixel write
    cmp     r12d, [fb_width]
    jae     .skip_px
    cmp     r13d, [fb_height]
    jae     .skip_px
    mov     eax, [fb_ppsl]
    movsxd  rcx, r13d
    imul    rax, rcx
    movsxd  rcx, r12d
    add     rax, rcx
    mov     r10, [fb_base]
    mov     [r10 + rax * 4], ebx
.skip_px:
    cmp     r12d, r14d
    jne     .step
    cmp     r13d, r15d
    je      .done
.step:
    mov     eax, r11d
    add     eax, eax                    ; e2 = 2 * err
    cmp     eax, r9d                    ; if e2 >= dy
    jl      .check_y
    add     r11d, r9d
    add     r12d, esi
.check_y:
    cmp     eax, r8d                    ; if e2 <= dx
    jg      .loop
    add     r11d, r8d
    add     r13d, edi
    jmp     .loop

.done:
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    ret

; fb_draw_char_scaled(uint8 ch [cl], int32 x [edx], int32 y [r8d], uint32 encoded [r9d], uint32 scale [[rsp+0x28]])
fb_draw_char_scaled:
    mov     eax, [rsp + 0x28]           ; scale (5th Win64 arg)

    push    rbp
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0x38                   ; 16B aligned for fb_fill_rect calls

    mov     ebp, eax                    ; scale
    movzx   eax, cl
    cmp     eax, 0x20
    jb      .fallback
    cmp     eax, 0x7E
    jbe     .lookup
.fallback:
    mov     eax, '?'
.lookup:
    sub     eax, 0x20
    lea     rsi, [font_8x8]
    lea     rsi, [rsi + rax * 8]

    mov     r12d, edx                   ; base x
    mov     r13d, r8d                   ; base y
    mov     r14d, r9d                   ; encoded color

    xor     ebx, ebx                    ; row 0..7
.row_loop:
    movzx   r15d, byte [rsi + rbx]
    xor     edi, edi                    ; col 0..7
.col_loop:
    test    r15b, 0x01
    jz      .next_col

    mov     ecx, edi
    imul    ecx, ebp
    add     ecx, r12d

    mov     edx, ebx
    imul    edx, ebp
    add     edx, r13d

    mov     r8d, ebp
    mov     r9d, ebp
    mov     [rsp + 0x20], r14d
    call    fb_fill_rect

.next_col:
    shr     r15b, 1
    inc     edi
    cmp     edi, FONT_W
    jb      .col_loop

    inc     ebx
    cmp     ebx, FONT_H
    jb      .row_loop

    add     rsp, 0x38
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    pop     rbp
    ret

; fb_draw_char(uint8 ch [cl], uint32 x [edx], uint32 y [r8d], uint32 encoded_color [r9d])
fb_draw_char:
    sub     rsp, 0x38
    mov     dword [rsp + 0x20], FONT_SCALE
    call    fb_draw_char_scaled
    add     rsp, 0x38
    ret

; fb_print(const char *str [rcx], uint32 rgb [edx])
fb_print:
    push    rbx
    push    rsi
    push    r12
    sub     rsp, 0x20

    mov     rsi, rcx
    mov     eax, edx
    call    fb_encode_color
    mov     r12d, eax

.next:
    movzx   ebx, byte [rsi]
    test    bl, bl
    jz      .done
    inc     rsi

    cmp     bl, 10                      ; '\n'
    je      .newline

    mov     eax, [fb_cursor_x]
    add     eax, CHAR_ADVANCE_X
    cmp     eax, [fb_width]
    jbe     .draw
    mov     eax, [fb_margin_x]
    mov     [fb_cursor_x], eax
    add     dword [fb_cursor_y], CHAR_ADVANCE_Y

.draw:
    mov     cl, bl
    mov     edx, [fb_cursor_x]
    mov     r8d, [fb_cursor_y]
    mov     r9d, r12d
    call    fb_draw_char
    add     dword [fb_cursor_x], CHAR_ADVANCE_X
    jmp     .next

.newline:
    mov     eax, [fb_margin_x]
    mov     [fb_cursor_x], eax
    add     dword [fb_cursor_y], CHAR_ADVANCE_Y
    jmp     .next

.done:
    add     rsp, 0x20
    pop     r12
    pop     rsi
    pop     rbx
    ret

; fb_print_centered(const char *str [rcx], int32 y [edx], uint32 rgb [r8d], uint32 scale [r9d])
; Measures string length and draws it horizontally centered at scanline y.
fb_print_centered:
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0x30

    mov     rsi, rcx                    ; str
    mov     r13d, edx                   ; y
    mov     eax, r8d                    ; rgb
    mov     r14d, r9d                   ; scale
    call    fb_encode_color
    mov     r12d, eax                   ; encoded color

    ; Count characters
    xor     ebx, ebx
.len_loop:
    cmp     byte [rsi + rbx], 0
    je      .len_done
    inc     ebx
    jmp     .len_loop
.len_done:
    test    ebx, ebx
    jz      .done

    ; advance = FONT_W * scale + scale
    mov     r15d, FONT_W
    imul    r15d, r14d
    add     r15d, r14d

    ; total_w = count * advance - scale
    mov     eax, ebx
    imul    eax, r15d
    sub     eax, r14d

    ; start_x = (fb_width - total_w) / 2
    mov     edi, [fb_width]
    sub     edi, eax
    sar     edi, 1

.draw_loop:
    movzx   ecx, byte [rsi]
    test    cl, cl
    jz      .done
    inc     rsi

    mov     edx, edi
    mov     r8d, r13d
    mov     r9d, r12d
    mov     [rsp + 0x20], r14d
    call    fb_draw_char_scaled
    add     edi, r15d
    jmp     .draw_loop

.done:
    add     rsp, 0x30
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    ret
