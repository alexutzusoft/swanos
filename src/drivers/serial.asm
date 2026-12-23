; ============================================================================
; SwanOS - COM1 Serial Driver (16550 UART, 0x3F8)
; Polling-mode serial output at 115200 baud, 8N1, with no interrupts required.
; ============================================================================

SERIAL_COM1         equ 0x3F8

; 16550 UART register offsets from SERIAL_COM1
SERIAL_REG_DATA     equ 0               ; RX/TX buffer (DLAB=0) / DLL (DLAB=1)
SERIAL_REG_IER      equ 1               ; Interrupt Enable (DLAB=0) / DLM (DLAB=1)
SERIAL_REG_FCR      equ 2               ; FIFO Control (write)
SERIAL_REG_LCR      equ 3               ; Line Control
SERIAL_REG_MCR      equ 4               ; Modem Control
SERIAL_REG_LSR      equ 5               ; Line Status

; Register flags and defaults
SERIAL_DIV_LO       equ 0x01            ; 115200 baud (115200 / 1)
SERIAL_DIV_HI       equ 0x00
SERIAL_LCR_DLAB     equ 0x80
SERIAL_LCR_8N1      equ 0x03
SERIAL_FCR_ENABLE   equ 0xC7            ; Enable FIFO, clear RX/TX, 14-byte threshold
SERIAL_MCR_LOOPBACK equ 0x1E            ; Loopback test, RTS, OUT1, OUT2
SERIAL_MCR_NORMAL   equ 0x0F            ; Normal operation, DTR, RTS, OUT1, OUT2
SERIAL_LSR_DR       equ 0x01            ; Receiver data ready
SERIAL_LSR_THRE     equ 0x20            ; Transmit holding register empty
SERIAL_TEST_BYTE    equ 0xAE
SERIAL_RX_TIMEOUT   equ 0x00010000
SERIAL_TX_TIMEOUT   equ 0x00100000

; serial_init() -> uint32 ready [eax]
; Configures COM1 for 115200 8N1 polling output and runs a loopback self-test.
; Returns 1 if COM1 is present and operational, 0 otherwise.
serial_init:
    mov     byte [serial_ready], 0

    ; Disable UART interrupts
    mov     dx, SERIAL_COM1 + SERIAL_REG_IER
    xor     al, al
    out     dx, al

    ; Enable DLAB to program the baud-rate divisor (115200 baud)
    mov     dx, SERIAL_COM1 + SERIAL_REG_LCR
    mov     al, SERIAL_LCR_DLAB
    out     dx, al

    mov     dx, SERIAL_COM1 + SERIAL_REG_DATA
    mov     al, SERIAL_DIV_LO
    out     dx, al

    mov     dx, SERIAL_COM1 + SERIAL_REG_IER
    mov     al, SERIAL_DIV_HI
    out     dx, al

    ; 8 data bits, no parity, 1 stop bit (clears DLAB)
    mov     dx, SERIAL_COM1 + SERIAL_REG_LCR
    mov     al, SERIAL_LCR_8N1
    out     dx, al

    ; Enable and clear FIFOs (14-byte threshold)
    mov     dx, SERIAL_COM1 + SERIAL_REG_FCR
    mov     al, SERIAL_FCR_ENABLE
    out     dx, al

    ; Loopback self-test to detect absent or faulty UART hardware
    mov     dx, SERIAL_COM1 + SERIAL_REG_MCR
    mov     al, SERIAL_MCR_LOOPBACK
    out     dx, al

    mov     dx, SERIAL_COM1 + SERIAL_REG_DATA
    mov     al, SERIAL_TEST_BYTE
    out     dx, al

    mov     ecx, SERIAL_RX_TIMEOUT
    mov     dx, SERIAL_COM1 + SERIAL_REG_LSR
.wait_rx:
    in      al, dx
    test    al, SERIAL_LSR_DR
    jnz     .check_byte
    pause
    dec     ecx
    jnz     .wait_rx
    jmp     .fail

.check_byte:
    mov     dx, SERIAL_COM1 + SERIAL_REG_DATA
    in      al, dx
    cmp     al, SERIAL_TEST_BYTE
    jne     .fail

    ; Switch back to normal operation
    mov     dx, SERIAL_COM1 + SERIAL_REG_MCR
    mov     al, SERIAL_MCR_NORMAL
    out     dx, al

    mov     byte [serial_ready], 1
    mov     eax, 1
    ret

.fail:
    xor     eax, eax
    ret

; serial_write_byte(uint8 ch [cl])
; Waits for THRE (with a safety bound) and transmits one byte on COM1.
serial_write_byte:
    cmp     byte [serial_ready], 0
    je      .done

    mov     r8b, cl
    mov     ecx, SERIAL_TX_TIMEOUT
    mov     dx, SERIAL_COM1 + SERIAL_REG_LSR
.wait_tx:
    in      al, dx
    test    al, SERIAL_LSR_THRE
    jnz     .send
    pause
    dec     ecx
    jnz     .wait_tx
    ret

.send:
    mov     dx, SERIAL_COM1 + SERIAL_REG_DATA
    mov     al, r8b
    out     dx, al
.done:
    ret

; serial_write_str(const char *str [rcx])
; Writes a null-terminated string over COM1, expanding LF to CRLF.
serial_write_str:
    cmp     byte [serial_ready], 0
    je      .done
    test    rcx, rcx
    jz      .done

    push    rsi
    sub     rsp, 0x20

    mov     rsi, rcx
    cld
.loop:
    lodsb
    test    al, al
    jz      .epilogue

    cmp     al, 0x0A
    jne     .send
    mov     cl, 0x0D
    call    serial_write_byte
    mov     cl, 0x0A
    call    serial_write_byte
    jmp     .loop

.send:
    mov     cl, al
    call    serial_write_byte
    jmp     .loop

.epilogue:
    add     rsp, 0x20
    pop     rsi
.done:
    ret

; serial_write_hex64(uint64 value [rcx])
; Writes "0x" followed by 16 uppercase hex digits over COM1.
serial_write_hex64:
    cmp     byte [serial_ready], 0
    je      .done

    push    rbx
    push    r12
    sub     rsp, 0x28

    mov     r12, rcx

    mov     cl, '0'
    call    serial_write_byte
    mov     cl, 'x'
    call    serial_write_byte

    mov     ebx, 60
.loop:
    mov     rax, r12
    mov     ecx, ebx
    shr     rax, cl
    and     eax, 0x0F
    cmp     al, 10
    jb      .digit
    add     al, 'A' - 10
    jmp     .emit
.digit:
    add     al, '0'
.emit:
    mov     cl, al
    call    serial_write_byte

    sub     ebx, 4
    jns     .loop

    add     rsp, 0x28
    pop     r12
    pop     rbx
.done:
    ret
