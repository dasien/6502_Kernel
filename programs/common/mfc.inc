; ============================================================================
; mfc.inc -- the MFC machine as a cc65 program sees it
; ============================================================================
; Every programs/*/glue.s includes this. Before it existed each glue file
; carried its own copy of these equates, 189 lines across ten files, and a
; register that moved had to be corrected in every one of them.
;
; Four things live here:
;   - the kernel ABI jump table at $FF00 (src/kernel/kernel.asm, JUMPS segment)
;   - the DOS ABI jump table at $AF00  (src/kernel/dos/dos.asm, DOSJUMP segment)
;   - the GUI toolkit's entry table at $B000, module bank 2 (src/kernel/gui/gui.asm),
;     and its reason codes
;   - the I/O registers a .PRG drives directly
;
; The I/O page is also described in src/kernel/kernel_vars.inc, for the ROM
; side. The two must agree; tests/scripts/check_io_equates.cmake compares them
; and fails the build if they drift. docs/board.md holds the full decode table,
; including the registers no program touches.
; ============================================================================

.ifndef MFC_INC
MFC_INC = 1

; ---- kernel ABI, $FF00-$FF59 ----------------------------------------------
; 30 entries, three bytes each. Call these rather than reaching into the ROM:
; the addresses are the contract, the routines behind them are not.
K_PRINT_CHAR       = $FF00      ; A = char -> screen
K_PRINT_MESSAGE    = $FF03      ; A/Y = null-terminated string
K_PRINT_NEWLINE    = $FF06      ; CR/LF
K_GET_KEYSTROKE    = $FF09      ; non-blocking: C set + A = char
K_CLEAR_SCREEN     = $FF0C      ; clear + home (also resets the kernel cursor)
K_GET_RAND_NUM     = $FF0F      ; -> A = pseudo-random byte
K_RETURN_MODULE    = $FF12      ; module exit point (BASIC BYE, and the like)
K_READ_LINE        = $FF15      ; read a command line into MON_CMDBUF
K_PARSE_HEX        = $FF18      ; 4 hex digits -> address
K_PRINT_HEX_BYTE   = $FF1B      ; A = byte -> two hex digits
K_MON_ENTRY        = $FF1E      ; launch the monitor
K_LAUNCH_BY_NAME   = $FF21      ; launch a module by name
K_LIST_MODULES     = $FF24      ; print the module catalog (BANKS)
K_PRINT_DEC        = $FF27      ; print a 32-bit value in decimal
K_PARSE_DEC        = $FF2A      ; parse a decimal string from MON_CMDBUF
K_SET_ATTR         = $FF2D      ; A = colour/attribute latch for following chars
K_PRINT_HELP_LINE  = $FF30      ; "syntax" TAB "description"
K_SOUND_TONE       = $FF33      ; tone on SID voice 1 (A = freq lo, X = freq hi)
K_SOUND_OFF        = $FF36      ; gate voice 1 off
K_GET_JIFFIES      = $FF39      ; 60 Hz monotonic counter -> A = lo, X = hi
K_HEX_PAIR         = $FF3C      ; 2 hex digits -> byte
K_PARSE_DEC_VAL    = $FF3F      ; decimal digits -> DEC_RESULT, no side effects
K_WAIT_FRAME       = $FF42      ; block until the VIC starts a new frame
K_RASTER_IRQ       = $FF45      ; A/X = raster-interrupt handler (RTS-ending), 0 = off
K_PTR_POLL         = $FF48      ; update PTR_X/PTR_Y/PTR_BTN (mouse or keys), move sprite 16
K_PTR_SHOW         = $FF4B      ; A = 0 hide, else show: sprite 16, capture, PTR_SHOWN
K_CELL_FILL        = $FF4E      ; A = glyph, X = attribute into the CELL_X..CELL_H rectangle
K_CELL_BLIT        = $FF51      ; (JUMP_VECTOR) into the rectangle; X = 0 glyphs, 1 colours
K_FONT_PUT         = $FF54      ; Y glyphs from (JUMP_VECTOR) to font byte index A/X
K_DEC_STR          = $FF57      ; 32-bit value at A/X -> decimal at (MON_MSG_PTR), Y = length

; The parameters those entries take outside the registers. MON_MSG_PTR and
; JUMP_VECTOR are two-byte zero-page pointers; the rest is page 2, which RESET
; clears. docs/architecture.md says what each entry reads, writes and clobbers.
MON_MSG_PTR_LO     = $16        ; K_DEC_STR's destination ($16-$17)
JUMP_VECTOR        = $18        ; K_CELL_BLIT's / K_FONT_PUT's source ($18-$19)
PTR_X              = $02E9      ; pointer X, 2 bytes, 0-639
PTR_Y              = $02EB      ; pointer Y, 2 bytes, 0-399
PTR_BTN            = $02ED      ; bit 0 button 1, bit 1 button 2, bit 2 middle
PTR_RAMP           = $02EE      ; keyboard pointer's acceleration (kernel-owned)
PTR_FLAGS          = $02EF      ; bit 0 PTR_SHOWN
CELL_X             = $02F0      ; rectangle: left column
CELL_Y             = $02F1      ;   top row
CELL_W             = $02F2      ;   width in cells
CELL_H             = $02F3      ;   height in rows
GUI_RETURN         = $02F4      ; non-zero: quitting relaunches the desktop
PTR_SHOWN          = $01        ; PTR_FLAGS: the pointer is shown

; ---- DOS ABI, $AF00-$AF2C --------------------------------------------------
; The FS_ entries report failure in carry and leave X undefined.
DOS_COLD           = $AF00      ; shell cold entry
FS_OPEN            = $AF03      ; A/X = name ptr, Y = mode (0 read, 1 write)
FS_GETB            = $AF06      ; -> C clear + A = byte, or C set = EOF
FS_PUTB            = $AF09      ; A = byte; C set = error
FS_CLOSE           = $AF0C      ; C set if the flush or the finalize failed
FS_DIR_FIRST       = $AF0F      ; -> C clear + DOS_ENTRY filled, or C set = none
FS_DIR_NEXT        = $AF12
BLK_READ_SECTOR    = $AF15
BLK_WRITE_SECTOR   = $AF18
FS_DELETE          = $AF1B
DOS_WARM           = $AF1E      ; re-enter the shell, no banner: how a .PRG exits
FS_RENAME          = $AF21      ; A/X = old name, DOS_PTR2 = new
FS_CHDIR           = $AF24      ; A/X = drawer name (in root); empty name = root. C set = failed
FS_NEWDRAWER       = $AF27      ; A/X = name: make a drawer in root. C set = refused, A = FS_E_*
FS_DROPDRAWER      = $AF2A      ; A/X = name: remove an empty drawer. C set = refused, A = FS_E_*

; Why FS_NEWDRAWER or FS_DROPDRAWER refused. The other FS_ entries give no reason.
FS_E_NAME          = $01        ; no name ("" or ".")
FS_E_NOTROOT       = $02        ; a drawer is open; drawers are one level deep
FS_E_EXISTS        = $03        ; root already has a file or drawer of that name
FS_E_NOTFOUND      = $04        ; no such drawer, or it is a file
FS_E_NOTEMPTY      = $05        ; the drawer has something in it
FS_E_WRITE         = $06        ; disk or directory full, not mounted, or a device error

DOS_PTR2           = $3E        ; $3E-$3F: FS_RENAME's second argument, the new name
DOS_ENTRY          = $0320      ; 32-byte current directory entry (name = first 11)
DOS_CWD_CLUS       = $0368      ; word: current drawer's first cluster, 0 = root
DOS_CWD_NAME       = $036A      ; 9 bytes: current drawer's name, NUL-terminated; first byte 0 = root

; DOS_ENTRY field offsets
DIR_NAME           = $00        ; 11 bytes: 8.3 name, space padded
DIR_ATTR           = $0B        ; attribute byte
DIR_SIZE           = $1C        ; 4 bytes: file size, little-endian
ATTR_DIRECTORY     = $10        ; DIR_ATTR bit: a drawer

; ---- the GUI toolkit, $B000-$B014 in module bank 2 -------------------------
; Map bank 2 first (read MODULE_BANK, keep it, write 2), and write back what was
; there after GUI_CLOSE. docs/gui_os_design.md, Question 6, "Entering and leaving
; the toolkit", says what each entry takes, returns and uses. A program must leave
; $7000-$77FF (the font) and $0400-$07FF (the toolkit's state) alone while it is open.
; tests/scripts/check_gui_abi.cmake holds every value here to the built module.
GUI_DESKTOP        = $B000      ; the desktop itself (DESK.PRG); does not return
GUI_OPEN           = $B003      ; show the plain desktop and pointer. C set = no font file
GUI_CLOSE          = $B006      ; back to a cleared text screen
GUI_DIALOG         = $B009      ; A/X = dialog table -> A = DLG_R_*; C set + A = DLG_E_*
GUI_SHOW_BAR       = $B00C      ; A/X = menu bar table -> A = 0; C set + A = MENU_E_*
GUI_RUN            = $B00F      ; the event loop; returns after GUI_END_RUN
GUI_END_RUN        = $B012      ; from a menu item's routine: GUI_RUN returns

; What GUI_DIALOG returns in A: the button (carry clear),
DLG_R_OK           = 1
DLG_R_CANCEL       = 2
; or why it refused the table (carry set).
DLG_E_TALL         = $20        ; more rows than its width allows
DLG_E_NOBUTTON     = $21        ; no OK and no Cancel button
DLG_E_COMMAND      = $22        ; an unknown command byte
DLG_E_NOEND        = $23        ; no 0 byte ends the table
DLG_E_WIDE         = $24        ; wider than 80 columns
DLG_E_OPEN         = $25        ; a dialog is already open
DLG_E_FIELDS       = $26        ; more than one text field
DLG_E_DEFAULT      = $27        ; the default is not one of its buttons
; Why a menu table is refused.
MENU_E_TITLES      = $10        ; too many titles in a bar
MENU_E_BAR_WIDE    = $11        ; a bar's titles take more than 80 cells
MENU_E_DROP_SIZE   = $12        ; a drop-down with no items, or wider than 80 cells
MENU_E_ITEMS       = $13        ; too many items in a drop-down
MENU_E_ORIENT      = $14        ; the wrong orientation bit for a bar or a drop-down

; The bank-select register for $B000-$EFFF. Reads back what was written.
MODULE_BANK        = $FE23

; ---- PIA -------------------------------------------------------------------
; Which control keys are held RIGHT NOW. Distinct from the keystroke buffer at
; $FE00, which records what was typed and carries no key-up: polling that cannot
; tell held from released, and the host only auto-repeats the most recent key, so
; moving while firing is impossible through it. Real-time programs read here.
KEY_STATE          = $FE0F

; ---- 6551 ACIA -------------------------------------------------------------
; Status bit 5 is /DCD and is ACTIVE LOW: set means NO carrier.
ACIA_DATA          = $FE29
ACIA_STATUS        = $FE2A
ACIA_COMMAND       = $FE2B
ACIA_CONTROL       = $FE2C

; ---- VIC register port -----------------------------------------------------
; The 80x25 CP437 character and colour planes are inside the VIC, not in the
; 64K map. Set a cell index through VREG_ADDR_LO/HI, then read or write the
; auto-incrementing data ports.
VREG_ADDR_LO       = $FE2D      ; cell index low (0..1999)
VREG_ADDR_HI       = $FE2E      ; cell index high
VREG_CHAR          = $FE2F      ; glyph data port; auto-increments the index
VREG_COLOR         = $FE30      ; colour/attribute data port; auto-increments
VREG_ATTR          = $FE31      ; attribute latch [R][BR][bg:3][fg:3]
VREG_CMD           = $FE32      ; command engine
VREG_STATUS        = $FE33      ; 0 = ready
VREG_CURSOR_LO     = $FE34      ; displayed cursor cell low
VREG_CURSOR_HI     = $FE35      ; cursor cell high; bit7 = hidden
VREG_CMD_PARAM     = $FE36      ; fill char for clear / fill-row / scroll
VREG_SCROLL_BOT    = $FE37      ; scroll-region bottom row

; Frame counter. READ: increments once per frame, wrapping; not a flag and not
; cleared by reading, so any number of readers see the same value and a delta above
; one says frames were missed. WRITE any value: present -- this frame is finished,
; show it now rather than at the next boundary. A program that presents is shown a
; frame sooner; one that never does is repainted at every boundary as before.
VREG_FRAME         = $FECD

; The commands a .PRG issues. The VIC answers more of them -- row sizing, font
; bank select, fine scroll -- which only the kernel drives; see docs/board.md.
VCMD_CLEAR         = $01        ; fill the screen (char = param, colour = latch)
VCMD_SCROLL_UP     = $02        ; scroll up one row, blank the bottom
VCMD_SCROLL_DOWN   = $03        ; scroll down one row, blank the top
VCMD_FILL_ROW      = $04        ; fill the row holding the current cell
VCMD_SCROLL_TOP    = $07        ; set the scroll-region top row (row = param)

; ---- RTC -------------------------------------------------------------------
; Writing RTC_LATCH snapshots the live clock into the read registers. Programs
; use it to seed an RNG so a run differs from the last, and to drive a 1 Hz tick.
RTC_LATCH          = $FE55
RTC_SEC            = $FE56      ; BCD seconds
RTC_MIN            = $FE57      ; BCD minutes
RTC_HOUR           = $FE58      ; BCD hours
RTC_FATTIME_LO     = $FE5D      ; host-packed FAT time, low
RTC_FATTIME_HI     = $FE5E      ; host-packed FAT time, high

; ---- VIC soft font ---------------------------------------------------------
; The glyph shapes are RAM inside the chip, reached through this index/data pair.
; They are NOT in the 6502's address space, so redefining a character costs no
; memory here -- but every byte of font data costs a port write. Sixteen sets.
VREG_FONT_LO       = $FE62      ; font byte index low
VREG_FONT_HI       = $FE63      ; font byte index high
VREG_FONT_DATA     = $FE64      ; font data port; auto-increments

; ---- VIC soft palette ------------------------------------------------------
; Sixteen colour slots, three bytes each. Every attribute byte names SLOTS, not
; colours, so these decide what the whole machine looks like. The index counts
; bytes, so restating one slot is a seek and three writes.
;
; A program only touches this if it has an opinion about its colours: load them
; on entry and the DOS puts the theme back when it gets the screen again. A
; program with no opinion inherits whatever is loaded, which is what you want
; from anything that is mostly text.
VREG_PAL_IDX       = $FECB      ; palette byte index (0..47)
VREG_PAL_DATA      = $FECC      ; palette data port; auto-increments

; ---- VIC sprites -----------------------------------------------------------
; 17 sprites of SPR_STRIDE bytes each, $FE65-$FECA.
SPR0               = $FE65
SPR_STRIDE         = 6

; ---- VIC sprite pattern RAM ------------------------------------------------
; 256 image slots of 16x16 pixels at 4 bits a pixel, 128 bytes each, inside the
; chip like the font and reached through this index/data pair. Slot n starts at
; byte n*128. Two pixels a byte, the LEFT one in the high nibble; 0 is
; transparent, 1-15 are palette slots. A sprite shows a slot instead of a glyph
; when SPR_BITMAP is set in its Y high byte (offset 3), and size then counts
; 16x16 slots rather than 8x16 cells.
VREG_SPRPAT_LO     = $FECE      ; pattern byte index low
VREG_SPRPAT_HI     = $FECF      ; pattern byte index high
VREG_SPRPAT_DATA   = $FED0      ; pattern data port; auto-increments
SPR_BITMAP         = $40        ; Y high byte: glyph register names a pattern slot

; ---- VIC raster --------------------------------------------------------------
; The line the beam is on: 0-399 are drawn, 400-499 are blanking (500 lines a
; frame, about 133 cycles a line at 4 MHz). Read LO first: it latches HI, so the
; pair is one coherent line even when the beam crosses 255/256 between the reads.
; A palette, fine-scroll or font change made on a visible line takes effect from
; that line down -- that is what a split is.
VREG_RASTER_LO     = $FED1      ; line bits 7-0; reading latches HI
VREG_RASTER_HI     = $FED2      ; bit 0 = line bit 8, bit 7 = in blanking
; Written, the same two registers set the COMPARE line: when the beam reaches it
; the raster interrupt goes pending, and with it enabled the VIC pulls IRQ.
VREG_RASTER_CTL    = $FED3      ; R: bit 7 pending, bit 0 enabled; W: bit 0 enable, bit 7 ack

; The clock's slow switch. The machine runs at 4 MHz; write CPU_SLOW and it runs at
; 1 MHz -- timer, display and sound still in real time -- until CPU_FULL is written
; back. For code that times itself by counting cycles and was written for a 1 MHz
; 6502. Read it to save the setting and put it back. A reset, and the DOS prompt,
; return the machine to full speed.
CPU_SPEED          = $FED4      ; R/W bit 0: 0 = 4 MHz, 1 = 1 MHz
CPU_FULL           = $00
CPU_SLOW           = $01

; The mouse: the host pointer, absolute, in nominal pixels (X 0-639, Y 0-399).
; Reading MOUSE_X_LO latches X-high and Y so the three read as a coherent pair.
; With no host pointer (console build, headless harness) every register, MOUSE_CTL
; included, reads 0, even after capture is written: use the keyboard then.
MOUSE_X_LO         = $FED5      ; X bits 7-0; read latches X_HI, Y
MOUSE_X_HI         = $FED6      ; X bits 9-8, from the latch
MOUSE_Y_LO         = $FED7      ; Y bits 7-0, from the latch
MOUSE_Y_HI         = $FED8      ; Y bit 8, from the latch
MOUSE_BTN          = $FED9      ; bit 0 left, 1 right, 2 middle, held now
MOUSE_WHEEL        = $FEDA      ; wrapping wheel-step counter; reading does not clear
MOUSE_CTL          = $FEDB      ; bit 0 capture (guest owns the mouse)

.endif
