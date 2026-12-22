; ============================================================================
; SwanOS - Linear Framebuffer Driver (GOP)
; Draws pixels and scaled 8x8 bitmap text directly to video memory.
; ============================================================================

FONT_W          equ 8
FONT_H          equ 8
FONT_SCALE      equ 2
CHAR_ADVANCE_X  equ (FONT_W * FONT_SCALE + 2)
CHAR_ADVANCE_Y  equ (FONT_H * FONT_SCALE + 6)

; fb_init(BootInfo *info [rcx])
fb_init:
    mov     rax, [rcx + BI_FB_BASE]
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
    mov     ebx, eax                    ; encoded pixel value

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

; fb_draw_char(uint8 ch [cl], uint32 x [edx], uint32 y [r8d], uint32 encoded_color [r9d])
fb_draw_char:
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15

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
    lea     rsi, [rsi + rax * 8]        ; pointer to 8-byte glyph

    mov     r12d, edx                   ; base x
    mov     r13d, r8d                   ; base y
    mov     r14d, r9d                   ; encoded color

    xor     ebx, ebx                    ; row 0..7
.row_loop:
    movzx   r15d, byte [rsi + rbx]      ; glyph row bits (LSB = left)
    xor     edi, edi                    ; col 0..7
.col_loop:
    test    r15b, 0x01
    jz      .next_col

    ; Draw FONT_SCALE x FONT_SCALE block for this set bit
    xor     r10d, r10d                  ; sy
.sy_loop:
    xor     r11d, r11d                  ; sx
.sx_loop:
    mov     ecx, edi
    imul    ecx, FONT_SCALE
    add     ecx, r12d
    add     ecx, r11d

    mov     edx, ebx
    imul    edx, FONT_SCALE
    add     edx, r13d
    add     edx, r10d

    mov     r8d, r14d
    call    fb_put_pixel

    inc     r11d
    cmp     r11d, FONT_SCALE
    jb      .sx_loop

    inc     r10d
    cmp     r10d, FONT_SCALE
    jb      .sy_loop

.next_col:
    shr     r15b, 1
    inc     edi
    cmp     edi, FONT_W
    jb      .col_loop

    inc     ebx
    cmp     ebx, FONT_H
    jb      .row_loop

    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    ret

; fb_print(const char *str [rcx], uint32 rgb [edx])
fb_print:
    push    rbx
    push    rsi
    push    r12

    mov     rsi, rcx
    mov     eax, edx
    call    fb_encode_color
    mov     r12d, eax                   ; encoded color

.next:
    movzx   ebx, byte [rsi]
    test    bl, bl
    jz      .done
    inc     rsi

    cmp     bl, 10                      ; '\n'
    je      .newline

    ; Wrap to next line if glyph would overflow screen width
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
    pop     r12
    pop     rsi
    pop     rbx
    ret
