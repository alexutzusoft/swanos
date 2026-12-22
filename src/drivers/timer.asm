; ============================================================================
; SwanOS - Legacy PIT Channel 2 Frame Timer
; Hardware-paced frame timing (~1,193,182 Hz) with no interrupts required.
; ============================================================================

PIT_CH2_DATA        equ 0x42
PIT_CMD_PORT        equ 0x43
PIT_CH2_CTRL        equ 0x61
PIT_CH2_MODE0_CMD   equ 0xB0            ; Ch 2, lo/hi byte, mode 0, binary
PIT_CH2_OUT_MASK    equ 0x20            ; Bit 5 of port 0x61
PIT_FRAME_TICKS     equ 19886           ; ~16.67 ms (~60 FPS)

; pit_start_frame(uint16 ticks [cx])
; Arms PIT Channel 2 one-shot countdown.
pit_start_frame:
    ; Enable Channel 2 gate (bit 0) and keep speaker disabled (bit 1)
    in      al, PIT_CH2_CTRL
    and     al, 0xFC
    or      al, 0x01
    out     PIT_CH2_CTRL, al

    ; Program Channel 2, lobyte/hibyte, mode 0 (output low until count = 0)
    mov     al, PIT_CH2_MODE0_CMD
    out     PIT_CMD_PORT, al

    mov     al, cl
    out     PIT_CH2_DATA, al
    mov     al, ch
    out     PIT_CH2_DATA, al
    ret

; pit_wait_frame()
; Waits until PIT Channel 2 output goes high (with a safety bound).
pit_wait_frame:
    mov     ecx, 0x02000000             ; Guard against missing hardware PIT
.spin:
    in      al, PIT_CH2_CTRL
    test    al, PIT_CH2_OUT_MASK
    jnz     .done
    pause
    dec     ecx
    jnz     .spin
.done:
    ret
