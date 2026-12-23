; ============================================================================
; SwanOS - Static Strings
; ============================================================================

msg_hello:
    db "Hello, SwanOS!", 0

msg_swanos:
    db "SwanOS", 0

msg_serial_banner:
    db "SwanOS v", SWANOS_VERSION, 10, 0

msg_serial_ready:
    db "serial: COM1 ready (115200 8N1)", 10, 0

msg_serial_fb:
    db "fb: front=", 0

msg_serial_backbuf:
    db " back=", 0

msg_serial_mmap:
    db "mmap: base=", 0

msg_serial_mmap_size:
    db " size=", 0

msg_serial_mmap_desc:
    db " desc=", 0

msg_serial_mmap_ver:
    db " ver=", 0

msg_serial_nl:
    db 10, 0

msg_serial_gdt_ok:
    db "gdt: loaded (TSS/IST1 ready)", 10, 0

msg_serial_idt_ok:
    db "idt: loaded (256 vectors)", 10, 0

msg_serial_pmm:
    db "pmm: bitmap=", 0

msg_serial_pmm_total:
    db " total=", 0

msg_serial_pmm_free:
    db " free=", 0

msg_serial_pmm_used:
    db " used=", 0

msg_serial_pmm_fail:
    db "pmm: init failed", 10, 0

msg_serial_pmm_test_ok:
    db "pmm: self-test OK", 10, 0

msg_serial_pmm_test_fail:
    db "pmm: self-test FAILED", 10, 0

msg_serial_vmm:
    db "vmm: pml4=", 0

msg_serial_vmm_pt:
    db " pt=", 0

msg_serial_vmm_mapped:
    db " mapped=", 0

msg_serial_vmm_fail:
    db "vmm: init failed", 10, 0

msg_serial_vmm_test_ok:
    db "vmm: self-test OK", 10, 0

msg_serial_vmm_test_fail:
    db "vmm: self-test FAILED", 10, 0

msg_exc_banner:
    db 10, "*** SwanOS CPU EXCEPTION ***", 10, 0
msg_exc_fb_title:
    db "SwanOS - CPU EXCEPTION", 10, 10, 0
msg_exc_vec:
    db "vec=", 0
msg_exc_err:
    db "  err=", 0
msg_exc_name:
    db "exc=", 0
msg_exc_rip:
    db "rip=", 0
msg_exc_cs:
    db "  cs =", 0
msg_exc_rfl:
    db "rfl=", 0
msg_exc_cr2:
    db "  cr2=", 0
msg_exc_rsp:
    db "rsp=", 0
msg_exc_ss:
    db "  ss =", 0
msg_exc_rax:
    db "rax=", 0
msg_exc_rbx:
    db "  rbx=", 0
msg_exc_rcx:
    db "rcx=", 0
msg_exc_rdx:
    db "  rdx=", 0
msg_exc_rsi:
    db "rsi=", 0
msg_exc_rdi:
    db "  rdi=", 0
msg_exc_rbp:
    db "rbp=", 0
msg_exc_r8:
    db "  r8 =", 0
msg_exc_r9:
    db "r9 =", 0
msg_exc_r10:
    db "  r10=", 0
msg_exc_r11:
    db "r11=", 0
msg_exc_r12:
    db "  r12=", 0
msg_exc_r13:
    db "r13=", 0
msg_exc_r14:
    db "  r14=", 0
msg_exc_r15:
    db "r15=", 0
msg_exc_halted:
    db 10, "System halted.", 10, 0

%macro EXC_NAME 1
%%start:
    db %1, 0
    times EXC_NAME_STRIDE - ($ - %%start) db 0
%endmacro

exc_names:
    EXC_NAME "#DE Divide Error"
    EXC_NAME "#DB Debug"
    EXC_NAME "NMI Non-Maskable Int"
    EXC_NAME "#BP Breakpoint"
    EXC_NAME "#OF Overflow"
    EXC_NAME "#BR Bound Range"
    EXC_NAME "#UD Invalid Opcode"
    EXC_NAME "#NM Device Not Avail"
    EXC_NAME "#DF Double Fault"
    EXC_NAME "Coproc Seg Overrun"
    EXC_NAME "#TS Invalid TSS"
    EXC_NAME "#NP Segment Not Pres"
    EXC_NAME "#SS Stack-Segment"
    EXC_NAME "#GP General Protect"
    EXC_NAME "#PF Page Fault"
    EXC_NAME "Reserved"
    EXC_NAME "#MF x87 FP Exception"
    EXC_NAME "#AC Alignment Check"
    EXC_NAME "#MC Machine Check"
    EXC_NAME "#XM SIMD FP Exception"
    EXC_NAME "#VE Virtualization"
    EXC_NAME "#CP Control Protect"
    EXC_NAME "Reserved"
    EXC_NAME "Reserved"
    EXC_NAME "Reserved"
    EXC_NAME "Reserved"
    EXC_NAME "Reserved"
    EXC_NAME "Reserved"
    EXC_NAME "#HV Hypervisor Inj"
    EXC_NAME "#VC VMM Comm"
    EXC_NAME "#SX Security Exc"
    EXC_NAME "Reserved"
