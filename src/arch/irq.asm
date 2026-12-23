; ============================================================================
; SwanOS - Low-Level I/O, Interrupt Control, and IRQ Entry Stubs
; Provides port I/O primitives, interrupt flag helpers, and IDT stubs for
; remapped 8259 PIC hardware interrupts (vectors 32..47 -> IRQs 0..15).
; ============================================================================

IRQ_VECTOR_BASE     equ 0x20            ; Remapped PIC master base vector

extern irq_dispatch

; Stub macro: pushes the hardware IRQ number (0..15) and jumps to common stub
%macro IRQ_STUB 1
irq_stub_%1:
    push    qword %1
    jmp     irq_common_stub
%endmacro

; io_outb(uint16_t port [cx], uint8_t value [dl])
io_outb:
    mov     al, dl
    mov     dx, cx
    out     dx, al
    ret

; io_inb(uint16_t port [cx]) -> uint8_t [al]
io_inb:
    mov     dx, cx
    xor     eax, eax
    in      al, dx
    ret

; io_outw(uint16_t port [cx], uint16_t value [dx])
io_outw:
    mov     ax, dx
    mov     dx, cx
    out     dx, ax
    ret

; io_inw(uint16_t port [cx]) -> uint16_t [ax]
io_inw:
    mov     dx, cx
    xor     eax, eax
    in      ax, dx
    ret

; io_outl(uint16_t port [cx], uint32_t value [edx])
io_outl:
    mov     eax, edx
    mov     dx, cx
    out     dx, eax
    ret

; io_inl(uint16_t port [cx]) -> uint32_t [eax]
io_inl:
    mov     dx, cx
    xor     eax, eax
    in      eax, dx
    ret

; io_wait()
; Small I/O delay using unused POST port 0x80 for legacy PIC/chipset settling.
io_wait:
    xor     eax, eax
    out     0x80, al
    ret

; irq_enable()
irq_enable:
    sti
    ret

; irq_disable()
irq_disable:
    cli
    ret

; irq_halt_once()
; Halts CPU until the next enabled interrupt wakes it.
irq_halt_once:
    hlt
    ret

; irq_install_stubs()
; Installs 64-bit interrupt gates for vectors 32..47 (IRQ 0..15).
irq_install_stubs:
    sub     rsp, 0x28

%assign i 0
%rep 16
    mov     ecx, IRQ_VECTOR_BASE + i
    lea     rdx, [irq_stub_%+i]
    xor     r8d, r8d                    ; IST = 0
    mov     r9d, IDT_TYPE_INT_GATE      ; Present, DPL=0, 64-bit interrupt gate
    call    idt_set_gate
%assign i i+1
%endrep

    add     rsp, 0x28
    ret

; Hardware IRQ entry stubs (IRQ 0..15 -> vectors 32..47)
IRQ_STUB 0
IRQ_STUB 1
IRQ_STUB 2
IRQ_STUB 3
IRQ_STUB 4
IRQ_STUB 5
IRQ_STUB 6
IRQ_STUB 7
IRQ_STUB 8
IRQ_STUB 9
IRQ_STUB 10
IRQ_STUB 11
IRQ_STUB 12
IRQ_STUB 13
IRQ_STUB 14
IRQ_STUB 15

; Common IRQ stub: saves all 15 GPRs, aligns stack to 16B with 32B shadow
; space, clears DF, calls irq_dispatch(irq_num [ecx]), restores GPRs, iretq.
irq_common_stub:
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

    mov     ecx, dword [rsp + 0x78]     ; pushed irq_num sits above 15 GPRs (15*8)
    mov     rbp, rsp                    ; save original rsp in callee-saved rbp
    and     rsp, -16                    ; force 16-byte alignment before call
    sub     rsp, 0x20                   ; Microsoft x64 ABI shadow space
    cld                                 ; Microsoft x64 ABI requires DF=0
    call    irq_dispatch
    mov     rsp, rbp

    pop     rax
    pop     rbx
    pop     rcx
    pop     rdx
    pop     rbp
    pop     rsi
    pop     rdi
    pop     r8
    pop     r9
    pop     r10
    pop     r11
    pop     r12
    pop     r13
    pop     r14
    pop     r15
    add     rsp, 8                      ; discard pushed irq_num
    iretq
