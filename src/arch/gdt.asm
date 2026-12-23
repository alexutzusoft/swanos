; ============================================================================
; SwanOS - Global Descriptor Table (GDT) and 64-bit TSS
; Replaces UEFI firmware segments with SwanOS-owned descriptors and sets up
; an IST1 stack so Double Fault (#DF) cannot triple-fault on stack overflow.
; ============================================================================

GDT_NULL            equ 0x00
GDT_KERNEL_CODE     equ 0x08
GDT_KERNEL_DATA     equ 0x10
GDT_USER_DATA       equ 0x18
GDT_USER_CODE       equ 0x20
GDT_TSS             equ 0x28
GDT_SIZE            equ 0x38

TSS_SIZE            equ 104
TSS_IST1_OFFSET     equ 36              ; Offset of IST1 in 64-bit TSS
TSS_IOPB_OFFSET     equ 102             ; Offset of I/O Map Base Address
IST1_STACK_SIZE     equ 4096

; gdt_init()
; Populates the TSS descriptor and IST1 stack, loads GDTR, reloads CS and
; data segment selectors, and loads TR with the 64-bit TSS selector.
gdt_init:
    ; Point TSS IST1 to the top of the dedicated 16-byte-aligned #DF stack
    lea     rax, [ist1_stack + IST1_STACK_SIZE]
    mov     [tss64 + TSS_IST1_OFFSET], rax
    mov     word [tss64 + TSS_IOPB_OFFSET], TSS_SIZE

    ; Patch the 16-byte 64-bit TSS descriptor base dynamically (RIP-relative)
    lea     rax, [tss64]
    lea     rcx, [gdt_table + GDT_TSS]
    mov     word [rcx + 0], TSS_SIZE - 1        ; limit[15:0]
    mov     word [rcx + 2], ax                  ; base[15:0]
    shr     rax, 16
    mov     byte [rcx + 4], al                  ; base[23:16]
    mov     byte [rcx + 5], 0x89                ; Present, DPL=0, 64-bit TSS (available)
    mov     byte [rcx + 6], 0x00                ; G=0, limit[19:16]=0
    shr     rax, 8
    mov     byte [rcx + 7], al                  ; base[31:24]
    shr     rax, 8
    mov     dword [rcx + 8], eax                ; base[63:32]
    mov     dword [rcx + 12], 0                 ; reserved

    ; Load GDTR with the runtime address of gdt_table
    lea     rax, [gdt_table]
    mov     word [gdtr + 0], GDT_SIZE - 1
    mov     qword [gdtr + 2], rax
    lgdt    [gdtr]

    ; Far return to reload CS with GDT_KERNEL_CODE
    push    qword GDT_KERNEL_CODE
    lea     rax, [.reload_cs]
    push    rax
    retfq

.reload_cs:
    ; Reload data and stack segment registers
    mov     ax, GDT_KERNEL_DATA
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     fs, ax
    mov     gs, ax

    ; Load Task Register (TSS for IST1)
    mov     ax, GDT_TSS
    ltr     ax
    ret
