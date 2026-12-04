; desk.s -- DESK.PRG, the 21-byte launcher for the GUI (docs/gui_os_design.md,
; "How it is built: a stub and a module"). The desktop itself is the ROM in module
; bank 2 (src/kernel/gui/gui.asm); this only maps it and jumps in.
;
; _DOS_RUN_FILE resets the stack and pushes DOS_WARM-1 before it jumps here, so the
; RTS on the no-ROM path lands at the ] prompt.
.PC02

PAGE_ENABLE = $1E               ; pager master switch (kernel_vars.inc)
MODULE_BANK = $FE23             ; bank-select register for $B000-$EFFF

.segment "CODE"
        LDA #1
        STA PAGE_ENABLE         ; pager on, as RESET leaves it (a boot launch left it off)
        LDA #2
        STA MODULE_BANK         ; map bank 2 into $B000-$EFFF
        LDA $B000
        BNE @go                 ; an unpopulated bank reads $00, as BANK_LAUNCH checks
        STZ MODULE_BANK         ; no GUI ROM: bank 0 again, and
        RTS                     ;   RTS lands on DOS_WARM, the ] prompt
@go:    JMP $B000               ; the GUI's entry; it never comes back here
