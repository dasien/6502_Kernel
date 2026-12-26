; ============================================================================
; gui_dialog.s -- libmfcgui: show a dialog (programs/common/mfcgui.h)
; ============================================================================

.export _gui_dialog

.include "mfc.inc"

.PC02

.segment "CODE"

; unsigned char __fastcall__ gui_dialog(const GuiDialog *dialog)
; The table's address arrives in A/X, as GUI_DIALOG takes it. It returns the
; button (carry clear) or the reason code (carry set) in A; no reason code is a
; button's value, so A alone says which.
.proc _gui_dialog
        jsr     GUI_DIALOG
        ldx     #0
        rts
.endproc
