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

msg_serial_nl:
    db 10, 0
