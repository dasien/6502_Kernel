; ================================================================
; kernel_vars.inc - addresses shared by the kernel BIOS and the monitor
; ================================================================
; Split out of kernel.asm so the two halves cannot drift: every zero-page slot,
; page-2 variable, I/O register and hardware constant lives here exactly once.
; Included by kernel.asm; will also be included by the monitor once it becomes a
; bank module of its own, which is the point -- both sides must agree on where
; MON_CMDBUF, MON_CURRADDR and the rest live, because the DOS shell reaches into
; the same page-2 buffer via _DOS_ARGPTR.
;
; Addresses only. No code, so it can be included anywhere without emitting bytes.
; ================================================================
; ================================================================
; SYSTEM CONSTANTS SECTION
; ================================================================
STACK_TOP          = $FF           ; Top of stack page

; ================================================================
; ZERO PAGE VARIABLES
; ================================================================
; EhBASIC owns $00-$13 and $5B-$FF, so nothing here may go in either. The one
; usable gap is $14-$5A: the monitor and kernel take $14-$39, the DOS owns
; $3A-$3F (dos.asm: BLK_BUF_PTR, DOS_PTR, DOS_PTR2), and the kernel LBN_* module
; lookup owns $40-$44 (kernel.asm). Only $45-$5A is free. Keep new slots there.
MON_CURRADDR_LO    = $14           ; Current address low byte
MON_CURRADDR_HI    = $15           ; Current address high byte
MON_MSG_PTR_LO     = $16           ; Message pointer low byte
MON_MSG_PTR_HI     = $17           ; Message pointer high byte
JUMP_VECTOR        = $18           ; Indirect jump vector (2 bytes: $18-$19)
; $1A-$1D: video cell-index scratch. The screen is not in the 64K map (it lives
; behind the VIC register port), so there is no 16-bit screen pointer. These hold
; the computed cell index (CURSOR_Y*80 + CURSOR_X) and a temporary for it.
VID_CELL_LO        = $1A           ; computed cell index low
VID_CELL_HI        = $1B           ; computed cell index high
VID_TMP_LO         = $1C           ; cell-computation temporary low
VID_TMP_HI         = $1D           ; cell-computation temporary high
; $1E-$20: kernel pager flags (see PAGE_ADVANCE / GET_KEYSTROKE).
PAGE_ENABLE        = $1E           ; pager master switch (1=on; a future setting toggles it)
PAGE_SUSPEND       = $1F           ; ESC at --MORE-- suspends paging for the rest of this output
PAGE_IN_BREAK      = $20           ; guard: inside the page-break prompt (don't re-count)
CMD_LINE_COUNT     = $21           ; Lines printed since the last pause/command
PAGE_ABORT_FLAG    = $22           ; Set to 1 if user pressed ESC
RNG_STATE_LO       = $23           ; RNG 16-bit LFSR state, low byte (was RNG_SEED)
RNG_MAX            = $24           ; Maximum value for random number
; $25-$34 was the runtime hex lookup table; now reclaimed (NIBBLE_TO_ASCII
; computes hex digits). $25-$28 reused as M: move scratch; $29-$32 since taken by
; sound/RNG/jiffy state; $33-$34 since taken by RASTER_VEC.
MOVE_DEST_LO       = $25           ; M: captured original destination low (copy mutates MON_DEST_ADDR)
MOVE_DEST_HI       = $26           ; M: captured original destination high
MOVE_DEND_LO       = $27           ; M: destination end = dest + (end - start), low
MOVE_DEND_HI       = $28           ; M: destination end high
SOUND_ENABLE       = $29           ; 1 = system sound on (BEL beep + sound ABI); 0 = muted
BEEP_TIMER         = $2A           ; jiffies until the BEL beep auto-gates-off (0 = idle)
RNG_STATE_HI       = $2B           ; RNG 16-bit LFSR state, high byte
RNG_TMP            = $2F           ; RNG scratch: multiplier during range reduction
RNG_TMP2           = $30           ; RNG scratch: product low during range reduction
JIFFY_LO           = $31           ; 60 Hz monotonic tick counter, low byte (K_GET_JIFFIES)
JIFFY_HI           = $32           ; 60 Hz monotonic tick counter, high byte
RASTER_VEC         = $33           ; raster IRQ handler (2 bytes, $33-$34); see K_RASTER_IRQ
DEC_TEMP_LO        = $35           ; Decimal conversion temporary low byte
DEC_TEMP_HI        = $36           ; Decimal conversion temporary high byte
DEC_DIGIT_IDX      = $37           ; Decimal digit index/counter
DEC_RESULT_LO      = $38           ; Decimal conversion result low byte
DEC_RESULT_HI      = $39           ; Decimal conversion result high byte
; PRINT_DEC (32-bit decimal) reuses the same $35-$39 workspace (it never runs
; concurrently with the H:/D: parse/print): $35-$38 = value, $39 = digit count.
DEC32_VAL          = $35           ; 4-byte little-endian value ($35-$38)
DEC32_CNT          = $39           ; digit count

; ================================================================
; MONITOR VARIABLES
; ================================================================

; Monitor Command Buffer and State Variables
MON_CMDBUF         = $0200         ; Command input buffer (80 bytes: $0200-$024F)
MON_CMDBUF_LEN     = 80            ; Maximum command buffer length

; Monitor variables relocated to $0269+ to avoid BASIC memory conflicts
; BASIC uses $0200-$0268, Monitor command buffer $0200-$024F overlaps but is inactive during BASIC mode
MON_CMDLEN         = $026A         ; Current length of command in buffer
MON_MODE           = $026B         ; Current monitor mode (0=Command, 1=Write)
MON_STARTADDR_LO   = $026C         ; Start address for range operations (low)
MON_STARTADDR_HI   = $026D         ; Start address for range operations (high)
MON_ENDADDR_LO     = $026E         ; End address for range operations (low)
MON_ENDADDR_HI     = $026F         ; End address for range operations (high)
MON_PARSE_PTR      = $0270         ; Parser position pointer
MON_HEX_TEMP       = $0272         ; Temporary storage for hex conversion
MON_BYTE_COUNT     = $0273         ; Count of bytes for write operations
MON_ERROR_FLAG     = $0275         ; Error flag for invalid operations
CURSOR_X           = $0276         ; Current cursor X position (0-79)
CURSOR_Y           = $0277         ; Current cursor Y position (0-24)
MON_FILL_VALUE     = $0279         ; Fill command byte value
MON_DEST_ADDR_LO   = $027A         ; Move/Copy destination address low byte
MON_DEST_ADDR_HI   = $027B         ; Move/Copy destination address high byte
MON_COPY_MODE      = $027C         ; Move/Copy mode (0=copy, 1=move)
MON_DUMP_SNAP      = $02DF         ; non-zero: DUMP_MEMORY_RANGE reads MON_SNAP_BUF
; The boot chime's player state ($02E0-$02E2), stepped by the jiffy IRQ. Page 2,
; not zero page, because a program launched while it plays would own zero page
; and a stale pointer there would send the IRQ's writes anywhere. An index into
; CHIME_TABLE needs no pointer at all. The DOS clears CHIME_ON before it runs a
; program, so the chime never writes the SID under one.
CHIME_ON           = $02E0         ; non-zero: the chime is playing
CHIME_IDX          = $02E1         ; offset of the next (wait, register, value) triple
CHIME_WAIT         = $02E2         ; jiffies until it is due
BOOT_NUM           = $02E3         ; 4 bytes ($02E3-$02E6): the boot report's counter,
                                   ; kept 32-bit so PRINT_DEC can print it in place
BOOT_TIMED         = $02E7         ; non-zero: the timer runs, so the report is paced
BOOT_UNTIL         = $02E8         ; the jiffy a boot pause ends on
; The pointer and cell-rectangle state behind K_PTR_POLL .. K_CELL_BLIT, and the
; GUI's relaunch flag. Page 2, not zero page: K_PTR_POLL runs from a raster handler,
; and a handler that wrote zero page would change it under whatever program it
; interrupted. RESET clears $0200-$02F4, so all of it starts at 0.
PTR_X              = $02E9         ; pointer X, 2 bytes ($02E9-$02EA), 0-639
PTR_Y              = $02EB         ; pointer Y, 2 bytes ($02EB-$02EC), 0-399
PTR_BTN            = $02ED         ; held buttons: bit 0 button 1, bit 1 button 2, bit 2 middle
PTR_RAMP           = $02EE         ; keyboard pointer: calls a direction has been held (0-28)
PTR_FLAGS          = $02EF         ; bit 0 PTR_SHOWN: K_PTR_SHOW turned the pointer on
CELL_X             = $02F0         ; K_CELL_FILL / K_CELL_BLIT rectangle: left column
CELL_Y             = $02F1         ;   top row
CELL_W             = $02F2         ;   width in cells
CELL_H             = $02F3         ;   height in rows
GUI_RETURN         = $02F4         ; non-zero: DOS_WARM relaunches the desktop (cleared by STOP and RESET)
; The drawer DESK started in, as DOS_CWD_NAME read then (9 bytes, $02F5-$02FD; DESK's,
; gui.asm). Above GUI_RETURN, so RESET and STOP leave it, and outside $0400-$07FF, so a
; program DESK launches cannot overwrite it. DESK saves it on a cold start unless
; GUI_RETURN is 2 ("returning" from a program); File > Quit restores it.
START_NAME         = $02F5
PTR_SHOWN          = $01           ; PTR_FLAGS: the pointer is shown (gates the NMI screen clear)
PTR_RAMP_MAX       = 28            ; step = PTR_RAMP/4 + 1, so the ramp tops out at 8 pixels
MON_SNAP_BUF       = $0400         ; 256-byte page snapshot for T:/Z: (free RAM)
; $0500-$07FF is the assembler's workspace (identifier buffers + symbol table; see
; assembler.inc). It lives here rather than in user RAM because this page sits
; below Ram_base and is otherwise unused, so it costs user programs nothing. It
; cannot live in the module bank:
; that window is ROM while a module is mapped, and a symbol table must be written.
MON_SEARCH_PATTERN = $027D         ; Search pattern buffer (16 bytes: $027D-$028C)
MON_PATTERN_LEN    = $028D         ; Search pattern length (1-16 bytes)
MON_LAST_CMD_BUF   = $028E         ; Last command buffer (80 bytes: $028E-$02DD)
MON_LAST_CMD_LEN   = $02DE         ; Last command length (1 byte)

; Monitor Mode Constants
MON_MODE_CMD       = 0             ; Command mode
MON_MODE_WRITE     = 1             ; Write mode

; Monitor Display Constants
MON_BYTES_PER_LINE = 16            ; Bytes per dump line (16 fits the 80-col screen)

; Screen and I/O Constants for Monitor. The screen lives behind the VIC register
; port (not in the 64K map); the kernel tracks the logical cursor in CURSOR_X/Y
; and writes through VREG_* (see SCREEN OUTPUT routines below).
SCREEN_WIDTH       = 80            ; Characters per line
SCREEN_HEIGHT      = 25            ; Lines on screen
LINES_PER_PAGE     = 24            ; Full screen height

; ASCII Character Constants
ASCII_CR           = $0D           ; Carriage return
ASCII_LF           = $0A           ; Line feed
ASCII_SPACE        = $20           ; Space
ASCII_COLON        = $3A           ; Colon ':'
ASCII_COMMA        = $2C           ; Comma ',' (field separator)
ASCII_DASH         = $2D           ; Dash '-'
ASCII_BACKSPACE    = $08           ; Backspace character
ASCII_BEL          = $07           ; Bell (rings a short beep via the SID)
ASCII_DELETE       = $7F           ; Delete character
ASCII_ESC          = $1B           ; Escape character
ASCII_DOT          = $2E           ; Dot '.' character
; ----------------------------------------------------------------
; MFC-DOS ABI - fixed entry points in the always-mapped DOS ROM ($8800-$AFFF).
; The kernel reaches the resident DOS shell here (the DOS ROM is always mapped).
; See src/kernel/dos/dos.asm. The DOS owns the filesystem and file commands; the
; monitor is a pure debugger launched by the DOS 'MON' command.
; ----------------------------------------------------------------
DOS_COLD           = $AF00         ; DOS shell cold entry (boot target)
DOS_WARM           = $AF1E         ; DOS shell re-entry (monitor Q returns here)

; Hardware I/O addresses for keyboard input
PIA_DATA           = $FE00         ; PIA data register for keyboard
PIA_CONTROL        = $FE02         ; PIA control register for keyboard
PIA_DATA_AVAIL     = $01           ; Bit mask for data available flag

; File I/O interface addresses
FIO_COMMAND        = $FE10         ; File operation command
FIO_STATUS         = $FE11         ; File operation status
; $FE12-$FE13 and $FE20-$FE21 are unused: a block load/save mode's addresses, removed.
FIO_NAME           = $FE14         ; Filename buffer start ($FE14-$FE1F)


; Module-slot bank select. Writing n maps bank n into the $B000-$EFFF module
; window: 0 = RAM (boot/default), 1..255 = read-only ROM modules. Reading returns
; the current bank. Lives in the always-mapped I/O page (see docs/architecture.md, Part 2).
MODULE_BANK        = $FE23         ; bank-select register for the $B000-$EFFF window
MODULE_BANK_RAM    = $00           ; bank value that maps the window to RAM
ROMID_BANK         = $EFF0         ; a module's identity block: its last 16 bytes
ROMID_DOS          = $AFF0         ; the DOS ROM's (layout in romid.inc)
ROMID_NAME         = 4             ; offset of the 8-character name
ROMID_SIZE         = 12            ; offset of the 32-bit size
MODULE_WINDOW_START = $B000        ; base of the bankable module window
MODULE_WINDOW_END  = $EFFF         ; last byte of the bankable module window (16 KB)

; Monitor module (bank 4). The monitor lives in the bankable window rather than in
; kernel ROM: as a disk program it would load at $0800 and so overwrite the very
; code it exists to debug, while a bank costs no user RAM and is present even with
; no disk. The accepted blind spot is that it cannot inspect its own window
; ($B000-$EFFF) or a sibling bank -- everything else in the map is visible.
MON_BANK           = $04           ; MODULE_BANK value that maps the monitor
MON_ENTRY_COLD     = $B000         ; cold entry: banner + fresh prompt (DOS 'MON')
MON_ENTRY_BREAK    = $B003         ; break-in entry: fresh prompt, no banner (NMI STOP)

; VDC-style video register port ($FE2D-$FE37). The 80x25 character and color
; planes live inside the VIC, NOT in the 64K map. Set a cell index via
; VREG_ADDR_LO/HI, then read/write the auto-incrementing VREG_CHAR/VREG_COLOR
; data ports. VREG_ATTR is the current-attribute latch applied to VREG_CHAR
; writes; VREG_CMD drives chip-side block ops; VREG_CURSOR_LO/HI position the
; displayed cursor (high-byte bit7 = hidden). See docs/architecture.md, Part 2.
VREG_ADDR_LO       = $FE2D         ; cell index low (0..1999)
VREG_ADDR_HI       = $FE2E         ; cell index high
VREG_CHAR          = $FE2F         ; char data port (auto-increments index)
VREG_COLOR         = $FE30         ; color data port (auto-increments index)
VREG_ATTR          = $FE31         ; current attribute latch
VREG_CMD           = $FE32         ; command engine
VREG_STATUS        = $FE33         ; 0 = ready
VREG_CURSOR_LO     = $FE34         ; cursor cell low
VREG_CURSOR_HI     = $FE35         ; cursor cell high (bit7 = hidden)
VREG_CMD_PARAM     = $FE36         ; command parameter / fill char

; VIC soft palette: sixteen colour slots of three bytes, reached through an
; index/data pair. Attributes name slots, so loading these changes what every
; colour on the machine means. The DOS writes them for THEME; a program that
; wants its own colours writes them too, and the shell restores the theme when
; it takes the screen back.
VREG_PAL_IDX       = $FECB         ; palette byte index (0..47)
VREG_PAL_DATA      = $FECC         ; palette data port (auto-increments)

; Frame counter ($FECD). READ: increments once per displayed frame, wrapping; a
; counter rather than a flag, and NOT cleared by reading, so any number of readers
; see the same value and a delta greater than one says frames were missed. WRITE
; any value: present -- the frame is finished, show it now instead of at the next
; boundary. The kernel itself never presents, so everything it draws is shown at
; each boundary as before.
VREG_FRAME         = $FECD
VREG_RASTER_CTL    = $FED3         ; raster IRQ: R bit7 pending/bit0 enabled; W bit0 enable, bit7 ack
CPU_SPEED          = $FED4         ; clock: R/W bit 0, 0 = 4 MHz, 1 = 1 MHz (TimingCircuit)
; Mouse (Mouse): the host pointer, absolute, in nominal pixels. Reading MOUSE_X_LO
; latches X-high and Y so the three read as a coherent pair. With no host pointer
; every register, MOUSE_CTL included, reads 0.
MOUSE_X_LO         = $FED5         ; X bits 7-0 (0-639); read latches X_HI, Y
MOUSE_X_HI         = $FED6         ; X bits 9-8, from the latch
MOUSE_Y_LO         = $FED7         ; Y bits 7-0 (0-399), from the latch
MOUSE_Y_HI         = $FED8         ; Y bit 8, from the latch
MOUSE_BTN          = $FED9         ; bit 0 left, 1 right, 2 middle, held now
MOUSE_WHEEL        = $FEDA         ; wrapping wheel-step counter; reading does not clear
MOUSE_CTL          = $FEDB         ; bit 0 capture (guest owns the mouse); reads 0 with no host pointer
MOUSE_CAPTURE      = $01           ; MOUSE_CTL bit 0
; VIC soft-font port: a 16-bit byte index into the sixteen 4 KB font sets, and an
; auto-incrementing data port. K_FONT_PUT streams glyphs through it.
VREG_FONT_LO       = $FE62         ; font byte index low
VREG_FONT_HI       = $FE63         ; font byte index high
VREG_FONT_DATA     = $FE64         ; font data port; auto-increments
; Sprite 16, the pointer (the topmost of the 17 sprites at $FE65 + 6n).
SPR16_X_LO         = $FEC5         ; X bits 7-0
SPR16_X_HI         = $FEC6         ; bits 1-0 X bits 9-8; bits 7-2 size/magnify
SPR16_Y_LO         = $FEC7         ; Y bits 7-0
SPR16_Y_HI         = $FEC8         ; bits 1-0 Y bits 9-8; bit 6 bitmap; bit 7 enable
SPR_ENABLE         = $80           ; Y high byte bit 7
RASTER_IRQ_ACK     = $81           ; acknowledge and stay enabled
TIMER_PENDING      = $80           ; reading TIMER_IRQ_ACK: bit 7 = the timer is pulling IRQ

; RTC (real-time clock) registers in the I/O page. Writing RTC_LATCH snapshots the
; live clock into the read registers. Used here only to seed the RNG at boot so
; random sequences differ from run to run.
RTC_LATCH          = $FE55
RTC_SEC            = $FE56         ; BCD seconds
RTC_MIN            = $FE57         ; BCD minutes
RTC_HOUR           = $FE58         ; BCD hours
RTC_FATTIME_LO     = $FE5D         ; host-packed FAT time (sub-second-ish entropy)
RTC_FATTIME_HI     = $FE5E

; Soft power switch ($FE61). Two writes in order cut the power: POWER_ARM then
; POWER_FIRE, and any other value cancels a half-entered sequence. A single magic
; byte would let one wild pointer take the machine down, which is why real
; soft-power and watchdog registers wanted an unlock sequence too.
;
; Distinct from the CPU's STP, deliberately. STP stops the processor and its clock
; -- it exists for battery work, where the part sleeps until a RESET wakes it -- so
; it means "the processor is off" while the system around it still has power.
; Switching the machine off is a system-level act and gets a system-level register.
POWER_REG          = $FE61
POWER_ARM          = $5A
POWER_FIRE         = $A5

VCMD_CLEAR         = $01           ; fill whole screen (char=param, color=latch)
VCMD_SCROLL_UP     = $02           ; scroll up one row, blank bottom
VCMD_SCROLL_DOWN   = $03           ; scroll down one row, blank top
VCMD_FILL_ROW      = $04           ; fill the row of the current cell

; File status codes
FILE_IN_PROGRESS   = $01           ; Operation in progress
FILE_SUCCESS       = $02           ; Operation completed successfully

; Live control-key state ($FE0F, read-only): which of the game keys are held
; RIGHT NOW, as a bitmask -- b0 up, b1 down, b2 left, b3 right, b4 fire (space),
; b5 button2 (left shift), b6-7 reserved. Distinct from the keystroke buffer at
; KEYBOARD_DATA, which records what was typed and carries no key-up. Nothing in
; the kernel uses this; it is declared here so the address is allocated in one
; place. Action games poll it directly (see programs/kpanic/glue.s).
KEY_STATE          = $FE0F

; Interrupt-related addresses and bits
TIMER_IRQ_ACK      = $FE0E         ; write to acknowledge the periodic timer IRQ
BASIC_NMI_FLAGS    = $DC           ; EhBASIC NmiBase (zero page): b7=enabled, b5=happened
BASIC_IRQ_FLAGS    = $DF           ; EhBASIC IrqBase (zero page): b7=enabled, b5=happened
INT_ENABLED        = $80           ; "interrupt enabled" bit in the above
INT_HAPPENED       = $20           ; "interrupt happened" bit (set by the ISR for BASIC)

; SID sound chip ($FE38-$FE54; real 6581/8580 register layout). Voice 1 is used
; for the system beep and the K_SOUND_TONE/K_SOUND_OFF ABI.
SID_V1_FREQLO      = $FE38         ; voice 1 frequency low
SID_V1_FREQHI      = $FE39         ; voice 1 frequency high
SID_V1_CTRL        = $FE3C         ; voice 1 control: b0 gate, b4 triangle
SID_V1_AD          = $FE3D         ; voice 1 attack (hi) / decay (lo)
SID_V1_SR          = $FE3E         ; voice 1 sustain (hi) / release (lo)
SID_MODEVOL        = $FE50         ; filter mode (hi nibble) + master volume (lo)
SID_CTRL_TONE      = $11           ; triangle ($10) + gate ($01): a clean beep tone
BEEP_FREQ_LO       = $AC           ; $39AC ~= 880 Hz at the nominal 1 MHz SID clock
BEEP_FREQ_HI       = $39
BEEP_LEN_JIFFIES   = $08           ; beep duration in ~60 Hz timer ticks (~130 ms)

