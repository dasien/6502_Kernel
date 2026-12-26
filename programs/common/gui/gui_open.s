; ============================================================================
; gui_open.s -- libmfcgui: open and close the toolkit (programs/common/mfcgui.h)
; ============================================================================
; One module: gui_close puts back the bank gui_open found. docs/gui_os_design.md,
; Question 6, "Entering and leaving the toolkit".
; ============================================================================

.export _gui_open, _gui_close

.include "mfc.inc"

.PC02

GUI_BANK   = 2
ROM_ID_AT  = $EFF0      ; the module's identity block (src/kernel/romid.inc):
ROM_NAME   = ROM_ID_AT + 4      ; "MFC", a format byte, then 8 characters of name

.segment "BSS"
found:  .res 1          ; MODULE_BANK as gui_open found it

.segment "RODATA"
marker: .byte "MFC"
name:   .byte "GUI     "

.segment "CODE"

; unsigned char gui_open(void) -- 0, or 1 when there is no GUI ROM or no font.
.proc _gui_open
        lda     MODULE_BANK
        sta     found
        lda     #GUI_BANK
        sta     MODULE_BANK
        ldx     #2              ; is bank 2 the GUI? Calling into anything else
@mark:  lda     ROM_ID_AT,x     ;   would run whatever bytes are there
        cmp     marker,x
        bne     @no
        dex
        bpl     @mark
        ldx     #7
@name:  lda     ROM_NAME,x
        cmp     name,x
        bne     @no
        dex
        bpl     @name
        jsr     GUI_OPEN
        bcs     @no             ; no font file: the text screen is as it was
        lda     #0
        tax
        rts
@no:    lda     found
        sta     MODULE_BANK
        lda     #1
        ldx     #0
        rts
.endproc

; void gui_close(void)
.proc _gui_close
        jsr     GUI_CLOSE
        lda     found           ; the bank found: a change only if open mapped it
        sta     MODULE_BANK
        rts
.endproc
