; ================================================================
; gui.asm - the MFC desktop (DESK), as module bank 2
; ================================================================
; Version:      0.11 (slice 7: the timer table, and the menu bar's clock)
; Bank:         2 (MODULE_BANK), entry table at $B000 (GUI_ENTRY)
;
; Reached from DESK.PRG (programs/desk), a 21-byte stub that maps bank 2 and jumps to
; $B000. A module's window is ROM, so this keeps no writable state in $B000-$EFFF;
; its state page is $0400-$07FF and its zero page $45-$5A (docs/gui_os_design.md,
; Question 3), and START_NAME is in page 2 ($02F5-$02FD, kernel_vars.inc), where a
; program DESK launches cannot overwrite it. It leaves through K_RETURN_MODULE, as
; BASIC and FORTH do.
;
; A program uses the toolkit through the slots after the desktop's: open, close, dialog,
; menubar, run and quit (docs/gui_os_design.md, Question 6, "Entering and leaving the
; toolkit").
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
;   - nothing else in the GUI runs from the IRQ but three steps, once a frame, from the
;     last band's interrupt: K_PTR_POLL (the pointer, sprite 16; Question 2), the timer
;     table's countdown (GUI_PROC_TICK) and the press flag. The last two only count and mark:
;     the main loop consumes the marks, and calls the vectors and the processes that are due
;     (no queue). No process's routine is ever entered from the interrupt.
; ================================================================

.PC02

.include "kernel_vars.inc"

; The $FF00 ABI entries this module calls.
K_GET_KEYSTROKE  = $FF09
K_CLEAR_SCREEN   = $FF0C
K_RETURN_MODULE  = $FF12
K_WAIT_FRAME     = $FF42
K_SET_ATTR       = $FF2D
K_RASTER_IRQ     = $FF45
K_PTR_POLL       = $FF48
K_PTR_SHOW       = $FF4B
K_CELL_FILL      = $FF4E
K_CELL_BLIT      = $FF51

; The DOS ABI (programs/common/mfc.inc): the font file is read through these.
FS_OPEN          = $AF03        ; A/X = name, Y = 0 read; C set = not found
FS_GETB          = $AF06        ; C clear + A = byte, C set = end of file
FS_CLOSE         = $AF0C
FS_DIR_FIRST     = $AF0F        ; C clear + DOS_ENTRY = the first entry; C set = none
FS_DIR_NEXT      = $AF12        ;   and the next
DOS_ENTRY        = $0320        ; 32 B: the entry FS_DIR_* returned (FAT layout)
DOS_CWD_NAME     = $036A        ; 9 B: the current drawer's name, NUL-terminated; "" = root
DIR_ATTR         = $0B          ; DOS_ENTRY offsets: the attribute byte
DIR_SIZE         = $1C          ;   and the size, 4 bytes little-endian
ATTR_DRAWER      = $10          ; the attribute's subdirectory ("drawer") bit
K_DEC_STR        = $FF57        ; 32-bit value at A/X -> digits at (MON_MSG_PTR), Y = length
K_GET_JIFFIES    = $FF39        ; A/X = the 60 Hz tick counter, low/high
FS_CHDIR         = $AF24        ; A/X = drawer name (resolved in root), "" = root; C set = failed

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
BAR_ATTR         = $70          ; menu bar colours: foreground 0 (black) on background 7
MENU_ATTR        = $70          ; a dropped menu's colours: the bar's
MENU_HI_ATTR     = $07          ; a highlighted item (or open title): the cells' colours swapped

; ---- menu tables (docs/gui_os_design.md, "Menus and dialog boxes as data tables") ----
; Content only: a table says what a menu holds and the toolkit computes every rectangle.
; One byte of item count (bits 0-6) ORed with an orientation (bit 7), then GEOS's 5-byte
; item for each: a text pointer (word), a type byte and a target (word). The target is the
; item's routine (MENU_ACTION) or, for a menu bar's title, the menu table it drops (SUB_MENU).
HORIZONTAL       = $00          ; orientation bit of the count byte: a bar,
VERTICAL         = $80          ;   or a drop-down
MENU_COUNT       = $7F          ; the count's bits: all seven, so no count reads as a smaller one
MENU_ACTION      = $00          ; item types (GEOS const.inc)
DYN_SUB_MENU     = $40          ;   named for the convention; not built (out of scope)
SUB_MENU         = $80
MENU_HDR         = 1            ; header bytes; item k starts at MENU_HDR + MENU_ITEM * k
MENU_ITEM        = 5            ; bytes an item
SCREEN_CELLS     = 80           ; the screen's width in cells, and so the most a menu may take
MENU_MAX_TITLES  = 15           ; titles in a bar: BAR_X holds their slots and an end sentinel
MENU_MAX_ITEMS   = 20           ; items in a drop-down: rows 1-20 are bands 0-6, one spare set each
; Why a table was refused: GUI_MENUBAR and GUI_OPEN_MENU return one of these in A, carry
; set, having changed nothing but zero page. Distinct from each other, DLG_E_* and DLG_R_*.
MENU_E_TITLES    = $10          ; a bar of more than MENU_MAX_TITLES titles
MENU_E_BAR_WIDE  = $11          ; a bar whose title slots total more than 80 cells
MENU_E_DROP_SIZE = $12          ; a drop-down with no items, or wider than 80 cells
MENU_E_ITEMS     = $13          ; a drop-down of more than MENU_MAX_ITEMS items
MENU_E_ORIENT    = $14          ; a bar that is not HORIZONTAL, a drop-down that is not VERTICAL

; ---- dialog tables (the same section of the design; GEOS _DoDlgBox, dlgbox1a.s) ----
; Content only, as the menus are: a table says what a dialog holds, and GUI_DLG_OPEN works
; out its size, its place and where each part goes. A 3-byte header, then 3-byte commands
; (a command byte and a word), then a 0 byte:
;   +0 form   DEF_DB_POS: centred on the screen, rounded down to a cell; SET_DB_POS: its
;             top-left cell is at the column and row that follow, moved left or up as far as
;             it needs to end on the screen. Only bit 7 is read.
;   +1 column, +2 row   cells; read only for SET_DB_POS
;   +3 the commands. Command numbers are const.inc's where GEOS has the command:
;   DB_OK       1   0: an OK button (the word is not read)
;   DB_CANCEL   2   0: a Cancel button, drawn the same (the word is not read)
;   DBTXTSTR    11  string: a line of proportional text, on the next text row
;   DB_GETSTRING 13 buffer: a text field for a file name, on the next text row ("The text
;                   field", below; GEOS spells it DBGETSTRING). The word is the address of
;                   FLD_MAX + 1 bytes of RAM, the text and its NUL: what is there at the open
;                   is the field's initial text, and what is there after the close is what
;                   was typed.
;   DB_TITLE    $20 string: the title, in the dialog's top cell row, which takes colours of
;                   its own. GEOS has no title command, so $20 is MFC's own, clear of
;                   const.inc's numbers (OK 1 ... DB_USR_ROUT 19)
;   DB_DEFAULT  $22 button: the default button, DB_OK or DB_CANCEL as the word. Also MFC's own.
;                   It takes no room. Without it the default is OK, or Cancel with no OK button;
;                   the last one counts.
; The default button has a border DLG_BORDER pixels thick. The focus, a dotted line under the
; label, starts on it; Tab moves the focus to the other button, and Return presses the button
; that has it. ESC does nothing.
; The layout, in cell rows: the title's, a blank one, one for each DBTXTSTR and DB_GETSTRING in
; table order, a blank one, the buttons', a blank one (the first two are there with no title
; too). The width is the widest of the title, the text lines, the field (FLD_CELLS) and the
; button row, plus DLG_MARGIN cells each side, rounded up to whole cells. Title, text and field
; start DLG_MARGIN cells in. The buttons are
; DLG_BUTTON_W cells each, DLG_BUTTON_GAP apart, in table order, the group centred (rounded
; down to a cell). There is one button of each kind: a repeated DB_OK or DB_CANCEL adds
; nothing. A repeated title draws over the first.
; The limits: 80 columns, and by width the rows of DLG_ROWS_40 / _60 / _80 (the largest whose
; colours fit the blanking lines); at least one button; one field; a DB_DEFAULT that
; names a button the table has; no other command byte; the 0 within the table's first 256
; bytes, which is as far as the 8-bit offset reads.
SET_DB_POS       = $00          ; form byte (const.inc): the position is the table's
DEF_DB_POS       = $80          ;   centred
DB_OK            = 1            ; GEOS const.inc: OK = 1
DB_CANCEL        = 2            ; GEOS const.inc: CANCEL = 2
DBTXTSTR         = 11           ; GEOS const.inc: DBTXTSTR = 11
DB_GETSTRING     = 13           ; GEOS const.inc: DBGETSTRING = 13
DB_TITLE         = $20          ; MFC's own (GEOS has none)
DB_DEFAULT       = $22          ; MFC's own
DLG_HDR          = 3            ; header bytes: form, column, row
DLG_CMD_SIZE     = 3            ; bytes a command: the command, a word
DLG_ATTR         = $70          ; the dialog's colours: foreground 0 on background 7
DLG_TITLE_ATTR   = $1F          ; its title row: foreground 15 (white) on background 1
DLG_BUTTON_ATTR  = $0F          ; a button: foreground 15 on background 0
DLG_BUTTON_W     = 8            ; a button's width in cells (64 pixels; one cell row tall)
DLG_BUTTON_GAP   = 2            ; cells between two buttons: adjacent, they would look like one
DLG_BORDER       = 2            ; the default button's border, pixels thick, inside its cells
DLG_FOCUS_ROW    = 12           ; the focus mark: a pixel row of the button, under the label's
DLG_FOCUS_DOTS   = $AA          ;   ink (rows 2-11), and its byte in each cell but the end ones
DLG_MARGIN       = 2            ; cells between the widest part and the dialog's edge, each side
DLG_FIXED_ROWS   = 5            ; the rows that are not text: title, blank, blank, buttons, blank
SCREEN_ROWS      = 25           ; the screen's height in cells
DLG_ROWS_40      = 17           ; the most rows of a dialog of up to 40 columns,
DLG_ROWS_60      = 12           ;   of 41 to 60,
DLG_ROWS_80      = 9            ;   and of 61 to 80 (see "The colour writes in the blanking lines")
; What the dialog entry returns in A: from GUI_DIALOG, which button closed the dialog
; (DLG_R_*); from GUI_DIALOG and GUI_DLG_OPEN, carry set, why the table was refused
; (DLG_E_*), having changed nothing but zero page. All distinct, MENU_E_* included.
DLG_R_OK         = 1
DLG_R_CANCEL     = 2
DLG_E_TALL       = $20          ; more rows than its width allows
DLG_E_NOBUTTON   = $21          ; neither DB_OK nor DB_CANCEL
DLG_E_COMMAND    = $22          ; an unknown command byte
DLG_E_NOEND      = $23          ; no 0 byte within the 8-bit table offset
DLG_E_WIDE       = $24          ; wider than 80 columns
DLG_E_OPEN       = $25          ; a dialog is already open
DLG_E_FIELDS     = $26          ; more than one DB_GETSTRING
DLG_E_DEFAULT    = $27          ; DB_DEFAULT names a button the table does not have, or none
DLG_MAX_BANDS    = 7            ; there are seven spare sets
SPARE_FIRST      = 9            ; the spare font sets are 9-15 (sets 0-8 hold the plane)
FLD_CELLS        = 14           ; a text field's width in cells: 12 of the font's widest glyphs
                                ;   (9 pixels), the caret and the outline fit in 112 pixels
FLD_MAX          = 12           ; the most characters: an 8.3 name with its dot
CARET_FRAMES     = 30           ; the caret is shown, then hidden, for this long
CARET_TOP        = 2            ; its first pixel row in the field's cell row,
CARET_ROWS       = 12           ;   and how many it has
CARET_PROC       = 1            ; its entry in DESK_PROCS
CARET_BIT        = 1 << CARET_PROC

; ---- the directory window (slice 4; see "The directory window" below) ----
WIN_DEF_CX       = 2            ; DESK's window: cells 2-77 by rows 2-21, below the bar
WIN_DEF_CY       = 2
WIN_DEF_CW       = 76
WIN_DEF_CH       = 20
WIN_ATTR         = $F0          ; its body and info line: foreground 0 on background 15
WIN_TITLE_ATTR   = $1F          ; its title row: foreground 15 on background 1
SEL_ATTR         = $0F          ; the selected icon's name row: foreground 15 on background 0
WIN_MAY_CLOSE    = $80          ; WIN_FLAGS: draw a close box in the title row
SLOT_COLS        = 6            ; icon slots: 6 across, 4 down (24, a page of records)
SLOT_W           = 12           ;   each 12 cells wide (96 pixels)
SLOT_H           = 4            ;   and 4 cell rows tall: the icon's 2, the label, a gap
SLOT_DX          = 2            ; the first slot's cell, from the window's top-left
SLOT_DY          = 3            ;   (under the title row, the info line and a blank row)
ICON_DX          = 5            ; the 2x2-cell icon's column in its slot (centred)
REC_ATTR         = 11           ; a record: 11 name, 1 attribute, 3 size, 1 spare
REC_SIZE         = 12
LAUNCH_LOW       = $0800        ; GUI_LAUNCH: a body must start at or above user RAM's start
LAUNCH_END       = $8800        ;   and end at or below $87FF (this is one past it)
KIND_PRG         = 0            ; (WIN_KIND's EXT_TAB order: PRG first)
KIND_FILE        = 3            ; icon kinds: 0 program, 1 text, 2 basic, 3 file, 4 folder
KIND_FOLDER      = 4
; The GUI header a .PRG may open with: docs/gui_os_design.md, Question 6, "The file
; layout". Offsets are into the file as stored, the 2-byte load address first. The tests
; build their header bytes from these (they are exported), and the gui_header_layout test
; compares them with that section.
HDR_JMP          = 2            ; 3 B: JMP to the real entry
HDR_MAGIC        = 5            ; 3 B: "GUI"
HDR_VERSION      = 8            ; the format version, HDR_FORMAT
HDR_FLAGS        = 9            ; (not honoured yet)
HDR_ICON_W       = 10           ; the icon's width in cells, HDR_CELLS
HDR_ICON_H       = 11           ;   and height
HDR_ATTRS        = 12           ; 4 B: the icon's attributes, one a cell
HDR_GLYPHS       = 16           ; 64 B: the icon's glyphs, row-major
HDR_NAME         = 80           ; 16 B: the display name, NUL padded (may have no NUL)
HDR_CODE         = 96           ; the header's length: a shorter file has none
HDR_FORMAT       = 1
HDR_CELLS        = 2
.assert HDR_MAGIC + 3 = HDR_VERSION && HDR_VERSION + 1 = HDR_FLAGS && HDR_FLAGS + 1 = HDR_ICON_W && HDR_ICON_W + 1 = HDR_ICON_H, error, "the GUI header's fields do not follow one another"
.assert HDR_ICON_H + 1 = HDR_ATTRS && HDR_ATTRS + 4 = HDR_GLYPHS && HDR_GLYPHS + 64 = HDR_NAME && HDR_NAME + 16 = HDR_CODE, error, "the GUI header's fields do not follow one another"
DBL_CLICK_JIFFIES = 30          ; a double-click: two presses on one drawer at most this many
                                ;   jiffies apart (half a second), read with K_GET_JIFFIES

; ---- the proportional font (loaded from SYSTEM/DESK.FNT into user RAM) ----
; The file is a GEOS-style strip, generated by tools/mkfont from the CP437 8x16 ROM
; glyphs. All multi-byte values are little-endian:
;   +0  2   magic "PF"
;   +2  1   height in pixel rows (16)
;   +3  1   baseline offset: rows from the glyph top to the baseline (12)
;   +4  1   first character ($20)       +5  1   last character ($7E)
;   +6  2   strip width in bytes (under 256)
;   +8  2*96 bit offset of each glyph in a strip row, one more entry than glyphs;
;           the last is the strip's width in bits, so a glyph's width is the
;           difference of neighbouring entries (ink columns plus one of spacing)
;   +200    height * strip width bytes, row 0 first; bit 7 of a row's first byte is
;           column 0, a set bit is foreground
; The renderer reads this layout at fixed offsets (FONT_IDX, FONT_STRIP), so it takes
; exactly the $20-$7E range mkfont writes.
FONT_RAM         = $7000        ; where the file is loaded: user RAM, clear of $0800 programs
FONT_END         = $7800        ; a longer file is refused
FONT_SW          = FONT_RAM + 6 ; strip width in bytes
FONT_IDX         = FONT_RAM + 8 ; the bit-offset table
FONT_STRIP       = FONT_RAM + 200
FONT_FIRST       = $20
FONT_COUNT       = 95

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
TXT_PTR          = $54          ; 2  GUI_TEXT: the string (and the font loader's store pointer)
TXT_ROWP         = $56          ; 2  GUI_GLYPH: the strip byte under the glyph's first column, this row
TXT_T            = $58          ;    GUI_GLYPH: the row's bits, high byte
TXT_R            = $59          ;    GUI_GLYPH: the row's bits, low byte
TXT_N            = $5A          ;    (GUI_GLYPH counts its rows in X: DCK_DEF's)
MENU_PTR         = $52          ; 2  the menu table being read. Shares PAINT_BAND:
                                ;   GUI_PAINT_DESKTOP runs only in GUI_OPEN, never with a
                                ;   menu table in hand (the 22-byte budget has no spare)
; The menu checks' scratch, shared with the mapper's and GUI_GLYPH's: a refusal may write
; no byte of the state page, and nothing is mapped or drawn while a table is checked.
CHK_COL          = MAP_X        ;    GUI_OPEN_MENU: the column its caller wants
CHK_ITEM         = MAP_X+1      ;    offset of the item being measured
CHK_N            = MAP_Y        ;    items still to measure
CHK_W            = MAP_Y+1      ;    cells so far: the bar's total, or the widest item
STR_W            = TXT_ROWP     ; 2  GUI_STR_WIDTH out: the string's width in pixels
; The dialog check's scratch and its result, in the same bytes for the same reason. DCK_CX to
; DCK_CH are in DLG_CX's order.
DCK_W            = MAP_X        ; 2  DLG_CHECK: the widest string, in pixels
DCK_BTNS         = MAP_Y        ;    the buttons the table has: bit 0 OK, bit 1 Cancel
DCK_FIRST        = MAP_Y+1      ;    the left one: 0 OK, 1 Cancel
DCK_CX           = MAP_SET      ;    the dialog's rectangle in cells
DCK_CY           = MAP_GLYPH
DCK_CW           = MAP_ROW
DCK_CH           = MAP_BIT      ;    (while the table is read: its text rows)
DCK_CMD          = MAP_FONT     ;    offset of the command being read
DCK_GROUP        = MAP_FONT+1   ;    the button row's width in cells
DCK_FLD          = MAP_TMP      ;    non-zero: the table has a text field
DCK_DEF          = TXT_N        ;    the default button: 0 OK, 1 Cancel. (While the table is read:
                                ;    0 not named, 1 OK, 2 Cancel, $80 a word that is neither)

; ---- state page $0400-$07FF ----
BAND_SET         = $0400        ; 16 B: font set of each band, indexed by band (9 used)
BAND_IDX         = $0410        ;    the band whose start the next raster IRQ switches to
; The timer table (slice 7, "Processes" below), in the gaps around the drawer state: a bit a
; process (PROC_MASK) in each flag byte, so the interrupt sets and the main line clears with
; TSB and TRB, and neither can lose the other's. The interrupt reads only these, never zero page.
PROC_MAX         = 4            ; processes the table holds
PROC_ENTRY       = 3            ; bytes a process in the table given to GUI_PROC_INIT
PROC_ALL         = $0F          ; every process's bit
PROC_COUNT       = $0411        ; 4 B: frames left, a process each
PROC_IVAL        = $0415        ; 4 B: the interval each count restarts from
PROC_DUE         = $0419        ; due: set by the interrupt, cleared as the main loop runs it
PROC_FROZEN      = $041D        ; frozen: neither counted down nor run
PROC_TBL         = $041E        ; 2  the table GUI_PROC_INIT was given
CLK_HOUR         = $046C        ; the time the clock shows, BCD; $FF none yet
CLK_MIN          = $046D
PROC_PEND        = $046E        ; to be started by the main loop's next pass
; Drawer navigation (slice 4, "The directory window" below), in the gap after PROC_DUE:
; nothing else in the module writes these, and a drawer change writes only DC_*.
; START_NAME, the drawer DESK started in (restored by GUI_QUIT), is page 2's $02F5-$02FD
; (kernel_vars.inc): it must outlive a launched program, which may write all of this page.
DC_SLOT          = $041A        ; the drawer slot of the last press, $FF none (the double-click)
DC_TIME          = $041B        ; 2  the jiffies of the last press on a drawer
TXT_MASKL        = $0420        ; GUI_GLYPH: the glyph's columns in the left font byte
TXT_NMASKL       = $0421        ;   and the complement
TXT_MASKR        = $0422        ;   the same in the right font byte
TXT_NMASKR       = $0423
TXT_SHL          = $0424        ; net bit shift, a count
TXT_DIR          = $0425        ;   its direction: 0 left, $80 right
TXT_ADV          = $0426        ; the glyph's advance in pixels
TXT_LIDX         = $0427        ; 2  font byte index of the left byte, this row
TXT_RIDX         = $0429        ; 2  and of the byte to its right (one cell on = +16)
TXT_DORIGHT      = $042B        ; non-zero: the glyph spills into the right byte
TXT_BUFL         = DLG_BUF      ; 16 B: the left cell's bytes while a glyph is merged,
TXT_BUFR         = DLG_BUF + 16 ;   16 B: the right cell's. DLG_BUF is a bounce buffer
                                ;   live only inside one band-copy chunk, never across text
                                ;   (WIN_HEADER keeps a file's header there, and is done
                                ;   with it before it draws the first glyph)
TXT_B0           = $042C        ; 2  the glyph's bit offset in a strip row
TXT_BITOFF       = $042E        ; its offset inside its first strip byte
TXT_S            = $042F        ; the pen's offset inside its font byte (x mod 8)
; The event layer (flag and vector, no queue): the last band's IRQ sets EVT_PRESS and
; records where; the main loop consumes it and calls the vectors.
EVT_FLAGS        = $0430        ; bit 0 EVT_PRESS: button 1 went down (TSB'd by the IRQ, TRB'd by the loop)
EVT_PREV         = $0431        ; the IRQ's last sight of button 1 (0 or 1)
EVT_X            = $0432        ; 2  where the last press happened
EVT_Y            = $0434        ; 2
HIT_X            = $0436        ; 2  the point GUI_INREGION tests
HIT_Y            = $0438        ; 2
VEC_MOUSE        = $043A        ; 2  called when a press is flagged
VEC_MAIN         = $043C        ; 2  called every pass (GEOS's appMain)
WTMP             = $043E        ; 2  scratch
EVT_PRESS        = $01
NAME_BUF         = $0440        ; 16 B: the font file's name, in RAM for FS_OPEN
; Menu state, $0450-$0481 (the design's 64-byte "menu stack and records").
R_TOP            = $0450        ; 8 B, the region GUI_INREGION tests, in the table's order:
R_BOT            = $0452        ;   top, bottom, left, right, each a word of pixels, inclusive
R_LEFT           = $0454
R_RIGHT          = $0456
MENU_TBL         = $0458        ; 2  the open drop-down's table
MENU_OPEN        = $045A        ; non-zero: a drop-down is showing
MENU_HI          = $045B        ; the highlighted item, $FF none
MENU_CX          = $045C        ; the drop-down's rectangle in cells (GUI_OPEN_MENU's layout): column,
MENU_CY          = $045D        ;   row, width, height -- in this order, matching RC_*
MENU_CW          = $045E
MENU_CH          = $045F
MENU_N           = $0460        ; its items, one to a row
MENU_TARGET      = $0461        ; 2  the chosen item's routine
RC_X             = $0463        ; the cell rectangle the drawing routines work on
RC_Y             = $0464
RC_W             = $0465
RC_H             = $0466
RC_ROW           = $0467        ; its row counter
RC_MODE          = $0468        ; GUI_RECT_PIXELS: 0 clear, else pattern
BAR_N            = $0469        ; titles in the bar
BAR_I            = $046A        ; loop counters
ITEM_Y           = $046B        ; offset of an item in its table
TEST_COUNT       = $046F        ; the test item's effect: counts its calls
ITEM_K           = $0470
BAR_SEL          = $0471        ; the open title + 1, 0 none
BAR_X            = $0472        ; 16 B: each title's slot, as a start cell; slot n is the end
BAR_TBL          = $0482        ; 2  the bar's menu table (GUI_MENUBAR's A/X; DESK's is MENU_TAB)
; The decorate pass's counters (WIN_HEADER), in the gap before the dialog block.
DEC_I            = $0484        ; a count: header bytes read, attributes, glyphs drawn
DEC_N            = $0485        ; icon bytes streamed, then the display name's kept characters
DEC_W            = $0486        ; their width in pixels
DEC_REC          = $0487        ; the next record WIN_FILL_STEP looks at; WIN_N or more: all done
RUN_QUIT         = $0488        ; non-zero: GUI_RUN returns (GUI_END_RUN sets it, GUI_RUN clears it)
SEL_SLOT         = $0489        ; the selected icon's slot, $FF none (GUI_WIN_CLICK)
FLD_ON           = $048A        ; non-zero: the open dialog has a text field (every open writes it)
DLG_FOCUS        = $048B        ; the button with the focus: 0 OK, 1 Cancel (every open writes it)
; The open dialog, $0490-$04CF (GUI_DLG_OPEN and GUI_DLG_CLOSE; see "Dialogs" below).
DLG_FIRST        = $0490        ; (the first byte of the block, for the asserts)
DLG_TBL          = $0490        ; 2  the open dialog's table
DLG_CX           = $0492        ; its rectangle in cells (GUI_DLG_OPEN's layout): column, row,
DLG_CY           = $0493        ;   width, height -- in this order, matching RC_*
DLG_CW           = $0494
DLG_CH           = $0495
DLG_B0           = $0496        ; the first band its cells touch
DLG_NB           = $0497        ;   and how many
DLG_OPEN         = $0498        ; non-zero: a dialog is showing
DLG_DRAW         = $0499        ; bit 7: GUI_MAP maps through DLG_SPARE (drawing into the copies)
DLG_DONE         = $049A        ; non-zero: a button was chosen (its DLG_R_*), the modal loop ends
DLG_VEC          = $049B        ; 4  VEC_MOUSE and VEC_MAIN as they were before the dialog
DLG_BAND         = $049F        ; DLG_COPY_BAND: the band being copied
DLG_SPAN         = $04A0        ;   the glyph its next run outside the dialog starts at
DLG_LEFT         = $04A1        ;   DLG_COPY_TO: glyphs of the run still to copy
DLG_HASTTL       = $04A2        ; non-zero: the table had a title
DLG_CMD          = $04A3        ; offset of the next command byte in the table
DLG_MODE         = $04A4        ; DLG_COLOURS: 0 save, bit 7 restore
DLG_ROW          = $04A5        ; loop counters (DLG_COPY_BAND: the row in the band; DLG_COMMANDS: the next text row)
DLG_N            = $04A6
DLG_LASTB        = $04A7        ; DLG_COLOURS: the band of the previous row
DLG_TAIL         = $04A8        ;   and the next byte's offset in that band's set tail
DLG_ATTRV        = $04A9        ; DLG_FILL_COLOURS: the attribute
DLG_CELL         = $04AA        ; 2  a cell index, row * 80 + column, for VREG_ADDR
DLG_SRC          = $04AC        ; 2  DLG_COPY_TO: font byte index of the source
DLG_DST          = $04AE        ; 2    and of the destination
DLG_SPARE        = $04B0        ; 16 B: the set GUI_MAP gives each band while DLG_DRAW is set
DLG_PREV         = $04C0        ; 16 B: BAND_SET as it was before the open
DLG_BTNX         = $04D0        ; 2  the buttons' cells (8x1 cells from here), index 0 OK, 1 Cancel
DLG_BTNY         = $04D2        ; 2
DLG_BTNH         = $04D4        ; 2  non-zero: the table had that button
DLG_RESULT       = $04D6        ; the Dialog item's result: what GUI_DEMO_DIALOG got (DLG_R_* or DLG_E_*)
DLG_LAST         = $04D6        ; (the last byte of the block)
DLG_BUF          = $0600        ; 128 B: the band copy's bounce buffer
DLG_BUF_SIZE     = 128
; The window and its directory listing, $04D7-$04F8 (see "The directory window" below).
; The window's own state comes first (open/draw/erase read only this), then the listing's.
WIN_FIRST        = $04D7        ; (the first byte of the block, for the asserts)
WIN_CX           = $04D7        ; the window's rectangle in cells: column, row, width,
WIN_CY           = $04D8        ;   height -- in this order, matching RC_*
WIN_CW           = $04D9
WIN_CH           = $04DA
WIN_FLAGS        = $04DB        ; bit 7 WIN_MAY_CLOSE: the title row has a close box
WIN_TITLE        = $04DC        ; 2  the title string
WIN_N            = $04DE        ; records the listing holds, 0-24
WIN_N32          = $04DF        ; 4  WIN_N as the 32-bit value K_DEC_STR reads
WIN_I            = $04E3        ; the record being shown
WIN_SX           = $04E4        ; its slot's top-left cell: column
WIN_SY           = $04E5        ;   and row
WIN_STR          = $04E6        ; 16 B: a label, or the count line, NUL-terminated
WIN_W            = $04F6        ; 2  the label's width in pixels
WIN_LAST         = $04F7        ; (the last byte of the block)
PAT_BUF          = $04F8        ; 8 B: GUI_PAINT_DESKTOP's copy of the current pattern
; The open dialog's text field ("The text field" below): written only by a dialog that has one.
FLD_FIRST        = $0500        ; (the first byte of the block, for the asserts)
FLD_BUF          = $0500        ; 2  the caller's buffer
FLD_LEN          = $0502        ; the characters in it, 0 to FLD_MAX
FLD_CX           = $0503        ; the field's first cell: column
FLD_CY           = $0504        ;   and row
FLD_PEN          = $0505        ; 2  the caret's pixel column, just after the last character
FLD_ESC          = $0507        ; keys: 0 none, 1 after an ESC, 2 inside an ESC [ sequence
FLD_I            = $0508        ; FLD_DRAW: the character being drawn
FLD_LAST         = $0508        ; (the last byte of the block)
WIN_REC          = $0680        ; 384 B: the listing, 24 records of 16 bytes (Question 5)
WIN_MAX          = 24
WIN_RECSZ        = 16

; Free: $048C-$048F and $0509-$05FF, 251 bytes.
; Nothing new overlaps what was there, and the build fails if it does. The state page runs BAND_SET ($0400) ...
; BAR_X ($0472-$0481), the bar's table ($0482-$0483), then the dialog block, the window's,
; the text field's at $0500 and the free bytes after it, and the copy buffer; zero page
; is unchanged ($45-$5A: the dialog reads its table through MENU_PTR and draws through
; MAP_* and TXT_PTR, and never runs with a menu table in hand -- the menu closes before
; an item's routine runs). An open drop-down keeps what it covers through the dialog
; block too (MNU_SAVE: DLG_CX..DLG_NB, DLG_SPARE, DLG_MODE and the copy counters), for
; the same reason, so it adds no state of its own.
.assert BAR_X + 16 = BAR_TBL && BAR_TBL + 2 <= DLG_FIRST, error, "dialog state overlaps the menu state"
.assert BAR_TBL + 2 <= DEC_I && DEC_W < DLG_FIRST, error, "the decorate counters overlap"
.assert DEC_REC > DEC_W && DEC_REC < DLG_FIRST, error, "the decorate pass's record number overlaps"
.assert RUN_QUIT > DEC_W && RUN_QUIT <> DEC_REC && RUN_QUIT < DLG_FIRST, error, "the quit flag overlaps"
.assert SEL_SLOT > DEC_W && SEL_SLOT > DEC_REC && SEL_SLOT > RUN_QUIT && SEL_SLOT < DLG_FIRST, error, "the selected slot overlaps"
.assert FLD_ON > SEL_SLOT && FLD_ON < DLG_FIRST, error, "the text field's flag overlaps"
.assert DLG_FOCUS > FLD_ON && DLG_FOCUS < DLG_FIRST, error, "the focused button overlaps"
.assert FLD_FIRST > PAT_BUF + 7 && FLD_BUF = FLD_FIRST && FLD_BUF + 2 = FLD_LEN && FLD_LEN + 1 = FLD_CX && FLD_CX + 1 = FLD_CY && FLD_CY + 1 = FLD_PEN && FLD_PEN + 2 = FLD_ESC && FLD_ESC + 1 = FLD_I && FLD_I = FLD_LAST, error, "the text field's block is mis-sized or overlaps PAT_BUF"
.assert FLD_LAST < $05FF && FLD_LAST < DLG_BUF, error, "the text field's state overlaps the tests' mark at $05FF or the copy buffer"
.assert HDR_CODE <= DLG_BUF_SIZE, error, "a GUI header does not fit the buffer WIN_HEADER reads it into"
.assert BAR_X + MENU_MAX_TITLES + 1 = BAR_TBL, error, "the title limit's end sentinel is not BAR_X's last byte"
.assert MENU_MAX_ITEMS / 3 + 1 <= DLG_MAX_BANDS, error, "a full drop-down touches more bands than there are spare sets"
.assert (DLG_ROWS_40 + 4) / 3 <= DLG_MAX_BANDS, error, "the tallest dialog can touch more bands than there are spare sets"
.assert DLG_PREV + 16 = DLG_BTNX && DLG_RESULT = DLG_LAST, error, "dialog state block mis-sized"
.assert DLG_LAST < $0500, error, "dialog state runs into the free page at $0500"
.assert DLG_BUF = $0600, error, "the copy buffer does not start after the free page"
.assert DLG_BUF + DLG_BUF_SIZE <= $0800, error, "the copy buffer leaves the state page"
.assert DLG_BUF_SIZE <= 128, error, "the copy buffer is over 128 bytes"
.assert MAP_X >= $45 && TXT_N <= $5A && MENU_PTR + 1 <= $5A, error, "zero page outside $45-$5A"
; The window block fills the gap after the dialog's, the records the page's last 384 bytes.
.assert WIN_FIRST = DLG_LAST + 1 && WIN_W + 2 = WIN_LAST + 1, error, "window state block mis-sized"
.assert WIN_STR + 16 = WIN_W && PAT_BUF = WIN_LAST + 1 && PAT_BUF + 8 = $0500, error, "window state or PAT_BUF runs into the free page at $0500"
.assert WIN_REC = DLG_BUF + DLG_BUF_SIZE, error, "the records do not follow the copy buffer"
.assert WIN_REC + WIN_MAX * WIN_RECSZ = $0800, error, "the records are not the state page's last 384 bytes"
.assert WIN_RECSZ = 16 && WIN_MAX = 24, error, "a record is 16 bytes and a page 24 records (Question 5)"
; The drawer DESK restores on quit is saved in page 2, above GUI_RETURN (RESET and STOP
; clear page 2 only up to it) and below $02FE, outside the state page a program may write.
; The double-click state stays here, after BAND_IDX, below every other block.
.assert START_NAME = GUI_RETURN + 1 && START_NAME + 9 <= $02FE, error, "START_NAME is not $02F5-$02FD"
.assert DC_SLOT > BAND_IDX && DC_TIME = DC_SLOT + 1, error, "drawer state mis-sized"
.assert PROC_COUNT > BAND_IDX && PROC_COUNT + PROC_MAX <= PROC_IVAL && PROC_IVAL + PROC_MAX <= PROC_DUE && PROC_DUE < DC_SLOT, error, "the timer table overlaps BAND_IDX or the drawer state"
.assert PROC_FROZEN >= DC_TIME + 2 && PROC_FROZEN < PROC_TBL && PROC_TBL + 2 <= TXT_MASKL, error, "the timer table overlaps the drawer state or the renderer's"
.assert CLK_HOUR > ITEM_Y && CLK_HOUR < CLK_MIN && CLK_MIN < PROC_PEND && PROC_PEND < TEST_COUNT, error, "the clock's state overlaps the menu state"
.assert PROC_ALL = (1 << PROC_MAX) - 1 && PROC_MAX <= 8, error, "PROC_ALL is not a bit a process"
.assert DC_TIME + 2 <= TXT_MASKL && TXT_MASKL < NAME_BUF && NAME_BUF + 16 <= R_TOP, error, "drawer state overlaps the renderer's"
.assert DC_TIME + 2 <= WIN_FIRST && DC_TIME + 2 <= DLG_FIRST && DC_TIME + 2 <= WIN_REC, error, "drawer state overlaps the window, dialog or records"

.segment "CODE"

; ----------------------------------------------------------------
; GUI_ENTRY - the entry table, the bank's first bytes. The addresses are the contract:
; programs/common/mfc.inc names them, and the gui_abi test holds the two together. New
; entries go at the end.
; ----------------------------------------------------------------
GUI_ENTRY:
        JMP GUI_DESKTOP         ; $B000: the desktop (DESK.PRG). Does not return
        JMP GUI_OPEN            ; $B003: the display, for a program. C set: no font file
        JMP GUI_CLOSE           ; $B006: back to a cleared text screen
        JMP GUI_DIALOG          ; $B009: A/X = a dialog table; A = DLG_R_*, or C set and why
        JMP GUI_SHOW_BAR        ; $B00C: A/X = a menu bar table; A = 0, or C set and why
        JMP GUI_RUN             ; $B00F: the event loop, until GUI_END_RUN
        JMP GUI_END_RUN         ; $B012: quit: GUI_RUN returns

GUI_DESKTOP:
        JSR GUI_INIT            ; and into the loop: nothing of DESK's sets RUN_QUIT
; ----------------------------------------------------------------
; GUI_RUN - the event loop, the desktop's and a program's (entry table slot $B00F). It
; returns once a routine it dispatched has called GUI_END_RUN. Clobbers A, X, Y.
; ----------------------------------------------------------------
GUI_RUN:
        STZ RUN_QUIT
; The main loop (GEOS's _MainLoop). While the directory window has icons
; to fill in, one file's a turn (WIN_FILL_STEP) and then a pass, with no wait for the frame:
; a press is dispatched between two files, with none open, and does what it does at any time.
; With nothing to fill in, or a menu open over the window, a pass and a wait for the frame.
; GUI_IDLE is the clean point the tests stop at: every icon is filled in, or a menu is open.
GUI_LOOP:
        JSR WIN_FILL_STEP
        BCC GUI_IDLE
        JSR GUI_PASS
        BEQ GUI_LOOP
        RTS
GUI_IDLE:
        JSR GUI_PASS
        BNE @quit
        JSR K_WAIT_FRAME
        BRA GUI_LOOP
@quit:  RTS

; GUI_PASS - one pass: consume the flags, drain the keyboard (keys are not events here, and
; a lone ESC is never an action), run the processes that are due, then the per-pass vector.
; Z clear: GUI_END_RUN was called.
GUI_PASS:
        LDA #EVT_PRESS
        TRB EVT_FLAGS           ; atomic test-and-clear: Z set = it was not set
        BEQ @keys
        JSR GUI_CALL_MOUSE
@keys:  JSR K_GET_KEYSTROKE
        BCS @keys
        JSR GUI_PROCS_RUN
        JSR GUI_CALL_MAIN
        LDA RUN_QUIT
        RTS

GUI_CALL_MOUSE:
        JMP (VEC_MOUSE)
GUI_CALL_MAIN:
        JMP (VEC_MAIN)

; ----------------------------------------------------------------
; GUI_INIT - the desktop's start-up: the drawer to restore on Quit, then the display (the
; steps GUI_OPEN shares: GUI_SETUP, GUI_PRESENT, GUI_POINTER, GUI_BANDS_ON) with the menu
; bar and the directory window on it.
; ----------------------------------------------------------------
GUI_INIT:
        LDA GUI_RETURN          ; 2: back from a program DESK launched (either return
        CMP #2                  ;   path), so START_NAME is still the drawer DESK first
        BEQ @kept               ;   started in: keep it
        LDX #8                  ; any other value: the drawer DESK starts in, before
@cwd:   LDA DOS_CWD_NAME,X      ;   anything can change the directory (GUI_QUIT restores
        STA START_NAME,X        ;   it, even from the no-font path below)
        DEX
        BPL @cwd
@kept:  STZ GUI_RETURN          ; the flag is spent: a later DOS_WARM lands at ]
        JSR GUI_SETUP
        BCC @font
        JMP GUI_QUIT            ; no font file: nothing was changed but this, so the
                                ;   ordinary quit puts everything back and lands at ]
@font:  JSR GUI_PAINT_AROUND    ; the fonts first, while the screen is still text: the
                                ;   desktop but under the window, which is drawn below
        LDA #<MENU_TAB
        LDX #>MENU_TAB
        JSR GUI_MENUBAR         ; the bar's pixels over the desktop, on row 0
        JSR GUI_PRESENT
        JSR GUI_BAR_CELLS       ; the bar's colours over its cells
        JSR GUI_POINTER         ; the arrow, shown BEFORE the handler exists (ruling 73):
                                ;   from here a STOP takes the kernel's clearing path
        JSR CLK_INIT            ; the clock's process set up, before the handler exists; it
                                ;   starts in the first pass, once the window is drawn
        JSR GUI_BANDS_ON
        JMP GUI_DIR_WINDOW      ; the window, drawn over the running bands (font load done:
                                ;   the listing's FS_DIR_* never meets an open file)

; ----------------------------------------------------------------
; GUI_OPEN - the toolkit's display for a program: the plain desktop, no menu bar, window or
; icons, with the pointer shown and the bands running. Entry table slot $B003.
; Out: C clear = open; C set = SYSTEM/DESK.FNT is missing or not a font, and the text screen,
; the bands and the font sets are as they were. Clobbers A, X, Y.
; START_NAME and GUI_RETURN are the desktop's, and are not touched: they bring it back, on
; its drawer, when a program it launched ends.
; ----------------------------------------------------------------
GUI_OPEN:
        JSR GUI_SETUP
        BCS @r
        STZ BAR_N               ; no bar, no icons and no close box for GUI_ON_CLICK to
        STZ WIN_N               ;   find: the state page may hold anything
        STZ WIN_FLAGS
        STZ PROC_TBL+1          ; nor the desktop's processes for a dialog's caret to join
        JSR GUI_PAINT_DESKTOP
        JSR GUI_PRESENT
        JSR GUI_POINTER         ; before the handler, as in GUI_INIT
        JSR GUI_BANDS_ON
        CLC
@r:     RTS

; ----------------------------------------------------------------
; GUI_CLOSE - let the display go: GUI_TEARDOWN, then a cleared text screen in the default
; colours with the cursor home. Entry table slot $B006. Clobbers A, X, Y. The caller puts
; MODULE_BANK back: this code cannot unmap the bank it runs in.
; ----------------------------------------------------------------
GUI_CLOSE:
        JSR GUI_TEARDOWN
        JMP K_CLEAR_SCREEN

; ----------------------------------------------------------------
; GUI_SHOW_BAR - a program's menu bar, drawn over the running display: GUI_MENUBAR's
; pixels and slots, then GUI_BAR_CELLS' colours. Entry table slot $B00C.
; In: A/X = a horizontal menu table. Out: C clear and A = 0, drawn. C set, A = MENU_E_*:
; refused, with nothing but zero page changed.
; ----------------------------------------------------------------
GUI_SHOW_BAR:
        JSR GUI_MENUBAR
        BCS @r
        JSR GUI_BAR_CELLS
        LDA #0
        CLC
@r:     RTS

; GUI_END_RUN - make GUI_RUN return, once the routine calling this has returned to it.
; Entry table slot $B012. Clobbers A.
GUI_END_RUN:
        LDA #1
        STA RUN_QUIT
        RTS

; ----------------------------------------------------------------
; GUI_SETUP - load the font, then set the event, menu, dialog and band state for a display
; not yet shown, with the desktop pattern current. C set: no font, nothing changed but the
; state page and zero page.
; ----------------------------------------------------------------
GUI_SETUP:
        LDA #$FF
        STA DC_SLOT             ; no press yet
        JSR GUI_LOAD_FONT       ; first, while a failure can still leave cleanly
        BCC @font
        RTS
@font:  LDA #$80
        STA VREG_CURSOR_HI      ; hide the hardware cursor
        STZ EVT_FLAGS           ; the event layer and menu state, before the IRQ exists
        STZ EVT_PREV
        LDA #PROC_ALL           ; no process runs: GUI_INIT sets the desktop's up, and a
        STA PROC_FROZEN         ;   program's display has none
        STZ PROC_DUE
        STZ PROC_PEND
        STZ MENU_OPEN
        STZ BAR_SEL
        STZ TEST_COUNT
        STZ DLG_OPEN
        STZ DLG_DRAW            ; GUI_MAP reads BAND_SET
        LDA #$FF
        STA MENU_HI
        LDA #<GUI_ON_CLICK
        STA VEC_MOUSE
        LDA #>GUI_ON_CLICK
        STA VEC_MOUSE+1
        LDA #<GUI_ON_FRAME
        STA VEC_MAIN
        LDA #>GUI_ON_FRAME
        STA VEC_MAIN+1
        LDX #0
@bands: TXA                     ; band b shows font set b to start with
        STA BAND_SET,X
        INX
        CPX #BAND_COUNT
        BNE @bands
        LDA #PAT_GREY
        JSR GUI_SETPATTERN
        CLC
        RTS

; GUI_PRESENT - show the painted plane: render from font RAM, set 0 for the top band, and
; the cell plane in the desktop's colours.
GUI_PRESENT:
        LDA #kCmdFontRam
        STA VREG_CMD            ; (takes no parameter) render from font RAM
        LDA #0
        JSR GUI_FONT_SET        ; set 0 for the top band
        JMP GUI_CELLS

; GUI_BANDS_ON - start the band split: the first compare line, then the handler.
GUI_BANDS_ON:
        LDA #1
        STA BAND_IDX            ; the first interrupt starts band 1, on line 48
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
; GUI_LOAD_FONT - read SYSTEM/DESK.FNT into FONT_RAM through the DOS ABI.
; Out: C clear = loaded; C set = missing, over-long or not a font file.
; ----------------------------------------------------------------
GUI_LOAD_FONT:
        LDY #0                  ; FS_OPEN splits a drawer path in place, so the name
@name:  LDA FONT_NAME,Y         ;   must be RAM, not this ROM: copy it to the state page
        STA NAME_BUF,Y
        BEQ @named
        INY
        BRA @name
@named: LDA #<NAME_BUF
        LDX #>NAME_BUF
        LDY #0                  ; read
        JSR FS_OPEN
        BCS @fail
        LDA #<FONT_RAM
        STA TXT_PTR
        LDA #>FONT_RAM
        STA TXT_PTR+1
@byte:  JSR FS_GETB             ; (leaves X undefined, so Y is set each time)
        BCS @eof
        LDY #0
        STA (TXT_PTR),Y
        INC TXT_PTR
        BNE @room
        INC TXT_PTR+1
@room:  LDA TXT_PTR+1
        CMP #>FONT_END
        BCC @byte
        JSR FS_CLOSE            ; too long to be ours
        BRA @fail
@eof:   JSR FS_CLOSE
        LDA FONT_RAM
        CMP #'P'
        BNE @fail
        LDA FONT_RAM+1
        CMP #'F'
        BNE @fail
        CLC
        RTS
@fail:  SEC
        RTS

; ----------------------------------------------------------------
; GUI_GLYPH - draw character A at the pen (MAP_X, MAP_Y) and move the pen on by the
; glyph's width. The pen's x is any pixel 0-639; its y must be the top of a cell row
; (a multiple of 16, under 400), so a glyph's 16 pixel rows are 16 consecutive bytes of
; one cell. A pen outside that draws nothing and does not move (GUI_PEN_OK), and so
; GUI_TEXT, which draws through here, writes no cell for any glyph it cannot place.
;
; Per pixel row: take 16 bits of the strip row from the glyph's first byte, shift them
; by the difference of the glyph's offset in its strip byte and the pen's offset in its
; font byte (left or right, so the glyph's first column lands on the pen's bit), mask
; to the glyph's columns, and merge into the font byte under the pen and, when the
; glyph spills over, the byte to its right: AND the complement of the mask, OR the bits.
; The cells' bytes are read into TXT_BUFL/TXT_BUFR first and written back after, one
; seek and one stream a cell each way (slice 4: the directory window's labels are most
; of DESK's start-up drawing). The pixels outside the glyph's columns are never changed.
; ----------------------------------------------------------------
GUI_GLYPH:
        PHA
        JSR GUI_PEN_OK
        PLA
        BCC @on
        RTS                     ; the pen is off the plane: nothing is drawn
@on:    SEC
        SBC #FONT_FIRST
        BCC @bad
        CMP #FONT_COUNT
        BCC @have
@bad:   LDA #'?'-FONT_FIRST
@have:  ASL
        TAX                     ; 2 * glyph: its entry in the offset table
        LDA FONT_IDX,X
        STA TXT_B0
        LDA FONT_IDX+1,X
        STA TXT_B0+1
        LDA FONT_IDX+2,X        ; the next glyph's offset less this one's: the advance
        SEC
        SBC TXT_B0
        STA TXT_ADV
        ; the strip byte holding the glyph's first column: b0 / 8
        LDA TXT_B0+1
        STA TXT_T
        LDA TXT_B0
        LSR TXT_T
        ROR
        LSR TXT_T
        ROR
        LSR TXT_T
        ROR
        CLC
        ADC #<FONT_STRIP
        STA TXT_ROWP
        LDA #>FONT_STRIP
        ADC #0
        STA TXT_ROWP+1
        LDA TXT_B0
        AND #7
        STA TXT_BITOFF
        LDA MAP_X
        AND #7
        STA TXT_S
        ; net shift: left by (bitoff - s) if that is not negative, else right by (s - bitoff)
        LDA TXT_BITOFF
        SEC
        SBC TXT_S
        BCS @left
        EOR #$FF
        ADC #1                  ; carry is clear here: -(difference)
        LDX #$80
        BRA @dir
@left:  LDX #0
@dir:   STA TXT_SHL
        STX TXT_DIR
        ; the glyph's columns as a mask (at most 8: a 9-wide glyph's last column is
        ; spacing), shifted to the pen: TXT_T = the left byte's part, TXT_R the right's
        LDA TXT_ADV
        CMP #9
        BCC @wd
        LDA #8
@wd:    TAX
        LDA MASK_TAB,X
        STA TXT_T
        STZ TXT_R
        LDX TXT_S
        BEQ @masked
@mshift: LSR TXT_T
        ROR TXT_R
        DEX
        BNE @mshift
@masked: LDA TXT_T
        STA TXT_MASKL
        EOR #$FF
        STA TXT_NMASKL
        LDA TXT_R
        STA TXT_MASKR
        EOR #$FF
        STA TXT_NMASKR
        JSR GUI_MAP             ; MAP_FONT = the pen's cell, row 0; MAP_TMP = its column
        LDA MAP_FONT
        STA TXT_LIDX
        CLC
        ADC #16
        STA TXT_RIDX
        LDA MAP_FONT+1
        STA TXT_LIDX+1
        ADC #0
        STA TXT_RIDX+1
        LDX #0
        LDA TXT_MASKR
        BEQ @nr                 ; the glyph fits in the left byte
        LDA MAP_TMP
        CMP #79
        BCS @nr                 ; the last column: nothing to its right
        DEX                     ; $FF
@nr:    STX TXT_DORIGHT
        LDY #<TXT_LIDX          ; the glyph's cell under the pen: its 16 bytes into
        JSR TXT_CELL_IN         ;   TXT_BUFL, and the right one's into TXT_BUFR
        LDA TXT_DORIGHT
        BEQ @rows
        LDY #<TXT_RIDX
        JSR TXT_CELL_IN
@rows:  LDX #15                 ; X = the row's byte in the buffers, row 0 at 15
@row:   LDY #1
        LDA (TXT_ROWP),Y
        STA TXT_R
        DEY
        LDA (TXT_ROWP),Y        ; A = the row's high byte, shifted in the register
        LDY TXT_SHL
        BEQ @shifted
        BIT TXT_DIR
        BMI @right
@lft:   ASL TXT_R
        ROL A
        DEY
        BNE @lft
        BRA @shifted
@right: LSR A
        ROR TXT_R
        DEY
        BNE @right
@shifted:
        AND TXT_MASKL           ; the left byte: the glyph's columns replace the pixels
        STA TXT_T
        LDA TXT_BUFL,X
        AND TXT_NMASKL
        ORA TXT_T
        STA TXT_BUFL,X
        BIT TXT_DORIGHT
        BPL @step               ; nothing spills right
        LDA TXT_R               ; the byte to its right
        AND TXT_MASKR
        STA TXT_R
        LDA TXT_BUFR,X
        AND TXT_NMASKR
        ORA TXT_R
        STA TXT_BUFR,X
@step:  LDA TXT_ROWP            ; the next strip row
        CLC
        ADC FONT_SW
        STA TXT_ROWP
        BCC @nc
        INC TXT_ROWP+1
@nc:    DEX
        BPL @row
        LDY #<TXT_LIDX          ; the merged bytes back, one stream a cell
        LDX #TXT_BUFL - TXT_BUFL
        JSR TXT_CELL_OUT
        LDA TXT_DORIGHT
        BEQ @done
        LDY #<TXT_RIDX
        LDX #TXT_BUFR - TXT_BUFL
        JSR TXT_CELL_OUT
@done:  LDA MAP_X               ; the pen moves on by the advance
        CLC
        ADC TXT_ADV
        STA MAP_X
        BCC @end
        INC MAP_X+1
@end:   RTS

; TXT_CELL_IN / TXT_CELL_OUT - one cell's 16 font bytes, from the index at $0400 + Y
; (TXT_LIDX or TXT_RIDX: the cell's row 0), into TXT_BUFL (Y TXT_LIDX) or TXT_BUFR, row 0
; at the buffer's byte 15; and out of the buffer at TXT_BUFL + X back to the cell. One
; seek and one auto-incrementing stream each way, not a seek, read, seek and write a row.
TXT_CELL_IN:
        JSR TXT_SEEK_Y
        LDX #15
        CPY #<TXT_LIDX
        BNE @r
@l:     LDA VREG_FONT_DATA
        STA TXT_BUFL,X
        DEX
        BPL @l
        RTS
@r:     LDA VREG_FONT_DATA
        STA TXT_BUFR,X
        DEX
        BPL @r
        RTS
TXT_CELL_OUT:
        JSR TXT_SEEK_Y
        TXA
        CLC
        ADC #15
        TAX                     ; the buffer's byte 15: row 0
        LDY #16
@w:     LDA TXT_BUFL,X
        STA VREG_FONT_DATA
        DEX
        DEY
        BNE @w
        RTS
TXT_SEEK_Y:
        LDA $0400,Y
        STA VREG_FONT_LO
        LDA $0401,Y
        STA VREG_FONT_HI
        RTS
.assert >TXT_LIDX = $04 && >(TXT_RIDX + 1) = $04, error, "TXT_SEEK_Y reads the indices in page $04"

; GUI_PEN_OK - C clear if the pen is drawable: x under 640, y a multiple of 16 under 400.
GUI_PEN_OK:
        LDA MAP_X+1
        CMP #2
        BCC @x
        BNE @no
        LDA MAP_X
        CMP #$80
        BCS @no                 ; x >= 640
@x:     LDA MAP_Y+1
        CMP #2
        BCS @no
        CMP #1
        BCC @y
        LDA MAP_Y
        CMP #$90
        BCS @no                 ; y >= 400
@y:     LDA MAP_Y
        AND #$0F
        BNE @no                 ; not on a cell row
        CLC
        RTS
@no:    SEC
        RTS

; ----------------------------------------------------------------
; GUI_TEXT - draw the NUL-terminated string at TXT_PTR from the pen (MAP_X, MAP_Y),
; as GUI_GLYPH does. TXT_PTR is left just past the NUL, MAP_X after the last glyph.
; ----------------------------------------------------------------
GUI_TEXT:
        LDY #0
        LDA (TXT_PTR),Y
        INC TXT_PTR
        BNE @got
        INC TXT_PTR+1
@got:   CMP #0
        BEQ @done
        JSR GUI_GLYPH
        BRA GUI_TEXT
@done:  RTS

; ----------------------------------------------------------------
; GUI_STR_WIDTH - STR_W = the width in pixels of the NUL-terminated string at TXT_PTR (left
; as it was): the sum of its glyphs' advances, each looked up as GUI_GLYPH does (a character
; outside the font counts as '?'). A string with no NUL in its first 256 characters gives
; $7F00 or more; it is past the screen anyway (DESK.FNT's narrowest glyph is 3 pixels).
; Writes only zero page. Uses A, X, Y.
; ----------------------------------------------------------------
GUI_STR_WIDTH:
        STZ STR_W
        STZ STR_W+1
        LDY #0
@ch:    LDA (TXT_PTR),Y
        BEQ @r
        SEC
        SBC #FONT_FIRST
        BCC @bad
        CMP #FONT_COUNT
        BCC @have
@bad:   LDA #'?'-FONT_FIRST
@have:  ASL
        TAX
        LDA FONT_IDX+2,X
        SEC
        SBC FONT_IDX,X
        CLC
        ADC STR_W
        STA STR_W
        BCC @n
        INC STR_W+1
@n:     INY
        BNE @ch
        LDA #$7F
        STA STR_W+1
@r:     RTS

; GUI_STR_CELLS - A = the cells the string at TXT_PTR takes in a menu: a cell of space, the
; text, another cell, rounded up to whole cells. Both a title's slot and a drop-down's width.
; Anything over SCREEN_CELLS comes back as SCREEN_CELLS + 1, so a byte holds it. As
; GUI_STR_WIDTH, writes only zero page.
GUI_STR_CELLS:
        JSR GUI_STR_WIDTH
        LDA STR_W
        CLC
        ADC #8 + 8 + 7
        STA STR_W
        LDA STR_W+1
        ADC #0
        LSR
        ROR STR_W
        LSR
        ROR STR_W
        LSR
        ROR STR_W
        TAX                     ; 256 cells or more?
        BNE @over
        LDA STR_W
        CMP #SCREEN_CELLS + 1
        BCC @r
@over:  LDA #SCREEN_CELLS + 1
@r:     RTS

; MENU_TEXT - TXT_PTR = the text of the item at offset Y of the table at MENU_PTR; Y comes
; back as the next item's offset.
MENU_TEXT:
        LDA (MENU_PTR),Y
        STA TXT_PTR
        INY
        LDA (MENU_PTR),Y
        STA TXT_PTR+1
.repeat MENU_ITEM - 1
        INY
.endrepeat
        RTS

; ----------------------------------------------------------------
; GUI_MENUBAR - the bar's pixels, from the horizontal menu table at A/X (low/high; DESK's
; is MENU_TAB). The bar is always cell row 0, all 80 cells: cleared to background, then each
; title set in the proportional font, left to right from cell 0. A title's slot is a whole
; number of cells (the cell-grid rule, so a highlight can colour it): GUI_STR_CELLS, with
; the text a cell in. Each slot's start cell goes in BAR_X, and the end of the last as a
; sentinel; the table goes in BAR_TBL for the clicks.
; Out: C clear = drawn. C set = refused, A = why (MENU_E_ORIENT, MENU_E_TITLES or
; MENU_E_BAR_WIDE): every check comes before the first write, so nothing is drawn or
; recorded. GUI_INIT runs it while the fonts are being built, before the cell plane is set.
; ----------------------------------------------------------------
GUI_MENUBAR:
        STA MENU_PTR
        STX MENU_PTR+1
        LDA (MENU_PTR)
        BPL @horiz              ; the orientation: a bar is HORIZONTAL
        LDA #MENU_E_ORIENT
        SEC
        RTS
@horiz: CMP #MENU_MAX_TITLES + 1
        BCC @few
        LDA #MENU_E_TITLES      ; BAR_X has no room for their slots and the sentinel
        SEC
        RTS
@few:   STA CHK_N               ; the slots' total, at most 80 + 81 at any step
        STZ CHK_W
        LDA #MENU_HDR
        STA CHK_ITEM
@sum:   LDA CHK_N
        BEQ @ok
        LDY CHK_ITEM
        JSR MENU_TEXT
        STY CHK_ITEM
        JSR GUI_STR_CELLS
        CLC
        ADC CHK_W
        STA CHK_W
        CMP #SCREEN_CELLS + 1
        BCS @wide
        DEC CHK_N
        BRA @sum
@wide:  LDA #MENU_E_BAR_WIDE
        SEC
        RTS
@ok:    LDA (MENU_PTR)          ; accepted: the first write is here
        STA BAR_N
        LDA MENU_PTR
        STA BAR_TBL
        LDA MENU_PTR+1
        STA BAR_TBL+1
        JSR GUI_BAR_RC
        LDA #0
        JSR GUI_RECT_PIXELS     ; the bar's cells cleared to background
        STZ BAR_X               ; the first slot starts at cell 0
        STZ BAR_I
        LDA #MENU_HDR
        STA ITEM_Y
@title: LDX BAR_I
        CPX BAR_N
        BEQ @end
        LDY ITEM_Y
        JSR MENU_TEXT
        STY ITEM_Y
        JSR GUI_STR_CELLS
        LDX BAR_I
        CLC
        ADC BAR_X,X
        STA BAR_X+1,X           ; where the next slot starts, or the sentinel
        LDA BAR_X,X
        INC A                   ; the pen: a cell into the slot, on row 0
        LDX #0
        JSR GUI_PEN_AT
        JSR GUI_TEXT
        INC BAR_I
        BRA @title
@end:   CLC
        RTS

; GUI_BAR_RC - RC_X..RC_H = the bar's cells: row 0, all of it.
GUI_BAR_RC:
        STZ RC_X
        STZ RC_Y
        LDA #SCREEN_CELLS
        STA RC_W
        LDA #1
        STA RC_H
        RTS

; ----------------------------------------------------------------
; GUI_BAR_CELLS - the bar's colours: its cells coloured BAR_ATTR, their glyphs put back as
; they are. The latch ends at the desktop's.
; ----------------------------------------------------------------
GUI_BAR_CELLS:
        JSR GUI_BAR_RC
        LDA #BAR_ATTR
        JMP GUI_RECT_COLOURS

; ----------------------------------------------------------------
; GUI_MAP - the tile mapper: a pixel of the 640x400 plane to the place that holds it.
; In:  MAP_X (0-639), MAP_Y (0-399)
; Out: MAP_SET   font set of the pixel's band (from BAND_SET; from DLG_SPARE while
;                DLG_DRAW bit 7 is set, so a dialog is drawn into its bands' copies)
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
        BIT DLG_DRAW            ; a dialog being drawn: its band's copy, not what shows
        BPL @set
        LDA DLG_SPARE,X
@set:   STA MAP_SET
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
; clear for a number under 32, so the ADC needs no CLC. The bytes are also copied to
; PAT_BUF, which GUI_PAINT_DESKTOP and GUI_RECT_PIXELS stream from.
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
        LDY #7                  ; and its 8 bytes into PAT_BUF, for the unrolled fills
@pat:   LDA (CUR_PAT),Y
        STA PAT_BUF,Y
        DEY
        BPL @pat
        RTS

; ----------------------------------------------------------------
; GUI_PAINT_DESKTOP - the current pattern over the whole 640x400 plane. A band's
; glyphs are contiguous in its font set and every cell holds the same 16 bytes (the
; 8-row pattern indexed by y and 7, twice), so each band is one GUI_MAP, one seek
; and one stream through the auto-incrementing font port. A glyph's 16 bytes are
; written unrolled from PAT_BUF (GUI_SETPATTERN's copy; 8 cycles a byte, against 16 for
; the indexed loop through CUR_PAT).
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
@count: TAX                     ; X = glyphs left in the band
@glyph:
.repeat 16, k                   ; a glyph is the 8-row pattern twice
        LDA PAT_BUF + (k .mod 8)
        STA VREG_FONT_DATA
.endrepeat
        DEX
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
        BEQ @done
        JMP @band               ; (past a branch's reach: the unrolled glyph)
@done:  RTS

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
; plus, in the last band's interrupt, K_PTR_POLL's own state (page 2 and sprite 16) and
; the timer table's counts and due bits (GUI_PROC_TICK) and the press flag (EVT_FLAGS,
; EVT_PREV, EVT_X/Y): state page, no zero page.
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
        JSR K_PTR_POLL          ;   a frame move the pointer (uses no zero page), after the
                                ;   band switch, count the timers down, then look for a
        JSR GUI_PROC_TICK       ;   press of button 1:
        LDA PTR_BTN
        AND #1
        TAX                     ; X = button 1 now
        EOR EVT_PREV
        STX EVT_PREV
        AND #1
        BEQ @done               ; no change
        CPX #1
        BNE @done               ; it went up
        LDA PTR_X               ; it went down: where, then raise the flag
        STA EVT_X
        LDA PTR_X+1
        STA EVT_X+1
        LDA PTR_Y
        STA EVT_Y
        LDA PTR_Y+1
        STA EVT_Y+1
        LDA #EVT_PRESS
        TSB EVT_FLAGS           ; one instruction: the loop's TRB cannot lose it
@done:  RTS

; ================================================================
; Menus: the interpreter for the tables above, and the two event vectors.
; ================================================================

; ----------------------------------------------------------------
; GUI_INREGION - is the point (HIT_X, HIT_Y) inside the region R_TOP..R_RIGHT (all four
; edges inclusive)? Out: A = $FF and Z clear if so, A = 0 and Z set if not.
; Adapted from GEOS _IsMseInRegion (vendor/geos/mouse/mouse1.s): the same compares, in the
; same order, but on the point in memory rather than the mouse registers, and with y a
; 16-bit value, since 400 lines are more than a byte (the original's y is 8-bit).
; ----------------------------------------------------------------
GUI_INREGION:
        LDA HIT_Y+1
        CMP R_TOP+1
        BNE @1
        LDA HIT_Y
        CMP R_TOP
@1:     BCC @out                ; above the top
        LDA HIT_Y+1
        CMP R_BOT+1
        BNE @2
        LDA HIT_Y
        CMP R_BOT
@2:     BEQ @3
        BCS @out                ; below the bottom
@3:     LDA HIT_X+1
        CMP R_LEFT+1
        BNE @4
        LDA HIT_X
        CMP R_LEFT
@4:     BCC @out                ; left of the left edge
        LDA HIT_X+1
        CMP R_RIGHT+1
        BNE @5
        LDA HIT_X
        CMP R_RIGHT
@5:     BEQ @in
        BCS @out                ; right of the right edge
@in:    LDA #$FF
        RTS
@out:   LDA #0
        RTS

; GUI_SCALE - the word (A << Y) into the region at offset X (R_TOP + X).
GUI_SCALE:
        STA R_TOP,X
        STZ R_TOP+1,X
@l:     ASL R_TOP,X
        ROL R_TOP+1,X
        DEY
        BNE @l
        RTS

; GUI_DEC16 - the region word at offset X, less one (a cell count to an inclusive edge).
GUI_DEC16:
        LDA R_TOP,X
        BNE @lo
        DEC R_TOP+1,X
@lo:    DEC R_TOP,X
        RTS

; GUI_REGION_FROM_RC - R_* = the pixels of the cell rectangle RC_X..RC_H.
GUI_REGION_FROM_RC:
        LDA RC_X
        LDX #R_LEFT-R_TOP
        LDY #3
        JSR GUI_SCALE
        LDA RC_X
        CLC
        ADC RC_W
        LDX #R_RIGHT-R_TOP
        LDY #3
        JSR GUI_SCALE
        LDX #R_RIGHT-R_TOP
        JSR GUI_DEC16
        LDA RC_Y
        LDX #0
        LDY #4
        JSR GUI_SCALE
        LDA RC_Y
        CLC
        ADC RC_H
        LDX #R_BOT-R_TOP
        LDY #4
        JSR GUI_SCALE
        LDX #R_BOT-R_TOP
        JMP GUI_DEC16

; GUI_RC_FROM_MENU - RC_X..RC_H = the open drop-down's cells.
GUI_RC_FROM_MENU:
        LDX #3
@c:     LDA MENU_CX,X
        STA RC_X,X
        DEX
        BPL @c
        RTS

; GUI_PEN_AT - the pen (MAP_X, MAP_Y) at cell column A, cell row X.
GUI_PEN_AT:
        STA MAP_X
        STZ MAP_X+1
        ASL MAP_X
        ROL MAP_X+1
        ASL MAP_X
        ROL MAP_X+1
        ASL MAP_X
        ROL MAP_X+1
        STX MAP_Y
        STZ MAP_Y+1
        ASL MAP_Y
        ROL MAP_Y+1
        ASL MAP_Y
        ROL MAP_Y+1
        ASL MAP_Y
        ROL MAP_Y+1
        ASL MAP_Y
        ROL MAP_Y+1
        RTS

; ----------------------------------------------------------------
; GUI_RECT_PIXELS - the pixels of the cell rectangle RC_X..RC_H: A = 0 clears them to
; background, anything else sets the current pattern (PAT_BUF). A cell row is contiguous in its
; band's font set, so each row is one GUI_MAP, one seek and one stream.
; ----------------------------------------------------------------
GUI_RECT_PIXELS:
        STA RC_MODE
        STZ RC_ROW
@row:   LDA RC_Y
        CLC
        ADC RC_ROW
        TAX
        LDA RC_X
        JSR GUI_PEN_AT
        JSR GUI_MAP
        JSR GUI_SEEK
        LDX RC_W
@cell:  LDA RC_MODE
        BEQ @zero
.repeat 16, k                   ; the pattern from PAT_BUF, unrolled: 8 cycles a byte
        LDA PAT_BUF + (k .mod 8)
        STA VREG_FONT_DATA
.endrepeat
        BRA @next
@zero:
.repeat 16                      ; unrolled: 4 cycles a byte (the window clears 1,520 cells)
        STZ VREG_FONT_DATA
.endrepeat
@next:  DEX
        BEQ @rowend
        JMP @cell               ; (past a branch's reach: the unrolled cell)
@rowend:
        INC RC_ROW
        LDA RC_ROW
        CMP RC_H
        BEQ @end
        JMP @row
@end:   RTS

; ----------------------------------------------------------------
; GUI_RECT_COLOURS - the cell rectangle's colours to attribute A, one row at a time:
; the attribute latch is set and the row's own glyphs (its slice of GLYPH_RAMP) are
; blitted back, which colours each cell from the latch. The latch ends at the desktop's.
; ----------------------------------------------------------------
GUI_RECT_COLOURS:
        JSR K_SET_ATTR
        STZ RC_ROW
@row:   LDA RC_Y
        CLC
        ADC RC_ROW
        STA CELL_Y
@mod:   CMP #3                  ; A = cell row mod 3
        BCC @got
        SBC #3
        BRA @mod
@got:   TAX
        LDA ROW_OFFSET,X
        CLC
        ADC RC_X
        STA JUMP_VECTOR
        LDA #>GLYPH_RAMP
        ADC #0
        STA JUMP_VECTOR+1
        LDA RC_X
        STA CELL_X
        LDA RC_W
        STA CELL_W
        LDA #1
        STA CELL_H
        LDX #0
        JSR K_CELL_BLIT
        INC RC_ROW
        LDA RC_ROW
        CMP RC_H
        BNE @row
        LDA #DESK_ATTR
        JMP K_SET_ATTR

; ----------------------------------------------------------------
; GUI_OPEN_MENU - draw the vertical menu at table A/X (low/high), its left edge at cell
; column Y (its title's slot), and make it the open one. The layout is computed here: the
; top is row 1, under the bar; one cell row an item; as wide as the widest item needs
; (GUI_STR_CELLS). A menu that would pass column 79 moves left until it ends there.
; Before anything is drawn, what the cells show is saved (MNU_SAVE: their glyphs into spare
; font sets, their colours into those sets' tails), so the close puts back exactly what was
; under the menu -- the desktop, a window, anything (ruling 112, option c). Then the cells
; are cleared and coloured MENU_ATTR, and the items set one to a row, a cell in.
; Out: C clear = drawn. C set = refused, A = why (MENU_E_ORIENT, MENU_E_DROP_SIZE or
; MENU_E_ITEMS): every check comes before the first write, so nothing is drawn or recorded.
; An empty menu must not get through: a rectangle 0 rows tall draws as 256. The caller
; closes any open menu first.
; ----------------------------------------------------------------
GUI_OPEN_MENU:
        STA MENU_PTR
        STX MENU_PTR+1
        STY CHK_COL
        LDA (MENU_PTR)
        BMI @vert               ; the orientation: a drop-down is VERTICAL
        LDA #MENU_E_ORIENT
        SEC
        RTS
@vert:  AND #MENU_COUNT
        BNE @some
        LDA #MENU_E_DROP_SIZE   ; no items
        SEC
        RTS
@some:  CMP #MENU_MAX_ITEMS + 1
        BCC @few
        LDA #MENU_E_ITEMS       ; more rows than the spare sets can save
        SEC
        RTS
@few:   STA CHK_N               ; the widest item
        STZ CHK_W
        LDA #MENU_HDR
        STA CHK_ITEM
@width: LDY CHK_ITEM
        JSR MENU_TEXT
        STY CHK_ITEM
        JSR GUI_STR_CELLS
        CMP CHK_W
        BCC @no
        STA CHK_W
@no:    DEC CHK_N
        BNE @width
        LDA CHK_W
        CMP #SCREEN_CELLS + 1
        BCC @ok
        LDA #MENU_E_DROP_SIZE   ; wider than the screen
        SEC
        RTS
@ok:    STA MENU_CW             ; accepted: the first write is here
        LDA #SCREEN_CELLS
        SEC
        SBC CHK_W               ; the last column it can start at,
        CMP CHK_COL
        BCC @col                ;   if the one wanted is past it: moved left
        LDA CHK_COL
@col:   STA MENU_CX
        LDA #1
        STA MENU_CY
        LDA (MENU_PTR)
        AND #MENU_COUNT
        STA MENU_N
        STA MENU_CH
        JSR GUI_DIV3            ; the bands its cells touch: 0 to the last row's
        INX
        STX DLG_NB
        STZ DLG_B0
        LDA MENU_PTR
        STA MENU_TBL
        LDA MENU_PTR+1
        STA MENU_TBL+1
        LDA #$FF
        STA MENU_HI
        STA MENU_OPEN
        JSR MNU_SAVE            ; what the menu will cover, before it is drawn
        JSR GUI_RC_FROM_MENU
        LDA #0
        JSR GUI_RECT_PIXELS
        LDA #MENU_ATTR
        JSR GUI_RECT_COLOURS
        LDA #MENU_HDR
        STA ITEM_Y
        STZ ITEM_K
@item:  LDA ITEM_K
        CMP MENU_N
        BCS @done
        LDA MENU_CY
        CLC
        ADC ITEM_K
        TAX
        LDA MENU_CX
        JSR GUI_PEN_AT
        LDA MAP_X               ; the text: a cell in from the left
        CLC
        ADC #8
        STA MAP_X
        BCC @t
        INC MAP_X+1
@t:     LDY ITEM_Y
        JSR MENU_TEXT
        STY ITEM_Y
        JSR GUI_TEXT
        INC ITEM_K
        BRA @item
@done:  CLC
        RTS

; GUI_CLOSE_MENU - hide the open drop-down (and unlight its title): its cells get back
; the glyphs and colours MNU_SAVE kept when it opened (MNU_RESTORE), whatever they were.
; A drop-down starts at row 1, so it never covers a bar cell. No menu open: nothing.
GUI_CLOSE_MENU:
        LDA MENU_OPEN
        BEQ @out
        JSR MNU_RESTORE
        LDA BAR_SEL
        BEQ @bar
        DEC A
        JSR GUI_BAR_SLOT_RC
        LDA #BAR_ATTR
        JSR GUI_RECT_COLOURS
@bar:   STZ BAR_SEL
        STZ MENU_OPEN
        LDA #$FF
        STA MENU_HI
@out:   RTS

; ----------------------------------------------------------------
; MNU_SAVE / MNU_RESTORE - what an open drop-down covers, kept in the spare font sets
; (ruling 112, option c). The k-th band the menu's cells touch (DLG_B0, DLG_NB, set by
; GUI_OPEN_MENU) saves into spare set 9 + k: the covered cells' glyphs at the same glyph
; codes they have in the band's own set, and their colours in that set's tail (glyphs
; 240-255), as a dialog does (ruling 83). No band is switched: BAND_SET is never written,
; and the menu is drawn in place over the live sets. MNU_RESTORE copies both back.
; They borrow the dialog's machinery and state (DLG_CX..DLG_CH, DLG_B0, DLG_NB,
; DLG_SPARE, DLG_MODE, the DLG_COLOURS and DLG_COPY_RUN counters, DLG_BUF): a menu and a
; dialog are never open together (the menu closes before an item's routine runs, and a
; dialog's open sets all of that state afresh), and nothing else writes it while a menu
; is open. Font sets 0-8 are written only by the restore, and no user RAM is used.
; ----------------------------------------------------------------
MNU_SAVE:
        LDX #3                  ; the menu's cells, for DLG_COLOURS
@rc:    LDA MENU_CX,X
        STA DLG_CX,X
        DEX
        BPL @rc
        LDX DLG_B0              ; each touched band's spare set
        LDY DLG_NB
        LDA #SPARE_FIRST
@sp:    STA DLG_SPARE,X
        INC A
        INX
        DEY
        BNE @sp
        STZ DLG_MODE            ; 0: save, live -> spare
        JSR DLG_COLOURS
        BRA MNU_GLYPHS

MNU_RESTORE:
        LDA #$80                ; bit 7: restore, spare -> live
        STA DLG_MODE
        JSR DLG_COLOURS
        ; falls through

; MNU_GLYPHS - copy the menu's cells' glyphs, a cell row at a time, between band X's
; live set (BAND_SET) and its spare (DLG_SPARE): from the live set when DLG_MODE is 0,
; back into it when bit 7 is set. A row's cells are one run of glyphs in its band.
MNU_GLYPHS:
        LDA MENU_CY
        STA DLG_ROW
@row:   LDA DLG_ROW
        JSR GUI_DIV3            ; X = the band, A = the row in it
        STX DLG_BAND
        TAX
        LDA ROW_OFFSET,X
        CLC
        ADC MENU_CX
        STA DLG_SPAN            ; the run: the row's first covered glyph
        LDA MENU_CW
        STA DLG_LEFT            ;   and its width
        LDA DLG_MODE
        ASL                     ; C = bit 7: the direction
        JSR DLG_COPY_RUN
        INC DLG_ROW
        LDA MENU_CY
        CLC
        ADC MENU_CH
        CMP DLG_ROW
        BNE @row
        RTS

; GUI_BAR_SLOT_RC - RC_* = the cells of the bar's title slot A: its columns, on row 0.
GUI_BAR_SLOT_RC:
        TAX
        LDA BAR_X,X
        STA RC_X
        LDA BAR_X+1,X
        SEC
        SBC RC_X
        STA RC_W
        STZ RC_Y
        LDA #1
        STA RC_H
        RTS

; GUI_ITEM_RC - RC_* = the cells of the open menu's item A.
GUI_ITEM_RC:
        PHA
        LDA MENU_CX
        STA RC_X
        LDA MENU_CW
        STA RC_W
        PLA
        CLC
        ADC MENU_CY
        STA RC_Y
        LDA #1
        STA RC_H
        RTS

; GUI_OPEN_BAR - drop the menu of bar title A (its target in the bar's table) under the
; title's slot and, if it was drawn, light the title. Refused: C set, A = GUI_OPEN_MENU's
; reason, no menu and no lit title.
GUI_OPEN_BAR:
        PHA
        STA ITEM_K
        ASL
        ASL
        CLC
        ADC ITEM_K
        ADC #MENU_HDR+3         ; the item's target
        TAY
        LDA BAR_TBL
        STA MENU_PTR
        LDA BAR_TBL+1
        STA MENU_PTR+1
        LDA (MENU_PTR),Y
        PHA
        INY
        LDA (MENU_PTR),Y
        TAX
        LDY ITEM_K              ; the title's slot: where the menu hangs from
        LDA BAR_X,Y
        TAY
        PLA
        JSR GUI_OPEN_MENU
        PLX                     ; the title (PLX keeps the carry, and A the reason)
        BCS @out                ; refused
        TXA
        INX
        STX BAR_SEL
        JSR GUI_BAR_SLOT_RC
        LDA #MENU_HI_ATTR
        JMP GUI_RECT_COLOURS
@out:   RTS

; GUI_FIND_TITLE - A = the bar title under (HIT_X, HIT_Y), $FF if none.
GUI_FIND_TITLE:
        STZ BAR_I
@next:  LDA BAR_I
        CMP BAR_N
        BCS @none
        JSR GUI_BAR_SLOT_RC
        JSR GUI_REGION_FROM_RC
        JSR GUI_INREGION
        BNE @found
        INC BAR_I
        BRA @next
@found: LDA BAR_I
        RTS
@none:  LDA #$FF
        RTS

; GUI_HIT_ITEM - A = the open menu's item under (HIT_X, HIT_Y), $FF if none.
GUI_HIT_ITEM:
        JSR GUI_RC_FROM_MENU
        JSR GUI_REGION_FROM_RC
        JSR GUI_INREGION
        BEQ @none
        LDA HIT_Y+1
        LSR
        LDA HIT_Y
        ROR
        LSR
        LSR
        LSR                     ; the cell row
        SEC
        SBC MENU_CY
        CMP MENU_N
        BCC @r
@none:  LDA #$FF
@r:     RTS

; ----------------------------------------------------------------
; GUI_ON_CLICK - the mouse vector: a press at (EVT_X, EVT_Y).
;   no menu open:  on a bar title, drop its menu; elsewhere, the window's (GUI_WIN_CLICK)
;   a menu open:   on an item, close the menu and run the item's routine;
;                  on a title, close it and (another title) drop that one;
;                  anywhere else, close it
; ----------------------------------------------------------------
GUI_ON_CLICK:
        LDX #3
@pt:    LDA EVT_X,X
        STA HIT_X,X
        DEX
        BPL @pt
        LDA MENU_OPEN
        BEQ @shut
        LDA #$FF
        STA DC_SLOT             ; a press on a menu ends any double-click
        JSR GUI_HIT_ITEM
        CMP #$FF
        BEQ @away
        STA ITEM_K
        ASL
        ASL
        CLC
        ADC ITEM_K
        ADC #MENU_HDR+2         ; the item's type
        TAY
        LDA MENU_TBL
        STA MENU_PTR
        LDA MENU_TBL+1
        STA MENU_PTR+1
        LDA (MENU_PTR),Y
        PHA
        INY
        LDA (MENU_PTR),Y
        STA MENU_TARGET
        INY
        LDA (MENU_PTR),Y
        STA MENU_TARGET+1
        JSR GUI_CLOSE_MENU      ; closed first: Quit never comes back
        PLA
        BNE @done               ; only a MENU_ACTION runs
        JMP (MENU_TARGET)
@away:  JSR GUI_FIND_TITLE
        PHA
        LDA BAR_SEL
        PHA
        JSR GUI_CLOSE_MENU
        PLX                     ; the title that was open, plus one
        PLA
        CMP #$FF
        BEQ @done
        STA ITEM_K
        INC A
        STX WTMP
        CMP WTMP
        BEQ @done               ; a click on the open title just closes it
        LDA ITEM_K
        JMP GUI_OPEN_BAR
@shut:  JSR GUI_FIND_TITLE
        CMP #$FF
        BNE @bar
        JMP GUI_WIN_CLICK       ; not on the bar: the window's
@bar:   LDX #$FF
        STX DC_SLOT
        JMP GUI_OPEN_BAR
@done:  RTS

; ----------------------------------------------------------------
; GUI_ON_FRAME - the per-pass vector: with a menu open, light the item under the pointer
; (the cells of that one row swapped to MENU_HI_ATTR) and put the previous one back.
; ----------------------------------------------------------------
GUI_ON_FRAME:
        LDA MENU_OPEN
        BEQ @out
        PHP
        SEI                     ; one coherent position: the IRQ moves it
        LDA PTR_X
        STA HIT_X
        LDA PTR_X+1
        STA HIT_X+1
        LDA PTR_Y
        STA HIT_Y
        LDA PTR_Y+1
        STA HIT_Y+1
        PLP
        JSR GUI_HIT_ITEM
        CMP MENU_HI
        BEQ @out
        PHA
        LDA MENU_HI
        CMP #$FF
        BEQ @new
        JSR GUI_ITEM_RC
        LDA #MENU_ATTR
        JSR GUI_RECT_COLOURS
@new:   PLA
        STA MENU_HI
        CMP #$FF
        BEQ @out
        JSR GUI_ITEM_RC
        LDA #MENU_HI_ATTR
        JMP GUI_RECT_COLOURS
@out:   RTS

; The items' routines: the test item's visible effect, and one that does nothing.
GUI_TEST_ITEM:
        INC TEST_COUNT
GUI_NOP:
        RTS

; ----------------------------------------------------------------
; GUI_QUIT - leave to the DOS ] prompt with DOS state intact. The File menu's Quit item
; runs it (there is no other way out of DESK but STOP). It does not return.
; The order matters (docs/gui_os_design.md, "Quitting and DOS state intact").
; ----------------------------------------------------------------
GUI_QUIT:
        JSR GUI_TEARDOWN
        LDA #<START_NAME        ; the drawer DESK started in (empty: root). FS_CHDIR resolves
        LDX #>START_NAME        ;   it in root, so it restores from inside another drawer
        JSR FS_CHDIR            ;   (a failure is ignored: Quit still quits)
        STZ GUI_RETURN          ; Quit always lands at ], never relaunches DESK
        JMP K_RETURN_MODULE     ; unmaps bank 2, clears the screen (which shows the
                                ;   hardware cursor again), enters DOS_WARM

; GUI_TEARDOWN - the display's hold on the machine let go, as Quit, a launch and GUI_CLOSE need.
GUI_TEARDOWN:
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
        JMP GUI_FONT_SET        ; set 0 (a clear of the screen does this too; stated here)

; ----------------------------------------------------------------
; GUI_LAUNCH - run the .PRG named in WIN_STR (in the current directory), whose listing
; record is at MENU_PTR (docs/gui_os_design.md, "Launching a .PRG and returning").
; The bounds are checked before anything is torn down: a body starting below $0800
; (user RAM's start) or running past $87FF (its end), or a file too short to have a
; load address, is refused -- the file is closed and DESK carries on as it was, with
; GUI_RETURN untouched. Otherwise: the teardown Quit does, a cleared text screen in the
; default colours with the cursor home, GUI_RETURN = 1 (a program DESK launched is
; running), the body streamed to its header address, and a JSR to it on a fresh stack.
; Two ways back, both into DESK's cold start with GUI_RETURN 2 ("returning"), so GUI_INIT
; keeps START_NAME: JMP DOS_WARM (the DOS hook sets 2 and runs /DESK.PRG), or RTS, which
; lands here and sets 2 itself. Nothing after the JSR reads the state page, which the
; program may have overwritten; this code is bank 2's ROM.
; ----------------------------------------------------------------
GUI_LAUNCH:
        LDY #REC_SIZE+2         ; the size: 64 KB or more cannot fit
        LDA (MENU_PTR),Y
        BEQ @len
@no:    RTS                     ; refused, nothing opened
@len:   DEY
        LDA (MENU_PTR),Y        ; WTMP = the body's length, the size less the 2-byte header
        STA WTMP+1
        DEY
        LDA (MENU_PTR),Y
        SEC
        SBC #2
        STA WTMP
        LDA WTMP+1
        SBC #0
        STA WTMP+1
        BCC @no                 ; under 2 bytes: no load address
        LDA #<WIN_STR
        LDX #>WIN_STR
        LDY #0                  ; read
        JSR FS_OPEN
        BCS @no
        JSR FS_GETB             ; the load address, low
        BCS @close
        STA TXT_PTR
        JSR FS_GETB             ;   and high
        BCS @close
        STA TXT_PTR+1
        CMP #>LAUNCH_LOW        ; below $0800: refused
        BCC @close
        LDA TXT_PTR             ; WTMP = the address past the body's last byte
        CLC
        ADC WTMP
        STA WTMP
        LDA TXT_PTR+1
        ADC WTMP+1
        STA WTMP+1
        BCS @close              ; past $FFFF
        CMP #>LAUNCH_END
        BCC @fits               ; ends by $87FF with room in the page
        BNE @close              ;   past $88FF: refused
        LDA WTMP
        BNE @close              ; $8801 or more: past $87FF
@fits:  LDA TXT_PTR             ; WTMP = the entry, the load address
        STA WTMP
        LDA TXT_PTR+1
        STA WTMP+1
        JSR GUI_TEARDOWN        ; accepted: from here on the desktop is gone
        JSR K_CLEAR_SCREEN      ; text, the default colours, the cursor home and shown
        LDA #1
        STA GUI_RETURN          ; a program DESK launched is running
@byte:  JSR FS_GETB             ; the body to (TXT_PTR), checked to fit above
        BCS @eof
        STA (TXT_PTR)
        INC TXT_PTR
        BNE @byte
        INC TXT_PTR+1
        BRA @byte
@eof:   JSR FS_CLOSE
        LDX #$FF                ; a fresh stack for the program
        TXS
        JSR @run                ; the program's RTS comes back here
        CLD                     ; whatever the program left: binary mode, interrupts on
        CLI
        LDA #2
        STA GUI_RETURN          ; "returning", as the DOS hook leaves it on the other path
        LDX #$FF
        TXS
        JMP GUI_ENTRY           ; the cold start, which keeps START_NAME and clears the flag
@run:   JMP (WTMP)
@close: JMP FS_CLOSE            ; refused: closed, and DESK carries on as it was

; ================================================================
; Dialogs: a table interpreter over the spare-font-set overlay (docs/gui_os_design.md,
; Question 3, "Back screen and RecoverRectangle"). No GEOS code: the tables hold content
; only and the layout is MFC's own (see "dialog tables" above); the code is new.
;
; Opening: each band the dialog's cells touch is copied into a spare font set (the k-th
; touched band into set 9 + k) through DLG_BUF, all but the glyphs under the dialog,
; which its drawing writes anyway (DLG_COPY_BAND); the colours of the cells it covers are
; saved in those sets' tails (glyphs 240-255, ruling 83); the dialog is drawn into the
; copies (GUI_MAP gives them while DLG_DRAW is set); then, in the blanking lines, the
; touched bands' BAND_SET entries switch to the copies and the dialog's colours are
; written, so the next frame shows all of it and no frame shows part. Closing switches
; the bands back and puts the saved colours back. Font sets 0-8 are never written, and
; nothing is saved in user RAM ($0800-$87FF) or in the state page but the copy buffer.
; ================================================================

; ----------------------------------------------------------------
; GUI_DEMO_DIALOG - the File menu's Dialog item: the module's demo dialog, modal.
; ----------------------------------------------------------------
GUI_DEMO_DIALOG:
        LDA #<DEMO_DLG
        LDX #>DEMO_DLG
        JSR GUI_DIALOG
        STA DLG_RESULT          ; DLG_R_OK or DLG_R_CANCEL (or a DLG_E_*)
        RTS
; ----------------------------------------------------------------
; GUI_DIALOG - open the dialog at table A/X, run its modal loop until a button is
; clicked or Return presses the one with the focus, and close it. The focus starts on the
; default button (DB_DEFAULT's; without one OK, or Cancel in a dialog with no OK button), and
; Tab moves it to the other. Entry table slot $B009. Returns A = DLG_R_OK or DLG_R_CANCEL, carry clear; a refused dialog
; returns A = its DLG_E_* at once, carry set, no loop. Clobbers X, Y. ESC does
; nothing (no key but Return and Tab acts, but for a text field's). Its own loop in GUI_IDLE's shape, with VEC_MOUSE and VEC_MAIN swapped
; for its life: a press anywhere but OK or Cancel does nothing, other keys are drained,
; nothing runs per pass but the processes. Run from an item's routine, so the menu is already closed.
; ----------------------------------------------------------------
GUI_DIALOG:
        JSR GUI_DLG_OPEN
        BCC @go
        RTS                     ; refused: A = why, carry set, nothing touched
@go:
        LDX #3
@save:  LDA VEC_MOUSE,X         ; VEC_MOUSE and VEC_MAIN, 4 bytes
        STA DLG_VEC,X
        DEX
        BPL @save
        LDA #<GUI_DLG_CLICK
        STA VEC_MOUSE
        LDA #>GUI_DLG_CLICK
        STA VEC_MOUSE+1
        LDA #<GUI_NOP
        STA VEC_MAIN
        LDA #>GUI_NOP
        STA VEC_MAIN+1
        STZ DLG_DONE
        LDA #EVT_PRESS
        TRB EVT_FLAGS           ; a press made while it opened is not a click on it
; The dialog's loop; the tests stop here, as at GUI_IDLE.
GUI_DLG_IDLE:
        LDA #EVT_PRESS
        TRB EVT_FLAGS
        BEQ @keys
        JSR GUI_CALL_MOUSE
@keys:  JSR K_GET_KEYSTROKE
        BCC @main
        LDX DLG_DONE            ; a button was pressed: a key queued after it is not
        BNE @keys               ;   for this dialog
        CMP #$0D                ; Return: the button with the focus
        BEQ @cr
        CMP #$09                ; Tab: the focus to the other button
        BNE @fld
        JSR DLG_TAB             ;   (keeps A: the field sees the key too, and ignores it)
@fld:   LDX FLD_ON              ; every other key is the text field's, or with no field
        BEQ @keys               ;   is drained and does nothing
        JSR FLD_KEY
        BRA @keys
@cr:    LDA DLG_FOCUS
        INC A                   ; (DLG_R_OK = index 0 + 1, DLG_R_CANCEL = index 1 + 1)
        STA DLG_DONE
        BRA @keys
@main:
        JSR GUI_PROCS_RUN       ; called here, not through VEC_MAIN: the dialog swaps that
        JSR GUI_CALL_MAIN
        LDA DLG_DONE
        BNE @close
        JSR K_WAIT_FRAME
        BRA GUI_DLG_IDLE
@close: LDX #3
@rest:  LDA DLG_VEC,X
        STA VEC_MOUSE,X
        DEX
        BPL @rest
        JSR GUI_DLG_CLOSE
        LDA DLG_DONE            ; which button closed it
        CLC
        RTS

; GUI_DLG_CLICK - the dialog's mouse vector: a press inside OK or Cancel ends the loop
; with that button's result (DLG_R_OK = index 0 + 1, DLG_R_CANCEL = index 1 + 1).
GUI_DLG_CLICK:
        LDX #3
@pt:    LDA EVT_X,X
        STA HIT_X,X
        DEX
        BPL @pt
        LDX #1
@btn:   LDA DLG_BTNH,X
        BEQ @next
        LDA DLG_BTNX,X
        STA RC_X
        LDA DLG_BTNY,X
        STA RC_Y
        LDA #DLG_BUTTON_W
        STA RC_W
        LDA #1
        STA RC_H
        PHX
        JSR GUI_REGION_FROM_RC
        JSR GUI_INREGION
        PLX                     ; (sets the flags from X: test the hit again from A)
        CMP #0
        BNE @hit
@next:  DEX
        BPL @btn
        RTS
@hit:   INX
        STX DLG_DONE
        RTS

; ----------------------------------------------------------------
; GUI_DLG_OPEN - show the dialog at table A/X over the plane (see above). Returns once
; it shows, carry clear. Refused: carry set, A = why (DLG_E_*). Every check (DLG_CHECK)
; comes before the first write to anything but zero page, so a refusal leaves the state
; page, the font sets and the planes as they were, and MENU_PTR too.
; ----------------------------------------------------------------
GUI_DLG_OPEN:
        BIT DLG_OPEN
        BPL @free
        LDA #DLG_E_OPEN         ; one dialog at a time: its state and saved colours
        SEC                     ;   belong to the open one
        RTS
@free:  LDY MENU_PTR            ; kept, for a refusal
        PHY
        LDY MENU_PTR+1
        PHY
        STA MENU_PTR            ; the table is read through MENU_PTR: no menu is open
        STX MENU_PTR+1
        JSR DLG_CHECK
        PLX
        PLY
        BCC @go
        STX MENU_PTR+1          ; refused: carry set, A = why
        STY MENU_PTR
        RTS
@go:    LDA MENU_PTR            ; accepted: the first writes are here
        STA DLG_TBL
        LDA MENU_PTR+1
        STA DLG_TBL+1
        LDX #3
@rect:  LDA DCK_CX,X            ; DLG_CX, DLG_CY, DLG_CW, DLG_CH
        STA DLG_CX,X
        DEX
        BPL @rect
        LDA DCK_BTNS            ; the buttons: which there are,
        AND #1
        STA DLG_BTNH
        LDA DCK_BTNS
        AND #2
        STA DLG_BTNH+1
        LDA DCK_DEF             ;   the focus on the default,
        STA DLG_FOCUS
        LDA DLG_CW              ;   the group centred, the table's first on the left
        SEC
        SBC DCK_GROUP
        LSR
        CLC
        ADC DLG_CX
        LDX DCK_FIRST
        STA DLG_BTNX,X
        CLC
        ADC #DLG_BUTTON_W + DLG_BUTTON_GAP
        TAY
        TXA
        EOR #1
        TAX
        TYA
        STA DLG_BTNX,X          ;   (and the other, if the table has it)
        LDA DLG_CY              ;   on the last row but one
        CLC
        ADC DLG_CH
        SEC
        SBC #2
        STA DLG_BTNY
        STA DLG_BTNY+1
        LDA DLG_CY              ; the bands it touches: top row / 3 to bottom row / 3
        JSR GUI_DIV3            ;   (at most DLG_MAX_BANDS: the row limits, asserted above)
        STX DLG_B0
        LDA DLG_CY
        CLC
        ADC DLG_CH
        DEC A
        JSR GUI_DIV3
        TXA
        SEC
        SBC DLG_B0
        INC A
        STA DLG_NB
        LDX #0                  ; the sets to draw into: each band's own, but the
@sets:  LDA BAND_SET,X          ;   touched ones' copies
        STA DLG_PREV,X
        STA DLG_SPARE,X
        INX
        CPX #BAND_COUNT
        BNE @sets
        LDX DLG_B0
        LDY DLG_NB
        LDA #SPARE_FIRST
@spare: STA DLG_SPARE,X
        INC A
        INX
        DEY
        BNE @spare
        LDX DLG_B0              ; copy each touched band into its spare set (but the
                                ;   glyphs under the dialog: they are drawn below)
        LDA DLG_NB
        STA DLG_N
@copy:  PHX
        JSR DLG_COPY_BAND
        PLX
        INX
        DEC DLG_N
        BNE @copy
        STZ DLG_MODE            ; the covered cells' colours into the set tails
        JSR DLG_COLOURS
        LDA #$80
        STA DLG_DRAW            ; from here GUI_MAP gives the copies
        JSR DLG_RC
        LDA #0
        JSR GUI_RECT_PIXELS     ; the dialog's cells cleared to background
        STZ DLG_HASTTL
        JSR DLG_COMMANDS
        STZ DLG_DRAW
        JSR DLG_WAIT_BLANK      ; show it: in the blanking lines, all at once
        PHP
        SEI                     ; the band handler never sees half of the switch
        LDX DLG_B0
        LDY DLG_NB
@show:  LDA DLG_SPARE,X
        STA BAND_SET,X
        INX
        DEY
        BNE @show
        JSR DLG_BAND0           ; (inside the SEI: it writes VREG_CMD_PARAM)
        PLP
        JSR DLG_RC              ; and the colours: the body, the title row, the button
        LDA #DLG_ATTR
        JSR DLG_FILL_COLOURS
        LDA DLG_HASTTL
        BEQ @nt
        LDA #1
        STA RC_H
        LDA #DLG_TITLE_ATTR
        JSR DLG_FILL_COLOURS
@nt:    LDX #1                  ; the buttons
@bc:    LDA DLG_BTNH,X
        BEQ @nb
        LDA DLG_BTNX,X
        STA RC_X
        LDA DLG_BTNY,X
        STA RC_Y
        LDA #DLG_BUTTON_W
        STA RC_W
        LDA #1
        STA RC_H
        PHX
        LDA #DLG_BUTTON_ATTR
        JSR DLG_FILL_COLOURS
        PLX
@nb:    DEX
        BPL @bc
        LDA #$FF
        STA DLG_OPEN
        CLC
        RTS

; ----------------------------------------------------------------
; DLG_CHECK - check the dialog table at MENU_PTR against every limit and lay it out (the
; rules are with the table's format, at the top of this file). Carry clear: DCK_CX..DCK_CH
; its rectangle, DCK_BTNS, DCK_FIRST, DCK_GROUP and DCK_DEF its buttons. Carry set: A = why it is
; refused (DLG_E_*). Writes only zero page. The checks go in table order (a command, the end
; byte), then the buttons, the default, the width, the height.
; ----------------------------------------------------------------
DLG_CHECK:
        STZ DCK_W
        STZ DCK_W+1
        STZ DCK_BTNS
        STZ DCK_CH              ; counts the text rows: the lines and the field
        STZ DCK_FLD
        STZ DCK_DEF
        LDY #DLG_HDR
@cmd:   LDA (MENU_PTR),Y
        BEQ @end
        CPY #256 - DLG_CMD_SIZE + 1     ; a command here would run past the offset, and the
        BCS @noend                      ;   next would wrap to the table's start
        STY DCK_CMD
        LDX #1                  ; the button's bit: OK 1, Cancel 2
        CMP #DB_OK
        BEQ @btn
        INX
        CMP #DB_CANCEL
        BEQ @btn
        CMP #DB_TITLE
        BEQ @str
        CMP #DBTXTSTR
        BEQ @line
        CMP #DB_GETSTRING
        BEQ @field
        CMP #DB_DEFAULT
        BEQ @dflt
        LDA #DLG_E_COMMAND
        SEC
        RTS
@dflt:  JSR DCK_DEF_WORD
        BRA @next
@two:   LDA #DLG_E_FIELDS
        SEC
        RTS
@field: LDA DCK_FLD
        BNE @two
        INC DCK_FLD
        INC DCK_CH
        LDA #FLD_CELLS * 8
        STA STR_W
        STZ STR_W+1
        BRA @widest
@noend: LDA #DLG_E_NOEND
        SEC
        RTS
@btn:   LDA DCK_BTNS
        BNE @more
        STX DCK_FIRST           ; the first: its index is its bit less 1
        DEC DCK_FIRST
@more:  TXA
        TSB DCK_BTNS
        BRA @next
@line:  INC DCK_CH
@str:   INY
        JSR MENU_TEXT           ; TXT_PTR = the command's word
        JSR GUI_STR_WIDTH
@widest:
        LDA DCK_W               ; the widest so far?
        CMP STR_W
        LDA DCK_W+1
        SBC STR_W+1
        BCS @next
        LDA STR_W
        STA DCK_W
        LDA STR_W+1
        STA DCK_W+1
@next:  LDA DCK_CMD
        CLC
        ADC #DLG_CMD_SIZE
        TAY
        BRA @cmd

@end:   LDA DCK_BTNS
        BNE @some
        LDA #DLG_E_NOBUTTON
        SEC
@ref:   RTS
@some:  JSR DCK_DEF_PICK
        BCS @ref                ; the default is not one of them
        LDX #DLG_BUTTON_W
        LDA DCK_BTNS
        CMP #3
        BNE @group
        LDX #2 * DLG_BUTTON_W + DLG_BUTTON_GAP
@group: STX DCK_GROUP
        LDA DCK_W               ; the strings' width and the margins, up to whole cells
        CLC
        ADC #2 * 8 * DLG_MARGIN + 7
        STA DCK_W
        LDA DCK_W+1
        ADC #0
        LSR
        ROR DCK_W
        LSR
        ROR DCK_W
        LSR
        ROR DCK_W
        TAX
        BNE @wide               ; 256 cells or more
        TXA
        CLC                     ; the button row's
        ADC DCK_GROUP
        ADC #2 * DLG_MARGIN
        CMP DCK_W
        BCS @width
        LDA DCK_W
@width: CMP #SCREEN_CELLS + 1
        BCS @wide
        STA DCK_CW
        LDX #DLG_ROWS_40        ; the most rows at that width
        CMP #40 + 1
        BCC @rows
        LDX #DLG_ROWS_60
        CMP #60 + 1
        BCC @rows
        LDX #DLG_ROWS_80
@rows:  LDA DCK_CH
        CLC
        ADC #DLG_FIXED_ROWS
        STA DCK_CH
        CPX DCK_CH
        BCS @place
        LDA #DLG_E_TALL
        SEC
        RTS
@wide:  LDA #DLG_E_WIDE
        SEC
        RTS

@place: LDA #SCREEN_CELLS       ; the last column it can start at,
        SEC
        SBC DCK_CW
        TAX
        LDA #SCREEN_ROWS        ;   and the last row
        SEC
        SBC DCK_CH
        TAY
        LDA (MENU_PTR)
        BPL @set
        TXA                     ; DEF_DB_POS: half of each
        LSR
        STA DCK_CX
        TYA
        LSR
        STA DCK_CY
        CLC
        RTS
@set:   STY DCK_CY              ; SET_DB_POS: the table's, or the last if that is past it
        TXA
        LDY #1
        CMP (MENU_PTR),Y
        BCC @col                ; (moved left)
        LDA (MENU_PTR),Y
@col:   STA DCK_CX
        LDA DCK_CY
        INY
        CMP (MENU_PTR),Y
        BCC @row                ; (moved up)
        LDA (MENU_PTR),Y
@row:   STA DCK_CY
        CLC
        RTS

; ----------------------------------------------------------------
; GUI_DLG_CLOSE - remove the open dialog: in the blanking lines, the touched bands go
; back to the sets they showed before, and each covered cell's colour comes back from
; the set tails. Nothing is repainted. No dialog open: nothing.
; ----------------------------------------------------------------
GUI_DLG_CLOSE:
        LDA DLG_OPEN
        BEQ @out
        JSR FLD_CLOSE           ; (before the wait: what follows it is timed)
        JSR DLG_WAIT_BLANK
        PHP
        SEI
        LDX DLG_B0
        LDY DLG_NB
@back:  LDA DLG_PREV,X
        STA BAND_SET,X
        INX
        DEY
        BNE @back
        JSR DLG_BAND0
        PLP
        LDA #$80
        STA DLG_MODE
        JSR DLG_COLOURS
        STZ DLG_OPEN
@out:   RTS

; DLG_BAND0 - the live font set to BAND_SET[0]. Called in the blanking lines with
; interrupts held: band 0's interrupt (line 400) may already have set the old one, and
; a change in the blanking lines is the next frame's starting state.
DLG_BAND0:
        LDA BAND_SET
        STA VREG_CMD_PARAM
        LDA #kCmdFontSet
        STA VREG_CMD
        RTS

; DLG_WAIT_BLANK - return at the start of the blanking lines (line 400): wait out any
; blanking now, then wait for the next. Reading VREG_RASTER_LO latches the high byte,
; whose bit 7 is set in the blanking lines. At most one frame.
DLG_WAIT_BLANK:
@vis:   LDA VREG_RASTER_LO
        LDA VREG_RASTER_HI
        BMI @vis
@blank: LDA VREG_RASTER_LO
        LDA VREG_RASTER_HI
        BPL @blank
        RTS

; GUI_DIV3 - X = A / 3, A = A mod 3 (A at most 24: a cell row to its band).
GUI_DIV3:
        LDX #0
@d:     CMP #3
        BCC @r
        SBC #3
        INX
        BRA @d
@r:     RTS

; DLG_RC - RC_X..RC_H = the dialog's cells.
DLG_RC:
        LDX #3
@c:     LDA DLG_CX,X
        STA RC_X,X
        DEX
        BPL @c
        RTS

; DLG_CELL_AT - DLG_CELL = row X * 80 + column A, a cell index for VREG_ADDR.
DLG_CELL_AT:
        STA DLG_CELL
        STZ DLG_CELL+1
        CPX #0
        BEQ @r
@l:     LDA DLG_CELL
        CLC
        ADC #80
        STA DLG_CELL
        BCC @n
        INC DLG_CELL+1
@n:     DEX
        BNE @l
@r:     RTS

; DLG_NEXT_ROW - DLG_CELL one row down.
DLG_NEXT_ROW:
        LDA DLG_CELL
        CLC
        ADC #80
        STA DLG_CELL
        BCC @r
        INC DLG_CELL+1
@r:     RTS

; DLG_SEEK_CELL - point the colour port at DLG_CELL.
DLG_SEEK_CELL:
        LDA DLG_CELL
        STA VREG_ADDR_LO
        LDA DLG_CELL+1
        STA VREG_ADDR_HI        ; (the high byte last: it wraps the index)
        RTS

; ----------------------------------------------------------------
; DLG_COPY_BAND - copy band X's glyphs that lie OUTSIDE the dialog from the set it shows
; (BAND_SET) into its spare (DLG_SPARE). The glyphs under the dialog are not copied: the
; open clears those cells (GUI_RECT_PIXELS) and draws over them, so every byte of them
; is written before the band is shown. A band's glyphs are contiguous in its set, row
; by row ((cell row mod 3) * 80 + column), so what is left is a few runs: from the
; start of the band, or the end of the dialog's cells in one row, to the dialog's first
; cell in the next row it covers, or the band's end (240 glyphs; 80 for the last band).
; The tail (glyphs 240-255) is not copied either: it holds the saved colours.
; A 320x160 dialog at rows 7-16 has 4 bands, 960 glyphs, and covers 400: 560 are copied.
; ----------------------------------------------------------------
DLG_COPY_BAND:
        STX DLG_BAND
        STZ DLG_SPAN            ; the first run starts at glyph 0
        STZ DLG_ROW             ; the band's rows, 0-2 (only 0 in the last band)
@row:   LDA DLG_BAND
        ASL
        ADC DLG_BAND            ; band * 3 (carry clear: band < 9)
        ADC DLG_ROW             ; the cell row
        SEC
        SBC DLG_CY
        CMP DLG_CH              ; a row of the dialog? (one above it wraps to >= 232)
        BCS @next
        LDX DLG_ROW
        LDA ROW_OFFSET,X
        CLC
        ADC DLG_CX              ; the dialog's first glyph in this row: the run ends there
        PHA
        JSR DLG_COPY_TO
        PLA
        CLC
        ADC DLG_CW              ; the next run starts after its last
        STA DLG_SPAN
@next:  INC DLG_ROW
        LDA DLG_ROW
        CMP #3
        BEQ @tail
        LDA DLG_BAND
        CMP #LAST_BAND
        BCC @row                ; (the last band has one row)
@tail:  LDA #BAND_GLYPHS
        LDX DLG_BAND
        CPX #LAST_BAND
        BCC DLG_COPY_TO         ; the last run, to the band's end
        LDA #80
        ; falls through

; DLG_COPY_TO - copy glyphs DLG_SPAN to A - 1 of band DLG_BAND from its shown set into
; its spare, through the 128-byte DLG_BUF, as the font port has one auto-incrementing
; index for reads and writes: seek the source, read a chunk of up to 8 glyphs, seek the
; destination, write it. A = DLG_SPAN: nothing. Each chunk's bytes go through the
; unrolled DLG_RD_ALL / DLG_WR_ALL, entered so that they move exactly that chunk.
DLG_COPY_TO:
        SEC
        SBC DLG_SPAN
        BNE @run
        RTS                     ; an empty run (the dialog at a band's edge)
@run:   STA DLG_LEFT
        CLC                     ; shown set -> spare
        ; falls through

; DLG_COPY_RUN - copy DLG_LEFT (not 0) glyphs from DLG_SPAN of band DLG_BAND: carry
; clear, from its shown set (BAND_SET) into its spare (DLG_SPARE); carry set, from the
; spare back into the shown set (MNU_RESTORE).
DLG_COPY_RUN:
        PHP
        LDA DLG_SPAN            ; glyph g of a set: font byte index set * 4096 + g * 16
        ASL
        ASL
        ASL
        ASL
        STA DLG_SRC             ; g * 16, low byte: the same in both sets
        STA DLG_DST
        LDA DLG_SPAN
        LSR
        LSR
        LSR
        LSR
        STA DLG_SRC+1           ; g / 16, the high byte's low nibble
        LDX DLG_BAND
        LDA DLG_SPARE,X
        ASL
        ASL
        ASL
        ASL
        ORA DLG_SRC+1
        STA DLG_DST+1
        LDA BAND_SET,X
        ASL
        ASL
        ASL
        ASL
        ORA DLG_SRC+1
        STA DLG_SRC+1
        PLP
        BCC DLG_COPY_CHUNK
        LDA DLG_SRC+1           ; the other way: the spare is the source
        LDX DLG_DST+1
        STA DLG_DST+1
        STX DLG_SRC+1
DLG_COPY_CHUNK:
        LDY DLG_LEFT            ; Y = this chunk's glyphs: all that are left, at most 8
        CPY #DLG_BUF_GLYPHS + 1
        BCC @n
        LDY #DLG_BUF_GLYPHS
@n:     TYA                     ; X = 2 * (8 - Y): the unrolled copies' entry for Y glyphs
        EOR #$FF
        SEC
        ADC #DLG_BUF_GLYPHS
        ASL
        TAX
        LDA DLG_SRC
        STA VREG_FONT_LO
        LDA DLG_SRC+1
        STA VREG_FONT_HI
        JSR DLG_RD              ; 8 cycles a byte (keeps X and Y)
        LDA DLG_DST
        STA VREG_FONT_LO
        LDA DLG_DST+1
        STA VREG_FONT_HI
        JSR DLG_WR              ; 8 cycles a byte
        TYA                     ; both on by Y * 16 bytes (at most 128)
        ASL
        ASL
        ASL
        ASL
        CLC
        ADC DLG_SRC
        STA DLG_SRC
        STA DLG_DST
        BCC @same
        INC DLG_SRC+1
        INC DLG_DST+1
@same:  TYA                     ; DLG_LEFT - Y
        EOR #$FF
        SEC
        ADC DLG_LEFT
        STA DLG_LEFT
        BNE DLG_COPY_CHUNK
        RTS

DLG_RD: JMP (DLG_RD_TAB,X)
DLG_WR: JMP (DLG_WR_TAB,X)

; The bounce, unrolled: byte k of a chunk is `LDA port / STA DLG_BUF + k` (4 + 4 cycles,
; 6 bytes of code), then `LDA DLG_BUF + k / STA port`, against 14 and 13 cycles a byte
; for the indexed loops they replace. A chunk of n glyphs (16 n bytes) enters both at
; byte 128 - 16 n, so it uses the top of the buffer; entry k of a table is for 8 - k
; glyphs. The buffer stays DLG_BUF_SIZE (128) bytes.
DLG_BUF_GLYPHS   = DLG_BUF_SIZE / 16
DLG_UNROLL_STEP  = 6            ; bytes of code per byte copied
DLG_RD_TAB:
.repeat DLG_BUF_GLYPHS, i
        .word   DLG_RD_ALL + i * 16 * DLG_UNROLL_STEP
.endrepeat
DLG_WR_TAB:
.repeat DLG_BUF_GLYPHS, i
        .word   DLG_WR_ALL + i * 16 * DLG_UNROLL_STEP
.endrepeat
DLG_RD_ALL:
.repeat DLG_BUF_SIZE, k
        LDA VREG_FONT_DATA
        STA DLG_BUF + k
.endrepeat
        RTS
DLG_RD_END:
DLG_WR_ALL:
.repeat DLG_BUF_SIZE, k
        LDA DLG_BUF + k
        STA VREG_FONT_DATA
.endrepeat
        RTS
DLG_WR_END:
.assert DLG_RD_END - DLG_RD_ALL = DLG_BUF_SIZE * DLG_UNROLL_STEP + 1, error, "the unrolled read is not 6 bytes a byte"
.assert DLG_WR_END - DLG_WR_ALL = DLG_BUF_SIZE * DLG_UNROLL_STEP + 1, error, "the unrolled write is not 6 bytes a byte"
.assert DLG_BUF_SIZE .mod 16 = 0, error, "the copy buffer is not whole glyphs"

; ----------------------------------------------------------------
; DLG_COLOURS - save (DLG_MODE 0) or restore (DLG_MODE bit 7) the colour of each cell
; the dialog covers, a cell row at a time, between the colour plane (VREG_ADDR /
; VREG_COLOR) and the tail of the spare set of the row's band: glyphs 240-255, font
; byte index set * 4096 + 3840 + n (ruling 83). The two ports have separate indices,
; so no buffer is needed. Band b's covered cells go in order, row by row, from n = 0.
; The limit: a band is at most 3 cell rows of at most 80 cells, 240 bytes, and a tail
; is 16 glyphs x 16 bytes = 256 bytes, so one band's covered cells always fit.
; ----------------------------------------------------------------
.assert 3 * 80 <= (256 - BAND_GLYPHS) * 16, error, "a band's colours do not fit its set tail"
DLG_COLOURS:
        LDA DLG_CX
        LDX DLG_CY
        JSR DLG_CELL_AT
        LDA DLG_CY
        STA DLG_ROW
        LDA #$FF
        STA DLG_LASTB
@row:   LDA DLG_ROW
        JSR GUI_DIV3            ; X = the row's band
        CPX DLG_LASTB
        BEQ @same
        STX DLG_LASTB           ; a new band: its tail from the start
        STZ DLG_TAIL
@same:  LDA DLG_SPARE,X
        ASL
        ASL
        ASL
        ASL
        ORA #>(BAND_GLYPHS * 16)  ; + 3840: glyph 240, row 0
        STA VREG_FONT_HI
        LDA DLG_TAIL
        STA VREG_FONT_LO
        JSR DLG_SEEK_CELL
        LDX DLG_CW
        BIT DLG_MODE
        BMI @rest
@save:  LDA VREG_COLOR
        STA VREG_FONT_DATA
        DEX
        BNE @save
        BRA @next
@rest:  LDA VREG_FONT_DATA
        STA VREG_COLOR
        DEX
        BNE @rest
@next:  LDA DLG_TAIL
        CLC
        ADC DLG_CW
        STA DLG_TAIL
        JSR DLG_NEXT_ROW
        INC DLG_ROW
        LDA DLG_CY
        CLC
        ADC DLG_CH
        CMP DLG_ROW
        BNE @row
        RTS

; ----------------------------------------------------------------
; The colour writes in the blanking lines: the largest dialog they fit.
; The open writes the dialog's colours just after it switches the bands to the copies,
; and the close restores the saved colours just after it switches them back. Both
; start at line 400, out of DLG_WAIT_BLANK, and must end before line 500, where the
; next frame starts (500 lines in 66,666 cycles): otherwise that frame shows the new
; glyphs in part of the old colours. That leaves DLG_BLANK_CYCLES, less DLG_BLANK_SPARE
; for band 0's interrupt (about 120 cycles, at line 400), the wait's 11-cycle poll and
; the switch up to its first BAND_SET store, rounded up.
;
; The cycles from the first BAND_SET store to the RTS, for a dialog of W x H cells
; whose top row is Y, with a title and both buttons (the most it writes):
;   open   805 + 9 W (H + 1) + 79 H + 44 (H - 1) + 88 Y
;          (the body and title rows at 9 cycles a cell and 79 a row; the button row's
;          16 cells; DLG_CELL_AT's 22 cycles a row down the screen, in its 4 calls)
;   close  109 + 22 Y + H (13 W + 166) + 11 * (the sum of each row's band)
;          (13 cycles a cell, 166 a row, and GUI_DIV3's 11 cycles a band in each row)
; Both are fitted to the emulator (bd_6502kern-417: 17 shapes from 16x1 to 80x10 at the
; top and the bottom of the screen, 8 frame phases each) and are at or above every
; measured figure, by at most 60 cycles. The close is the larger from 2 rows up.
;
; THE LARGEST DIALOG: 80 columns by 9 rows (full width) fits anywhere on the screen
; (at the bottom, its worst place: close 11,942 cycles by the model, 11,891 measured).
; 80 by 10 does not: at the bottom its close is 13,166 cycles by the model, over the
; 13,033; measured, 13,119, ending on line 499, with nothing left for band 0's
; interrupt should it land after the switch. A narrower dialog may be taller: at most
; 12 rows at 60 columns, 17 at 40. DLG_CHECK holds every table to those rows, in three
; steps by width (DLG_ROWS_80, _60, _40), and the asserts below hold the three to the
; model, each at its step's widest and at the bottom of the screen (both costs grow with
; the width and the top row, so a size that fits there fits anywhere).
; ----------------------------------------------------------------
DLG_BLANK_CYCLES = 100 * 66666 / 500    ; 13,333: lines 400-499
DLG_BLANK_SPARE  = 300
DLG_BLANK_BUDGET = DLG_BLANK_CYCLES - DLG_BLANK_SPARE   ; 13,033

; DLG_COLOUR_CYCLES cw, ch, cy - set DLG_OPEN_CYC and DLG_CLOSE_CYC to the model's cycles
; for a dialog of cw x ch cells whose top row is cy.
.macro DLG_COLOUR_CYCLES cw, ch, cy
        DLG_BANDSUM .set 0
.repeat ch, i
        DLG_BANDSUM .set DLG_BANDSUM + ((cy) + i) / 3
.endrepeat
        DLG_OPEN_CYC .set 805 + 9 * (cw) * ((ch) + 1) + 79 * (ch) + 44 * ((ch) - 1) + 88 * (cy)
        DLG_CLOSE_CYC .set 109 + 22 * (cy) + (ch) * (13 * (cw) + 166) + 11 * DLG_BANDSUM
.endmacro
; DLG_FITS cw, ch, cy, text - assert that such a dialog fits the blanking lines.
.macro DLG_FITS cw, ch, cy, text
        DLG_COLOUR_CYCLES cw, ch, cy
.assert DLG_OPEN_CYC <= DLG_BLANK_BUDGET && DLG_CLOSE_CYC <= DLG_BLANK_BUDGET, error, text
.endmacro
; DLG_NOFIT cw, ch, cy, text - assert that it does not.
.macro DLG_NOFIT cw, ch, cy, text
        DLG_COLOUR_CYCLES cw, ch, cy
.assert DLG_OPEN_CYC > DLG_BLANK_BUDGET || DLG_CLOSE_CYC > DLG_BLANK_BUDGET, error, text
.endmacro
        DLG_FITS  80, DLG_ROWS_80, SCREEN_ROWS - DLG_ROWS_80, "80 x DLG_ROWS_80 does not fit the blanking lines"
        DLG_NOFIT 80, DLG_ROWS_80 + 1, SCREEN_ROWS - 1 - DLG_ROWS_80, "80 x DLG_ROWS_80 + 1 fits: the stated limit is stale"
        DLG_FITS  60, DLG_ROWS_60, SCREEN_ROWS - DLG_ROWS_60, "60 x DLG_ROWS_60 does not fit the blanking lines"
        DLG_NOFIT 60, DLG_ROWS_60 + 1, SCREEN_ROWS - 1 - DLG_ROWS_60, "60 x DLG_ROWS_60 + 1 fits: the stated limit is stale"
        DLG_FITS  40, DLG_ROWS_40, SCREEN_ROWS - DLG_ROWS_40, "40 x DLG_ROWS_40 does not fit the blanking lines"
        DLG_NOFIT 40, DLG_ROWS_40 + 1, SCREEN_ROWS - 1 - DLG_ROWS_40, "40 x DLG_ROWS_40 + 1 fits: the stated limit is stale"

; DLG_FILL_COLOURS - the cell rectangle RC_X..RC_H to attribute A, through VREG_COLOR
; (the glyphs are left alone).
DLG_FILL_COLOURS:
        STA DLG_ATTRV
        LDA RC_X
        LDX RC_Y
        JSR DLG_CELL_AT
        LDA RC_H
        STA DLG_N
@row:   JSR DLG_SEEK_CELL
        LDX RC_W
        LDA DLG_ATTRV
@c:     STA VREG_COLOR
        DEX
        BNE @c
        JSR DLG_NEXT_ROW
        DEC DLG_N
        BNE @row
        RTS

; ----------------------------------------------------------------
; DLG_COMMANDS - draw the table's commands (into the copies), each where the layout puts it:
; DLG_CX..DLG_CH, DLG_BTNX/Y and DLG_FOCUS are set, and DLG_CHECK has passed every command
; byte. Then the default button's border and the focus mark (DLG_MARKS).
; ----------------------------------------------------------------
DLG_COMMANDS:
        STZ FLD_ON              ; no field yet
        LDA #DLG_HDR
        STA DLG_CMD
        LDA DLG_CY              ; the first text line: under the title row and a blank one
        CLC
        ADC #2
        STA DLG_ROW             ; (no band copy is running: DLG_ROW is free here)
@cmd:   LDY DLG_CMD
        LDA (MENU_PTR),Y
        BEQ @end
        LDX #0                  ; the button index: OK 0, Cancel 1
        CMP #DB_OK
        BEQ @btn
        INX
        CMP #DB_CANCEL
        BEQ @btn
        CMP #DB_TITLE
        BEQ @title
        CMP #DB_GETSTRING
        BEQ @field
        CMP #DB_DEFAULT
        BEQ @done               ; (DLG_CHECK read it)
        LDX DLG_ROW             ; DBTXTSTR: the next text row
        INC DLG_ROW
        BRA @str
@title: LDX DLG_CY              ; the top row
        LDA #$FF
        STA DLG_HASTTL
@str:   LDA DLG_CX
        CLC
        ADC #DLG_MARGIN
        JSR GUI_PEN_AT
        LDY DLG_CMD
        INY
        JSR MENU_TEXT           ; TXT_PTR = the command's word
@draw:  JSR GUI_TEXT
@done:  LDA DLG_CMD
        CLC
        ADC #DLG_CMD_SIZE
        STA DLG_CMD
        BRA @cmd
@end:   JMP DLG_MARKS
@field: JSR FLD_OPEN
        BRA @done
@btn:   STX DLG_N               ; (no fill is running: DLG_N is free here)
        LDY DLG_BTNX,X
        LDA DLG_BTNY,X
        TAX
        TYA
        JSR GUI_PEN_AT
        LDX DLG_N
        LDA MAP_X               ; the label: part-way in, about the middle of 64
        CLC
        ADC BTN_LABEL_X,X
        STA MAP_X
        BCC @lbl
        INC MAP_X+1
@lbl:   LDA BTN_LABEL_LO,X
        STA TXT_PTR
        LDA BTN_LABEL_HI,X
        STA TXT_PTR+1
        BRA @draw

BTN_LABEL_X:    .byte   24, 16
BTN_LABEL_LO:   .byte   <STR_OK, <STR_CANCEL
BTN_LABEL_HI:   .byte   >STR_OK, >STR_CANCEL

; ================================================================
; The directory window (slice 4): one window, below the bar, that shows the current
; directory as icons with their names and an item count (docs/gui_os_design.md,
; Question 5, "How the desktop reads a directory" and "Icons").
;
; Two separate parts (ruling 113). The window -- WIN_OPEN, WIN_DRAW, WIN_ERASE -- owns
; only its state (WIN_CX..WIN_TITLE): a rectangle on the cell grid, a title and a
; WIN_FLAGS byte whose WIN_MAY_CLOSE bit the title row's drawing reads (clear here; the
; drawer view sets it). The listing -- WIN_LIST, WIN_SHOW_LIST -- reads the directory into
; the records and lays them out in whatever window is open. Menus and dialogs keep their
; own state (MENU_*, DLG_*): the window is the layer under them, drawn into font sets 0-8,
; and a drop-down or a dialog over it saves and restores its cells as it does the desktop.
; The listing reads its records through MENU_PTR: it runs with no menu table in hand.
; ================================================================

; GUI_DIR_WINDOW - read the current directory, open the window (titled Disk in root, the
; drawer's name in a drawer), draw it and show the listing in it.
; A drawer's view sets the window's WIN_MAY_CLOSE (its close box goes back to root); the
; root's leaves it clear. The close box is drawn and hit-tested from that flag alone.
; Run at start-up and again after every change of directory (GUI_CHDIR), and a new listing
; has nothing selected: this store starts the byte as well as ending the last selection. The
; window's cells are all repainted below, so the old highlight goes with them.
GUI_DIR_WINDOW:
        LDA #$FF
        STA SEL_SLOT
        JSR WIN_LIST            ; the enumerate pass first, whole (no FS_OPEN between)
        LDA #<STR_DISK
        LDX #>STR_DISK
        LDY DOS_CWD_NAME
        BEQ @open               ; root
        LDA #<DOS_CWD_NAME
        LDX #>DOS_CWD_NAME
        JSR WIN_OPEN
        LDA #WIN_MAY_CLOSE
        TSB WIN_FLAGS
        BRA @draw
@open:  JSR WIN_OPEN
@draw:  JSR WIN_DRAW
        JSR WIN_SHOW_LIST       ; the window whole, with default icons and 8.3 names,
        JMP WIN_DECORATE        ;   before any file is opened: the main loop opens them

; ----------------------------------------------------------------
; GUI_WIN_CLICK - a press at (HIT_X, HIT_Y) with no menu open and off the bar's titles.
;   on the close box (only while WIN_FLAGS has WIN_MAY_CLOSE): back to root
;   on an icon or its name: select it (SEL_SELECT), and then
;     a drawer's, the second press on it within DBL_CLICK_JIFFIES: open the drawer
;     a .PRG's, the same: run the program (GUI_LAUNCH)
;     a drawer's or a .PRG's otherwise: remember it and when (DC_SLOT, DC_TIME)
;     any other file's: forget any first press
;   anywhere else (the body, the title row, the info line, the desktop): select nothing
;     (SEL_CLEAR) and forget any first press
; A single press opens nothing. One icon at most is selected, and it stays so until another
; is, a press clears it, or a listing is shown (GUI_DIR_WINDOW): a press on a menu or a
; dialog never gets here. Hit tests are on the icon's 2x2 cells, its slot's name row (12
; cells) and the close box's cell, through GUI_INREGION.
; ----------------------------------------------------------------
GUI_WIN_CLICK:
        BIT WIN_FLAGS
        BPL @icons              ; no close box
        LDA WIN_CX
        INC A                   ; the close box: the title row's second cell
        STA RC_X
        LDA WIN_CY
        STA RC_Y
        LDA #1
        STA RC_W
        STA RC_H
        JSR GUI_REGION_FROM_RC
        JSR GUI_INREGION
        BEQ @icons
        LDA #$FF
        STA DC_SLOT
        JSR SEL_CLEAR
        LDA #<STR_ROOT          ; an empty name: root
        LDX #>STR_ROOT
        JMP GUI_CHDIR
@icons: STZ WIN_I
@slot:  LDA WIN_I
        CMP WIN_N
        BCC @try
        JMP @miss               ; on no icon
@try:   JSR WIN_SLOT
        LDA WIN_SX
        CLC
        ADC #ICON_DX
        STA RC_X
        LDA WIN_SY
        STA RC_Y
        LDA #2
        STA RC_W
        STA RC_H
        JSR GUI_REGION_FROM_RC
        JSR GUI_INREGION
        BNE @hit
        JSR SEL_NAME_HIT
        BNE @hit
        INC WIN_I
        BRA @slot
@hit:   JSR SEL_SELECT
        JSR WIN_REC_AT          ; MENU_PTR = record WIN_I (no menu is open)
        LDY #REC_ATTR
        LDA (MENU_PTR),Y
        AND #ATTR_DRAWER
        BNE @dc                 ; a drawer
        JSR WIN_KIND
        CMP #KIND_PRG
        BEQ @dc                 ; a .PRG: a double-click runs it
        BRA @forget             ; any other file: no double-click to finish
@dc:    JSR K_GET_JIFFIES
        STA WTMP
        STX WTMP+1
        LDA WIN_I
        CMP DC_SLOT
        PHP                     ; Z set: the drawer of the first press
        LDA WTMP                ; jiffies since that press (unsigned: the wrap is harmless)
        SEC
        SBC DC_TIME
        TAY
        LDA WTMP+1
        SBC DC_TIME+1
        TAX                     ; X:Y = the gap
        LDA WTMP                ; this press is the first of the next double-click,
        STA DC_TIME             ;   unless it finishes one
        LDA WTMP+1
        STA DC_TIME+1
        LDA WIN_I
        STA DC_SLOT
        PLP
        BNE @r                  ; another drawer's, or no first press
        TXA
        BNE @r                  ; 256 jiffies or more
        CPY #DBL_CLICK_JIFFIES + 1
        BCS @r                  ; too slow
        LDA #$FF
        STA DC_SLOT
        JSR WIN_LABEL           ; WIN_STR = the name, as FS_CHDIR and FS_OPEN read one
        LDY #REC_ATTR
        LDA (MENU_PTR),Y
        AND #ATTR_DRAWER
        BEQ @prg
        LDA #<WIN_STR
        LDX #>WIN_STR
        JMP GUI_CHDIR
@prg:   JMP GUI_LAUNCH          ; a .PRG (the only file kind that gets here)
@r:     RTS
@miss:  JSR SEL_CLEAR
@forget:
        LDA #$FF
        STA DC_SLOT
        RTS

; GUI_CHDIR - FS_CHDIR to name A/X and, if it changed, show the new directory. On a
; failure (carry set) the DOS changed nothing, so neither does this: the listing stays.
GUI_CHDIR:
        JSR FS_CHDIR
        BCS @r
        JMP GUI_DIR_WINDOW
@r:     RTS

; GUI_PAINT_AROUND - the desktop pattern over every cell but those DESK's window takes
; (WIN_DEF_RC), as four rectangles: the rows above it and below it, the columns left and
; right of it. GUI_INIT's start-up paint: the window clears and draws its own cells, so
; painting them first would be thrown away (slice 4's window-drawn budget).
GUI_PAINT_AROUND:
        LDY #0
@rect:  LDX #0
@rc:    LDA AROUND_RC,Y
        STA RC_X,X
        INY
        INX
        CPX #4
        BNE @rc
        PHY
        LDA #1
        JSR GUI_RECT_PIXELS
        PLY
        CPY #16
        BNE @rect
        RTS

; WIN_OPEN - make the window DESK's rectangle with title A/X (a NUL-terminated string,
; read when the window is drawn) and no close box. Draws nothing.
WIN_OPEN:
        STA WIN_TITLE
        STX WIN_TITLE+1
        LDX #3
@rc:    LDA WIN_DEF_RC,X
        STA WIN_CX,X
        DEX
        BPL @rc
        STZ WIN_FLAGS
        RTS

; WIN_RC - RC_X..RC_H = the window's cells.
WIN_RC:
        LDX #3
@c:     LDA WIN_CX,X
        STA RC_X,X
        DEX
        BPL @c
        RTS

; WIN_DRAW - the window's frame: every cell cleared to background in WIN_ATTR, the top
; row in WIN_TITLE_ATTR with the title a few cells in, and a close box in its second
; cell when WIN_FLAGS has WIN_MAY_CLOSE. The body is left empty for the listing.
WIN_DRAW:
        JSR WIN_RC
        LDA #0
        JSR GUI_RECT_PIXELS     ; (leaves RC_* as they are)
        LDA #WIN_ATTR
        JSR GUI_RECT_COLOURS
        LDA #1
        STA RC_H
        LDA #WIN_TITLE_ATTR
        JSR GUI_RECT_COLOURS
        BIT WIN_FLAGS
        BPL @title
        LDA WIN_CX
        INC A
        LDX WIN_CY
        JSR GUI_PEN_AT
        JSR GUI_MAP
        JSR GUI_SEEK
        LDX #0
@box:   LDA CLOSE_BOX,X
        STA VREG_FONT_DATA
        INX
        CPX #16
        BNE @box
@title: LDA WIN_CX              ; the title three cells in: clear of the close box
        CLC
        ADC #3
        LDX WIN_CY
        JSR GUI_PEN_AT
        LDA WIN_TITLE
        STA TXT_PTR
        LDA WIN_TITLE+1
        STA TXT_PTR+1
        JMP GUI_TEXT

; WIN_ERASE - the window's cells back to the desktop: the current pattern, DESK_ATTR.
WIN_ERASE:
        JSR WIN_RC
        LDA #1
        JSR GUI_RECT_PIXELS
        LDA #DESK_ATTR
        JMP GUI_RECT_COLOURS

; ----------------------------------------------------------------
; WIN_LIST - the enumerate pass: FS_DIR_FIRST, then FS_DIR_NEXT until carry set, each
; entry copied from DOS_ENTRY into a 16-byte record at WIN_REC (11 name, 1 attribute,
; the size's low 3 bytes, 1 spare), WIN_N counting them. A drawer's "." and ".." are
; neither stored nor counted (the DOS already skips deleted, long-name and volume
; entries). At 24 records it stops reading: there is no paging (ruling 112), and
; nothing is written past the records.
; ----------------------------------------------------------------
WIN_LIST:
        JSR WIN_FIRST_REC
        STZ WIN_N
        JSR FS_DIR_FIRST
@entry: BCS @done
        LDA DOS_ENTRY
        CMP #'.'                ; "." or "..": no 8.3 name starts with a dot
        BEQ @next
        LDY #0
@name:  LDA DOS_ENTRY,Y         ; the name and the attribute
        STA (MENU_PTR),Y
        INY
        CPY #REC_SIZE
        BNE @name
@size:  LDA DOS_ENTRY+DIR_SIZE-REC_SIZE,Y
        STA (MENU_PTR),Y
        INY
        CPY #REC_SIZE+3
        BNE @size
        LDA #0
        STA (MENU_PTR),Y        ; the spare
        JSR WIN_NEXT_REC
        INC WIN_N
        LDA WIN_N
        CMP #WIN_MAX
        BEQ @done               ; a page: the rest are not read
@next:  JSR FS_DIR_NEXT
        BRA @entry
@done:  RTS

; WIN_FIRST_REC / WIN_NEXT_REC - MENU_PTR at the first record, or on to the next.
WIN_FIRST_REC:
        LDA #<WIN_REC
        STA MENU_PTR
        LDA #>WIN_REC
        STA MENU_PTR+1
        RTS
WIN_NEXT_REC:
        LDA MENU_PTR
        CLC
        ADC #WIN_RECSZ
        STA MENU_PTR
        BCC @r
        INC MENU_PTR+1
@r:     RTS

; ----------------------------------------------------------------
; WIN_REC_AT - MENU_PTR at record WIN_I.
WIN_REC_AT:
        STZ MENU_PTR+1
        LDA WIN_I
        LDX #4
@x16:   ASL
        ROL MENU_PTR+1
        DEX
        BNE @x16
        CLC
        ADC #<WIN_REC
        STA MENU_PTR
        LDA MENU_PTR+1
        ADC #>WIN_REC
        STA MENU_PTR+1
        RTS

; ----------------------------------------------------------------
; WIN_SHOW_LIST - the records in the open window's body, in directory order: record k
; in slot k (SLOT_COLS across, from the top left), as its kind's 2x2-cell icon with its
; name centred under it in proportional text, then the count on the info line.
; ----------------------------------------------------------------
WIN_SHOW_LIST:
        JSR WIN_FIRST_REC
        STZ WIN_I
@rec:   LDA WIN_I
        CMP WIN_N
        BCS WIN_INFO            ; all shown: the count last
        JSR WIN_SLOT
        JSR WIN_KIND
        TAX
        LDA ICON_LO,X
        STA TXT_PTR
        LDA ICON_HI,X
        STA TXT_PTR+1
        LDY #0                  ; the icon's glyphs: top left, top right, bottom left,
        LDX WIN_SY              ;   bottom right, 16 bytes each
        JSR WIN_ICON_ROW        ; the top two cells, one stream
        LDX WIN_SY
        INX
        JSR WIN_ICON_ROW        ; the bottom two
        JSR WIN_LABEL
        JSR WIN_WIDTH
        LDA #SLOT_W * 8         ; centred in the slot: (96 - width) / 2, 0 if wider
        SEC
        SBC WIN_W
        BCS @fit
        LDA #0
@fit:   LSR
        PHA
        LDA WIN_SY
        INC A
        INC A
        TAX
        LDA WIN_SX
        JSR GUI_PEN_AT
        PLA
        CLC
        ADC MAP_X
        STA MAP_X
        BCC @pen
        INC MAP_X+1
@pen:   LDA #<WIN_STR
        STA TXT_PTR
        LDA #>WIN_STR
        STA TXT_PTR+1
        JSR GUI_TEXT
        JSR WIN_NEXT_REC
        INC WIN_I
        BRA @rec

; WIN_INFO - the info line: "N items" ("1 item"), N from K_DEC_STR. No sizes.
WIN_INFO:
        LDA WIN_N
        STA WIN_N32
        STZ WIN_N32+1
        STZ WIN_N32+2
        STZ WIN_N32+3
        LDA #<WIN_STR
        STA MON_MSG_PTR_LO
        LDA #>WIN_STR
        STA MON_MSG_PTR_HI
        LDA #<WIN_N32
        LDX #>WIN_N32
        JSR K_DEC_STR           ; the digits at WIN_STR, Y = how many
        LDX #0
@word:  LDA STR_ITEMS,X         ; then " item", and "s" unless it is one
        STA WIN_STR,Y
        BEQ @draw
        INY
        INX
        CPX #5
        BNE @word
        LDA WIN_N
        CMP #1
        BNE @word
        LDA #0
        STA WIN_STR,Y
@draw:  LDA WIN_CX
        INC A
        LDX WIN_CY
        INX
        JSR GUI_PEN_AT
        LDA #<WIN_STR
        STA TXT_PTR
        LDA #>WIN_STR
        STA TXT_PTR+1
        JMP GUI_TEXT

; ----------------------------------------------------------------
; WIN_DECORATE - start the second pass (Question 5, "Decorate") on the listing just drawn,
; from its first record. The main loop does the work, a file a turn (WIN_FILL_STEP), so
; showing another directory starts it afresh and a program's launch leaves it unfinished.
; ----------------------------------------------------------------
WIN_DECORATE:
        STZ DEC_REC
        RTS

; WIN_FILL_STEP - the next .PRG record of HDR_CODE bytes or more: opened, its GUI header read
; and shown by WIN_HEADER, and closed. Records with nothing to read are passed over in the
; same call. C set: a file was read, and there may be more. C clear: none is left, or a menu
; is open: it covers cells of the window (and MENU_PTR and DLG_BUF are its own), so the pass
; goes on once it closes. A press may have moved WIN_I and MENU_PTR since the last call.
WIN_FILL_STEP:
        LDA MENU_OPEN
        BNE @none
@rec:   LDA DEC_REC
        CMP WIN_N
        BCS @none
        STA WIN_I
        INC DEC_REC
        JSR WIN_REC_AT
        JSR WIN_KIND
        CMP #KIND_PRG
        BNE @rec
        LDY #REC_SIZE+1         ; the size's middle and high bytes
        LDA (MENU_PTR),Y
        INY
        ORA (MENU_PTR),Y
        BNE @long
        LDY #REC_SIZE
        LDA (MENU_PTR),Y
        CMP #HDR_CODE
        BCC @rec                ; too short for a header
@long:  JSR WIN_LABEL           ; WIN_STR = the file's name
        LDA #<WIN_STR
        LDX #>WIN_STR
        LDY #0                  ; read
        JSR FS_OPEN
        BCS @rec
        JSR WIN_HEADER
        JSR FS_CLOSE
        SEC
        RTS
@none:  CLC
        RTS

; WIN_HEADER - read the open file's first HDR_CODE bytes into DLG_BUF (free: no menu or
; dialog is open), then, with a GUI header of this version and a 2x2 icon, give slot WIN_I
; its attributes, its glyphs and its display name, unless empty, in place of the 8.3 label,
; cut to the whole characters that fit the slot. Otherwise nothing is drawn: so too when
; FS_GETB reports the end of the data inside the header, the only damage detected here.
WIN_HEADER:
        STZ DEC_I
@read:  JSR FS_GETB
        BCS @not                ; the data ended early
        LDX DEC_I
        STA DLG_BUF,X
        INC DEC_I
        LDA DEC_I
        CMP #HDR_CODE
        BNE @read
        LDA DLG_BUF+HDR_MAGIC
        CMP #'G'
        BNE @not
        LDA DLG_BUF+HDR_MAGIC+1
        CMP #'U'
        BNE @not
        LDA DLG_BUF+HDR_MAGIC+2
        CMP #'I'
        BNE @not
        LDA DLG_BUF+HDR_VERSION
        CMP #HDR_FORMAT
        BNE @not
        LDA DLG_BUF+HDR_ICON_W
        CMP #HDR_CELLS
        BNE @not
        LDA DLG_BUF+HDR_ICON_H
        CMP #HDR_CELLS
        BEQ @gui
@not:   RTS
@gui:   JSR WIN_SLOT
        STZ DEC_I               ; the attributes: cell DEC_I of the 2x2, row-major
@attr:  LDA DEC_I
        AND #1
        CLC
        ADC WIN_SX
        ADC #ICON_DX
        STA RC_X
        LDA DEC_I
        LSR
        CLC
        ADC WIN_SY
        STA RC_Y
        LDA #1
        STA RC_W
        STA RC_H
        LDX DEC_I
        LDA DLG_BUF+HDR_ATTRS,X
        JSR GUI_RECT_COLOURS
        INC DEC_I
        LDA DEC_I
        CMP #4
        BNE @attr
        LDA WIN_SY              ; the glyphs: two cells a row, one stream each
        STA RC_Y
        STZ DEC_N
@row:   LDA WIN_SX
        CLC
        ADC #ICON_DX
        LDX RC_Y
        JSR GUI_PEN_AT
        JSR GUI_MAP
        JSR GUI_SEEK
        LDX DEC_N
@byte:  LDA DLG_BUF+HDR_GLYPHS,X
        STA VREG_FONT_DATA
        INX
        TXA
        AND #31
        BNE @byte
        STX DEC_N
        INC RC_Y
        CPX #64
        BNE @row
        LDA DLG_BUF+HDR_NAME    ; an empty name leaves the 8.3 label as it is
        BNE @named
        RTS
@named: LDA WIN_SX              ; the 8.3 label's pixels cleared: the slot's third row
        STA RC_X
        LDA WIN_SY
        CLC
        ADC #2
        STA RC_Y
        LDA #SLOT_W
        STA RC_W
        LDA #1
        STA RC_H
        LDA #0
        JSR GUI_RECT_PIXELS
        STZ DEC_N               ; the name into WIN_STR: a NUL if it is under 16, but
        STZ DEC_W               ;   drawn by count, since 16 characters leave no room
@ch:    LDX DEC_N
        LDA DLG_BUF+HDR_NAME,X
        STA WIN_STR,X
        BEQ @pen
        SEC                     ; its width, as GUI_STR_WIDTH looks it up
        SBC #FONT_FIRST
        BCC @bad
        CMP #FONT_COUNT
        BCC @have
@bad:   LDA #'?'-FONT_FIRST
@have:  ASL
        TAX
        LDA FONT_IDX+2,X
        SEC
        SBC FONT_IDX,X
        CLC
        ADC DEC_W
        CMP #SLOT_W * 8 + 1
        BCS @pen                ; the clip: this one would leave the slot
        STA DEC_W
        INC DEC_N
        LDA DEC_N
        CMP #HDR_CODE - HDR_NAME
        BNE @ch
@pen:   LDA WIN_SY              ; centred in the slot, as the 8.3 label was
        INC A
        INC A
        TAX
        LDA WIN_SX
        JSR GUI_PEN_AT
        LDA #SLOT_W * 8
        SEC
        SBC DEC_W
        LSR
        CLC
        ADC MAP_X
        STA MAP_X
        BCC @draw
        INC MAP_X+1
@draw:  STZ DEC_I
@glyph: LDX DEC_I
        CPX DEC_N
        BEQ @end
        LDA WIN_STR,X
        JSR GUI_GLYPH
        INC DEC_I
        BRA @glyph
@end:   RTS

; WIN_SLOT - WIN_SX, WIN_SY = the top-left cell of slot WIN_I in the open window.
WIN_SLOT:
        LDA WIN_I
        LDX #0
@div:   CMP #SLOT_COLS          ; X = the slot's row, A = its column
        BCC @got
        SBC #SLOT_COLS
        INX
        BRA @div
@got:   ASL
        ASL
        STA WIN_SX              ; column * 4
        ASL                     ; column * 8 (carry clear: column < 6)
        ADC WIN_SX              ; column * 12
        ADC WIN_CX
        ADC #SLOT_DX
        STA WIN_SX
        TXA
        ASL
        ASL                     ; row * 4
        ADC WIN_CY
        ADC #SLOT_DY
        STA WIN_SY
        RTS
.assert SLOT_W = 12 && SLOT_H = 4, error, "WIN_SLOT multiplies by 12 and 4"
.assert SLOT_DX + SLOT_COLS * SLOT_W <= WIN_DEF_CW, error, "the slots run past the window's right edge"
.assert SLOT_DY + (WIN_MAX / SLOT_COLS) * SLOT_H <= WIN_DEF_CH, error, "the slots run past the window's bottom"
.assert WIN_DEF_CY >= 1 && WIN_DEF_CX + WIN_DEF_CW <= 80 && WIN_DEF_CY + WIN_DEF_CH <= 25, error, "the window is not below the bar on the screen"

; WIN_KIND - A = the icon kind of the record at MENU_PTR: the folder for a drawer, else
; by extension (EXT_TAB: program, text, basic), else the generic file.
WIN_KIND:
        LDY #REC_ATTR
        LDA (MENU_PTR),Y
        AND #ATTR_DRAWER
        BEQ @file
        LDA #KIND_FOLDER
        RTS
@file:  STZ WTMP                ; the kind being tried
        LDX #0                  ;   and its extension in EXT_TAB
@try:   LDY #8
@cmp:   LDA (MENU_PTR),Y
        CMP EXT_TAB,X
        BNE @no
        INX
        INY
        CPY #11
        BNE @cmp
        LDA WTMP
        RTS
@no:    INC WTMP
        LDA WTMP
        CMP #KIND_FILE
        BEQ @r                  ; none matched: the generic file
        ASL
        ADC WTMP                ; kind * 3 (carry clear)
        TAX
        BRA @try
@r:     RTS

; WIN_ICON_ROW - two cells of the icon at TXT_PTR into the plane: cell row X, columns
; WIN_SX + ICON_DX and the one after (one run of glyphs in the row's band), from byte Y
; of the icon on, 32 bytes. Y comes back 32 further on.
WIN_ICON_ROW:
        PHY
        LDA WIN_SX
        CLC
        ADC #ICON_DX
        JSR GUI_PEN_AT
        JSR GUI_MAP
        JSR GUI_SEEK
        PLY
@b:     LDA (TXT_PTR),Y
        STA VREG_FONT_DATA
        INY
        TYA
        AND #31
        BNE @b
        RTS

; WIN_LABEL - WIN_STR = the record at MENU_PTR's name as it reads: the base without its
; padding, then a dot and the extension only when there is one ("A.PRG", "README",
; "LONGNAME.TXT"), NUL-terminated.
WIN_LABEL:
        LDY #7
@trim:  LDA (MENU_PTR),Y        ; the base's last character that is not padding
        CMP #' '
        BNE @base
        DEY
        BPL @trim
@base:  INY
        STY WTMP                ; the base's length
        LDY #0
        LDX #0
@cb:    CPY WTMP
        BEQ @ext
        LDA (MENU_PTR),Y
        STA WIN_STR,X
        INX
        INY
        BRA @cb
@ext:   LDY #8
        LDA (MENU_PTR),Y
        CMP #' '
        BEQ @end                ; no extension: no dot
        LDA #'.'
        STA WIN_STR,X
        INX
@ce:    LDA (MENU_PTR),Y
        CMP #' '
        BEQ @end
        STA WIN_STR,X
        INX
        INY
        CPY #11
        BNE @ce
@end:   STZ WIN_STR,X
        RTS

; WIN_WIDTH - WIN_W = WIN_STR's width in pixels (GUI_STR_WIDTH). Overwrites TXT_PTR (it
; points it at WIN_STR) and TXT_ROWP (GUI_STR_WIDTH's STR_W); no other zero page changes.
WIN_WIDTH:
        LDA #<WIN_STR
        STA TXT_PTR
        LDA #>WIN_STR
        STA TXT_PTR+1
        JSR GUI_STR_WIDTH
        LDA STR_W
        STA WIN_W
        LDA STR_W+1
        STA WIN_W+1
        RTS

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

FONT_NAME:
        .byte   "SYSTEM/DESK.FNT", 0

; A mask of the top n bits, for n = 0-8: a glyph's columns in a byte.
MASK_TAB:
        .byte   $00, $80, $C0, $E0, $F0, $F8, $FC, $FE, $FF

; The menu bar, as a menu table: MENU_TAB, a horizontal menu whose items are the titles,
; each dropping a vertical menu (SUB_MENU, the target the table). Content only: GUI_MENUBAR
; and GUI_OPEN_MENU lay the bar and the drop-downs out.
MENU_TAB:
        .byte   2 | HORIZONTAL
        .word   STR_FILE
        .byte   SUB_MENU
        .word   FILE_MENU
        .word   STR_EDIT
        .byte   SUB_MENU
        .word   EDIT_MENU

FILE_MENU:
        .byte   3 | VERTICAL
        .word   STR_TEST
        .byte   MENU_ACTION
        .word   GUI_TEST_ITEM
        .word   STR_DIALOG
        .byte   MENU_ACTION
        .word   GUI_DEMO_DIALOG
        .word   STR_QUIT
        .byte   MENU_ACTION
        .word   GUI_QUIT

EDIT_MENU:
        .byte   4 | VERTICAL
        .word   STR_UNDO
        .byte   MENU_ACTION
        .word   GUI_NOP
        .word   STR_CUT
        .byte   MENU_ACTION
        .word   GUI_NOP
        .word   STR_COPY
        .byte   MENU_ACTION
        .word   GUI_NOP
        .word   STR_PASTE
        .byte   MENU_ACTION
        .word   GUI_NOP

; The File menu's demo dialog, centred: a title, one line of text, and OK and Cancel. Six
; rows high and as wide as its text needs.
DEMO_DLG:
        .byte   DEF_DB_POS, 0, 0
        .byte   DB_TITLE
        .word   STR_DLG_TITLE
        .byte   DBTXTSTR
        .word   STR_DLG_TEXT
        .byte   DB_OK
        .word   0
        .byte   DB_CANCEL
        .word   0
        .byte   0

STR_DLG_TITLE:  .byte   "Dialog", 0
STR_DLG_TEXT:   .byte   "This box was drawn from a data table.", 0

STR_FILE:       .byte   "File", 0
STR_EDIT:       .byte   "Edit", 0
STR_TEST:       .byte   "Test", 0
STR_QUIT:       .byte   "Quit", 0
STR_DIALOG:     .byte   "Dialog", 0
STR_OK:         .byte   "OK", 0
STR_CANCEL:     .byte   "Cancel", 0
STR_UNDO:       .byte   "Undo", 0
STR_CUT:        .byte   "Cut", 0
STR_COPY:       .byte   "Copy", 0
STR_PASTE:      .byte   "Paste", 0

; ---- the directory window's data ----
STR_DISK:       .byte   "Disk", 0               ; the root window's title (ruling 112)
STR_ITEMS:      .byte   " items", 0             ; after the count; " item" for one
STR_ROOT:       .byte   0                       ; FS_CHDIR's empty name: back to root
WIN_DEF_RC:     .byte   WIN_DEF_CX, WIN_DEF_CY, WIN_DEF_CW, WIN_DEF_CH
; The desktop around it (GUI_PAINT_AROUND): column, row, width, height each, none empty.
AROUND_RC:      .byte   0, 0, 80, WIN_DEF_CY
                .byte   0, WIN_DEF_CY + WIN_DEF_CH, 80, 25 - WIN_DEF_CY - WIN_DEF_CH
                .byte   0, WIN_DEF_CY, WIN_DEF_CX, WIN_DEF_CH
                .byte   WIN_DEF_CX + WIN_DEF_CW, WIN_DEF_CY, 80 - WIN_DEF_CX - WIN_DEF_CW, WIN_DEF_CH
.assert WIN_DEF_CX > 0 && WIN_DEF_CX + WIN_DEF_CW < 80 && WIN_DEF_CY + WIN_DEF_CH < 25, error, "a rectangle around the window is empty"

; The extensions with icons of their own, 3 bytes each, in kind order (0, 1, 2).
EXT_TAB:        .byte   "PRG", "TXT", "BAS"

; Each kind's icon, by kind number: program, text, basic, file, folder.
ICON_LO:        .byte   <ICON_PRG, <ICON_TXT, <ICON_BAS, <ICON_FILE, <ICON_FOLDER
ICON_HI:        .byte   >ICON_PRG, >ICON_TXT, >ICON_BAS, >ICON_FILE, >ICON_FOLDER

; The default icons (Question 5, "Icons"; ruling 112): 2x2 cells, 16x32 pixels, as four
; glyphs of 16 bytes -- top left, top right, bottom left, bottom right -- bit 7 the
; leftmost pixel, a set bit foreground. "file" is the bare page, "text" the page with
; lines, so a file of any other type never looks like text.
ICON_PRG:       ; a window with a prompt: >_
        .byte   $00, $00, $00, $00, $00, $00, $00, $7F, $7F, $40, $5F, $40, $40, $40, $50, $48
        .byte   $00, $00, $00, $00, $00, $00, $00, $FE, $FE, $02, $FA, $02, $02, $02, $02, $02
        .byte   $44, $42, $44, $48, $51, $40, $40, $40, $40, $7F, $00, $00, $00, $00, $00, $00
        .byte   $02, $02, $02, $02, $F2, $02, $02, $02, $02, $FE, $00, $00, $00, $00, $00, $00
ICON_TXT:       ; a page with a folded corner and lines of text
        .byte   $00, $00, $00, $00, $00, $7F, $40, $40, $40, $40, $40, $5F, $40, $5F, $40, $5F
        .byte   $00, $00, $00, $00, $00, $C0, $60, $50, $48, $78, $08, $C8, $08, $E8, $08, $88
        .byte   $40, $5F, $40, $5F, $40, $5F, $40, $40, $7F, $00, $00, $00, $00, $00, $00, $00
        .byte   $08, $E8, $08, $C8, $08, $08, $08, $08, $F8, $00, $00, $00, $00, $00, $00, $00
ICON_BAS:       ; the page with a B on it
        .byte   $00, $00, $00, $00, $00, $7F, $40, $40, $40, $40, $40, $40, $4F, $4C, $4C, $4F
        .byte   $00, $00, $00, $00, $00, $C0, $60, $50, $48, $78, $08, $08, $88, $C8, $C8, $88
        .byte   $4C, $4C, $4F, $40, $40, $40, $40, $40, $7F, $00, $00, $00, $00, $00, $00, $00
        .byte   $C8, $C8, $88, $08, $08, $08, $08, $08, $F8, $00, $00, $00, $00, $00, $00, $00
ICON_FILE:      ; the bare page
        .byte   $00, $00, $00, $00, $00, $7F, $40, $40, $40, $40, $40, $40, $40, $40, $40, $40
        .byte   $00, $00, $00, $00, $00, $C0, $60, $50, $48, $78, $08, $08, $08, $08, $08, $08
        .byte   $40, $40, $40, $40, $40, $40, $40, $40, $7F, $00, $00, $00, $00, $00, $00, $00
        .byte   $08, $08, $08, $08, $08, $08, $08, $08, $F8, $00, $00, $00, $00, $00, $00, $00
ICON_FOLDER:    ; a folder with a tab
        .byte   $00, $00, $00, $00, $00, $00, $00, $00, $00, $7C, $82, $81, $80, $FF, $80, $80
        .byte   $00, $00, $00, $00, $00, $00, $00, $00, $00, $00, $00, $FC, $02, $FF, $01, $01
        .byte   $80, $80, $80, $80, $80, $80, $80, $80, $FF, $00, $00, $00, $00, $00, $00, $00
        .byte   $01, $01, $01, $01, $01, $01, $01, $01, $FF, $00, $00, $00, $00, $00, $00, $00

; The close box, one cell: a square, drawn in the title row's foreground.
CLOSE_BOX:
        .byte   $00, $00, $00, $00, $7E, $42, $42, $42, $42, $42, $42, $7E, $00, $00, $00, $00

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

; ================================================================
; Processes: a timer table (docs/gui_os_design.md, Question 3, "Processes and timers"), after
; GEOS's. A table is PROC_MAX entries of a routine (word) and an interval (byte, 1-255 frames;
; 0: the entry is unused). The last band's interrupt counts each running process down once a
; frame and marks it due (GUI_PROC_TICK); the main loop's pass, and the dialog's, call the
; routines that are due (GUI_PROCS_RUN). A process that comes due again before the main loop
; got to it runs once. A process with its PROC_FROZEN bit set is neither counted nor run:
; TSB freezes one and TRB lets it go on from where its count was. A routine may use A, X, Y
; and any zero page a click's routine may; it runs with a menu or a dialog open too, so it
; must not touch what those own (the MENU_*, DLG_* and BAR_* state).
; They are at the end of the code so that the renderer's loops, which DESK's start-up time
; depends on, move as little as they can against the page boundaries.
; ================================================================

; ----------------------------------------------------------------
; GUI_PROC_INIT - take the table at A/X, every process frozen, and have the next pass start
; those with an interval: each then runs at once, and again every interval. Clobbers A, X, Y.
; Adapted from GEOS _InitProcesses (vendor/geos/process/process1.s): all frozen first, then
; the intervals copied; but a fixed number of entries, byte intervals, and the routines left
; in the table.
; ----------------------------------------------------------------
GUI_PROC_INIT:
        STA MENU_PTR
        STX MENU_PTR+1
        LDY #PROC_ALL           ; frozen first: the interrupt may be running
        STY PROC_FROZEN
        STZ PROC_DUE
        STZ PROC_PEND
        STA PROC_TBL
        STX PROC_TBL+1
        LDX #PROC_MAX-1
        LDY #PROC_MAX * PROC_ENTRY - 1
@proc:  LDA (MENU_PTR),Y
        STA PROC_IVAL,X
        STA PROC_COUNT,X
        BEQ @next               ; unused: it stays frozen
        LDA PROC_MASK,X
        TSB PROC_PEND
@next:  DEY
        DEY
        DEY
        DEX
        BPL @proc
        RTS

; ----------------------------------------------------------------
; GUI_PROC_TICK - the interrupt's half, once a frame: count down each process that is not
; frozen, and at 0 mark it due and start its count again. Absolute addresses only.
; Adapted from GEOS _ProcessTimers (vendor/geos/process/process2.s), with byte counts.
; ----------------------------------------------------------------
GUI_PROC_TICK:
        LDA PROC_FROZEN
        CMP #PROC_ALL
        BEQ @out                ; none runs (all of DESK's start-up, and every program)
        LDX #PROC_MAX-1
@proc:  LDA PROC_MASK,X
        BIT PROC_FROZEN
        BNE @next
        DEC PROC_COUNT,X
        BNE @next
        TSB PROC_DUE            ; one instruction: the main line's TRB cannot lose it
        LDA PROC_IVAL,X
        STA PROC_COUNT,X
@next:  DEX
        BPL @proc
@out:   RTS

; ----------------------------------------------------------------
; GUI_PROCS_RUN - the main loop's half: start the processes that wait for it, then call the
; routine of each that is due and not frozen, the last entry's first. Clobbers A, X, Y.
; Adapted from GEOS _ExecuteProcesses (vendor/geos/process/process1.s): the same order, the
; due mark cleared before the call, the routine called through a word in memory.
; ----------------------------------------------------------------
GUI_PROCS_RUN:
        LDA PROC_PEND
        BEQ @run
        TSB PROC_DUE            ; the first run is now
        TRB PROC_FROZEN
        STZ PROC_PEND
@run:   LDA PROC_DUE
        BEQ @out
        LDX #PROC_MAX-1
@proc:  LDA PROC_MASK,X
        BIT PROC_FROZEN
        BNE @next
        TRB PROC_DUE            ; Z set: it was not due
        BEQ @next
        PHX
        LDA PROC_TBL
        STA MENU_PTR            ; (free between a pass's steps: each user sets it itself)
        LDA PROC_TBL+1
        STA MENU_PTR+1
        STX WTMP
        TXA
        ASL
        ADC WTMP                ; X * PROC_ENTRY (the ASL left the carry clear)
        TAY
        LDA (MENU_PTR),Y
        STA WTMP
        INY
        LDA (MENU_PTR),Y
        STA WTMP+1
        JSR @call
        PLX
@next:  DEX
        BPL @proc
@out:   RTS
@call:  JMP (WTMP)
.assert PROC_ENTRY = 3, error, "GUI_PROCS_RUN multiplies by 3"

; ----------------------------------------------------------------
; GUI_CLOCK - the desktop's process: the RTC's time at the menu bar's right end, HH:MM in 24
; hours, drawn only when it is not the time already shown. The digits are proportional, so the
; clock's cells are cleared first; their colours are the bar's already.
; ----------------------------------------------------------------
CLK_CX           = 74           ; the clock's cells, on row 0: 74-79. The digits start a cell
CLK_CW           = 6            ;   in and take at most 35 pixels
GUI_CLOCK:
        STA RTC_LATCH           ; (any value) hours and minutes of one moment
        LDA RTC_HOUR
        LDX RTC_MIN
        CMP CLK_HOUR
        BNE @draw
        CPX CLK_MIN
        BNE @draw
        RTS
@draw:  STA CLK_HOUR
        STX CLK_MIN
        LDA #CLK_CX
        STA RC_X
        STZ RC_Y
        LDA #CLK_CW
        STA RC_W
        LDA #1
        STA RC_H
        LDA #0
        JSR GUI_RECT_PIXELS     ; cleared to background
        LDA #CLK_CX + 1
        LDX #0
        JSR GUI_PEN_AT
        LDA CLK_HOUR
        JSR CLK_BCD
        LDA #':'
        JSR GUI_GLYPH
        LDA CLK_MIN
        JSR CLK_BCD
GUI_CLOCK_SHOWN:                ; (a label for the tests: the time is on the bar)
        RTS
.assert CLK_CX + CLK_CW = SCREEN_CELLS, error, "the clock does not end at the bar's right end"

; CLK_BCD - the two digits of A at the pen.
CLK_BCD:
        PHA
        LSR
        LSR
        LSR
        LSR
        ORA #'0'
        JSR GUI_GLYPH
        PLA
        AND #$0F
        ORA #'0'
        JMP GUI_GLYPH

; CLK_INIT - no time shown yet, and the desktop's processes set up (GUI_INIT).
CLK_INIT:
        LDA #$FF
        STA CLK_HOUR
        STA CLK_MIN
        LDA #<DESK_PROCS
        LDX #>DESK_PROCS
        JMP GUI_PROC_INIT

; The desktop's processes: the clock looks at the time twice a second, and the caret of a
; dialog's text field. The caret's interval is 0 here, so GUI_PROC_INIT leaves it frozen and
; start-up never counts it: FLD_START gives it CARET_FRAMES as a field opens, and FLD_CLOSE
; freezes it again.
DESK_PROCS:
        .word   GUI_CLOCK
        .byte   30
        .word   GUI_CARET
        .byte   0
        .res    (PROC_MAX - 2) * PROC_ENTRY, 0
.assert CARET_PROC = 1, error, "the caret is not DESK_PROCS' second entry"
.assert * - DESK_PROCS = PROC_MAX * PROC_ENTRY, error, "DESK_PROCS is not a whole table"

; A process's bit in PROC_DUE, PROC_FROZEN and PROC_PEND.
PROC_MASK:
        .repeat PROC_MAX, I
        .byte   1 << I
        .endrepeat

; ----------------------------------------------------------------
; The selection (GUI_WIN_CLICK's): SEL_SLOT's icon, shown by its name row's 12 cells in
; SEL_ATTR. Colour only, and not the icon's cells: a program's icon has colours of its own
; that are only in its file. WIN_HEADER draws a name's pixels and leaves its row's colours,
; so a file filled in after it was selected stays highlighted.
; ----------------------------------------------------------------

; SEL_ROW_RC - RC_* = the name row's cells of the slot at WIN_SX, WIN_SY (WIN_SLOT).
SEL_ROW_RC:
        LDA WIN_SX
        STA RC_X
        LDA WIN_SY
        INC A
        INC A
        STA RC_Y
        LDA #SLOT_W
        STA RC_W
        LDA #1
        STA RC_H
        RTS

; SEL_NAME_HIT - is (HIT_X, HIT_Y) on that row? Z clear if so, as GUI_INREGION.
SEL_NAME_HIT:
        JSR SEL_ROW_RC
        JSR GUI_REGION_FROM_RC
        JMP GUI_INREGION

; SEL_CLEAR - nothing selected, the old name row back in the window's colours. Keeps WIN_I.
; A slot past the listing is not painted: a program's display (GUI_OPEN) has WIN_N 0 and
; never sets SEL_SLOT, which may hold anything.
SEL_CLEAR:
        LDA SEL_SLOT
        CMP WIN_N
        BCS @none
        LDX WIN_I
        PHX
        STA WIN_I
        LDA #WIN_ATTR
        JSR SEL_PAINT
        PLX
        STX WIN_I
@none:  LDA #$FF
        STA SEL_SLOT
        RTS

; SEL_SELECT - select slot WIN_I, in place of any other.
SEL_SELECT:
        LDA WIN_I
        CMP SEL_SLOT
        BEQ @r                  ; it is already
        JSR SEL_CLEAR
        LDA WIN_I
        STA SEL_SLOT
        LDA #SEL_ATTR
        BRA SEL_PAINT
@r:     RTS

; SEL_PAINT - slot WIN_I's name row to attribute A.
SEL_PAINT:
        PHA
        JSR WIN_SLOT
        JSR SEL_ROW_RC
        PLA
        JMP GUI_RECT_COLOURS

; ----------------------------------------------------------------
; The text field (DB_GETSTRING): one row of a dialog, FLD_CELLS wide, that a file name is typed
; in. The text lives in the caller's buffer, NUL-terminated at every moment the caller can see
; it; FLD_LEN is its length. Editing is at the end only: a character is added, or Backspace
; takes the last off. The outline, the text and the caret are pixels in the dialog's own
; colours, so the field adds no colour write to the blanking lines'.
;
; The open draws through GUI_MAP into the bands' copies, as the rest of the dialog; after it,
; BAND_SET names the copies, so the same code draws on what shows, and the close throws it all
; away. Everything here runs from the main line, the caret's process included. None of it runs
; at start-up, or for a dialog with no field (but FLD_CLOSE's look at FLD_ON).
; ----------------------------------------------------------------

; FLD_OPEN - DLG_COMMANDS' field: take the command at DLG_CMD's buffer and the next text row,
; draw the field with the buffer's text, and start the caret. A buffer with no NUL in its
; first FLD_MAX + 1 bytes is cut to FLD_MAX characters, here, with a NUL.
FLD_OPEN:
        LDA #1
        STA FLD_ON
        STZ FLD_ESC
        LDA DLG_CX
        CLC
        ADC #DLG_MARGIN
        STA FLD_CX
        LDA DLG_ROW
        STA FLD_CY
        INC DLG_ROW
        LDY DLG_CMD
        INY
        JSR MENU_TEXT           ; TXT_PTR = the command's word
        LDA TXT_PTR
        STA FLD_BUF
        LDA TXT_PTR+1
        STA FLD_BUF+1
        LDY #0
@len:   LDA (TXT_PTR),Y
        BEQ @got
        INY
        CPY #FLD_MAX
        BNE @len
        LDA #0
        STA (TXT_PTR),Y
@got:   STY FLD_LEN
        JSR FLD_DRAW
        ; falls through

; FLD_START - let the caret's process go. Only under the desktop's own table: a program's
; display has no processes (GUI_OPEN clears PROC_TBL), and there the caret stands still.
FLD_START:
        LDA PROC_TBL
        CMP #<DESK_PROCS
        BNE @r
        LDA PROC_TBL+1
        CMP #>DESK_PROCS
        BNE @r
        LDA #CARET_FRAMES
        STA PROC_IVAL + CARET_PROC
        JSR FLD_RESTART
        LDA #CARET_BIT
        TRB PROC_FROZEN
@r:     RTS

; FLD_RESTART - the caret was just drawn: a whole interval until it changes. (The count first:
; the interrupt cannot then mark it due again after the TRB.)
FLD_RESTART:
        LDA #CARET_FRAMES
        STA PROC_COUNT + CARET_PROC
        LDA #CARET_BIT
        TRB PROC_DUE
        RTS

; FLD_CLOSE - freeze the caret's process, if the dialog being closed has a field.
FLD_CLOSE:
        LDA FLD_ON
        BEQ @r
        LDA #CARET_BIT
        TSB PROC_FROZEN         ; (first: the interrupt then marks it no more)
        TRB PROC_DUE
@r:     RTS

; FLD_KEY - the key A, typed with a field open (any but Return). An arrow, Home, End or a page
; key arrives as ESC [, perhaps digits, and a last byte of $40 or more that may be a letter or
; a tilde: all of it is skipped, so it types nothing. An ESC followed by anything but [ was a
; lone one and does nothing. A key read after the one that ended the dialog is not for it.
FLD_KEY:
        LDX DLG_DONE
        BNE @r
        CMP #$1B
        BEQ @esc
        LDX FLD_ESC
        BEQ @plain
        DEX
        BNE @seq
        STZ FLD_ESC
        CMP #'['
        BNE @plain              ; the ESC was a lone one
        LDA #2
        STA FLD_ESC
@r:     RTS
@esc:   LDA #1
        STA FLD_ESC
        RTS
@seq:   CMP #$40
        BCS @last
        CMP #$20
        BCS @r                  ; a digit or a semicolon: more to come
        STZ FLD_ESC             ; a control key: there was no sequence
        BRA @plain
@last:  STZ FLD_ESC
        RTS
@plain: CMP #$08                ; Backspace, either way it arrives
        BEQ @back
        CMP #$7F
        BEQ @back
        BCS @r
        CMP #'a'
        BCC @fold
        CMP #'z' + 1
        BCS @fold
        SBC #$20 - 1            ; (carry clear) a capital, as the DOS stores it
@fold:  CMP #$21
        BCC @r                  ; a space or a control key
        LDX #FLD_BAD_N - 1
@bad:   CMP FLD_BAD,X
        BEQ @r
        DEX
        BPL @bad
        LDY FLD_LEN
        CPY #FLD_MAX
        BCS @r                  ; full
        JSR FLD_PTR
        STA (TXT_PTR),Y
        INY
        BRA @cut
@back:  LDY FLD_LEN
        BEQ @r                  ; empty
        JSR FLD_PTR
        DEY
@cut:   LDA #0
        STA (TXT_PTR),Y         ; the text ends here now
        STY FLD_LEN
        JSR FLD_DRAW
        JMP FLD_RESTART

; The printable characters no DOS name holds, but the space.
FLD_BAD:        .byte   $22, "*+,/:;<=>?[", $5C, "]|"
FLD_BAD_N       = * - FLD_BAD

; FLD_PTR - TXT_PTR = the field's buffer. Keeps A and Y.
FLD_PTR:
        LDX FLD_BUF
        STX TXT_PTR
        LDX FLD_BUF+1
        STX TXT_PTR+1
        RTS

; FLD_DRAW - the whole field, its caret shown: the cells cleared, the outline's sides, the text
; (by FLD_LEN), then the outline's top and bottom, which the glyphs' cells would wipe out.
FLD_DRAW:
        LDA FLD_CX
        STA RC_X
        LDA FLD_CY
        STA RC_Y
        LDA #FLD_CELLS
        STA RC_W
        LDA #1
        STA RC_H
        LDA #0
        JSR GUI_RECT_PIXELS     ; (leaves MAP_FONT at the first cell's top byte)
        JSR GUI_SEEK
        LDA #$80
        JSR @side
        LDA MAP_FONT
        CLC
        ADC #(FLD_CELLS - 1) * 16
        STA MAP_FONT
        BCC @nc
        INC MAP_FONT+1
@nc:    JSR GUI_SEEK
        LDA #$01
        JSR @side
        LDA FLD_CX
        LDX FLD_CY
        JSR GUI_PEN_AT
        LDA #2                  ; the text starts two pixels in
        TSB MAP_X
        JSR FLD_PTR
        STZ FLD_I
@ch:    LDY FLD_I
        CPY FLD_LEN
        BEQ @lines
        LDA (TXT_PTR),Y
        JSR GUI_GLYPH           ; (leaves TXT_PTR)
        INC FLD_I
        BRA @ch
@lines: LDA MAP_X
        STA FLD_PEN
        LDA MAP_X+1
        STA FLD_PEN+1
        LDA FLD_CX
        LDX FLD_CY
        JSR GUI_PEN_AT
        JSR GUI_MAP
        JSR GUI_SEEK
        LDX #FLD_CELLS
@line:  LDA #$FF
        STA VREG_FONT_DATA      ; the cell's top row,
        LDA #15
        TSB MAP_FONT
        JSR GUI_SEEK
        LDA #$FF
        STA VREG_FONT_DATA      ;   and its last: the port is then at the next cell's top
        INC MAP_FONT
        BNE @next
        INC MAP_FONT+1
@next:  DEX
        BNE @line
        BRA GUI_CARET           ; its column is blank: this shows it
@side:  LDX #16
@s:     STA VREG_FONT_DATA
        DEX
        BNE @s
        RTS

; ----------------------------------------------------------------
; GUI_CARET - the caret's process: show it if it is hidden and hide it if it shows, by flipping
; its pixels, CARET_ROWS of them at FLD_PEN. No character's ink is ever in that column.
; ----------------------------------------------------------------
GUI_CARET:
        LDA #0
        LDX FLD_CY
        JSR GUI_PEN_AT          ; MAP_Y = the field's cell row
        LDA #CARET_TOP
        TSB MAP_Y
        LDA FLD_PEN
        STA MAP_X
        LDA FLD_PEN+1
        STA MAP_X+1
        JSR GUI_MAP
        LDA #0
        LDX MAP_BIT
        SEC
@bit:   ROL
        DEX
        BPL @bit
        STA MAP_TMP             ; the pixel in its byte
        LDX #CARET_ROWS
@row:   JSR GUI_SEEK
        LDA VREG_FONT_DATA
        EOR MAP_TMP
        PHA
        JSR GUI_SEEK            ; the read moved the port on
        PLA
        STA VREG_FONT_DATA
        INC MAP_FONT            ; (inside the cell: no carry)
        DEX
        BNE @row
        RTS
.assert CARET_TOP >= 1 && CARET_TOP + CARET_ROWS <= 15, error, "the caret is not inside the outline"
.assert 2 + FLD_MAX * 9 < FLD_CELLS * 8 - 1, error, "a full field's caret does not fit inside the outline"

; ----------------------------------------------------------------
; The default button and the focus. The default's border is drawn once, as the dialog opens;
; the focus mark moves with DLG_FOCUS. Both are pixels in the button's own colours, so they add
; no colour write to the blanking lines'. At the open they go into the bands' copies, and Tab's
; to what shows, as the text field's do (see there). None of it runs at start-up.
; ----------------------------------------------------------------

; DCK_DEF_WORD - DLG_CHECK's DB_DEFAULT: the command at offset Y's word into DCK_DEF. It is
; judged after the whole table is read, when the buttons are known.
DCK_DEF_WORD:
        INY
        LDA (MENU_PTR),Y
        TAX
        INY
        LDA (MENU_PTR),Y
        BNE @bad
        TXA
        BEQ @bad                ; (0 here would read as no DB_DEFAULT)
        CMP #DB_CANCEL + 1
        BCC @set
@bad:   LDA #$80
@set:   STA DCK_DEF
        RTS

; DCK_DEF_PICK - DLG_CHECK's default button, from DCK_DEF as read and DCK_BTNS: carry clear,
; DCK_DEF = its index; carry set, A = DLG_E_DEFAULT, the table does not have it.
DCK_DEF_PICK:
        LDA DCK_DEF
        BNE @named
        LDA DCK_BTNS            ; not named: OK, or Cancel with no OK button
        AND #1
        EOR #1
        BRA @set
@named: AND DCK_BTNS            ; ($80 is no button's bit)
        BEQ @bad
        LSR                     ; 1 or 2 to the index, 0 or 1
@set:   STA DCK_DEF
        CLC
        RTS
@bad:   LDA #DLG_E_DEFAULT
        SEC
        RTS
.assert DB_OK = 1 && DB_CANCEL = 2, error, "a button's command is not its bit in DCK_BTNS"

; DLG_MARKS - the open's marks, over the labels already drawn: the border on the button
; DLG_FOCUS names, which is the default, then the focus mark on it. A button's cells follow one
; another in the font set, 16 bytes each.
DLG_MARKS:
        JSR DLG_BTN_AT
        LDX #DLG_BUTTON_W
@cell:  JSR @edge               ; the top rows,
        LDA #$C0                ;   the left side in the first cell,
        CPX #DLG_BUTTON_W
        BEQ @side
        LDA #$03                ;   the right side in the last,
        CPX #1
        BNE @foot
@side:  STA MAP_TMP
        LDA #DLG_BORDER
        TSB MAP_FONT
@row:   JSR GUI_SEEK
        LDA VREG_FONT_DATA
        ORA MAP_TMP             ; (the label may have ink in the same byte)
        PHA
        JSR GUI_SEEK            ; the read moved the port on
        PLA
        STA VREG_FONT_DATA
        INC MAP_FONT            ; (inside the cell: no carry)
        LDA MAP_FONT
        AND #$0F
        CMP #16 - DLG_BORDER
        BNE @row
@foot:  LDA #16 - DLG_BORDER
        TSB MAP_FONT
        JSR @edge               ;   and the bottom rows
        LDA MAP_FONT
        AND #$F0
        STA MAP_FONT
        JSR DLG_NEXT_CELL
        DEX
        BNE @cell
        BRA DLG_MARK_ON
@edge:  JSR GUI_SEEK
        LDA #$FF
        STA VREG_FONT_DATA
        STA VREG_FONT_DATA
        RTS
.assert DLG_BORDER = 2, error, "DLG_MARKS draws a border 2 pixels thick"

; DLG_TAB - the focus, and its mark, to the other button, if there is one. Keeps A.
DLG_TAB:
        LDX DLG_BTNH
        BEQ @r
        LDX DLG_BTNH+1
        BEQ @r
        PHA
        LDA #0
        JSR DLG_MARK            ; off the old one
        LDA DLG_FOCUS
        EOR #1
        STA DLG_FOCUS
        JSR DLG_MARK_ON
        PLA
@r:     RTS

; DLG_MARK_ON - draw the focus mark on button DLG_FOCUS. DLG_MARK - its bytes to A: 0 clears it.
; Nothing else has a pixel there.
DLG_MARK_ON:
        LDA #DLG_FOCUS_DOTS
DLG_MARK:
        PHA
        JSR DLG_BTN_AT
        PLY
        LDA #DLG_FOCUS_ROW
        TSB MAP_FONT
        LDX #DLG_BUTTON_W - 2   ; the cells between the first and the last
@cell:  JSR DLG_NEXT_CELL
        JSR GUI_SEEK
        STY VREG_FONT_DATA
        DEX
        BNE @cell
        RTS
.assert DLG_FOCUS_ROW >= DLG_BORDER && DLG_FOCUS_ROW < 16 - DLG_BORDER, error, "the focus mark is on the border"

; DLG_BTN_AT - MAP_FONT = button DLG_FOCUS's first byte, its top-left cell's top row.
DLG_BTN_AT:
        LDX DLG_FOCUS
        LDY DLG_BTNX,X
        LDA DLG_BTNY,X
        TAX
        TYA
        JSR GUI_PEN_AT
        JMP GUI_MAP

; DLG_NEXT_CELL - MAP_FONT to the same byte of the next cell on. Keeps X and Y.
DLG_NEXT_CELL:
        LDA MAP_FONT
        CLC
        ADC #16
        STA MAP_FONT
        BCC @r
        INC MAP_FONT+1
@r:     RTS

.export DB_DEFAULT, DLG_E_DEFAULT, DLG_FOCUS
.export DCK_DEF_WORD, DCK_DEF_PICK, DLG_MARKS, DLG_TAB, DLG_MARK_ON, DLG_MARK, DLG_BTN_AT, DLG_NEXT_CELL
.export DB_GETSTRING, DLG_E_FIELDS, FLD_ON, FLD_FIRST, FLD_LAST
.export FLD_OPEN, FLD_START, FLD_RESTART, FLD_CLOSE, FLD_KEY, FLD_PTR, FLD_DRAW, GUI_CARET, DESK_PROCS

.export SEL_ROW_RC, SEL_NAME_HIT, SEL_CLEAR, SEL_SELECT, SEL_PAINT, SEL_SLOT
.export GUI_DESKTOP, GUI_OPEN, GUI_CLOSE      ; and GUI_DIALOG, below: the entry table's
.export GUI_SHOW_BAR, GUI_RUN, GUI_END_RUN    ; the entry table's too
.export GUI_IDLE, GUI_GLYPH, GUI_TEXT, GUI_MENUBAR, GUI_LOAD_FONT, MENU_TAB, FILE_MENU, EDIT_MENU, GUI_MAP, GUI_SEEK, GUI_SETPATTERN, GUI_PAINT_DESKTOP, GUI_BAND_IRQ
.export GUI_OPEN_MENU, GUI_CLOSE_MENU, GUI_INREGION, GUI_PEN_OK, GUI_QUIT, GUI_TEST_ITEM, GUI_NOP
.export GUI_DIALOG, GUI_DLG_IDLE, GUI_DLG_OPEN, GUI_DLG_CLOSE, GUI_DEMO_DIALOG, DEMO_DLG
.export GUI_RECT_PIXELS, GUI_RECT_COLOURS
.export DLG_E_TALL, DLG_E_NOBUTTON, DLG_E_COMMAND, DLG_E_NOEND, DLG_E_WIDE, DLG_E_OPEN
.export MENU_E_TITLES, MENU_E_BAR_WIDE, MENU_E_DROP_SIZE, MENU_E_ITEMS, MENU_E_ORIENT
.export GUI_BAR_CELLS           ; for the tests: the bar's colours
.export DLG_COPY_BAND           ; for the tests: the band copy, called alone (bd_6502kern-417)
.export GUI_PAINT_AROUND, GUI_PRESENT, GUI_POINTER, CLK_INIT   ; for the tests:
.export WIN_SLOT, WIN_LABEL, WIN_INFO   ;   the start-up profile's boundaries (bd_6502kern-e6r)
.export GUI_DIR_WINDOW, WIN_OPEN, WIN_DRAW, WIN_ERASE, WIN_LIST, WIN_SHOW_LIST
.export ICON_PRG, ICON_TXT, ICON_BAS, ICON_FILE, ICON_FOLDER, STR_DISK
.export GUI_LAUNCH, WIN_DECORATE, WIN_FILL_STEP
.export HDR_JMP, HDR_MAGIC, HDR_VERSION, HDR_FLAGS, HDR_ICON_W, HDR_ICON_H, HDR_ATTRS, HDR_GLYPHS
.export HDR_NAME, HDR_CODE, HDR_FORMAT, HDR_CELLS
.export GUI_PROC_INIT, GUI_PROCS_RUN, GUI_PROC_TICK, GUI_CLOCK, GUI_CLOCK_SHOWN
.export PROC_COUNT, PROC_IVAL, PROC_DUE, PROC_FROZEN, PROC_PEND, PROC_MAX, CLK_HOUR, CLK_MIN
.export GUI_WIN_CLICK, GUI_CHDIR, DBL_CLICK_JIFFIES, START_NAME, DC_SLOT, DC_TIME, CLOSE_BOX

; ----------------------------------------------------------------
; The glyph codes of one band, 0, 1, 2 ... 239: GUI_BLIT_RAMP's and GUI_RECT_COLOURS'
; source. GUI_RECT_COLOURS adds an offset of up to 239 to the low byte alone, so the
; table starts a page; its own segment (gui_memory.cfg) puts it there with no padding
; in CODE.
; ----------------------------------------------------------------
.segment "RAMP"
GLYPH_RAMP:
        .repeat BAND_GLYPHS, I
        .byte   I
        .endrepeat
.assert <GLYPH_RAMP = 0, error, "GLYPH_RAMP does not start a page"
.assert * - GLYPH_RAMP = BAND_GLYPHS, error, "GLYPH_RAMP is not one band's codes"
.export GLYPH_RAMP              ; for the tests: the table in the ROM
