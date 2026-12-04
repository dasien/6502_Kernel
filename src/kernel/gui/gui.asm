; ================================================================
; gui.asm - the MFC desktop (DESK), as module bank 2
; ================================================================
; Version:      0.2 (slice 1: the display core; the desktop is a grey pattern)
; Bank:         2 (MODULE_BANK), entry at $B000
;
; Reached from DESK.PRG (programs/desk), a 21-byte stub that maps bank 2 and jumps to
; $B000. A module's window is ROM, so this keeps no writable state in $B000-$EFFF;
; its state page is $0400-$07FF and its zero page $45-$5A (docs/gui_os_design.md,
; Question 3). It leaves through K_RETURN_MODULE, as BASIC and FORTH do.
;
; The display is the glyph-tiled framebuffer of Question 1, option A: a 640x400
; 1-bit plane held in nine font sets, one per raster band (8 bands of 3 cell rows
; and a last band of 1). Cell (cx, cy) shows glyph (cy mod 3) * 80 + cx of the font
; set of band cy / 3, so a band is 240 glyphs. Everything that draws goes through
; GUI_MAP, which turns a pixel (x, y) into (set, glyph, row, bit).
;
; The rules of Question 1 that this file keeps:
;   - $FECD is never written (a presenting program's bands are ignored);
;   - the band handler sets the font first and the next compare line after, and
;     touches no other shared VIC state;
;   - a parameterised VIC command from the main line runs inside PHP / SEI ... PLP
;     (GUI_FONT_SET), because the handler shares VREG_CMD_PARAM;
;   - nothing else in the GUI runs from the IRQ but K_PTR_POLL, once a frame, from the
;     last band's interrupt (the pointer, sprite 16; Question 2).
; ================================================================

.PC02

.include "kernel_vars.inc"

; The $FF00 ABI entries this module calls.
K_GET_KEYSTROKE  = $FF09
K_RETURN_MODULE  = $FF12
K_SET_ATTR       = $FF2D
K_RASTER_IRQ     = $FF45
K_PTR_POLL       = $FF48
K_PTR_SHOW       = $FF4B
K_CELL_FILL      = $FF4E
K_CELL_BLIT      = $FF51

; VIC raster compare line (not in kernel_vars.inc).
VREG_RASTER_LO   = $FED1        ; compare line bits 7-0
VREG_RASTER_HI   = $FED2        ; bit 0 = compare line bit 8
VREG_SPRPAT_LO   = $FECE        ; sprite pattern RAM byte index, low
VREG_SPRPAT_HI   = $FECF        ;   and high
VREG_SPRPAT_DATA = $FED0        ; pattern data port, auto-incrementing
SPR16_GLYPH      = $FEC9        ; sprite 16: pattern slot
SPR16_ATTR       = $FECA        ; sprite 16: attribute
SPR_BITMAP       = $40          ; Y-high bit 6: the sprite shows a bitmap pattern

kCmdFontRom      = $08          ; VIC command: render from the CP437 ROM font
kCmdFontRam      = $09          ; VIC command: render from font RAM
kCmdFontReset    = $0A          ; VIC command: reload CP437 into every font set
kCmdFontSet      = $0B          ; VIC command: live font set = VREG_CMD_PARAM

BAND_COUNT       = 9            ; raster bands: 8 of 3 cell rows, 1 of 1 row
BAND_GLYPHS      = 240          ; glyphs in a 3-row band (3 * 80)
LAST_BAND        = 8            ; the 1-row band: 80 glyphs
DESK_ATTR        = $07          ; desktop colours: foreground 7 (light grey) on background 0
PAT_GREY         = 0            ; pattern numbers (see PATTERN_TAB)

; ---- zero page $45-$5A ----
MAP_X            = $45          ; 2  GUI_MAP in: pixel x, 0-639
MAP_Y            = $47          ; 2  GUI_MAP in: pixel y, 0-399
MAP_SET          = $49          ;    GUI_MAP out: font set
MAP_GLYPH        = $4A          ;    GUI_MAP out: glyph code in that set, 0-239
MAP_ROW          = $4B          ;    GUI_MAP out: byte row inside the glyph, 0-15
MAP_BIT          = $4C          ;    GUI_MAP out: bit in that byte, 7 = leftmost pixel
MAP_FONT         = $4D          ; 2  GUI_MAP out: font byte index of the pixel's byte
MAP_TMP          = $4F          ;    GUI_MAP scratch: cell column
CUR_PAT          = $50          ; 2  curPattern: points at the current 8-byte pattern
PAINT_BAND       = $52          ;    GUI_PAINT_DESKTOP: band being painted
PAINT_N          = $53          ;    GUI_PAINT_DESKTOP: glyphs left in the band

; ---- state page $0400-$07FF ----
BAND_SET         = $0400        ; 16 B: font set of each band, indexed by band (9 used)
BAND_IDX         = $0410        ;    the band whose start the next raster IRQ switches to
GLYPH_RAMP       = $0500        ; 240 B: 0, 1, 2 ... 239, the glyph codes of one band

.segment "CODE"

GUI_ENTRY:
        JSR GUI_INIT
GUI_IDLE:
        JSR K_GET_KEYSTROKE     ; carry set = a key, in A; a lone ESC is just a key
        BCC GUI_IDLE            ;   here, and never an action (design rule, Question 3)
        JSR GUI_KEY
        BRA GUI_IDLE

; ----------------------------------------------------------------
; GUI_INIT - set up the display once: band table, the desktop painted into the
; nine font sets, the cell plane, the hardware cursor hidden, and the band handler.
; ----------------------------------------------------------------
GUI_INIT:
        LDA #$80
        STA VREG_CURSOR_HI      ; hide the hardware cursor
        LDX #0
@bands: TXA                     ; band b shows font set b to start with
        STA BAND_SET,X
        INX
        CPX #BAND_COUNT
        BNE @bands
        LDX #0
@ramp:  TXA
        STA GLYPH_RAMP,X
        INX
        CPX #BAND_GLYPHS
        BNE @ramp
        LDA #PAT_GREY
        JSR GUI_SETPATTERN
        JSR GUI_PAINT_DESKTOP   ; the fonts first, while the screen is still text
        LDA #kCmdFontRam
        STA VREG_CMD            ; (takes no parameter) render from font RAM
        LDA #0
        JSR GUI_FONT_SET        ; set 0 for the top band
        JSR GUI_CELLS
        JSR GUI_POINTER         ; the arrow, shown BEFORE the handler exists (ruling 73):
                                ;   from here a STOP takes the kernel's clearing path
        LDA #1
        STA BAND_IDX           ; the first interrupt starts band 1, on line 48
        LDA #48
        STA VREG_RASTER_LO      ; the compare line first,
        STZ VREG_RASTER_HI
        LDA #<GUI_BAND_IRQ
        LDX #>GUI_BAND_IRQ
        JMP K_RASTER_IRQ        ;   then the handler, which enables the interrupt

; ----------------------------------------------------------------
; GUI_POINTER - load the arrow into pattern slot 0, make sprite 16 a bitmap sprite
; showing it, and turn the pointer on (K_PTR_SHOW A=1: sprite enabled, capture claimed,
; PTR_SHOWN set). K_PTR_POLL moves it from then on.
; ----------------------------------------------------------------
GUI_POINTER:
        STZ VREG_SPRPAT_LO      ; pattern byte index 0: slot 0
        STZ VREG_SPRPAT_HI
        LDX #0
@pat:   LDA ARROW_PATTERN,X
        STA VREG_SPRPAT_DATA    ; auto-increments
        INX
        CPX #128
        BNE @pat
        STZ SPR16_GLYPH         ; pattern slot 0
        STZ SPR16_ATTR
        LDA #SPR_BITMAP         ; bitmap sprite, 16x16, not yet enabled, Y high bits 0
        STA SPR16_Y_HI
        LDA #1
        JMP K_PTR_SHOW

; ----------------------------------------------------------------
; GUI_CELLS - the cell plane: every cell gets the desktop colours, and glyph
; (cy mod 3) * 80 + cx, which is its place in its band's font set.
; ----------------------------------------------------------------
GUI_CELLS:
        LDA #DESK_ATTR
        JSR K_SET_ATTR          ; glyph blits colour each cell from this latch
        STZ CELL_X
        STZ CELL_Y
        LDA #80
        STA CELL_W
        LDA #25
        STA CELL_H
        LDA #0
        LDX #DESK_ATTR
        JSR K_CELL_FILL         ; the whole colour plane (and glyph 0 everywhere)
        STZ CELL_Y
        LDA #3
        STA CELL_H
@band:  JSR GUI_BLIT_RAMP       ; one 3-row band: 240 glyphs
        LDA CELL_Y
        CLC
        ADC #3
        STA CELL_Y
        CMP #24
        BCC @band
        LDA #1
        STA CELL_H              ; row 24, the last band: the first 80 of the ramp
GUI_BLIT_RAMP:
        LDA #<GLYPH_RAMP
        STA JUMP_VECTOR         ; the blit leaves it past the source
        LDA #>GLYPH_RAMP
        STA JUMP_VECTOR+1
        LDX #0                  ; glyph plane
        JMP K_CELL_BLIT

; ----------------------------------------------------------------
; GUI_MAP - the tile mapper: a pixel of the 640x400 plane to the place that holds it.
; In:  MAP_X (0-639), MAP_Y (0-399)
; Out: MAP_SET   font set of the pixel's band (from BAND_SET)
;      MAP_GLYPH glyph code, (cell row mod 3) * 80 + cell column
;      MAP_ROW   byte row inside the glyph, y mod 16
;      MAP_BIT   bit in that byte, 7 - (x mod 8)
;      MAP_FONT  font byte index of that byte: set * 4096 + glyph * 16 + row
; Uses A, X, Y and MAP_TMP.
; ----------------------------------------------------------------
GUI_MAP:
        LDA MAP_X
        AND #7
        EOR #7
        STA MAP_BIT
        LDA MAP_X+1
        STA MAP_TMP
        LDA MAP_X
        LSR MAP_TMP             ; x / 8 as a 16-bit shift (x high is 0-2)
        ROR
        LSR MAP_TMP
        ROR
        LSR MAP_TMP
        ROR                     ; the cell column (at most 79)
        STA MAP_TMP
        LDA MAP_Y
        AND #$0F
        STA MAP_ROW
        LDA MAP_Y+1
        LSR
        LDA MAP_Y
        ROR
        LSR
        LSR
        LSR                     ; y / 16, the cell row (at most 24)
        LDX #0
@div:   CMP #3                  ; X = cell row / 3 (the band), A = cell row mod 3
        BCC @got
        SBC #3
        INX
        BRA @div
@got:   TAY
        LDA BAND_SET,X
        STA MAP_SET
        LDA ROW_OFFSET,Y
        CLC
        ADC MAP_TMP             ; (cell row mod 3) * 80 + column, at most 239
        STA MAP_GLYPH
        LSR
        LSR
        LSR
        LSR                     ; glyph / 16
        STA MAP_FONT+1
        LDA MAP_SET
        ASL
        ASL
        ASL
        ASL                     ; set * 16: the set's 4 KB in the index's high byte
        ORA MAP_FONT+1
        STA MAP_FONT+1
        LDA MAP_GLYPH
        ASL
        ASL
        ASL
        ASL                     ; glyph * 16, low byte
        ORA MAP_ROW
        STA MAP_FONT
        RTS

; GUI_SEEK - point the font port at the byte GUI_MAP found. Uses A.
GUI_SEEK:
        LDA MAP_FONT
        STA VREG_FONT_LO
        LDA MAP_FONT+1
        STA VREG_FONT_HI
        RTS

; ----------------------------------------------------------------
; GUI_SETPATTERN - make pattern A (0-31) the current pattern: CUR_PAT points at its
; 8 bytes. Adapted from GEOS _SetPattern (vendor/geos/graph/pattern.s): the same
; multiply by 8 into a table, whose contents here are new. The ASL leaves carry
; clear for a number under 32, so the ADC needs no CLC.
; ----------------------------------------------------------------
GUI_SETPATTERN:
        ASL
        ASL
        ASL
        ADC #<PATTERN_TAB
        STA CUR_PAT
        LDA #0
        ADC #>PATTERN_TAB
        STA CUR_PAT+1
        RTS

; ----------------------------------------------------------------
; GUI_PAINT_DESKTOP - the current pattern over the whole 640x400 plane. A band's
; glyphs are contiguous in its font set and every cell holds the same 16 bytes (the
; 8-row pattern indexed by y and 7, twice), so each band is one GUI_MAP, one seek
; and one stream through the auto-incrementing font port.
; ----------------------------------------------------------------
GUI_PAINT_DESKTOP:
        STZ MAP_X
        STZ MAP_X+1
        STZ MAP_Y
        STZ MAP_Y+1
        STZ PAINT_BAND
@band:  JSR GUI_MAP             ; the band's first pixel: glyph 0, row 0
        JSR GUI_SEEK
        LDA #BAND_GLYPHS
        LDX PAINT_BAND
        CPX #LAST_BAND
        BCC @count
        LDA #80
@count: STA PAINT_N
@glyph: LDX #2                  ; a glyph is the 8-row pattern twice
@half:  LDY #0
@byte:  LDA (CUR_PAT),Y
        STA VREG_FONT_DATA
        INY
        CPY #8
        BNE @byte
        DEX
        BNE @half
        DEC PAINT_N
        BNE @glyph
        LDA MAP_Y               ; the next band starts 48 lines down
        CLC
        ADC #48
        STA MAP_Y
        BCC @next
        INC MAP_Y+1
@next:  INC PAINT_BAND
        LDA PAINT_BAND
        CMP #BAND_COUNT
        BNE @band
        RTS

; ----------------------------------------------------------------
; GUI_FONT_SET - live font set = A. A parameterised command: the band handler shares
; VREG_CMD_PARAM, so the main line issues it with interrupts held (16 cycles).
; ----------------------------------------------------------------
GUI_FONT_SET:
        PHP
        SEI
        STA VREG_CMD_PARAM
        LDA #kCmdFontSet
        STA VREG_CMD
        PLP
        RTS

; ----------------------------------------------------------------
; GUI_BAND_IRQ - the raster handler (called by the kernel's IRQ_HANDLER, which saves
; A/X/Y and has acknowledged the interrupt). BAND_IDX is the band that starts at the
; next compare line, so: switch to its font set FIRST, then set the compare line of
; the band after it. Band 0 starts on line 400, in the blanking lines, so a frame
; begins on set 0. Touches nothing but VREG_CMD(_PARAM), VREG_RASTER and BAND_IDX,
; plus, in the last band's interrupt, K_PTR_POLL's own state (page 2 and sprite 16).
; ----------------------------------------------------------------
GUI_BAND_IRQ:
        LDX BAND_IDX
        LDA BAND_SET,X
        STA VREG_CMD_PARAM
        LDA #kCmdFontSet
        STA VREG_CMD
        INX
        CPX #BAND_COUNT
        BNE @next
        LDX #0
@next:  STX BAND_IDX
        LDA BAND_LINE_LO,X
        STA VREG_RASTER_LO
        LDA BAND_LINE_HI,X
        STA VREG_RASTER_HI
        CPX #0
        BNE @done               ; X = 0: this was the last band's interrupt, so once
        JMP K_PTR_POLL          ;   a frame move the pointer (uses no zero page; its RTS
@done:  RTS                     ;   returns to the kernel). The band switch is done first.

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
        LDA #kCmdFontRom
        STA VREG_CMD            ; render from the ROM font again
        LDA #$00
        JSR GUI_FONT_SET        ; set 0 (the clear below does this too; stated here)
        STZ GUI_RETURN          ; Quit always lands at ], never relaunches DESK
        JMP K_RETURN_MODULE     ; unmaps bank 2, clears the screen (which shows the
                                ;   hardware cursor again), enters DOS_WARM

; ---- data ----

; The desktop's 8x8 patterns, numbered from 0, 8 bytes each, top row first; bit 7 is
; the leftmost pixel. 0 is a one-pixel checkerboard: 50% grey.
PATTERN_TAB:
        .byte   $AA, $55, $AA, $55, $AA, $55, $AA, $55

; The arrow pointer: 16x16, 4 bits a pixel, two pixels a byte with the left one in the
; high nibble, 8 bytes a row. 0 is transparent, 8 (dark grey) the outline, 15 (white)
; the fill. The hot spot is the top-left pixel, the arrow's tip.
ARROW_PATTERN:
        .byte   $80, $00, $00, $00, $00, $00, $00, $00   ; O...............
        .byte   $88, $00, $00, $00, $00, $00, $00, $00   ; OO..............
        .byte   $8F, $80, $00, $00, $00, $00, $00, $00   ; OWO.............
        .byte   $8F, $F8, $00, $00, $00, $00, $00, $00   ; OWWO............
        .byte   $8F, $FF, $80, $00, $00, $00, $00, $00   ; OWWWO...........
        .byte   $8F, $FF, $F8, $00, $00, $00, $00, $00   ; OWWWWO..........
        .byte   $8F, $FF, $FF, $80, $00, $00, $00, $00   ; OWWWWWO.........
        .byte   $8F, $FF, $FF, $F8, $00, $00, $00, $00   ; OWWWWWWO........
        .byte   $8F, $FF, $FF, $FF, $80, $00, $00, $00   ; OWWWWWWWO.......
        .byte   $8F, $FF, $FF, $FF, $F8, $00, $00, $00   ; OWWWWWWWWO......
        .byte   $8F, $FF, $FF, $88, $88, $80, $00, $00   ; OWWWWWOOOOO.....
        .byte   $8F, $F8, $FF, $80, $00, $00, $00, $00   ; OWWOWWO.........
        .byte   $8F, $80, $8F, $F8, $00, $00, $00, $00   ; OWO.OWWO........
        .byte   $88, $00, $8F, $F8, $00, $00, $00, $00   ; OO..OWWO........
        .byte   $80, $00, $08, $FF, $80, $00, $00, $00   ; O....OWWO.......
        .byte   $00, $00, $08, $88, $00, $00, $00, $00   ; .....OOO........

; Row of a band's cell rows (cell row mod 3), times 80 glyphs.
ROW_OFFSET:
        .byte   0, 80, 160

; The raster line each band starts on: band 0 on line 400 (the blanking lines, ready
; for the next frame), band b on line 48 * b.
BAND_LINE_LO:
        .byte   <400
        .repeat 8, I
        .byte   <((I + 1) * 48)
        .endrepeat
BAND_LINE_HI:
        .byte   >400
        .repeat 8, I
        .byte   >((I + 1) * 48)
        .endrepeat

.export GUI_IDLE, GUI_MAP, GUI_SEEK, GUI_SETPATTERN, GUI_PAINT_DESKTOP, GUI_BAND_IRQ
