; ============================================================================
; SwanOS - 3D Spinning Cube Renderer (Pure x86-64 Assembly, SSE2 + x87)
; Back-face culled convex cube with directional shading, convex-quad scanline
; fill, crisp edge outlines, and dirty-rect double buffering.
; ============================================================================

COLOR_CUBE_EDGE     equ 0x00C6E2FF      ; Crisp ice-blue edge outline

; cube_init()
; Computes screen-relative layout and initializes rotation state.
cube_init:
    push    rbx
    sub     rsp, 0x20

    fninit

    ; min_dim = min(fb_width, fb_height)
    mov     eax, [fb_width]
    mov     ebx, [fb_height]
    cmp     eax, ebx
    cmova   eax, ebx
    mov     [cube_min_dim], eax

    ; focal = (float)min_dim * 0.56f
    cvtsi2ss xmm0, eax
    mulss   xmm0, [cube_focal_factor]
    movss   [cube_focal], xmm0

    ; box_half = (int)(min_dim * 0.275f)
    cvtsi2ss xmm0, eax
    mulss   xmm0, [cube_box_factor]
    cvttss2si ecx, xmm0
    mov     [cube_box_half], ecx

    ; cx = fb_width / 2
    mov     edx, [fb_width]
    shr     edx, 1
    mov     [cube_cx], edx

    ; cy = fb_height / 2 - (int)(min_dim * 0.06f)
    mov     edx, [fb_height]
    shr     edx, 1
    cvtsi2ss xmm0, eax
    mulss   xmm0, [cube_y_offset_factor]
    cvttss2si r8d, xmm0
    sub     edx, r8d
    mov     [cube_cy], edx

    ; Dirty rectangle around cube center
    mov     r8d, [cube_cx]
    sub     r8d, ecx
    mov     [cube_box_x], r8d
    mov     r8d, [cube_cy]
    sub     r8d, ecx
    mov     [cube_box_y], r8d
    shl     ecx, 1
    mov     [cube_box_size], ecx

    ; Text Y positioned cleanly below the dirty rectangle
    mov     edx, [cube_cy]
    add     edx, [cube_box_half]
    cvtsi2ss xmm0, eax
    mulss   xmm0, [cube_text_gap_factor]
    cvttss2si r8d, xmm0
    add     edx, r8d
    mov     [cube_text_y], edx

    ; Encode background and edge colors once
    mov     eax, COLOR_BG
    call    fb_encode_color
    mov     [cube_bg_encoded], eax

    mov     eax, COLOR_CUBE_EDGE
    call    fb_encode_color
    mov     [cube_edge_encoded], eax

    ; Starting 3/4 view angles
    mov     eax, [cube_init_ax]
    mov     [cube_ax], eax
    mov     eax, [cube_init_ay]
    mov     [cube_ay], eax
    mov     eax, [cube_init_az]
    mov     [cube_az], eax

    add     rsp, 0x20
    pop     rbx
    ret

; cube_sincos(float angle [xmm0]) -> sin [xmm0], cos [xmm1]
cube_sincos:
    movss   [cube_tmp_angle], xmm0
    fld     dword [cube_tmp_angle]
    fsincos
    fstp    dword [cube_tmp_cos]
    fstp    dword [cube_tmp_sin]
    movss   xmm0, [cube_tmp_sin]
    movss   xmm1, [cube_tmp_cos]
    ret

; cube_rotate_vec(float *src [rcx], float *dst [rdx])
; Applies Ry(ay) -> Rx(ax) -> Rz(az) using precomputed sin/cos globals.
cube_rotate_vec:
    movss   xmm0, [rcx]                 ; x
    movss   xmm1, [rcx + 4]             ; y
    movss   xmm2, [rcx + 8]             ; z

    ; 1. Rotate around Y: x1 = x*cy + z*sy, z1 = -x*sy + z*cy
    movss   xmm3, xmm0
    mulss   xmm3, [cube_cy_v]
    movss   xmm4, xmm2
    mulss   xmm4, [cube_sy_v]
    addss   xmm3, xmm4                  ; x1

    movss   xmm5, xmm2
    mulss   xmm5, [cube_cy_v]
    movss   xmm4, xmm0
    mulss   xmm4, [cube_sy_v]
    subss   xmm5, xmm4                  ; z1

    ; 2. Rotate around X: y2 = y1*cx - z1*sx, z2 = y1*sx + z1*cx
    movss   xmm0, xmm1
    mulss   xmm0, [cube_cx_v]
    movss   xmm4, xmm5
    mulss   xmm4, [cube_sx_v]
    subss   xmm0, xmm4                  ; y2

    movss   xmm2, xmm1
    mulss   xmm2, [cube_sx_v]
    movss   xmm4, xmm5
    mulss   xmm4, [cube_cx_v]
    addss   xmm2, xmm4                  ; z2

    ; 3. Rotate around Z: x3 = x1*cz - y2*sz, y3 = x1*sz + y2*cz
    movss   xmm1, xmm3
    mulss   xmm1, [cube_cz_v]
    movss   xmm4, xmm0
    mulss   xmm4, [cube_sz_v]
    subss   xmm1, xmm4                  ; x3

    mulss   xmm3, [cube_sz_v]
    mulss   xmm0, [cube_cz_v]
    addss   xmm0, xmm3                  ; y3

    movss   [rdx], xmm1
    movss   [rdx + 4], xmm0
    movss   [rdx + 8], xmm2
    ret

; cube_step_and_draw()
; Renders one full frame of the spinning cube and advances rotation angles.
cube_step_and_draw:
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0x30                   ; 16B aligned + shadow + 5th arg

    ; 1. Clear cube dirty rectangle in back buffer
    mov     ecx, [cube_box_x]
    mov     edx, [cube_box_y]
    mov     r8d, [cube_box_size]
    mov     r9d, [cube_box_size]
    mov     eax, [cube_bg_encoded]
    mov     [rsp + 0x20], eax
    call    fb_fill_rect

    ; 2. Precompute sin/cos for current angles
    movss   xmm0, [cube_ax]
    call    cube_sincos
    movss   [cube_sx_v], xmm0
    movss   [cube_cx_v], xmm1

    movss   xmm0, [cube_ay]
    call    cube_sincos
    movss   [cube_sy_v], xmm0
    movss   [cube_cy_v], xmm1

    movss   xmm0, [cube_az]
    call    cube_sincos
    movss   [cube_sz_v], xmm0
    movss   [cube_cz_v], xmm1

    ; 3. Rotate and project all 8 vertices
    xor     ebx, ebx
.vert_loop:
    lea     rcx, [cube_verts]
    lea     rax, [rbx + rbx * 2]        ; idx * 3
    lea     rcx, [rcx + rax * 4]        ; &cube_verts[idx]
    lea     rdx, [cube_tmp_vec]
    call    cube_rotate_vec

    ; z_cam = CUBE_DIST - z
    movss   xmm2, [cube_dist]
    subss   xmm2, [cube_tmp_vec + 8]
    ; inv_z = focal / z_cam
    movss   xmm3, [cube_focal]
    divss   xmm3, xmm2

    ; sx = cx + (int)(x * inv_z)
    movss   xmm0, [cube_tmp_vec]
    mulss   xmm0, xmm3
    cvttss2si eax, xmm0
    add     eax, [cube_cx]
    lea     rsi, [cube_px]
    mov     [rsi + rbx * 4], eax

    ; sy = cy - (int)(y * inv_z)  (flip Y-up -> Y-down)
    movss   xmm1, [cube_tmp_vec + 4]
    mulss   xmm1, xmm3
    cvttss2si eax, xmm1
    mov     edx, [cube_cy]
    sub     edx, eax
    lea     rsi, [cube_py]
    mov     [rsi + rbx * 4], edx

    inc     ebx
    cmp     ebx, 8
    jb      .vert_loop

    ; 4. Cull back faces and shade visible faces
    xor     ebx, ebx
.cull_loop:
    lea     rsi, [cube_faces]
    lea     rsi, [rsi + rbx * 4]
    movzx   r12d, byte [rsi]            ; i0
    movzx   r13d, byte [rsi + 1]        ; i1
    movzx   r14d, byte [rsi + 2]        ; i2

    lea     rdi, [cube_px]
    lea     r15, [cube_py]

    ; cross = (p1.x - p0.x)*(p2.y - p0.y) - (p1.y - p0.y)*(p2.x - p0.x)
    mov     eax, [rdi + r13 * 4]
    sub     eax, [rdi + r12 * 4]        ; p1.x - p0.x
    mov     ecx, [r15 + r14 * 4]
    sub     ecx, [r15 + r12 * 4]        ; p2.y - p0.y
    imul    eax, ecx

    mov     edx, [r15 + r13 * 4]
    sub     edx, [r15 + r12 * 4]        ; p1.y - p0.y
    mov     ecx, [rdi + r14 * 4]
    sub     ecx, [rdi + r12 * 4]        ; p2.x - p0.x
    imul    edx, ecx

    sub     eax, edx                    ; negative => front-facing
    lea     rsi, [cube_face_vis]
    jge     .face_hidden
    mov     byte [rsi + rbx], 1

    ; Rotate face normal and compute directional diffuse lighting
    lea     rcx, [cube_normals]
    lea     rax, [rbx + rbx * 2]
    lea     rcx, [rcx + rax * 4]
    lea     rdx, [cube_tmp_vec]
    call    cube_rotate_vec

    ; dot = nx*lx + ny*ly + nz*lz
    movss   xmm0, [cube_tmp_vec]
    mulss   xmm0, [cube_light_x]
    movss   xmm1, [cube_tmp_vec + 4]
    mulss   xmm1, [cube_light_y]
    addss   xmm0, xmm1
    movss   xmm1, [cube_tmp_vec + 8]
    mulss   xmm1, [cube_light_z]
    addss   xmm0, xmm1

    ; Clamp diffuse to [0.0, 1.0]
    xorps   xmm1, xmm1
    maxss   xmm0, xmm1
    movss   xmm1, [cube_one]
    minss   xmm0, xmm1

    ; Interpolate RGB from deep slate-blue (#1C3052) to sky-blue (#62AEFA)
    ; R: 28 + 70 * diffuse
    movss   xmm1, xmm0
    mulss   xmm1, [cube_delta_r]
    addss   xmm1, [cube_base_r]
    cvttss2si r8d, xmm1

    ; G: 48 + 126 * diffuse
    movss   xmm1, xmm0
    mulss   xmm1, [cube_delta_g]
    addss   xmm1, [cube_base_g]
    cvttss2si r9d, xmm1

    ; B: 82 + 168 * diffuse
    movss   xmm1, xmm0
    mulss   xmm1, [cube_delta_b]
    addss   xmm1, [cube_base_b]
    cvttss2si r10d, xmm1

    mov     eax, r8d
    shl     eax, 16
    shl     r9d, 8
    or      eax, r9d
    or      eax, r10d
    call    fb_encode_color
    lea     rsi, [cube_face_color]
    mov     [rsi + rbx * 4], eax
    jmp     .cull_next

.face_hidden:
    mov     byte [rsi + rbx], 0
.cull_next:
    inc     ebx
    cmp     ebx, 6
    jb      .cull_loop

    ; 5. Pass 1: Fill visible convex quads
    xor     ebx, ebx
.fill_loop:
    lea     rsi, [cube_face_vis]
    cmp     byte [rsi + rbx], 0
    je      .fill_next

    mov     ecx, ebx
    lea     rsi, [cube_face_color]
    mov     edx, [rsi + rbx * 4]
    call    cube_fill_face

.fill_next:
    inc     ebx
    cmp     ebx, 6
    jb      .fill_loop

    ; 6. Pass 2: Draw crisp edge outlines for all visible faces
    xor     ebx, ebx
.edge_face_loop:
    lea     rsi, [cube_face_vis]
    cmp     byte [rsi + rbx], 0
    je      .edge_face_next

    xor     r12d, r12d                  ; edge 0..3
.edge_loop:
    lea     rsi, [cube_faces]
    lea     rsi, [rsi + rbx * 4]
    movzx   r13d, byte [rsi + r12]      ; a index
    mov     eax, r12d
    inc     eax
    and     eax, 3
    movzx   r14d, byte [rsi + rax]      ; b index

    lea     rdi, [cube_px]
    lea     r15, [cube_py]
    mov     ecx, [rdi + r13 * 4]        ; x0
    mov     edx, [r15 + r13 * 4]        ; y0
    mov     r8d, [rdi + r14 * 4]        ; x1
    mov     r9d, [r15 + r14 * 4]        ; y1
    mov     eax, [cube_edge_encoded]
    mov     [rsp + 0x20], eax
    call    fb_draw_line

    inc     r12d
    cmp     r12d, 4
    jb      .edge_loop

.edge_face_next:
    inc     ebx
    cmp     ebx, 6
    jb      .edge_face_loop

    ; 7. Present dirty rectangle to visible framebuffer
    mov     ecx, [cube_box_x]
    mov     edx, [cube_box_y]
    mov     r8d, [cube_box_size]
    mov     r9d, [cube_box_size]
    call    fb_blit_rect

    ; 8. Advance rotation angles
    movss   xmm0, [cube_ax]
    addss   xmm0, [cube_step_ax]
    movss   [cube_ax], xmm0

    movss   xmm0, [cube_ay]
    addss   xmm0, [cube_step_ay]
    movss   [cube_ay], xmm0

    movss   xmm0, [cube_az]
    addss   xmm0, [cube_step_az]
    movss   [cube_az], xmm0

    add     rsp, 0x30
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    ret

; cube_fill_face(uint32 face_idx [ecx], uint32 encoded_color [edx])
; Scanline convex-quad rasterizer using min/max edge intersections.
cube_fill_face:
    push    rbp
    push    rbx
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0x48                   ; locals + 16B aligned shadow space

    mov     r15d, edx                   ; encoded color

    ; Load 4 screen vertices onto stack locals:
    ; [rsp+0x20..0x2F] = qx[4] (int32), [rsp+0x30..0x3F] = qy[4] (int32)
    lea     rsi, [cube_faces]
    lea     rsi, [rsi + rcx * 4]
    lea     rdi, [cube_px]
    lea     r10, [cube_py]

    mov     r12d, 0x7FFFFFFF            ; min_y
    mov     r13d, -0x7FFFFFFF           ; max_y

    xor     ebx, ebx
.load_v:
    movzx   eax, byte [rsi + rbx]
    mov     ecx, [rdi + rax * 4]        ; px
    mov     edx, [r10 + rax * 4]        ; py
    mov     [rsp + 0x20 + rbx * 4], ecx
    mov     [rsp + 0x30 + rbx * 4], edx
    cmp     edx, r12d
    cmovl   r12d, edx
    cmp     edx, r13d
    cmovg   r13d, edx
    inc     ebx
    cmp     ebx, 4
    jb      .load_v

    ; Clamp vertical scanline range to [0, fb_height - 1]
    test    r12d, r12d
    jns     .miny_ok
    xor     r12d, r12d
.miny_ok:
    mov     eax, [fb_height]
    dec     eax
    cmp     r13d, eax
    cmovg   r13d, eax
    cmp     r12d, r13d
    jg      .done

    mov     ebp, r12d                   ; current scanline y
.scan_y:
    mov     r12d, 0x7FFFFFFF            ; x_min
    mov     r14d, -0x7FFFFFFF           ; x_max

    xor     ebx, ebx                    ; edge 0..3
.edge_it:
    mov     eax, ebx
    inc     eax
    and     eax, 3

    mov     r8d, [rsp + 0x20 + rbx * 4] ; ax
    mov     r9d, [rsp + 0x30 + rbx * 4] ; ay
    mov     r10d, [rsp + 0x20 + rax * 4] ; bx
    mov     r11d, [rsp + 0x30 + rax * 4] ; by

    ; Determine y_lo and y_hi
    mov     ecx, r9d
    mov     edx, r11d
    cmp     ecx, edx
    jle     .y_ord
    xchg    ecx, edx
.y_ord:
    cmp     ebp, ecx
    jl      .next_edge
    cmp     ebp, edx
    jg      .next_edge

    ; Horizontal edge: include both endpoints
    cmp     r9d, r11d
    jne     .sloped
    cmp     r8d, r12d
    cmovl   r12d, r8d
    cmp     r8d, r14d
    cmovg   r14d, r8d
    cmp     r10d, r12d
    cmovl   r12d, r10d
    cmp     r10d, r14d
    cmovg   r14d, r10d
    jmp     .next_edge

.sloped:
    ; x = ax + ((y - ay) * (bx - ax)) / (by - ay)  (64-bit safe)
    mov     eax, ebp
    sub     eax, r9d
    movsxd  rax, eax
    mov     ecx, r10d
    sub     ecx, r8d
    movsxd  rcx, ecx
    imul    rax, rcx

    mov     ecx, r11d
    sub     ecx, r9d
    movsxd  rcx, ecx
    cqo
    idiv    rcx
    add     eax, r8d

    cmp     eax, r12d
    cmovl   r12d, eax
    cmp     eax, r14d
    cmovg   r14d, eax

.next_edge:
    inc     ebx
    cmp     ebx, 4
    jb      .edge_it

    cmp     r12d, r14d
    jg      .next_y

    mov     ecx, r12d
    mov     edx, r14d
    mov     r8d, ebp
    mov     r9d, r15d
    call    fb_fill_hline

.next_y:
    inc     ebp
    cmp     ebp, r13d
    jle     .scan_y

.done:
    add     rsp, 0x48
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbx
    pop     rbp
    ret
