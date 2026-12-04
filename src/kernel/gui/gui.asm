; ================================================================
; gui.asm - the MFC desktop (DESK), as module bank 2
; ================================================================
; Version:      0.1 (slice 1: launch and exit only; nothing is drawn yet)
; Bank:         2 (MODULE_BANK), entry at $B000
;
; Reached from DESK.PRG (programs/desk), a 21-byte stub that maps bank 2 and jumps to
; $B000. A module's window is ROM, so this keeps no writable state in $B000-$EFFF;
; its state page is $0400-$07FF and its zero page $45-$5A (docs/gui_os_design.md,
; Question 3). It leaves through K_RETURN_MODULE, as BASIC and FORTH do.
; ================================================================

.PC02

.include "kernel_vars.inc"

; The $FF00 ABI entries this module calls.
K_GET_KEYSTROKE  = $FF09
K_RETURN_MODULE  = $FF12
K_RASTER_IRQ     = $FF45
K_PTR_SHOW       = $FF4B

kCmdFontReset    = $0A          ; VIC command: reload CP437 into every font set

.segment "CODE"

GUI_ENTRY:
@idle:
        JSR K_GET_KEYSTROKE     ; carry set = a key, in A; a lone ESC is just a key
        BCC @idle               ;   here, and never an action (design rule, Question 3)
        JSR GUI_KEY
        BRA @idle

; ----------------------------------------------------------------
; GUI_KEY - act on the key in A.
; ----------------------------------------------------------------
GUI_KEY:
        ; ---- TEMPORARY (slice 1, ruling 64): Q or q quits before the menu bar exists.
        ; ---- The slice-2 Quit menu item removes these four lines.
        AND #$DF                ; fold lowercase to upper
        CMP #'Q'
        BEQ GUI_QUIT
        ; ---- end TEMPORARY
        RTS

; ----------------------------------------------------------------
; GUI_QUIT - leave to the DOS ] prompt with DOS state intact.
; The order matters (docs/gui_os_design.md, "Quitting and DOS state intact").
; ----------------------------------------------------------------
GUI_QUIT:
        LDA #$00                ; pointer hidden, capture released, PTR_SHOWN clear:
        JSR K_PTR_SHOW          ;   a later program's STOP must not clear its screen
        LDA #$00
        LDX #$00
        JSR K_RASTER_IRQ        ; no raster handler left calling into a bank about to go
        LDA #kCmdFontReset
        STA VREG_CMD            ; CP437 back into every font set (takes no parameter)
        STZ GUI_RETURN          ; Quit always lands at ], never relaunches DESK
        JMP K_RETURN_MODULE     ; unmaps bank 2, clears the screen, enters DOS_WARM
