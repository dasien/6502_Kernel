; ============================================================================
; slice0.s -- THROWAWAY measurement routines for GUI slice 0 (bd_6502kern-1yr)
; ============================================================================
; docs/gui_os_design.md, Question 7, "Slice 0 measurements". Every routine here
; draws through VREG_FONT_DATA in the nine-band glyph-tiled layout of Question 1
; (option A): band b (b = cell row / 3, so row 24 is band 8) lives in font set
; b, and the cell at (cx, cy) holds glyph (cy mod 3) * 80 + cx of that set, so a
; cell's 16 bytes are contiguous at  set*4096 + glyph*16  and the cells of one
; cell row of a region are contiguous too.  Region buffers are in that tile
; order: for each cell row, for each cell, 16 bytes.
;
; Arguments come in zero page (the harness sets them); each routine ends in RTS.
; ============================================================================

.PC02
.include "mfc.inc"

; ---- zero page ($90-$B5: free for a standalone program) ---------------------
src     = $90           ; 2  source pointer
dst     = $92           ; 2  destination pointer
cnt     = $94           ; 2  working byte count
cnt0    = $96           ; 2  bytes per cell row of a region
cx      = $98           ; region: first cell column
cy      = $99           ;         first cell row
cw      = $9A           ;         width in cells
ch      = $9B           ;         height in cells
rowc    = $9C           ; current cell row
rowend  = $9D           ; cy + ch
cxo     = $9E           ; 2  cx * 16
bidx    = $A0           ; band handler: which of the nine interrupts is next
bandn   = $A1           ; redraw_screen: band number
ti      = $A2           ; text: char number
tw      = $A3           ; text: width of this glyph
ts      = $A4           ; text: pixel x mod 8
tx      = $A5           ; 2  text: pixel x of this glyph
f1      = $A7           ; 2  font index of the byte in the left cell
f2      = $A9           ; 2  ... and in the right cell
gp      = $AB           ; 2  glyph bitmap pointer
thp     = $AD           ; 2  shift table pointer (bits that stay in the left cell)
tlp     = $AF           ; 2  shift table pointer (bits that spill into the right cell)
hm      = $B1           ; mask to keep in the left cell
lm      = $B2           ; mask to keep in the right cell
hb      = $B3           ; glyph bits for the left cell
lb      = $B4           ; glyph bits for the right cell
rr      = $B5           ; pixel row 0..15

; ---- fixed memory ----------------------------------------------------------
GLYPHS  = $1C00         ; 32 glyphs x 16 bytes (proportional text bitmaps)
CHARS   = $1E00         ; 40 glyph numbers: the line of text
CWIDTH  = $1E40         ; 32 widths in pixels
RAMSINK = $1EF0         ; where the RAM copy loop writes
TABHI   = $2000         ; 8 pages: page s, entry v = v >> s
TABLO   = $2800         ; 8 pages: page s, entry v = (v << (8 - s)) & $FF
MENUBUF = $3000         ; 20 x 7 cells x 16 = 2,240 bytes
DLGBUF  = $4000         ; 40 x 10 cells x 16 = 6,400 bytes (also the 4 KB region)
SAVEBUF = $5900         ; 6,400 bytes: what is under the dialog
DESKBUF = $7200         ; 240 glyphs x 16 = 3,840 bytes: the desktop pattern per band

.segment "CODE"

; ---- copy loops: 14 cycles a byte to the port, 15 a byte from it ------------
; COPYBYTES: cnt bytes from (src) to TARGET.  Whole pages first; the tail runs Y up
; from 256 - cnt to 256 with src lowered by the same amount, so the loop is the
; plain LDA (zp),Y / STA / INY / BNE at every byte.
.macro COPYBYTES target
        .local page, tail, done, t
        ldy     #0
        lda     cnt+1
        beq     tail
page:   lda     (src),y
        sta     target
        iny
        bne     page
        inc     src+1
        dec     cnt+1
        bne     page
tail:   lda     cnt
        beq     done
        clc
        adc     src
        sta     src
        lda     src+1
        adc     #$FF
        sta     src+1
        lda     #0
        sec
        sbc     cnt
        tay
t:      lda     (src),y
        sta     target
        iny
        bne     t
        inc     src+1
done:
.endmacro

.macro READBYTES
        .local page, tail, done, t
        ldy     #0
        lda     cnt+1
        beq     tail
page:   lda     VREG_FONT_DATA
        sta     (dst),y
        iny
        bne     page
        inc     dst+1
        dec     cnt+1
        bne     page
tail:   lda     cnt
        beq     done
        clc
        adc     dst
        sta     dst
        lda     dst+1
        adc     #$FF
        sta     dst+1
        lda     #0
        sec
        sbc     cnt
        tay
t:      lda     VREG_FONT_DATA
        sta     (dst),y
        iny
        bne     t
        inc     dst+1
done:
.endmacro

; Common set-up for a region: cnt0 = cw * 16, cxo = cx * 16, rowend, rowc.
.macro REGION_SETUP
        lda     cw
        sta     cnt0
        stz     cnt0+1
        .repeat 4
        asl     cnt0
        rol     cnt0+1
        .endrepeat
        lda     cx
        sta     cxo
        stz     cxo+1
        .repeat 4
        asl     cxo
        rol     cxo+1
        .endrepeat
        lda     cy
        sta     rowc
        clc
        adc     ch
        sta     rowend
.endmacro

; ---- draw_region: cw x ch cells at (cx, cy), from (src), into the font port --
.align 256               ; keep the copy loop inside one page: a taken branch that
                        ; crosses a page costs a cycle, which would not be the loop's shape
.export draw_region
draw_region:
        REGION_SETUP
dr_row:   lda     cnt0
        sta     cnt
        lda     cnt0+1
        sta     cnt+1
        ldx     rowc
        lda     rowbase_lo,x
        clc
        adc     cxo
        sta     VREG_FONT_LO
        lda     rowbase_hi,x
        adc     cxo+1
        sta     VREG_FONT_HI
        COPYBYTES VREG_FONT_DATA
        inc     rowc
        lda     rowc
        cmp     rowend
        bne     dr_row
        rts

; ---- save_region: the same cells, read from the font port into (dst) --------
.align 256               ; keep the copy loop inside one page: a taken branch that
                        ; crosses a page costs a cycle, which would not be the loop's shape
.export save_region
save_region:
        REGION_SETUP
sr_row:   lda     cnt0
        sta     cnt
        lda     cnt0+1
        sta     cnt+1
        ldx     rowc
        lda     rowbase_lo,x
        clc
        adc     cxo
        sta     VREG_FONT_LO
        lda     rowbase_hi,x
        adc     cxo+1
        sta     VREG_FONT_HI
        READBYTES
        inc     rowc
        lda     rowc
        cmp     rowend
        bne     sr_row
        rts

; ---- dialog_open: save what is under the dialog, then draw it ---------------
; The caller sets dst = SAVEBUF and src = the dialog's tile buffer.
.export dialog_open
dialog_open:
        jsr     save_region
        jmp     draw_region

; ---- redraw_screen: all 32,000 bytes, band by band, from DESKBUF ------------
.align 256               ; keep the copy loop inside one page: a taken branch that
                        ; crosses a page costs a cycle, which would not be the loop's shape
.export redraw_screen
redraw_screen:
        stz     bandn
rs_b:     lda     #0
        sta     VREG_FONT_LO
        lda     bandn
        asl
        asl
        asl
        asl
        sta     VREG_FONT_HI
        lda     #<DESKBUF
        sta     src
        lda     #>DESKBUF
        sta     src+1
        lda     bandn
        cmp     #8
        beq     @last
        lda     #$00
        sta     cnt
        lda     #$0F            ; 240 glyphs x 16 = 3,840
        sta     cnt+1
        bra     @go
@last:  lda     #$00
        sta     cnt
        lda     #$05            ; 80 glyphs x 16 = 1,280
        sta     cnt+1
@go:    COPYBYTES VREG_FONT_DATA
        inc     bandn
        lda     bandn
        cmp     #9
        bne     rs_b
        rts

; ---- the band copy: 240 glyphs from DESKBUF into the spare set 9 ------------
.align 256               ; keep the copy loop inside one page: a taken branch that
                        ; crosses a page costs a cycle, which would not be the loop's shape
.export copy_band_port
copy_band_port:
        lda     #0
        sta     VREG_FONT_LO
        lda     #$90
        sta     VREG_FONT_HI
        lda     #<DESKBUF
        sta     src
        lda     #>DESKBUF
        sta     src+1
        lda     #$00
        sta     cnt
        lda     #$0F
        sta     cnt+1
        COPYBYTES VREG_FONT_DATA
        rts

; ... and the same loop writing RAM: every instruction the same, the operand of
; each STA is a RAM address in place of the port.
.align 256               ; keep the copy loop inside one page: a taken branch that
                        ; crosses a page costs a cycle, which would not be the loop's shape
.export copy_band_ram
copy_band_ram:
        lda     #0
        sta     RAMSINK
        lda     #$90
        sta     RAMSINK
        lda     #<DESKBUF
        sta     src
        lda     #>DESKBUF
        sta     src+1
        lda     #$00
        sta     cnt
        lda     #$0F
        sta     cnt+1
        COPYBYTES RAMSINK
        rts

; ---- draw_text: 40 proportional glyphs, read-modify-write through the port --
; Row cy is the cell row; the text starts at pixel (tx, cy * 16).  Each glyph is
; 16 bitmap rows, left-aligned in a byte, tw pixels wide.  At pixel offset s the
; glyph's bits straddle two cells: the left byte takes (g >> s) and the right
; (g << (8 - s)), each merged into what is there: seek, read, AND the keep mask,
; OR the bits, seek again, write.  The shifts come from two 2 KB tables.
.export draw_text
draw_text:
        stz     ti
@char:  ldx     ti
        ldy     CHARS,x         ; glyph number
        tya
        sta     gp
        stz     gp+1
        .repeat 4
        asl     gp
        rol     gp+1
        .endrepeat
        lda     gp
        clc
        adc     #<GLYPHS
        sta     gp
        lda     gp+1
        adc     #>GLYPHS
        sta     gp+1
        lda     CWIDTH,y
        sta     tw
        tax
        lda     WMASK,x         ; the glyph's pixels, as a mask at offset 0
        pha
        lda     tx
        and     #7
        sta     ts
        stz     thp
        stz     tlp
        lda     #>TABHI
        clc
        adc     ts
        sta     thp+1
        lda     #>TABLO
        clc
        adc     ts
        sta     tlp+1
        ply                     ; Y = the mask
        lda     (thp),y
        eor     #$FF
        sta     hm
        lda     (tlp),y
        eor     #$FF
        sta     lm
        ; font index of the left cell's row 0: rowbase[cy] + (x >> 3) * 16
        lda     tx+1
        lsr
        lda     tx
        ror
        lsr
        lsr
        sta     f1
        stz     f1+1
        .repeat 4
        asl     f1
        rol     f1+1
        .endrepeat
        ldx     cy
        lda     f1
        clc
        adc     rowbase_lo,x
        sta     f1
        lda     f1+1
        adc     rowbase_hi,x
        sta     f1+1
        lda     f1
        clc
        adc     #16
        sta     f2
        lda     f1+1
        adc     #0
        sta     f2+1
        stz     rr
@row:   ldy     rr
        lda     (gp),y
        tay
        lda     (thp),y
        sta     hb
        lda     (tlp),y
        sta     lb
        ; left cell
        lda     f1
        sta     VREG_FONT_LO
        lda     f1+1
        sta     VREG_FONT_HI
        lda     VREG_FONT_DATA
        and     hm
        ora     hb
        tax
        lda     f1
        sta     VREG_FONT_LO
        lda     f1+1
        sta     VREG_FONT_HI
        stx     VREG_FONT_DATA
        ; right cell
        lda     f2
        sta     VREG_FONT_LO
        lda     f2+1
        sta     VREG_FONT_HI
        lda     VREG_FONT_DATA
        and     lm
        ora     lb
        tax
        lda     f2
        sta     VREG_FONT_LO
        lda     f2+1
        sta     VREG_FONT_HI
        stx     VREG_FONT_DATA
        inc     f1
        bne     :+
        inc     f1+1
:       inc     f2
        bne     :+
        inc     f2+1
:       inc     rr
        lda     rr
        cmp     #16
        bne     @row
        ; next glyph
        lda     tx
        clc
        adc     tw
        sta     tx
        bcc     :+
        inc     tx+1
:       inc     ti
        lda     ti
        cmp     #40
        beq     @done
        jmp     @char
@done:  rts

; ---- the band split ---------------------------------------------------------
; Nine interrupts a frame: eight font switches (compare lines 48, 96 ... 384, one
; per band boundary) and a ninth in the blanking lines (compare 400) that puts set
; 0 back for the next frame.  Set the font first, the compare line after.
.export band_init
band_init:
        stz     bidx
        lda     #48
        sta     VREG_RASTER_LO
        stz     VREG_RASTER_HI
        lda     #<band_irq
        ldx     #>band_irq
        jmp     K_RASTER_IRQ

.export band_stop
band_stop:
        lda     #0
        tax
        jmp     K_RASTER_IRQ

.export band_irq
band_irq:
        ldx     bidx
        lda     bset,x
        sta     VREG_CMD_PARAM
        lda     #$0B            ; kCmdFontSet
        sta     VREG_CMD
        inx
        cpx     #9
        bne     :+
        ldx     #0
:       stx     bidx
        lda     bcl,x
        sta     VREG_RASTER_LO
        lda     bch,x
        sta     VREG_RASTER_HI
        rts

; Nothing running: the main line while the bands, the jiffy and a sound play.
.export idle
idle:   jmp     idle

; Negative control for the late-switch counter: a main line that holds SEI for
; about 700 cycles (5 raster lines) at a time, so switches MUST land late.
.export sei_spin
sei_spin:
        sei
        ldx     #140
@d:     dex
        bne     @d
        cli
        nop
        nop
        bra     sei_spin

; ---- controls: loops whose cycle count is known from the 65C02 timings ------
; Run by the harness with the I flag set, so no interrupt adds to the count.
.export ctl_delay
ctl_delay:
        ldy     #10
@o:     ldx     #100
@i:     dex
        bne     @i
        dey
        bne     @o
        rts

.align 256               ; keep the copy loop inside one page: a taken branch that
                        ; crosses a page costs a cycle, which would not be the loop's shape
.export ctl_copy256
ctl_copy256:
        lda     #<DESKBUF
        sta     src
        lda     #>DESKBUF
        sta     src+1
        ldy     #0
@l:     lda     (src),y
        sta     VREG_FONT_DATA
        iny
        bne     @l
        rts

.segment "RODATA"

; Font index of cell row n, column 0: band (n / 3) * 4096 + (n mod 3) * 80 glyphs * 16.
rowbase_lo:
        .repeat 25, I
        .byte   <(((I / 3) * 4096) + ((I .mod 3) * 1280))
        .endrepeat
rowbase_hi:
        .repeat 25, I
        .byte   >(((I / 3) * 4096) + ((I .mod 3) * 1280))
        .endrepeat

; The mask of a glyph w pixels wide, at offset 0.
WMASK:  .repeat 9, W
        .byte   ($FF << (8 - W)) & $FF
        .endrepeat

bset:   .byte   1, 2, 3, 4, 5, 6, 7, 8, 0
bcl:    .repeat 8, I
        .byte   <((I + 1) * 48)
        .endrepeat
        .byte   <400
bch:    .repeat 8, I
        .byte   >((I + 1) * 48)
        .endrepeat
        .byte   >400
