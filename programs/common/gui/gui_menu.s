; ============================================================================
; gui_menu.s -- libmfcgui: a menu bar, the event loop and its end
; (programs/common/mfcgui.h)
; ============================================================================

.export _gui_menubar, _gui_run, _gui_quit

.include "mfc.inc"

.PC02

.segment "CODE"

; unsigned char __fastcall__ gui_menubar(const GuiMenu *bar)
; The table's address arrives in A/X, as GUI_SHOW_BAR takes it; it returns 0 or
; the reason code in A.
.proc _gui_menubar
        jsr     GUI_SHOW_BAR
        ldx     #0
        rts
.endproc

; void gui_run(void)
.proc _gui_run
        jmp     GUI_RUN
.endproc

; void gui_quit(void)
.proc _gui_quit
        jmp     GUI_END_RUN
.endproc
