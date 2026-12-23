; ============================================================================
; SwanOS - Interrupt Descriptor Table (IDT) and CPU Exception Handlers
; Installs 64-bit interrupt gates for vectors 0..255, with full register
; dumps over COM1 serial and the GOP framebuffer on CPU exceptions (0..31).
; ============================================================================

IDT_ENTRIES         equ 256
IDT_ENTRY_SIZE      equ 16
IDT_SIZE            equ (IDT_ENTRIES * IDT_ENTRY_SIZE)
IDT_TYPE_INT_GATE   equ 0x8E            ; Present, DPL=0, 64-bit interrupt gate

EXC_NAME_STRIDE     equ 24
EXC_BG_COLOR        equ 0x001A0C10      ; Dark crimson-slate panic background
EXC_TITLE_COLOR     equ 0x00FF6B6B      ; Highlighted error header
EXC_TEXT_COLOR      equ 0x00F2F5F9      ; Crisp off-white register dump

; InterruptFrame offsets on stack when exception_handler(frame [rcx]) runs
IF_RAX              equ 0x00
IF_RBX              equ 0x08
IF_RCX              equ 0x10
IF_RDX              equ 0x18
IF_RBP              equ 0x20
IF_RSI              equ 0x28
IF_RDI              equ 0x30
IF_R8               equ 0x38
IF_R9               equ 0x40
IF_R10              equ 0x48
IF_R11              equ 0x50
IF_R12              equ 0x58
IF_R13              equ 0x60
IF_R14              equ 0x68
IF_R15              equ 0x70
IF_VECTOR           equ 0x78
IF_ERROR            equ 0x80
IF_RIP              equ 0x88
IF_CS               equ 0x90
IF_RFLAGS           equ 0x98
IF_RSP              equ 0xA0
IF_SS               equ 0xA8

; Stub macros: push a dummy error code on vectors that do not push one
%macro ISR_NOERR 1
isr_stub_%1:
    push    qword 0
    push    qword %1
    jmp     isr_common_stub
%endmacro

%macro ISR_ERR 1
isr_stub_%1:
    push    qword %1
    jmp     isr_common_stub
%endmacro

; idt_set_gate(uint32 vec [ecx], void *handler [rdx], uint8 ist [r8b], uint8 attr [r9b])
idt_set_gate:
    lea     rax, [idt_table]
    movzx   ecx, cl
    shl     ecx, 4                      ; offset = vec * 16
    add     rax, rcx

    mov     word [rax + 0], dx                  ; offset[15:0]
    mov     word [rax + 2], GDT_KERNEL_CODE     ; selector
    mov     byte [rax + 4], r8b                 ; IST index (0..7)
    mov     byte [rax + 5], r9b                 ; type & attributes
    shr     rdx, 16
    mov     word [rax + 6], dx                  ; offset[31:16]
    shr     rdx, 16
    mov     dword [rax + 8], edx                ; offset[63:32]
    mov     dword [rax + 12], 0                 ; reserved
    ret

; idt_init()
; Populates all 256 IDT gates dynamically (position-independent) and loads IDTR.
idt_init:
    sub     rsp, 0x28

    ; Default handler for vectors 32..255 (safe iretq)
    mov     ebx, 32
.fill_default:
    mov     ecx, ebx
    lea     rdx, [isr_default]
    xor     r8d, r8d
    mov     r9d, IDT_TYPE_INT_GATE
    call    idt_set_gate
    inc     ebx
    cmp     ebx, IDT_ENTRIES
    jb      .fill_default

    ; CPU exception stubs (vectors 0..31); #DF (8) uses IST1
%assign i 0
%rep 32
    mov     ecx, i
    lea     rdx, [isr_stub_%+i]
    %if i == 8
        mov     r8d, 1
    %else
        xor     r8d, r8d
    %endif
    mov     r9d, IDT_TYPE_INT_GATE
    call    idt_set_gate
%assign i i+1
%endrep

    lea     rax, [idt_table]
    mov     word [idtr + 0], IDT_SIZE - 1
    mov     qword [idtr + 2], rax
    lidt    [idtr]

    add     rsp, 0x28
    ret

; Default stub for non-exception vectors (32..255)
isr_default:
    iretq

; CPU exception entry stubs (vectors 0..31)
ISR_NOERR 0     ; #DE Divide Error
ISR_NOERR 1     ; #DB Debug
ISR_NOERR 2     ; NMI
ISR_NOERR 3     ; #BP Breakpoint
ISR_NOERR 4     ; #OF Overflow
ISR_NOERR 5     ; #BR BOUND Range Exceeded
ISR_NOERR 6     ; #UD Invalid Opcode
ISR_NOERR 7     ; #NM Device Not Available
ISR_ERR   8     ; #DF Double Fault (IST1)
ISR_NOERR 9     ; Coprocessor Segment Overrun
ISR_ERR   10    ; #TS Invalid TSS
ISR_ERR   11    ; #NP Segment Not Present
ISR_ERR   12    ; #SS Stack-Segment Fault
ISR_ERR   13    ; #GP General Protection Fault
ISR_ERR   14    ; #PF Page Fault
ISR_NOERR 15    ; Reserved
ISR_NOERR 16    ; #MF x87 Floating-Point Error
ISR_ERR   17    ; #AC Alignment Check
ISR_NOERR 18    ; #MC Machine Check
ISR_NOERR 19    ; #XM SIMD Floating-Point Exception
ISR_NOERR 20    ; #VE Virtualization Exception
ISR_ERR   21    ; #CP Control Protection Exception
ISR_NOERR 22    ; Reserved
ISR_NOERR 23    ; Reserved
ISR_NOERR 24    ; Reserved
ISR_NOERR 25    ; Reserved
ISR_NOERR 26    ; Reserved
ISR_NOERR 27    ; Reserved
ISR_NOERR 28    ; #HV Hypervisor Injection Exception
ISR_ERR   29    ; #VC VMM Communication Exception
ISR_ERR   30    ; #SX Security Exception
ISR_NOERR 31    ; Reserved

; Common stub saves all GPRs, calls exception_handler(frame [rcx]), and halts
isr_common_stub:
    cli
    push    r15
    push    r14
    push    r13
    push    r12
    push    r11
    push    r10
    push    r9
    push    r8
    push    rdi
    push    rsi
    push    rbp
    push    rdx
    push    rcx
    push    rbx
    push    rax

    cld
    mov     rcx, rsp                    ; rcx = InterruptFrame *
    sub     rsp, 0x20                   ; 16B aligned + shadow space
    call    exception_handler

.halt:
    cli
    hlt
    jmp     .halt

; fmt_hex64(uint64 val [rcx], char *buf [rdx])
; Writes "0x" + 16 uppercase hex digits + NUL (19 bytes) into buf.
fmt_hex64:
    mov     byte [rdx + 0], '0'
    mov     byte [rdx + 1], 'x'
    add     rdx, 2
    mov     r8d, 60
.loop:
    mov     rax, rcx
    push    rcx
    mov     ecx, r8d
    shr     rax, cl
    pop     rcx
    and     eax, 0x0F
    cmp     al, 10
    jb      .digit
    add     al, 'A' - 10
    jmp     .store
.digit:
    add     al, '0'
.store:
    mov     byte [rdx], al
    inc     rdx
    sub     r8d, 4
    jns     .loop
    mov     byte [rdx], 0
    ret

; exception_handler(InterruptFrame *frame [rcx])
; Dumps the exception details and full register state to COM1 first, then
; mirrors the dump onto the GOP framebuffer if initialized.
exception_handler:
    push    rbx
    push    rsi
    push    r12
    push    r13
    push    r14
    sub     rsp, 0x20

    mov     r12, rcx                    ; r12 = InterruptFrame *
    mov     r13, cr2                    ; Snapshot CR2 before any memory ops

    ; Dump to COM1 serial first (most resilient during a crash)
    xor     r14d, r14d                  ; r14d = 0 -> serial
    lea     rcx, [msg_exc_banner]
    call    serial_write_str
    call    .dump_body

    ; Mirror crash screen onto the framebuffer when initialized
    cmp     qword [fb_base], 0
    je      .done
    mov     ecx, EXC_BG_COLOR
    call    fb_clear
    mov     ecx, 32
    mov     edx, 32
    call    fb_set_cursor
    lea     rcx, [msg_exc_fb_title]
    mov     edx, EXC_TITLE_COLOR
    call    fb_print

    mov     r14d, 1                     ; r14d = 1 -> framebuffer
    call    .dump_body
    call    fb_present

.done:
    add     rsp, 0x20
    pop     r14
    pop     r13
    pop     r12
    pop     rsi
    pop     rbx
    ret

; Helper: emits a NUL-terminated string using mode in r14d (0=serial, 1=fb)
.emit_label:
    test    r14d, r14d
    jnz     .el_fb
    jmp     serial_write_str
.el_fb:
    mov     edx, EXC_TEXT_COLOR
    jmp     fb_print

.emit_hex:
    sub     rsp, 0x28
    lea     rdx, [exc_hex_buf]
    call    fmt_hex64
    lea     rcx, [exc_hex_buf]
    call    .emit_label
    add     rsp, 0x28
    ret

.dump_body:
    sub     rsp, 0x28

    ; vec=<hex> err=<hex>
    lea     rcx, [msg_exc_vec]
    call    .emit_label
    mov     rcx, [r12 + IF_VECTOR]
    call    .emit_hex
    lea     rcx, [msg_exc_err]
    call    .emit_label
    mov     rcx, [r12 + IF_ERROR]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    ; Exception name on its own line (prevents line wrapping on narrow modes)
    lea     rcx, [msg_exc_name]
    call    .emit_label
    mov     rax, [r12 + IF_VECTOR]
    cmp     rax, 31
    jbe     .name_ok
    mov     eax, 15                     ; Reserved
.name_ok:
    imul    rax, EXC_NAME_STRIDE
    lea     rcx, [exc_names]
    add     rcx, rax
    call    .emit_label
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    ; rip, cs
    lea     rcx, [msg_exc_rip]
    call    .emit_label
    mov     rcx, [r12 + IF_RIP]
    call    .emit_hex
    lea     rcx, [msg_exc_cs]
    call    .emit_label
    mov     rcx, [r12 + IF_CS]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    ; rflags, cr2
    lea     rcx, [msg_exc_rfl]
    call    .emit_label
    mov     rcx, [r12 + IF_RFLAGS]
    call    .emit_hex
    lea     rcx, [msg_exc_cr2]
    call    .emit_label
    mov     rcx, r13
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    ; rsp, ss
    lea     rcx, [msg_exc_rsp]
    call    .emit_label
    mov     rcx, [r12 + IF_RSP]
    call    .emit_hex
    lea     rcx, [msg_exc_ss]
    call    .emit_label
    mov     rcx, [r12 + IF_SS]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    ; GPR pairs
    lea     rcx, [msg_exc_rax]
    call    .emit_label
    mov     rcx, [r12 + IF_RAX]
    call    .emit_hex
    lea     rcx, [msg_exc_rbx]
    call    .emit_label
    mov     rcx, [r12 + IF_RBX]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_rcx]
    call    .emit_label
    mov     rcx, [r12 + IF_RCX]
    call    .emit_hex
    lea     rcx, [msg_exc_rdx]
    call    .emit_label
    mov     rcx, [r12 + IF_RDX]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_rsi]
    call    .emit_label
    mov     rcx, [r12 + IF_RSI]
    call    .emit_hex
    lea     rcx, [msg_exc_rdi]
    call    .emit_label
    mov     rcx, [r12 + IF_RDI]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_rbp]
    call    .emit_label
    mov     rcx, [r12 + IF_RBP]
    call    .emit_hex
    lea     rcx, [msg_exc_r8]
    call    .emit_label
    mov     rcx, [r12 + IF_R8]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_r9]
    call    .emit_label
    mov     rcx, [r12 + IF_R9]
    call    .emit_hex
    lea     rcx, [msg_exc_r10]
    call    .emit_label
    mov     rcx, [r12 + IF_R10]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_r11]
    call    .emit_label
    mov     rcx, [r12 + IF_R11]
    call    .emit_hex
    lea     rcx, [msg_exc_r12]
    call    .emit_label
    mov     rcx, [r12 + IF_R12]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_r13]
    call    .emit_label
    mov     rcx, [r12 + IF_R13]
    call    .emit_hex
    lea     rcx, [msg_exc_r14]
    call    .emit_label
    mov     rcx, [r12 + IF_R14]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_r15]
    call    .emit_label
    mov     rcx, [r12 + IF_R15]
    call    .emit_hex
    lea     rcx, [msg_serial_nl]
    call    .emit_label

    lea     rcx, [msg_exc_halted]
    call    .emit_label

    add     rsp, 0x28
    ret
