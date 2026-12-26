; ============================================================================
; hello_hdr.s -- HELLO.PRG's GUI header (docs/gui_os_design.md, Question 6,
; "The file layout"). The shared config puts GUIHDR first in the image; mkprg
; adds the load address in front of it.
; ============================================================================

.import __STARTUP_RUN__                 ; crt0's entry

.segment "GUIHDR"
        jmp     __STARTUP_RUN__
        .byte   "GUI", 1, %00000100     ; magic, version, flags: standalone
        .byte   2, 2                    ; icon: 2 x 2 cells
        .byte   $0F, $0F, $0F, $0F      ; attributes
        ; The icon, a window saying "Hi": four 8x16 cells, row-major.
        .byte   $00,$00,$00,$00,$7F,$7F,$7F,$7F,$7F,$40,$40,$40,$40,$40,$40,$59
        .byte   $00,$00,$00,$00,$FE,$FE,$FE,$FE,$FE,$02,$02,$02,$02,$02,$02,$9A
        .byte   $59,$59,$59,$5F,$5F,$59,$59,$59,$40,$40,$40,$7F,$00,$00,$00,$00
        .byte   $82,$9A,$9A,$9A,$9A,$9A,$9A,$9A,$02,$02,$02,$FE,$00,$00,$00,$00
        .byte   "HELLO", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0    ; display name, 16
