# An optional graphical OS for MFC: design

Research spike, written from [briefs/gui-os-research.md](briefs/gui-os-research.md). Part 1
decides how the GUI is launched and left, which display model it draws on, and how it gets a
pointer (questions 1 and 2). Part 2 follows it and covers questions 3 to 7: what to take from
GEOS, the kernel ABI, filesystem integration, the application model and phasing. Nothing here
is implemented, and no prototype was built.

The reference is [mist64/geos](https://github.com/mist64/geos), the reconstructed source of
GEOS 2.0. Nothing from it is adapted yet, so there is no credit or `vendor/geos/` change in
this spike; part 2 records the plan for later.

Conventions. Any figure that is not measured is marked **estimate** and shows its
arithmetic. Any address, register or entry point that does not exist today is marked
**proposed**. Everything unmarked is in [architecture.md](architecture.md),
[board.md](board.md) or [video_design.md](video_design.md).

Mockups. [images/gui/](images/gui/README.md) holds static pictures of the GUI drawn under this
design's display rules: the desktop, a menu, a dialog and the question 6 hello window. It also
shows the failure modes the PR #8 review found. They are illustrations; no GUI code exists.

## Summary of decisions

| Question | Decision | Rejected |
|---|---|---|
| Launch | A DOS command `DESK`, a 21-byte stub program on disk that restores the pager, maps bank 2 and jumps to the GUI. The GUI quits through `K_RETURN_MODULE`, which lands at the `]` prompt. `DESK` as the last line of `SYSTEM/STARTUP.CFG` starts it at boot, ending the config there | A `MODULE_DIR` record (a kernel ROM change for no gain); a GUI that lives entirely in user RAM |
| Placement | Code in module bank 2. State in the `$0400-$07FF` scratch page. Overflow and resources on disk | All-RAM `.PRG`; state in bank 0 (not visible while bank 2 is mapped) |
| Display | Glyph-tiled framebuffer: 640x400, 1 bit a pixel, two colours per 8x16 cell, built from nine font sets switched by raster band. Every colour boundary lies on the 8x16 cell grid | Character-cell GUI; new VIC bitmap mode (kept as a drop-in upgrade) |
| Pointer | A chipset mouse device (7 registers, **proposed** `$FED5-$FEDB`), drawn as sprite 16 | Keyboard-only pointer on `$FE0F` (kept as a fallback source) |
| GEOS (part 2) | Adopt its table-driven menus and dialogs, graphics string, process table and flag-and-vector events; five parts adapted, the rest rewritten; drop its bitmap addressing, desk accessories and clock. Menu and dialog tables describe **content only**: the toolkit computes every rectangle (revised 2026-12-13, "Menus and dialog boxes as data tables") | Copying GEOS's C64 layout; its deskTop (no source in mist64/geos); GEOS's pixel geometry in the tables |
| Kernel ABI (part 2) | Six new entries, an NMI change and a RESET line, 544 B of 1,209 B free | An event queue in the kernel; pixel primitives in the kernel |
| Filesystem (part 2) | Two-pass directory read; the desktop loads programs itself; a plain `.PRG` may overwrite `$0400-$07FF`, so the desktop rebuilds on return | Keeping desktop state alive across a launch |
| Applications (part 2) | A `.PRG` with a 96-byte GUI header, linked against `libmfcgui` | A header alone; a library alone; a ROM module |

## "Optional": launch and exit

### What "optional" means here

The machine boots exactly as it does today: RESET, the boot report, the DOS, the
`SYSTEM/STARTUP.CFG` runner, the sign-on, the `]` prompt. No kernel or DOS routine changes to
make the GUI exist. The GUI is a program the shell launches, as `WIN` was under MS-DOS.

### The command

The command is **`DESK`** (the desktop). It is short like `MON` and `EDIT`, it names the thing
rather than a vendor's product, and it leaves room for later `DESK` arguments. Typing it at
the `]` prompt starts the GUI. Quitting from the desktop's menu returns to the `]` prompt.

### How it is built: a stub and a module

`DESK` is a disk file, `DESK.PRG`, of 21 bytes, loaded by the DOS like any program (2-byte
load-address header, entry at the start; see `dos_internals.md`, "Program file format").

What the loader does decides the rest. `_DOS_RUN_FILE` (`dos.asm`) loads the body, resets the
stack (`LDX #$FF / TXS`), pushes `DOS_WARM-1` and jumps to the load address. Its header says it
"does NOT return on success": a program's `RTS` lands on `DOS_WARM`, at the `]` prompt, never
back in whatever called the loader. The stub is written for that:

```
        LDA #1
        STA PAGE_ENABLE     ; $1E: pager on, as RESET leaves it (a boot launch left it off)
        LDA #2
        STA MODULE_BANK     ; map bank 2 into $B000-$EFFF
        LDA $B000
        BNE @go             ; an unpopulated bank reads $00, as BANK_LAUNCH checks
        STZ MODULE_BANK     ; no GUI ROM: bank 0 again, and
        RTS                 ;   RTS lands on DOS_WARM, the ] prompt
@go:    JMP $B000           ; the GUI's entry; it never comes back here
```

That is 2 + 2 + 2 + 3 + 3 + 2 + 3 + 1 + 3 = 21 bytes. The stub is entered once and is never
returned to, so where it loads does not matter; it loads at `$0800` like every program, and a
program the desktop later loads over it breaks nothing. `PAGE_ENABLE` and `MODULE_BANK` have no
`mfc.inc` equates; the stub source names them itself (`kernel_vars.inc`).

The GUI proper is a 16 KB ROM module installed as bank 2. It is built and installed the way
the monitor is (`monitor.rom` into bank 4): a new `gui.rom`, and one more `installBank` line
in the host (**proposed**; the host change is `src/computer/Computer6502.cpp`, done in the
implementation work). Bank 2 is free in `architecture.md`, and it is the one that was the
assembler before the assembler folded into the monitor.

The GUI leaves through **`K_RETURN_MODULE` (`$FF12`)**, the exit BASIC and FORTH use. It is in
the kernel ROM, so the GUI can `JMP` to it from bank 2: `RETURN_FROM_MODULE` (`kernel.asm`)
unmaps the bank (`STZ MODULE_BANK`, safe because it is running from `$F000-$FFFF`), resets the
stack, calls `CLEAR_SCREEN` and jumps to `DOS_WARM`. A disk program and a module therefore exit
the same way, with a clean stack, through `DOS_WARM`.

Why a stub on disk rather than a record in `MODULE_DIR` like BASIC, FORTH and the monitor. The
exit is the same either way, so the reasons are cost and ownership:

- A `MODULE_DIR` record is 5 bytes of kernel ROM plus the name string (`"DESK", 0`, 5 more),
  and a kernel version bump, for a launch the stub already gives. The stub costs no kernel ROM.
- The DOS resolves a name as built-in command, then `MODULE_DIR` module, then disk file, so the
  stub is found without any table change.
- The stub is the only part that must be on disk, and it is replaceable like any program. The
  code that is large is in ROM.

`DESK` therefore appears in `CATALOG` and can be copied or replaced like any program. `&DESK`
is not needed. `BANKS` lists only `MODULE_DIR`, so it will not show bank 2. The boot report
reads identity blocks from banks 1 to 255, so a `ROM_ID` block in `gui.rom` adds one line,
"GUI ROM installed as module bank 2", to the report. That is the same line every other bank
prints, and no boot step changes.

### Quitting and "DOS state intact"

Quitting runs, in order:

1. `K_RASTER_IRQ` (`$FF45`) with 0, so no raster handler is left calling into a bank that is
   about to go, and no band switch can land in the middle of the steps that follow.
2. `kCmdFontReset` (`$0A`) through `VREG_CMD`. It reloads CP437 into every font set, because
   the display model below overwrites nine of them and a later program that selects a soft
   font set must not find pixels in it. It takes no parameter.
3. `STZ GUI_RETURN` (`$02F4`, question 5; 3 bytes of module). `K_RETURN_MODULE`
   ends in `DOS_WARM`, which is exactly where the return hook tests that flag. A flag left
   set by an earlier launch would make Quit relaunch `DESK`, and the user could not reach `]`
   without STOP. Clearing it here makes Quit always land at `]`.
4. `JMP K_RETURN_MODULE`. Its clear is `CLEAR_SCREEN`, the routine behind `K_CLEAR_SCREEN`
   (`$FF0C`, `kernel.asm`): it loads the default attribute (`$02`) into `VREG_ATTR` and a space
   into `VREG_CMD_PARAM`, issues the clear, and homes `CURSOR_X` and `CURSOR_Y`. The clear also
   selects the ROM font and set 0, turns every sprite off, resets the scroll region, row sizes
   and fine scroll, and turns the raster interrupt off (`VIC::cmdClear`). A raw `kCmdClear`
   written by the GUI would not do: it fills with whatever `VREG_CMD_PARAM` and the attribute
   latch hold, which are the band handler's last font-set number and whatever colour the GUI
   last drew in, and it leaves the kernel cursor where it was
([what that looks like](images/gui/8-quit-raw-clear.png)).

`DOS_WARM` then prints one newline and the prompt on the cleared screen, and puts the theme and
the default attribute back, as it does after any program.

DOS state is intact because the GUI never writes where the DOS keeps it. The DOS's variables
are in page 3 and up (`$0300` onward) and in the DOS ROM's own workspace; the current drawer
(`OPEN`) is one of them. The GUI's state is in `$0400-$07FF` (below), its code is in
bank 2, and it prints nothing through `K_PRINT_CHAR`, so the pager and cursor are untouched.
The stack does not need to balance: `_DOS_RUN_FILE` reset it on the way in and
`K_RETURN_MODULE` resets it on the way out.

### Starting it at boot

Add one line to `SYSTEM/STARTUP.CFG`, as the last line:

```
# SYSTEM/STARTUP.CFG
OPEN GAMES
DESK
```

`_DOS_STARTUP` runs each line through the shell's own interpreter (`_DOS_DISPATCH`), so `DESK`
launches the stub like a typed command. That launch does not come back to the runner, because
no launch does: `_DOS_RUN_FILE` and `K_LAUNCH_BY_NAME` both leave the call chain behind, a
`MODULE_DIR` module and a disk program alike. What follows, from `dos.asm` as it stands:

- **Lines after `DESK` never run**, not even after the user quits. `DESK` must be the last line.
- **The runner's restore is skipped.** `_DOS_STARTUP` saves `PAGE_ENABLE` in `DOS_CFG_PAGE`,
  turns paging off for the file, and restores it only at its `@done`, which a launch never
  reaches. The stub sets `PAGE_ENABLE` to 1 itself. That is the value RESET gives it, and no
  verb changes it today; if a pager setting is ever added, the stub must read that setting
  instead.
- **The sign-on is skipped.** `_DOS_COLD` calls `_DOS_SPLASH` after `_DOS_STARTUP` returns,
  which it now does not. Quitting the GUI after a boot launch lands at the `]` prompt on a
  cleared screen, in the drawer the config opened, with no sign-on box. The box is not in the
  ABI, so the GUI cannot print it; that is accepted.

After a typed `DESK` nothing is skipped: quitting lands at `]` as quitting any program does.
No DOS routine changes for either path.

The existing escape hatch covers a broken desktop: ESC pressed during boot skips the file, and
the STOP key (NMI) breaks into the monitor. DOS itself never starts the GUI; with no `DESK`
line, nothing changes.

### Placement: bank 2 confirmed, with a caveat about state

Bank 2 fits and is the right home, with two facts to design around.

**Banks 1 to 255 are ROM, and bank 0 is the only RAM.** `Memory` ignores writes to a mapped
non-zero bank. So the GUI cannot keep variables in the window, and it cannot use bank 0 as
scratch, because bank 0 is not visible while bank 2 is mapped. The module is code and
constants only. Writable state goes in user RAM, which is always visible.

The state goes in **`$0400-$07FF`**. `architecture.md` calls it scratch for any program
that uses neither the monitor's `T:`/`Z:` snapshot nor the assembler. The GUI uses neither.
That is 1 KB, all of it the GUI's: the stub is never returned to, so it needs no room
there. It holds the pointer, the event queue, menu and window records and the dirty-rectangle list. A zero-page budget of about 32 bytes was assumed to fit the gap at
`$3A-$5A` that `architecture.md` lists. **Part 2 corrects this**: the DOS uses `$3A-$3F`, so
the free gap is `$45-$5A`, 22 bytes (see "Part 2 conventions and sources").

The menu bar's state sits in this page at the end of the menu block, before the dialog block at
`$0490`. An `.assert` in `src/kernel/gui/gui.asm` fails the build if the two overlap. `GUI_MENUBAR`
records the bar's bytes and the clicks read them. The event loop's quit flag is in the gap after them. The timer
table and the clock (slice 7; question 3, "Processes and timers") are in the gaps around the drawer state and the
menu state, held there by `.assert`s of their own:

| Address | Name | Size | Contents |
|---|---|---|---|
| `$0411-$0414` | `PROC_COUNT` | 4 | the frames each process has left |
| `$0415-$0418` | `PROC_IVAL` | 4 | the interval each count restarts from |
| `$0419` | `PROC_DUE` | 1 | a bit a process: due. The interrupt sets it (`TSB`), the main loop clears it (`TRB`) |
| `$041D` | `PROC_FROZEN` | 1 | a bit a process: neither counted down nor run |
| `$041E-$041F` | `PROC_TBL` | 2 | the process table `GUI_PROC_INIT` was given |
| `$046C-$046D` | `CLK_HOUR`, `CLK_MIN` | 2 | the time the clock shows, BCD; `$FF` before the first |
| `$046E` | `PROC_PEND` | 1 | a bit a process: to be started by the next pass |
| `$0472-$0481` | `BAR_X` | 16 | the cell each title's slot starts at, then the end of the last slot: at most 15 titles |
| `$0482-$0483` | `BAR_TBL` | 2 | the bar's horizontal menu table (DESK's is `MENU_TAB`) |
| `$0488` | `RUN_QUIT` | 1 | non-zero makes `GUI_RUN` return: `GUI_END_RUN` sets it, `GUI_RUN` clears it on entry |
| `$0489` | `SEL_SLOT` | 1 | the selected icon's slot, `$FF` none (question 5, "The selection") |
| `$048A` | `FLD_ON` | 1 | non-zero: the open dialog has a text field. Every dialog's open writes it |
| `$048B` | `DLG_FOCUS` | 1 | the open dialog's button with the focus: 0 OK, 1 Cancel. Every dialog's open sets it to the default |
| `$0500-$0501` | `FLD_BUF` | 2 | the text field's buffer (question 3, "Dialogs"). These and the rest of the block are written only by a dialog with a field |
| `$0502` | `FLD_LEN` | 1 | the characters in it, 0 to 12 |
| `$0503-$0504` | `FLD_CX`, `FLD_CY` | 2 | the field's first cell: column and row |
| `$0505-$0506` | `FLD_PEN` | 2 | the caret's pixel column |
| `$0507` | `FLD_ESC` | 1 | how far into an `ESC [` key sequence the keys are |
| `$0508` | `FLD_I` | 1 | the drawing loop's character |

The bar's rectangle is not recorded: it is always cell row 0, all 80 cells. `$0484-$0486` hold the decorate pass's
counters and `$0487` (`DEC_REC`) the next record it looks at (question 5). Free in the whole page: `$048C-$048F` and `$0509-$05FF`, 251 bytes
(`$05FF` stays free: the tests use it as a launched program's mark).

Two consequences. A **STOP** key press maps the monitor over the window, and `Q` returns to
the DOS prompt, not the desktop: the GUI is dropped, and that is acceptable for a debugger
break. The monitor's break entry does not clear the screen, so without a change it would print
into the GUI's cell plane, drawn from a pixel font set, with sprite 16 and the raster bands
still live ([what that looks like](images/gui/7-stop-monitor.png)). The NMI handler therefore gains (**proposed**, a few bytes in the kernel; question
4) a call that disables the raster interrupt, because that handler is in the window the NMI
path unmaps, and a `JSR CLEAR_SCREEN`, which puts back the ROM font, set 0, the default
colours and a homed cursor and turns the sprites off. And a plain `.PRG` that the desktop launches loads at `$0800`
and may use `$0400-$07FF` as scratch, so the desktop rebuilds its state from the DOS and the
disk when such a program returns. Only GUI-aware applications (question 6) promise to leave
that page alone.

**16 KB is the budget.** Event loop, menus, dialogs, graphics primitives and one text
renderer are the core of such a toolkit. I expect them in 10 to 14 KB of 65C02 code
(**estimate**, from the size class of comparable 8-bit toolkits; not measured, and part 2
gives per-part sizes). The remainder, 2 to 6 KB, is little for icons and fonts, so those
live on disk and load into user RAM or video RAM at start. If the code alone exceeds 16 KB,
a second ROM bank (any bank above 4 is unused; **proposed** bank 5) holds the desktop and
file manager, reached through a trampoline in the `$0400-$07FF` page. That is a
page-sized change, not a redesign.

### Alternatives considered

| Option | Result |
|---|---|
| **`.PRG` in user RAM** | Rejected as the home of the code. A 10 to 14 KB resident GUI leaves 18 to 22 KB of the 32 KB at `$0800-$87FF` for applications (**estimate**: 32 KB less the code), and every application loads at `$0800`, so the GUI would have to sit high and crowd the C stack at the top of user RAM. Launching an application would overwrite or evict it. It also needs the disk and a full load to start. It is simpler to build, which is its only advantage. |
| **Module only, via `MODULE_DIR`** | Rejected, narrowly. It launches and exits exactly as the stub does (both end at `DOS_WARM`, and both end a `STARTUP.CFG` run where they stand), so it is not wrong; it spends about 10 bytes of kernel ROM and a kernel release on a launch the 21-byte stub gives for nothing. |
| **Mix: ROM code, RAM state, disk resources** (recommended) | The code costs no user RAM, the stub makes launch an ordinary DOS program launch, and the only kernel changes are the NMI and RESET lines of question 4. |

## Question 1: Display model

### The constraints

The VIC is a text chip. The cell planes and the 16 font sets live inside it and are reached
through the register port at `$FE2D-$FE37` and `$FE62-$FE64`, so the guest pays one port write
per byte and pays no address space (`video_design.md`, "Architecture"). A cell is 8x16
nominal pixels, and the screen is 80x25 cells, which is 640x400 nominal pixels. The host
scales that, so a pixel is the same size in both directions.

All redraw times below use these assumptions, and each is **estimate**:

- The clock is 4 MHz and the frame is 60 Hz, so one frame is 4,000,000 / 60 = 66,667 cycles.
- A port access costs the same as a RAM access. `board.md` says there is no bus contention and
  the host models no device delay.
- A copy loop from RAM to a port is `LDA (zp),Y` (5) + `STA port` (4) + `INY` (2) + `BNE` (3) =
  **14 cycles a byte**. A fill with one value, unrolled as repeated `STA port`, is **4 cycles
  a byte**.

Nothing was measured. The cycle counts are exact for a loop of that shape, and the first
implementation slice (part 2) should time a full region redraw on the emulated machine to confirm
the port costs the same as RAM.

### The three options

**A. Glyph-tiled framebuffer.** Every cell of a region gets its own glyph code, and drawing
means writing that glyph's 16 bytes in font RAM through `VREG_FONT_DATA`. One 256-glyph font
is 4,096 bytes and covers 16x16 cells = 128x256 pixels. There are 16 sets, and `kCmdFontSet`
can change the live set mid-frame as a raster split (`video_design.md`, "The raster": the
font is one of the things that splits). A cell row is 16 pixel lines, so a split at a
multiple of 16 lines changes the font for a whole row. With 80 cells in a row, a band of 3
rows holds 240 distinct glyphs, which fits one set. Nine bands (8 of 3 rows, 1 of 1 row)
cover all 25 rows, so the **whole screen is a 640x400 bitmap using nine font sets**.

Colour comes from the cell's attribute byte: a 3-bit foreground (plus bright) and a 3-bit
background per 8x16 cell, which is two colours in each cell, set through `VREG_COLOR` or the
`VREG_ATTR` latch. Pixels within a cell cannot differ in colour, like the ZX Spectrum's
attribute clash but on a coarser 8x16 grid.

**B. Character-cell GUI.** Windows, menus and dialogs from CP437 box-drawing characters and
the soft font. There are no pixel graphics. A cell is the smallest thing that can be
addressed: 80x25 positions. Each cell takes any of the 256 glyphs in the live set and its own
colours. Sprites supply the pointer and icons.

**C. A new VIC bitmap mode** (**proposed**). A chip-side mode bit makes the renderer draw a
linear bitmap instead of glyphs. The baseline is 640x400 at 1 bit a pixel in 32,000 bytes of
chip RAM, with colour from the existing attribute plane per cell. A 4-bit variant at 320x200
(16 colours a pixel) uses the same 32,000 bytes and the same time through the port.

### Comparison

| | A. Glyph-tiled | B. Character-cell | C. New bitmap mode |
|---|---|---|---|
| Resolution | 640x400 using nine bands of font sets (128x256 with a single set) | 80x25 cells; the pixel grid is not addressable | 640x400 (or 320x200 at 4 bpp) |
| Colours | 2 per 8x16 cell (3-bit fg + bright, 3-bit bg) | 2 per cell | 2 per cell at 1 bpp; 16 per pixel at 4 bpp |
| Memory in the 64K map | 0 | 0 | 0 |
| Memory in the chip | 9 x 4,096 = 36,864 B of the 65,536 B font RAM; 7 sets stay free | 4,000 B (cell plane and colour plane, already there) | 32,000 B of new chip RAM |
| Full-screen redraw | 32,000 B x 14 = 448,000 cycles = 112 ms = 6.7 frames (copy); 32,000 x 4 = 128,000 = 32 ms = 1.9 frames (solid fill) | 2,000 cells x 14 = 28,000 cycles = 7.0 ms = 0.42 frame; 2,000 x 23 = 46,000 cycles = 11.5 ms = 0.69 frame if every cell also takes its own attribute | Same bytes, same time as A: 112 ms copy, 32 ms fill. Less with a chip-side fill or blit, which is extra cost |
| One 4 KB region (a 128x256 window) | 4,096 x 14 = 57,344 cycles = 14.3 ms = 0.86 frame | 16x16 cells = 256 x 14 = 3,584 cycles = 0.9 ms | Same as A |
| Text, byte-aligned (monospace) | 16 bytes a glyph x 14 = 224 cycles = 56 us; an 80-char line is 4.5 ms | 14 cycles a character; an 80-char line is 1,120 cycles = 0.28 ms | As A |
| Text, proportional | About 100 cycles a pixel row (two read-modify-writes at about 38 cycles, below, plus about 24 to shift and mask) x 16 rows = 1,600 cycles = 0.4 ms a character; a 40-char line is 16 ms, about one frame | Not possible | As A |
| Icons, lines, patterns | Yes, pixel-exact | Only as 2x2 glyph tiles or sprites | Yes, pixel-exact |
| Chip work (C++) | None | None | New registers, renderer, tests (below) |
| Pointer sprite | Composited above the planes, no save-under | Same | Same, if the renderer keeps sprites on top |

The 56 us figure is 224 / 4,000,000. The 11.5 ms figure for B with attributes is one pass:
`VREG_CHAR` takes the colour from the latch, so each cell writes `VREG_ATTR` and then
`VREG_CHAR` (`LDA (zp),Y` 5 + `STA` 4 + `LDA (zp),Y` 5 + `STA` 4 + `INY` 2 + `BNE` 3 = 23
cycles a cell). No second stream through `VREG_COLOR` is needed.
Because all of these are loop-shape arithmetic, they are lower bounds: a real drawing routine
adds address setup, clipping and the branches around the loop. A typical dialog (320x160
pixels, 6,400 bytes) is 6,400 x 14 = 89,600 cycles = 22 ms = 1.3 frames, and a menu
(160x112, 2,240 bytes) is 31,360 cycles = 7.8 ms.

### What each option costs

**A costs no chip work and pays in CPU and in discipline.** The nine-band split uses
machinery that exists and has tests (`tests/test_vic_raster.cpp`, and the font set switching
in `tests/test_vic_softfont.cpp`), driven by `K_RASTER_IRQ` (`$FF45`). A band change is one
IRQ per band. Each costs about 91 cycles, counted from `IRQ_HANDLER` and `RASTER_DISPATCH` in
`kernel.asm`: 7 to enter; 21 in the kernel's check and register save (`PHA`, `LDA`/`BPL` on
`VREG_RASTER_CTL`, the acknowledge, `PHX`, `PHY`); 6 for the `JSR RASTER_DISPATCH`; 6 for its
`JMP (RASTER_VEC)`; 20 in the handler to set the next compare line and the next set; 6 for
`RTS`; 25 to restore, test the timer and `RTI` (`PLY`, `PLX`, `LDA`/`BPL` on `TIMER_IRQ_ACK`,
`PLA`, `RTI`). Nine of them are 819 cycles a frame, which is 1.2% of 66,667 (**estimate**).
The rules the raster section imposes become GUI rules. The GUI never
writes `$FECD` to present, because a presenting program is drawn from its live settings and
its bands are ignored; the cost is that a frame is shown at the next boundary, at most one
frame (16.7 ms) after it is finished. The hardware cursor is hidden through
`VREG_CURSOR_HI`. A drawing routine addresses a pixel as (set, glyph, row), not (x, y),
and that mapping lives in one routine so the rest of the GUI sees a 640x400 plane.
The mapping is also what makes C a cheap upgrade later. Setting up the cell plane (glyph
codes and colours for 2,000 cells) is done once at start: 2,000 x 14 = 28,000 cycles = 7 ms.

*Raster jitter and the timing margin.* A split takes effect on the line where the
`kCmdFontSet` write lands (`VIC::recordSplit`), not on the compare line. A line is 66,667 / 500
= 133 cycles. From the start of the compare line the write lands after: up to 7 cycles to finish
the current instruction, 7 to enter, 21 of check and save, 12 for `JSR` and `JMP (RASTER_VEC)`,
and 12 in the handler (`LDA #` / `STA VREG_CMD_PARAM` / `LDA #` / `STA VREG_CMD`), about 59
cycles. That leaves a margin of about 74 cycles inside the first line of the band
(**estimate**). Two things eat it:

- **The jiffy IRQ.** It shares the IRQ line. If the compare arrives while the timer half of
  `IRQ_HANDLER` is running (about 65 cycles with no beep or chime playing, more with one), the
  raster waits for its `RTI` and the switch can land a line late.
- **Any `SEI` section**, in the kernel or the GUI, delays it by its own length.

A late switch draws the top pixel line (or lines) of the band's first cell row from the
previous band's set: one line of wrong pixels across the screen for one frame
([what that looks like](images/gui/6-raster-jitter.png), with several bands late at once). The GUI rules are
that the band handler sets the font first and the next compare line after, that GUI code holds
`SEI` for no more than about 20 cycles at a time, and that nothing else in the GUI runs from the
IRQ. Slice 0 measures how often a switch is late. If the glitch is visible it counts against A
the way a slow redraw does: C needs no raster bands, so it removes the problem outright.

*The shared command parameter.* `kCmdFontSet` takes its set from `VREG_CMD_PARAM` (`$FE36`),
which every parameterised command shares and which cannot be read back. A raster IRQ that lands
between main-line code's `STA VREG_CMD_PARAM` and its `STA VREG_CMD` overwrites the parameter,
and the main-line command runs with the band's set number. The convention: while the bands run,
main-line code issues a parameterised command only inside `PHP` / `SEI` ... `PLP` (4 bytes and 9
cycles a command, well inside the 20-cycle limit above), and the band handler touches no other
shared VIC state (not the font index, the cell index or the attribute latch).

Drawing is read-modify-write through the port, since there is no 32,000-byte copy of the
screen in RAM to compose in (user RAM is 32 KB in total). The font port has one
auto-incrementing index (`VREG_FONT_LO/HI`), and reading `VREG_FONT_DATA` advances it as
writing does, so changing a byte in place costs a seek, a read, the merge, a second seek and
the write: about 38 cycles a byte (**estimate**: 14 + 4 + 6 + 14 + 4, a seek being two `LDA zp`
/ `STA abs` pairs). A compositing buffer is a region buffer the size of the window being drawn,
in tile order, in user RAM. That is the real memory cost of A and of C, and it is the same for
both.

**B costs nothing and gives up the point of the exercise.** It is the cheapest and fastest
option, and it is what the MFC shell already is. But it has no proportional fonts, no icons
that are not tiles, no lines at an angle, and no dialogs that are anything but a grid of
80x25. The brief names proportional fonts, menus and a file manager with icons as the
target. B delivers menus and dialogs, and it does not deliver the rest, so it is a text-mode
user interface (Turbo Vision, the DOS Shell) rather than a GEOS. It is the right fallback
if A fails its first measurement.

**C costs a chipset change, and A already gives the same picture.** The cost, concretely
(**estimates**):

- *VIC registers.* A mode/control register, a bitmap byte index (low and high, since 32,000
  needs 15 bits) and an auto-incrementing data port, which is **4 bytes**. A clear-bitmap
  command goes through `VREG_CMD` at no register cost. A chip-side fill or blit (which is what
  would make C faster than A) is 8 to 10 more bytes for source, destination, size and a go.
- *I/O budget.* `$FED5-$FEFF` is 43 bytes. The minimum C takes 4 of them, leaving 39. With a
  blitter it takes about 14, leaving about 29. The mouse (below) takes 7 of the same 43 whichever
  option is chosen, so C with a blitter and a mouse leaves about 22.
- *Renderer.* `DisplayWidget` draws the bitmap with per-cell colours in place of glyphs when
  the mode bit is set, and has to agree with the raster-band logic (a band may carry the mode
  or not) and with sprites, which composite on top. About 150 to 250 lines of C++ in
  `VIC.h`, `VIC.cpp` and `DisplayWidget.cpp`. `video_design.md` notes that "renderer geometry
  is not unit-testable here and is verified by eye", so the renderer is the part with no automated
  test.
- *Tests.* A new `tests/test_vic_bitmap.cpp` in the style of `test_vic_softfont.cpp`: the
  addresses pinned, the index auto-incrementing and wrapping at 32,000, the data
  round trip, the mode switching off to text, `kCmdClear` turning it off, and the sprites
  and font untouched. About 100 to 150 lines. Plus `board.md` and `architecture.md` tables and the
  memory-layout validator.

What C buys over A is **linear addressing** (a horizontal line is contiguous bytes, not a
stride of 16), no raster IRQ and so no raster jitter, and all 16 font sets left free, since
the bitmap uses none of them, where A holds nine and leaves 7. Redraw speed is the same unless the blitter is built. Those gains do not
justify a chip change before anything has been drawn.

### Recommendation

**Build the GUI on the glyph-tiled framebuffer (A): a 640x400, 1-bit plane with two colours
per 8x16 cell, held in nine font sets switched by raster band.** It gives the pixels the brief
wants (lines, icons, proportional text) from hardware that exists and is tested, at no I/O
budget and no C++ change. Every drawing routine goes through one "(x, y) to (set, glyph, row)"
mapping, so if the first measurement shows the strided addressing or the raster bands to be a
real problem, C replaces that one routine and the rest of the GUI does not change.

Rejected: **B** because it is a text UI and cannot show proportional type or icons, which is
the goal; it remains the fallback. **C** because it spends the last scarce resource, I/O page
bytes and a renderer, to get the picture A already produces, and it can be added later behind
the same mapping routine if the measurement asks for it.

![The desktop on the glyph-tiled framebuffer: 640x400, 1 bit a pixel, two colours per 8x16 cell](images/gui/1-desktop.png)

More mockups, and how they were drawn, are in [images/gui/](images/gui/README.md).

### The cell-grid rule

Colour belongs to the 8x16 cell, not the pixel, so **every colour boundary lies on the cell
grid**. A rectangle that has colours of its own (a window, its title bar, a menu, a menu item's
highlight, a dialog, a button, a list row, an icon) starts at an x that is a multiple of 8 and a
y that is a multiple of 16, and its width is a multiple of 8 and its height a multiple of 16.
Off the grid, the edge cells hold two areas' pixels with one cell's two colours, so the
desktop's colours bleed into the window's edge, or the reverse.

What follows from it:

- Menu items and list rows are **16 pixels tall**, one cell row, so a highlight (the cell's
  colours swapped) covers exactly one item.
- A title bar is one cell row. A button is a whole number of cells, 8x1 (64x16) by default.
- The toolkit enforces the rule rather than trusting callers: `GUI_CENTRE` centres on whole
  cells, and a rectangle given in pixels is rounded outward to the grid before it is drawn.
- Text sits on that grid vertically. `GUI_TEXT` (through `GUI_GLYPH`) takes a pen y that is a
  multiple of 16 and under 400, and a pen x under 640; a glyph whose pen is outside that range is
  **not drawn** and writes no cell (a glyph that starts inside but runs past x = 639 is clipped at
  the right edge, never into the next cell row). This is the limit of the 16-row glyph write, not
  a convention: a y off the cell row would spill the glyph into the cell below.
- Pixels inside the cells are free. Text, lines, frames and icon art drawn in the colours of
  the rectangle they sit in may be at any pixel position; only a change of colour must wait
  for a cell boundary.
- The pointer (sprite 16) and dragged outlines are sprites, composited over the plane, so the
  rule does not apply to them.

Option C keeps the rule at 1 bit a pixel (its colour is still per cell). The 4-bit variant
would lift it.

What breaking the rule looks like: [a window off the grid](images/gui/5b-cells-unaligned-clash.png)
(against [the same window on it](images/gui/5a-cells-aligned.png)), and
[a menu highlight across two items](images/gui/9b-highlight-straddle-zoom.png).

## Question 2: Pointer and input

### What exists

A keyboard reaches the guest two ways. `PIA_DATA` is a queue of typed bytes; the arrow keys
arrive as ESC-prefixed sequences (`ESC [ A` to `ESC [ D`), and there is no key-up. `KEY_STATE`
at `$FE0F` is the live held-key bitmask: bit 0 Up, 1 Down, 2 Left, 3 Right, 4 Fire (Space),
5 Button 2 (Left Shift), updated by the host on every press and release. It reads 0 in the
console build and the headless test harness. The host already has mouse handlers in
`DisplayWidget` (`mousePressEvent`, `mouseMoveEvent`, `mouseReleaseEvent`), used only to select
text for copying. There is no mouse device.

The sprite block has 17 sprites at `$FE65-$FECA`, positioned in nominal pixels 0 to 639 by 0
to 399, with bitmap patterns (16x16, 4 bits a pixel, palette slots 1 to 15, slot 0
transparent) from the pattern RAM at `$FECE-$FED0`. The renderer draws them in index order
over the planes (`DisplayWidget::drawSprites` loops 0 to 16), so **sprite 16 is topmost**.
Neither the scroll region, the fine scroll nor the raster bands move them.

### The pointer is a sprite

Whichever device supplies the position, the pointer is a bitmap sprite, sprite 16
(**proposed** convention). Reasons:

- It composites over the glyph-tiled plane, so it needs no save-under, no restore and no
  redraw when it moves. In GEOS the pointer was a hardware sprite as well, for the same reason.
- One 16x16 arrow costs one pattern slot, which is 128 bytes: 128 x 14 = 1,792 cycles to
  upload once (**estimate**), which is under 3% of a frame.
- Moving it is writes to the position bytes only. Offset 1 and offset 3 also carry size,
  magnify and enable bits, which the GUI holds constant: four stores of
  about 4 cycles plus the operand setup, around 30 cycles in all (**estimate**), so every
  frame is affordable.
- A second pattern slot per cursor shape (arrow, text beam, busy) is switched by changing the
  one glyph register, as `video_design.md` describes for animation.
- The sprite's pixel grid is the framebuffer's: 640x400. The pointer's hot spot maps to a
  framebuffer pixel with no scaling.

The cost is that the pointer is not part of the plane, so a screen capture of the plane does not
include it, and the GUI has 16 of the 17 sprites left for other overlays (drag outlines,
icons being dragged).

### Option 1: keyboard pointer

Poll `$FE0F` once per frame with `K_WAIT_FRAME` (`$FF42`). The four direction bits give eight
directions. Fire (Space) is button 1 and Left Shift is button 2.

The speed cannot be analogue, so the pointer needs an acceleration ramp: 1 pixel a frame for the
first few frames, rising to 8. Crossing the screen at the top speed is 640 / 8 = 80 frames =
1.3 s, and at the start it is 640 frames = 10.7 s. A pixel-accurate pick of a small target
means releasing and re-pressing to reset the ramp. It costs no chipset work and has no
host-side code.

Problems:

- **Two buttons only**, and both are keys the typist also uses: Space inserts a space in a text
  field, and Shift is a modifier. The GUI would need a mode to say whether Space is a click or
  a character.
- **ESC is not an action.** The arrow sequences in the queue begin with a bare ESC, and held-key
  buffer drops can leave a lone ESC. A GUI that treats a lone ESC as "cancel" would
  mis-cancel. (The same rule is already followed by the full-screen programs.)
- **No drag with a modifier**, because Space and Shift are the only buttons.
- **Not testable by the existing suites without a host path**: the register reads 0 in the
  console build and the headless harness. Only a test that calls `PIA::setKeyState` can drive
  it, and then it does not exercise the host mapping.

### Option 2: a chipset mouse device

A new device, `Mouse`, a chip in the board's own style. The host reports the pointer's
**absolute** position in nominal pixels, so no relative deltas, no acceleration and no pointer
grab are needed: the sprite sits where the host's pointer is.

**Registers** (**proposed**, `$FED5-$FEDB`, 7 bytes of the 43 free):

| Address | Name | Contents |
|---|---|---|
| `$FED5` | `MOUSE_X_LO` | X, bits 7-0 (0 to 639). Reading it latches `MOUSE_X_HI` and `MOUSE_Y` so the three read as a pair |
| `$FED6` | `MOUSE_X_HI` | X bit 8 and bit 9, from the latch |
| `$FED7` | `MOUSE_Y_LO` | Y, bits 7-0 (0 to 399), from the latch |
| `$FED8` | `MOUSE_Y_HI` | Y bit 8, from the latch |
| `$FED9` | `MOUSE_BTN` | Bit 0 left, bit 1 right, bit 2 middle, held right now |
| `$FEDA` | `MOUSE_WHEEL` | A wrapping counter of wheel steps, not cleared by reading (the frame counter's rule) |
| `$FEDB` | `MOUSE_CTL` | Bit 0: capture. Set by the guest to say the guest owns the mouse |

The low-byte-latches-the-rest read follows the RTC and the raster; the counter that is not
cleared by reading follows `$FECD`. Cost is 7 of 43 bytes, leaving 36.

**Host side.** `DisplayWidget` already sees mouse events. It would call
`setMouseTracking(true)`, convert each event's position by the current zoom into nominal
pixels (the widget knows its character size and zoom, and `board.md` fixes the 640x400 grid),
clamp to 0..639 and 0..399, and hand it to the device, as `DisplayWidget::updateKeyState`
hands `PIA::setKeyState` the held keys. While `MOUSE_CTL` capture is set the widget stops
using left-drag for text selection and hides the host cursor (`Qt::BlankCursor`), because the
sprite is now the cursor. When capture is clear, which is every other program, selection
works as it does today. In the console build and the headless harness the registers read 0
and the GUI falls back to the keyboard.

**Estimated cost:** about 150 lines of C++ for the device and 40 in `DisplayWidget`, plus a new
`tests/test_mouse.cpp` in the style of `test_pia_keystate.cpp` (addresses pinned and not
colliding with the neighbours, the latch giving a coherent pair, clamping, buttons, the wheel
counter wrapping, capture). Plus the `board.md` decode table and `architecture.md`
register table.

**Why testing is better here.** The device is driven by a single call, so a test (and the
GUI's own integration tests, once they exist) can place the pointer at a pixel and press a
button without a window. The keyboard path cannot say "click at (320, 200)".

### Recommendation

**Add the chipset mouse (option 2) and draw the pointer as sprite 16.** A windowed desktop
with menus, drag, double-click and text fields needs a pointing device with a real position
and at least two buttons that are not typing keys, and the host already has one under the
user's hand. Seven I/O bytes, one small device class and one test file buy that, and they
make the whole GUI testable without a window.

The keyboard is not rejected as a *source*. The GUI holds one pointer model (position and
buttons) with two feeders, the mouse registers when `MOUSE_CTL` capture reads back, and a
keyboard ramp over `$FE0F` otherwise. That is about 40 lines and is the way the GUI works in
the console build and under the headless harness. As the *primary* design the keyboard
is rejected for the reasons above: no absolute position, two buttons that collide with typing,
10 s to cross the screen from rest.

## Part 2 conventions and sources

Part 2 answers questions 3 to 7. It builds on the part 1 decisions (stub plus bank 2, state in
`$0400-$07FF`, glyph-tiled framebuffer, mouse device with sprite 16) and does not reopen them.

**GEOS source read.** The reference was cloned from `github.com/mist64/geos` (default branch) and
the files named below were read; the table in question 3 says how much of each. A part whose source is
not in that repository is marked **unverified** and has no file name. Claims about what a routine does
rest on its header comment and the code read. No GEOS code was built or run.

**Sizes.** Module sizes are **estimates**; nothing was assembled. A figure taken from GEOS is a source
line count of the named files (`wc -l`), which only indicates relative weight. Kernel ROM costs in
question 4 are instruction-by-instruction byte counts, with the arithmetic shown.

**Findings against the reference documents.** Four facts from `src/` and the linker maps differ from
`architecture.md` or from part 1, and they shape the design. Addresses in this list come from the
source or a build, so `architecture.md` now carries the DOS jump table and the corrected zero-page rows
(`$3A-$3F`, `$40-$44`, `$45-$5A`). The two build-derived figures, `$F946` and `$AA72`, are labelled
(map): they change with every build, appear in no reference document, and are not proposals.

1. *Kernel free space.* `architecture.md` ("ROM Layout") says `CODE` is `$F000-$F61C` with about
   2.0 KB free. The linker map of a build of this tree (`cmake-build-debug/kernel/kernel.map`, (map))
   says `CODE` is `$F000-$F946`, `$0947` = 2,375 bytes. The document is stale; question 4 uses the map.
2. *Zero page.* `architecture.md` lists `$3A-$5A` as free and part 1 budgeted about 32 bytes there. It
   is not all free. `dos.asm` (src) uses `$3A-$3F` (`BLK_BUF_PTR`, `DOS_PTR`, `DOS_PTR2`) on every file
   call. `kernel.asm` (src) uses `$40-$44` (`LBN_NAME_PTR`, `LBN_MOD_PTR`, `LBN_IDX`) during a launch by
   name. `$5A` in `dos.asm` is the *value* `POWER_ARM`, not an address. The free gap is **`$45-$5A`, 22
   bytes**, with `$40-$44` usable as temporaries that a shell launch clobbers.
3. *Launch return.* `_DOS_RUN_FILE` (src) resets the stack (`LDX #$FF / TXS`), pushes `DOS_WARM-1` as
   the program's return address and jumps to the load address. A plain `RTS` from a program lands at the
   `]` prompt, never back in whatever loaded it. The cc65 glue's `QUITDOS` also ends in `JMP DOS_WARM`.
   Part 1's launch, quit and boot sections follow from this (they were corrected after review), and
   question 5 designs the desktop's own launch and return around it.
4. *The `$0400-$07FF` page.* Whether a plain `.PRG` may overwrite it is settled in question 5: yes.

## Question 3: Architecture from GEOS

### Files read in mist64/geos

Paths are under `kernal/` in the repository, except `inc/` and `README.md`, which are at its top level.

| File | Read |
|---|---|
| `mainloop/mainloop1.s`, `mainloop2.s`, `mainloop3.s` | whole |
| `irq/irq.s` | first 120 lines (the IRQ entry and the register save) |
| `mouse/mouse1.s`, `mouse3.s`, `mouse4.s` | whole |
| `mouse/mouse2.s` | up to `CheckClickPos`, and the start of `DoMouseFault` |
| `menu/menu1.s` | first 160 lines (`DoMenu` and its table format) |
| `menu/menu3.s` | lines 35 to 60 (`Menu_3`, `Menu_4`) |
| `dlgbox/dlgbox1a.s` | whole (`DoDlgBox`) |
| `graph/rect.s` | `Rectangle`, and the header comments of the other four |
| `graph/pattern.s`, `graph/graphicsstring.s` | whole |
| `graph/scanline.s` | head (`GetScanLine`) |
| `graph/line.s` | head and `HorizontalLine` |
| `graph/point.s` | head and the set-up of `DrawLine` (not the plotting loops) |
| `fonts/fonts2.s`, `fonts/fonts3.s` | head only |
| `bswfont/bswfont.s` | head (the font data) |
| `process/process1.s`, `process2.s`, `process3c.s` | whole |
| `icon/icon1.s` | head (`DoIcons`) |
| `load/deskacc.s` | head (`LdDeskAcc`) |
| `header/header.s`, `time/time1.s` | head |
| `inc/const.inc`, `inc/geossym.inc`, `README.md` ("Memory Layout") | the parts quoted |

Not read, and not relied on: `dlgbox1b` to `dlgbox1k` (the dialog command routines and the file
picker), `menu2.s`, `fonts4*.s`, the sprite code and the disk drivers. Anything below that depends on
them is marked **unverified**.

### Verdict by part

"Adapted" means the 6502 is carried over with edits, and the original file is named. "Rewrite" means new
code that follows an idea or a data layout. A data layout GEOS defines is an interface convention, not
code, so adopting a layout is a rewrite.

| Part | Verdict | Adapted or rewrite | Original in mist64/geos |
|---|---|---|---|
| Main loop | **Adopt** the shape | Rewrite | `mainloop/mainloop1.s` (`_MainLoop`) |
| Event dispatch | **Adopt** the vector model | Rewrite | `mouse/mouse4.s` (`_DoCheckButtons`) |
| Hit test | **Adopt** | **Adapted**, y widened to 9 bits | `mouse/mouse1.s` (`_IsMseInRegion`) |
| Pointer clamp and fault | **Adapt** | Rewrite | `mouse/mouse2.s` (`CheckMsePos`) |
| Menus | **Adapt** the table format: items kept, geometry dropped | Rewrite | `menu/menu1.s` (`_DoMenu`) |
| Dialog boxes | **Adapt** the table format: commands kept, coordinates dropped | Rewrite | `dlgbox/dlgbox1a.s` (`_DoDlgBox`) |
| Graphics string | **Adopt** | **Adapted** | `graph/graphicsstring.s` (`_GraphicsString`) |
| Patterns | **Adopt** | **Adapted** | `graph/pattern.s` (`_SetPattern`) |
| Rectangles | **Adapt** | Rewrite | `graph/rect.s` (`_Rectangle`) |
| Lines | **Adapt** | Rewrite | `graph/line.s`, `graph/point.s` |
| Scanline addressing | **Drop** | none | `graph/scanline.s` (replaced by the tile mapper) |
| Proportional fonts | **Adapt** the data format | Rewrite | `fonts/fonts2.s`, `bswfont/bswfont.s` |
| Processes and timers | **Adopt** | **Adapted** | `process/process1.s`, `process/process2.s` |
| Sleep and delays | **Adopt** | **Adapted** | `process/process3c.s` |
| Icon strips | **Adapt** | Rewrite | `icon/icon1.s` (`_DoIcons`) |
| Desktop and file manager | **Drop** the GEOS one | Rewrite | none in mist64/geos: **unverified** |
| Desk accessories | **Drop** | none | `load/deskacc.s` |
| Clock | **Drop** | none | `time/time1.s` (reads the C64's CIA) |
| Memory layout | **Adapt** | Rewrite | `README.md`, `inc/const.inc`, `inc/geossym.inc` |

Five parts are adapted code, from six files: `mouse1.s`, `graphicsstring.s`, `pattern.s`,
`process1.s`, `process2.s` and `process3c.s`. The rest are rewrites. That fits the brief's expectation:
most of GEOS assumes the VIC-II bitmap and C64 addresses.

### Main loop and event dispatch

**What GEOS does.** `_MainLoop` (`mainloop1.s`) runs `_DoCheckButtons`, `_ExecuteProcesses`,
`_DoCheckDelays`, `_DoUpdateTime`, then calls the application's `appMain` vector and starts again.
`_DoCheckButtons` (`mouse4.s`) tests bits of a `pressFlag` byte and calls one vector per set bit:
`inputVector`, `mouseVector`, `keyVector`, and `mouseFaultVec` when `faultData` is non-zero. The IRQ does
the time-critical half: `_InterruptMain` (`mainloop3.s`) calls `ProcessMouse`, `__ProcessTimers`,
`__ProcessDelays`, `ProcessCursor` and `__GetRandom` on every interrupt, and `irq.s` saves the 32 bytes
of `r0-r15` around it.

**MFC decision.** Adopt both halves as a flag-and-vector model with no queue.

- *IRQ half, from the raster handler.* The kernel IRQ is not extensible: it offers `RASTER_VEC` and
  nothing else (`K_RASTER_IRQ`). The last band's raster handler (part 1 installs one per band) runs the
  per-frame work 60 times a second, as GEOS ran its IRQ work: poll the pointer (`K_PTR_POLL`, question
  4), count the timer table down (`GUI_PROC_TICK`) and set the press flag. The kernel saves A, X and Y
  around the handler but no register file, so the handler uses no zero page: the RAM and registers it reads
  and writes are the state page, the pointer poll's state (page 2 and sprite 16, with the mouse's or the
  held keys' registers as its input) and the VIC registers the handler writes.
  It only counts and marks; it calls no vector and no process.
- *Main-loop half.* One pass (`GUI_PASS`) checks the flags, drains the keyboard, runs the processes that are
  due (`GUI_PROCS_RUN`), calls `appMain`, then waits for the frame with `K_WAIT_FRAME` (`$FF42`). A dialog has
  a loop of its own (`GUI_DLG_IDLE`), which runs the due processes at the same place in its pass, so a process
  goes on while a dialog is open, as it does while a menu is. GEOS has no counterpart to `K_WAIT_FRAME`.
  Here that wait is what stops the main loop from spinning. While the
  desktop has icons to fill in, the loop reads one file and then makes a pass with no wait (question 5,
  "Decorate").
- *No event queue.* GEOS has none for the pointer, and the keyboard queue is the kernel's, behind
  `K_GET_KEYSTROKE`. Part 1 listed an event queue among the state; it is not needed, so that state
  shrinks and **no queue entry is proposed for the kernel ABI**.
- A lone `ESC` is never treated as "cancel" (part 1, keyboard source).

*Rewrite.* The vectors are the idea, and the code is 40 to 60 lines. `mouse4.s` is 73 lines, much of it
sprite handling that does not apply. The module's event layer is about 250 bytes (**estimate**).

### Menus and dialog boxes as data tables

**What GEOS does.** `_DoMenu` (`menu1.s`, header comment) takes `r0` pointing to a table. A menu is
`top, bottom` (bytes), `left, right` (words) and a count ORed with a type, then one `text pointer, type,
target` triple per item, where the target is a sub-menu table or the action routine. The types include
`MENU_ACTION` (`$00`) and `DYN_SUB_MENU` (`$40`) (`const.inc`). `_DoDlgBox` (`dlgbox1a.s`) takes `r0`
pointing to a dialog description: a form byte, top, bottom, left and right (`OFF_DB_*` in `const.inc`),
then command bytes ending in `NULL` (for example `DB_USR_ROUT` = 19). Each command byte indexes
`DlgBoxProcL/H`, a table of routines, which the loop calls with the saved `r5-r10`. `DoDlgBox` then
enters `MainLoop`, and the buttons are icons (`DoIcons`).

**MFC decision (revised 2026-12-13).** Keep the idea, and change what the table holds. A menu bar or
a dialog is still a byte table, in the module ROM or in the application, read by a short interpreter:
the cheapest way to describe a user interface. But the table describes **content** (titles, items,
text and buttons) and **not geometry**. The toolkit computes every rectangle.

*Why.* GEOS puts pixel coordinates in the tables, so every application does its own layout: it measures
its titles, sizes its menus and dialogs, and positions each control. That is tedious, and a slip
corrupts the screen. The first DESK slices showed it: a table whose left edge is past its right edge
makes the dialog copy wrap (`bd_6502kern-amm`), and titles wider than their bar are drawn outside it
(`bd_6502kern-eou`). A modern toolkit (macOS's `NSMenu`, Windows, GTK, Qt) takes a list of items and
does the layout itself. MFC does the same. The toolkit's own layout also always lands on the cell grid
(question 1, "The cell-grid rule"), so a program cannot break that rule by choosing an odd rectangle.
The table format was only ever adopted as a convention (*Rewrite*, below), so dropping GEOS's geometry
costs no reuse.

**Menus.** A menu table is a count byte ORed with the orientation (`HORIZONTAL` for the bar, `VERTICAL`
for a drop-down), then GEOS's `text pointer, type, target` triple per item, unchanged. GEOS's `top,
bottom, left, right` words are gone. The toolkit lays a menu out as follows:

- *The bar* is cell row 0, all 80 cells. Its titles go left to right from cell 0, each in a slot of one
  cell, the text, one cell, rounded up to whole cells (`GUI_MENUBAR`).
- *A drop-down* opens under its title's slot, from row 1. It is one cell row per item, and as wide as
  its widest item plus one cell each side, rounded up to whole cells. If it would pass column 79, it
  moves left until it ends there (`GUI_OPEN_MENU`, whose caller gives the slot's column in Y).
- *Limits, checked before anything is drawn or stored.* At most 15 titles (`BAR_X` holds the slot
  starts and an end sentinel, 16 bytes), whose slots fit the 80 cells. A drop-down has 1 to 20 items,
  because what it covers is saved in the 7 spare font sets and rows 1-20 touch bands 0-6, and is at
  most 80 cells wide. A table over any limit, or of the wrong orientation, is refused: carry set and a
  reason code in A, with no byte of the state page, font set or cell changed. (The checks use only zero
  page.) The author sees the refusal the first time the program runs.

Each refusal has a code of its own (ruling 157), named in `gui.asm` and distinct from the dialogs' codes
below and the dialog results `DLG_R_OK` (1, `GUI_OK` in C) and `DLG_R_CANCEL` (2, `GUI_CANCEL`):

| Name | C name (`mfcgui.h`) | Value | Returned by | Meaning |
|---|---|---|---|---|
| `MENU_E_TITLES` | `GUI_E_TITLES` | `$10` | `GUI_MENUBAR` | too many titles: more than 15 |
| `MENU_E_BAR_WIDE` | `GUI_E_BAR_WIDE` | `$11` | `GUI_MENUBAR` | bar too wide: the title slots total more than 80 cells |
| `MENU_E_DROP_SIZE` | `GUI_E_DROP_SIZE` | `$12` | `GUI_OPEN_MENU` | drop-down empty (no items) or too wide (more than 80 cells) |
| `MENU_E_ITEMS` | `GUI_E_ITEMS` | `$13` | `GUI_OPEN_MENU` | too many items: more than 20 |
| `MENU_E_ORIENT` | `GUI_E_ORIENT` | `$14` | both | wrong orientation: a bar that is not `HORIZONTAL`, or a drop-down that is not `VERTICAL` |

**Dialogs.** A dialog table is a 3-byte header, then 3-byte commands with **no coordinates**, then a `0`
byte. Every part has a fixed size, so a C program can write a table as structs.

| Offset | Bytes | Contents |
|---|---|---|
| 0 | 1 | form: `DEF_DB_POS` (`$80`), centred, or `SET_DB_POS` (`$00`), at the cell that follows (only bit 7 is read) |
| 1 | 1 | column of the top-left cell, read only for `SET_DB_POS` |
| 2 | 1 | row of the top-left cell, read only for `SET_DB_POS` |
| 3, 6, ... | 3 each | a command: a command byte, then a word |
| last | 1 | `0` |

| Command | Value | Word | Meaning |
|---|---|---|---|
| `DB_OK` | 1 | 0 (not read) | an OK button |
| `DB_CANCEL` | 2 | 0 (not read) | a Cancel button |
| `DBTXTSTR` | 11 | string address | a line of text; the lines go down in table order |
| `DB_GETSTRING` | 13 | address of a 13-byte buffer in RAM | a text field for a file name, one to a table. 13 is GEOS's `DBGETSTRING`; the word's meaning is MFC's |
| `DB_TITLE` | `$20` | string address | the title, on the top row |
| `DB_DEFAULT` | `$22` | 1 (`DB_OK`) or 2 (`DB_CANCEL`) | that button is the default. It takes no room. MFC's own, as `DB_TITLE` is |

A button does not run a routine: the dialog returns which button was pressed (`GUI_DIALOG`: `DLG_R_OK` or
`DLG_R_CANCEL` in A, carry clear). A click presses the button under the pointer, and Return presses the button that has
the focus (bd_6502kern-159, rulings 190 and 191):

- *The default button* is the one `DB_DEFAULT` names (`GUI_DEFAULT(button)` in C), or without one OK, or Cancel when
  there is no OK button. If the command is repeated, the last one counts. A dialog whose OK destroys something names
  Cancel. The default has a border: the outermost 2 pixels of its 64 by 16, in the button's own white on black.
- *The focus* is on the default when the dialog opens. Tab moves it to the other button and back; in a dialog with one
  button Tab does nothing. The border stays on the default. The focus mark is a dotted line under the label: in the
  button's pixel row 12, every other pixel of columns 8 to 54. The labels' ink is in rows 2 to 11 and the border in
  rows 0, 1, 14 and 15 and columns 0, 1, 62 and 63, so the mark covers no pixel of either.
- *ESC does nothing*, alone or as the start of an arrow key's `ESC [` sequence: a dropped sequence can leave a lone ESC,
  so it is never an action. No other key moves the focus, and once a button is pressed, keys already queued do nothing.

Both marks are pixels only, so they add no colour write to the blanking lines.
`GUI_DLG_OPEN` sizes and places the dialog:

- *Size from content.* The title row, a blank row, one row per text line or field, a blank row, the button row
  and a blank row: 5 rows and one for each text line and field. The title's row and the blank one under it are there
  with no `DB_TITLE` too. As wide as the widest of the title, the text lines, the field (14 cells) and the button
  row, plus two cells each side, rounded up to whole cells. The title, the text and the field start two cells in, left
  aligned.
- *Buttons* go in one row, in table order, each `DLG_BUTTON_W` (8) cells and `DLG_BUTTON_GAP` (2) cells
  apart, because two adjacent buttons in the same colours would look like one. The group is centred in the
  dialog, rounded down to a cell. There is one button of each kind: a repeated `DB_OK` or `DB_CANCEL` adds
  nothing.
- *The text field* (`DB_GETSTRING`, bd_6502kern-kd4) takes its row in table order, as a line of text does, and is 14
  cells wide: an outline drawn in pixels, in the dialog's own colours, so it adds no colour write. The buffer holds up to
  12 characters (an 8.3 name with its dot) and a NUL. Its text at the open is the field's **initial text** (ruling
  190), shown as it is; a buffer with no NUL in its 13 bytes is cut to its first 12 characters. The buffer is
  kept up to date as keys are typed, always with its NUL, so after the close, by any button, it holds the text as typed.
  Editing is at the end only: a character is added, or Backspace (`$08` or `$7F`) takes the last one off. It takes
  letters (made capitals, as the DOS stores them), digits, the dot and ``! # $ % & ' ( ) - @ ^ _ ` { } ~``, which are the
  characters a DOS name may hold. Any other key does nothing, a lone ESC included. An arrow key arrives as `ESC [`
  and a letter, and is skipped whole. The field does not check that the text is a valid name: the command that asked does.
  The caret stands just after the last character ("Processes and timers" has its blink).
- *Position.* `DEF_DB_POS` centres it on the screen, rounded down to the cell grid. `SET_DB_POS` puts its
  top-left cell at the column and row given. One that would pass column 79 or row 24 moves left or up until
  it ends there.
- *Limits, checked before anything is written.* At most 80 columns. At most 17 rows at up to 40 columns, 12 at
  41 to 60 and 9 at 61 to 80 (`DLG_ROWS_40`, `DLG_ROWS_60`, `DLG_ROWS_80`): the sizes whose colour writes fit
  the blanking lines ("The largest dialog whose colour writes fit the blanking lines", under the slice 0
  measurements). 17 rows never touch more than 7 bands, so these also keep a dialog to the 7 spare font sets.
  At least one button, at most one text field, a `DB_DEFAULT` that names a button the table has, no command byte
  but the six above, and the `0` within the table's first 256 bytes,
  as far as its 8-bit offset reads. Over any of them, or with a dialog already open, it is refused the same
  way as a menu: carry set and a reason code in A, with no byte of the state page, font set or cell changed.
  Since the toolkit computes the size, it checks the size it computed, so a program finds out from the
  refusal rather than from a corrupted screen.

Each refusal has its own code here too (ruling 157), named in `gui.asm`. `GUI_DLG_OPEN` and `GUI_DIALOG`
both return them. A table with more than one fault gets the first of: already open; the first bad command,
second field or missing end, in table order; no button; a default it does not have (only the last `DB_DEFAULT` is
judged); too wide; too tall.

| Name | C name (`mfcgui.h`) | Value | Meaning |
|---|---|---|---|
| `DLG_E_TALL` | `GUI_E_TALL` | `$20` | too tall for its width: more than 17, 12 or 9 rows |
| `DLG_E_NOBUTTON` | `GUI_E_NOBUTTON` | `$21` | no button: neither `DB_OK` nor `DB_CANCEL` |
| `DLG_E_COMMAND` | `GUI_E_COMMAND` | `$22` | an unknown command byte |
| `DLG_E_NOEND` | `GUI_E_NOEND` | `$23` | no end byte: no `0` within the table's first 256 bytes |
| `DLG_E_WIDE` | `GUI_E_WIDE` | `$24` | wider than 80 columns |
| `DLG_E_OPEN` | `GUI_E_OPEN` | `$25` | a dialog is already open |
| `DLG_E_FIELDS` | `GUI_E_FIELDS` | `$26` | more than one text field |
| `DLG_E_DEFAULT` | `GUI_E_DEFAULT` | `$27` | `DB_DEFAULT` names a button the table does not have, or its word is neither 1 nor 2 |

Later controls (a list, a user routine) join as more commands that take part in the same
row layout. None of them carries coordinates.

**What changes in DESK.** The first five slices followed the GEOS format, with geometry in the tables.
Slice 6 begins by moving DESK to the content tables. For the menus (`bd_6502kern-3oo`),
`MENU_TAB`, `FILE_MENU` and `EDIT_MENU` hold content only, and `GUI_MENUBAR` and `GUI_OPEN_MENU` compute
the layout. Its drop-downs are now as wide as their text, 8 and 7 cells instead of 20 and 16.
For the dialogs (`bd_6502kern-rnt`), `DEMO_DLG` holds content only and `GUI_DLG_OPEN` computes the
layout; the demo is now 6 rows, as wide as its line of text, instead of 40 cells by 10. This slice covers
four earlier beads:

- `bd_6502kern-eou` (titles past the bar) cannot occur: the bar is always all 80 cells, and titles that
  total more are refused.
- `bd_6502kern-vfm` (title count) is the 15-title limit above.
- `bd_6502kern-amm` (left past right, or top below bottom, in a dialog) cannot occur: a table holds no edges.
- `bd_6502kern-zgb` (a refused dialog writes state): every limit is checked before anything is written.

*Rewrite.* The layout is adopted as a convention. The code is not reusable: `DoMenu` and `DoDlgBox`
pass state in `r0-r15` and call the bitmap rectangle routines. The dialog command routines
(`dlgbox1b` to `1k`, including the file picker) were **not read**, so the MFC command set (title, text,
OK, Cancel, text field, list, user routine) is defined from the `DoDlgBox` loop and `const.inc` only,
and its size is **unverified** against GEOS.

*Size.* Menus about 1.2 KB and dialogs about 1.4 KB (**estimates**). The GEOS sources are 753 lines in
`menu1`-`menu3` and about 1,900 in `dlgbox*`, the latter including a file picker that MFC does not copy.

### Graphics primitives

Three layers.

1. **Tile mapper (new, no GEOS source).** One routine turns (x, y) in the 640x400 plane into (font set,
   glyph, row, bit); a second reads or writes a byte there through `VREG_FONT_LO/HI` and
   `VREG_FONT_DATA`. It replaces `GetScanLine` (`scanline.s`), which maps a scanline number to the
   address of its first byte in the foreground and background screens. **Drop** `scanline.s`. About 400
   bytes with the band table (**estimate**).
2. **Fills and lines.** `HorizontalLine` (`line.s`) writes a pattern byte across a row of the C64's
   8-byte cards (it steps the address by 8) and masks the partial first and last byte. `_Rectangle`
   (`rect.s`) calls it once per scanline, taking the pattern byte from `curPattern` indexed by `y and 7`.
   MFC keeps both ideas, an 8-row pattern indexed by `y and 7` and masks at the two ends, and rewrites the
   middle, because writes go to a port with an auto-incrementing index and the stride between
   horizontally adjacent bytes is 16, so each byte needs a re-seek (part 1 gives the redraw times).
   `DrawLine` (`point.s`) is Bresenham-style: absolute dx and dy, a compare to choose the major axis and
   error terms in `r8` and `r10` in the part read. MFC rewrites the plotting step against the tile mapper
   and keeps the integer algorithm. About 1.8 KB for the tile mapper, fills, rectangles, lines and
   frames together (**estimate**).
3. **Graphics string.** Adapt `_GraphicsString` (`graphicsstring.s`): a byte stream of commands
   (`MOVEPENTO`, `LINETO`, `RECTANGLETO`, `NEWPATTERN`, `ESC_PUTSTRING`, `FRAME_RECTO`, `PEN_X_DELTA`,
   `PEN_Y_DELTA`, `PEN_XY_DELTA`; the numbers are in `const.inc`) dispatched through a lo/hi byte table
   until a zero byte. It is the compact way to ship a window frame or an icon as data. **Adapted**: the
   dispatch loop is hardware-neutral; the edits are the 9-bit y operand and the calls it makes.

**Patterns.** `_SetPattern` (`pattern.s`) is a multiply-by-8 index into a pattern table. **Adapted**;
the table contents are new art. An 8x8 pattern repeats across 8x16 cells the same way it repeats down
scanlines in GEOS.

**Back screen and `RecoverRectangle`.** GEOS keeps a second 8,000-byte bitmap (`BACK_SCR_BASE`,
`inc/geossym.inc`) and `RecoverRectangle` copies from it, which is how a menu or dialog is erased. MFC has no
bitmap in the 64K map and no 8 KB spare. The replacement is **spare font sets**: part 1's display uses
nine of the 16 sets, so seven are free. To open a dialog, copy the affected bands' glyphs into spare sets
and draw into the copy. There is no copy command and the font port has one auto-incrementing index,
which reads advance as writes do, so a copy bounces through RAM: seek the source, read a chunk into a
128-byte buffer in the state page (`LDA VREG_FONT_DATA` 4 + `STA abs,Y` 5 + `INY` 2 + `BNE` 3 = 14
cycles a byte), seek the destination, write it back (`LDA abs,Y` 4 + `STA` 4 + `INY` 2 + `BNE` 3 = 13),
and repeat. A band is 240 glyphs = 3,840 bytes: 3,840 x 27 = 103,680 cycles, plus 30 chunks x 2 seeks
x 14 = 840, about 104,520 cycles = 26 ms = 1.6 frames (**estimate**). Then switch that band's set (one byte in the raster table). To close it, switch the band back. That
costs **no user RAM** beyond the 128-byte buffer, about two frames to show and one to hide, and limits open overlays to seven bands (a menu plus
a dialog needs two or three). Slice 3 measures it: see "Slice 0 measurements", where the overlay rows sit
beside the slice 0 dialog rows. bd_6502kern-417 then copies only the glyphs outside the dialog (those under
it are drawn over) and unrolls the bounce to 8 cycles a byte each way, the buffer still 128 bytes. *Rewrite.*

**Colours under a dialog** (ruling 83). Colour is per cell and lives in the colour plane, not the font sets,
so the copy does not carry it. Each band's covered cells' colour bytes are saved in the unused tail of that
band's spare set: a band is `BAND_GLYPHS` = 240 glyphs, so glyphs 240-255 (16 x 16 = 256 bytes) of every set
are free, and one band's covered cells are at most 3 rows x 80 cells = 240 bytes. Closing restores each cell's
colour from there. This costs no user RAM (`$0800-$87FF` belongs to the application, which opens dialogs in
Question 6's model), no state-page buffer and no extra set, and keeps the seven-band overlay capacity.

**What a drop-down covers** (ruling 112, option c; bd_6502kern-7cg). Slice 4 puts a window under the menu
bar, so closing a drop-down can no longer repaint its cells from the desktop pattern. Opening one saves what
its cells show into the spare sets instead: the k-th band it touches into set 9 + k, each covered cell's 16
glyph bytes at the glyph code it has in its own band's set, through the same unrolled bounce and 128-byte
buffer, and the cells' colours in that set's tail as a dialog's are. No band is switched (`BAND_SET` is never
written) and the menu is drawn in place as before. Closing copies the glyphs and colours back, then unlights
the title; a drop-down starts at row 1, so it never covers the bar. A menu and a dialog are never open
together (the menu closes before an item's routine runs), so the menu borrows the dialog's spare sets, copy
buffer and state bytes and adds no state of its own; a drop-down of more than 20 items, which would touch more
than seven bands, is refused. Measured in "Slice 0 measurements", beside the menu row.

### Proportional fonts

GEOS fonts are strips. `curIndexTable` holds, per character, an offset in bits into one wide bitmap
(`cardDataPntr`), `curSetWidth` is the strip's width in bytes and `baselineOffset` locates the baseline
(`geossym.inc`). The data in `bswfont/bswfont.s` (header comment: "System font BSW/9") begins with a header
and then a table of increasing 16-bit offsets (`$0005`, `$0007`, `$000b`, ...), consistent with that
layout. The drawing code shifts a source column into place with chains of `lsr` (`fonts3.s`, labels `c7`
to `c0` and the wider `e7` to `e0`); only its head was read.

**Decision.** Adapt the data format and rewrite the drawing. The strip suits a 1-bit plane with a byte
stride. In MFC the rows are 16-byte glyphs in tile order, so the inner loop (take the character's columns,
shift to the pen's bit offset, merge with the byte already there) is the same arithmetic with a different
destination, and it is where part 1's 1,600-cycles-a-character figure comes from. Fonts live on disk and
load into user RAM at start (a strip is a few hundred bytes), as part 1 said. The BSW font data itself is
not used by default; a new font is. It is a candidate for conversion if the licence plan below is
followed. About 1.5 KB of module code (**estimate**).

### Processes and timers

GEOS has a table of up to 20 processes (`_InitProcesses` header comment). `_InitProcesses`
(`process1.s`) takes a table of `routine, interval` word pairs and marks every entry frozen.
`_ProcessTimers` (`process2.s`), called each interrupt, decrements every unfrozen counter and sets
`SET_RUNABLE` when one reaches zero. `_ExecuteProcesses`, from the main loop, calls each runnable routine
through `r0`. Sleep and delays (`process3c.s`) pop the caller's return address into a delay table so that
execution resumes after an interval.

**Adopt, adapted** (built in slice 7, bd_6502kern-8mp; the clock included, 305 bytes). It is plain table code
with no hardware in it. The screen-saver block at the end of `_ProcessTimers`, which `process2.s` wraps in
`.ifdef wheels_screensaver` (line 64), belongs to the Wheels build and is left out. The time base is the frame,
60 a second: `_ProcessTimers`' part (`GUI_PROC_TICK`) runs in the last band's interrupt, and
`_ExecuteProcesses`' part (`GUI_PROCS_RUN`) in the main loop's pass and the dialog's.

*The table.* **Four processes** (`PROC_MAX`), not GEOS's 20: the state page has no room for more. An entry is 3
bytes, a routine (word) and an interval in frames (byte, 1 to 255, so at most 4.25 seconds); an interval of 0 is an
unused entry. All four entries are always there. The table is constant data, in ROM for DESK (`DESK_PROCS`), and
`GUI_PROC_INIT` takes its address in A/X. The state is 13 bytes: a count and an interval byte a process, and for all
of them a due, a frozen and a pending byte, a bit a process, and the table's address (question 1's state page table
has the addresses). One bit byte for each flag lets `TSB` and `TRB` change a process's bit in one instruction, so
the interrupt and the main loop cannot lose each other's marks.

*What it does.*

- `GUI_PROC_INIT` freezes everything, then copies the intervals and leaves the used entries pending. The next pass
  starts them: each runs at once, and then every interval. DESK's first pass comes after its window is drawn, so no
  process runs, or is counted, before that.
- A process that comes due again before the main loop has run it runs once, not twice.
- A frozen process is neither counted nor run. `TSB PROC_FROZEN` with its bit freezes it, and `TRB` lets it go on.
- The table has no zero page of its own. `GUI_PROCS_RUN` borrows the menu table pointer and calls through a word of
  the state page.
- A routine may use what a click's routine may, but it can run while a menu or a dialog is open, so it must leave
  their state alone.

*The clock* (`GUI_CLOCK`) is DESK's first process, every 30 frames. It latches the RTC and, if the hour or the minute
is not the one shown, clears cells 74-79 of row 0 and draws `HH:MM`, 24-hour, in the bar's colours. A drop-down starts
at row 1 and DESK's dialog is centred, so neither covers it. A dialog that touched rows 0-2 would be a problem: a
minute that changed under it would be drawn in the band's spare copy, and be lost at the close until the next one.
DESK has no such dialog.

*The caret* (`GUI_CARET`, bd_6502kern-kd4) is the second, of a dialog's text field: every 30 frames it flips the caret's
12 pixels, so the caret is shown for 30 frames and hidden for 30. It runs only while a dialog with a field is open. Its interval
in `DESK_PROCS` is 0, so `GUI_PROC_INIT` leaves it frozen and not pending, and start-up neither counts nor runs it (ruling
193). The open draws the field with its caret shown, sets the interval and the count and clears the `PROC_FROZEN` bit
(`FLD_START`); the close sets the bit again before it puts the screen back (`FLD_CLOSE`). A key that changes the text
redraws the field with the caret shown and starts the 30 frames again. The process draws through `GUI_MAP`, which while the
dialog is open gives the spare sets that show, so the close throws its pixels away with the rest of the dialog.

*Whose they are.* The clock, the caret's blink and the table are DESK's only (ruling 182). `GUI_OPEN` leaves every process
frozen and clears `PROC_TBL`'s high byte, and `FLD_START` starts the caret only when `PROC_TBL` is `DESK_PROCS`. So a
program's display has no clock and no running process, and in a program's dialog the field's caret is shown but does not
blink. The entry table has no slot for processes. Sleep and delays are not built.

### Desktop and file manager

GEOS's desktop, *deskTop*, is a separate application (`README.md` calls it the default shell, "a file
manager and application launcher"); its source is **not in mist64/geos**. Nothing of it was read, so how
it lays out icons, tracks selection and handles drag is **unverified** and nothing is taken from it.
**Drop** it as a source. The MFC desktop is a new design (question 5). It borrows only the shape: a
window of icons with names under them, a menu bar, double-click to open, and one level of folders, which
matches MFC drawers.

`load/deskacc.s` (`LdDeskAcc`) swaps the running application out so a desk accessory can run. MFC has no
RAM expansion or swap area, so **drop** desk accessories. `time/time1.s` reads the C64's CIA clock;
**drop**, the RTC and jiffy counter replace it.

### Memory layout against `architecture.md`

| GEOS (`README.md`; the addresses from `inc/geossym.inc`, lines 121-124, and `OS_VARS_LGH` from `inc/const.inc`) | MFC (`architecture.md`) |
|---|---|
| `$0400-$5FFF` application RAM (`APP_RAM`) | `$0800-$87FF`, 32 KB, the application's but for the font at `$7000-$77FF` while the toolkit is open (question 6) |
| `$6000` second bitmap, 8,000 bytes (`BACK_SCR_BASE`) | none: the spare font sets are the back store (above) |
| `$7900` print buffer (`PRINTBASE`) | out of scope (no printing) |
| `$8000-$84FF` OS variables and disk buffers (`OS_VARS`, `OS_VARS_LGH` = `$0500`) | state in `$0400-$07FF` (1,024 B); the DOS keeps its own state in page 3 and up |
| `$9000-$FFFF` kernel, bitmap at `$A000` | toolkit in module bank 2 (16 KB ROM); kernel BIOS at `$F000-$FFFF` |
| zero page: `r0-r15` plus about `$22-$3F` and `a0-a9` (`geossym.inc`) | 22 bytes, `$45-$5A` |

**Zero page, with the correction above.** 22 bytes, **proposed** allocation: source, destination and
pattern pointers (6), pen x and y (4), width, height and loop counters (4), a font pointer (2), the
process dispatch word (2), the raster handler's scratch (2), two spare. Cold data goes in the state page
and is addressed absolute (4 cycles instead of 3, one byte more per instruction). GEOS's `r0-r15`, 32
bytes of general registers, is dropped: it is what makes the GEOS calling convention easy, and it does not
fit.

**State page budget** (`$0400-$07FF`, 1,024 bytes, **estimate**): pointer and flags 24, menu stack and
records 64, window records 8 x 16 = 128, band-to-set table 16, directory page of 24 entries x 16 bytes =
384, dirty rectangles 32, process table 13 and the clock 2 (as built, for 4 processes; "Processes and
timers"), the font-set copy buffer 128. What was built also keeps the open dialog's state here, and leaves 251
bytes free (question 1's state page table). The blit ramp (240 bytes) is in the module's ROM.

## Question 4: Kernel ABI

### Existing `$FF00` routines the GUI uses

| Entry | Address | Used for |
|---|---|---|
| `K_GET_KEYSTROKE` | `$FF09` | keyboard events and text fields (non-blocking, case preserved) |
| `K_SET_ATTR` | `$FF2D` | the colour latch that `VREG_CHAR` writes apply |
| `K_SOUND_TONE`, `K_SOUND_OFF` | `$FF33`, `$FF36` | click and error tones, honouring `SOUND_ENABLE` |
| `K_GET_JIFFIES` | `$FF39` | the double-click interval |
| `K_WAIT_FRAME` | `$FF42` | the main loop's pacing |
| `K_RASTER_IRQ` | `$FF45` | the band handler; quit calls it with 0 |

The DOS ABI at `$AF00` (the `DOSJUMP` table in `dos.asm`, listed in `architecture.md` ("DOS jump table"), `cc65_to_prg.md` and
`programs/common/mfc.inc`) supplies `FS_OPEN`, `FS_GETB`, `FS_PUTB`, `FS_CLOSE`, `FS_DIR_FIRST`,
`FS_DIR_NEXT`, `FS_DELETE`, `FS_RENAME` and `DOS_WARM`. Question 5 uses them.

Existing and **not** used: `K_PRINT_CHAR`, `K_PRINT_MESSAGE`, `K_PRINT_NEWLINE`, `K_READ_LINE` (the cell
plane holds glyph indices of the pixel plane, so text output would corrupt it). `K_PRINT_DEC` (`$FF27`)
is unusable for the same reason: it builds the digits on the stack and emits them through `PRINT_CHAR`.
`K_DEC_STR` below fills that gap. `K_CLEAR_SCREEN` (`$FF0C`) is not called while the GUI runs; its routine,
`CLEAR_SCREEN`, is what puts the text screen back on the way out, called by `K_RETURN_MODULE` on quit and
by the NMI addition on STOP (part 1).

### Kernel ROM free space

**1,209 bytes, found from the linker map.** `cmake-build-debug/kernel/kernel.map` (a `dev` preset build
of this tree) reports `CODE` at `$F000-$F946`, size `$0947` = 2,375 bytes. `src/kernel/memory.cfg` puts
`IORESV` at `$FE00`, so `CODE` may grow to `$FDFF`: `$FE00 - $F947 = $04B9` = **1,209 bytes**. The jump
table is separate: `JUMPS` is `$FF00-$FF47` (72 bytes, 24 entries) and `VECS` starts at `$FFFA`, so
`$FF48-$FFF9` is 178 bytes, **59 more 3-byte slots**. The roughly 2.0 KB in `architecture.md` is stale
(finding 1).

### Proposed new entries (one related set, moving together)

Six entries, an NMI change and one RESET line, all **proposed**, at the next free slots. A rectangle is four bytes in a
parameter block, not registers, because a rectangle has four coordinates and the 6502 has three
registers.

| Entry | Addr | In | Out | ROM cost | Fits (of 1,209) | Why the kernel, not the module |
|---|---|---|---|---|---|---|
| `K_PTR_POLL` | `$FF48` | none | pointer state updated, sprite 16 moved | 190 B | yes | any program wants "the pointer"; one model for mouse and keyboard; it owns the capture bit, which STOP must release |
| `K_PTR_SHOW` | `$FF4B` | A = 0 hide, else show | sprite 16 on or off; capture bit set or clear | 40 B | yes | same set |
| `K_CELL_FILL` | `$FF4E` | A = glyph, X = attribute; rectangle in the block | cell and colour planes filled | 100 B | yes | `programs/common/glue/vic_write.s` exports only single-cell writes (`_vaddr`, `_vputc`, `_vattr`, `_vputcolor`), so every program that fills a rectangle writes its own loop around them; one ROM loop serves all |
| `K_CELL_BLIT` | `$FF51` | source in `JUMP_VECTOR` (`$18-$19`); X = 0 glyphs, 1 colours; rectangle in the block | a w x h block copied into the plane | 95 B | yes | same |
| `K_FONT_PUT` | `$FF54` | A/X = font byte index; source in `JUMP_VECTOR`; Y = glyph count | glyphs copied into soft-font RAM | 50 B | yes | the glue has `vfseek/vfwrite` (`font.s`); this is the loop form every soft-font program needs |
| `K_DEC_STR` | `$FF57` | A/X = pointer to a 32-bit value; destination in `MON_MSG_PTR` (`$16-$17`) | NUL-terminated decimal digits; Y = length | 51 B | yes | `K_PRINT_DEC` cannot serve a pixel display; this shares its divide (`DIV10_32`) and workspace |
| NMI additions | none | none | none | 15 B | yes | the NMI path is kernel code, and the GUI's bank is about to be unmapped |
| RESET addition | none | none | none | 3 B | yes | `GUI_RETURN` is outside the range RESET clears |

State goes in `$02E9-$02FF` (`architecture.md`: "leftover system-variable space", 23 bytes). **Proposed**:
`PTR_X` (2), `PTR_Y` (2), `PTR_BTN` (1), `PTR_RAMP` (1), `PTR_FLAGS` (1) = 7 bytes at `$02E9-$02EF`; the
rectangle block `CELL_X`, `CELL_Y`, `CELL_W`, `CELL_H` = 4 bytes at `$02F0-$02F3`; `GUI_RETURN` (question
5) = 1 byte at `$02F4`. That is 12 of 23, 11 left.

**ROM cost arithmetic** (**estimate**: instruction byte counts; nothing was assembled).

- `K_PTR_POLL`: capture test (`LDA abs` 3, `AND #` 2, `BEQ` 2) = 7. Mouse path: five (`LDA abs` + `STA abs`)
  = 5 x 6 = 30, plus a branch 2 = 32. Keyboard path: ramp 18, two axes x (16-bit step 22 + clamp 14) = 72,
  button map 12, misc 8 = 110. Sprite write: two plain stores 12, two read-modify-writes 20, `RTS` 1 = 33.
  Total 7 + 32 + 110 + 33 + 8 for prologue and epilogue = **190**.
- `K_PTR_SHOW`: six record stores of about 5 bytes plus the capture store of 5 = **40**.
- `K_CELL_FILL`: cell index `y x 80` (80 = 64 + 16, as `COMPUTE_CELL` does) 28; per row: set the address
  twice 24, two width loops 16, step 80 cells 12, row counter 6, prologue 14 = **100**.
- `K_CELL_BLIT`: the same walk with one `(ptr),Y` pass and `STA VREG_CHAR,X` (`VREG_CHAR` is `$FE2F` and
  `VREG_COLOR` `$FE30`, adjacent, so X selects the plane for free): 28 + 12 + 10 + 12 + 12 + 6 + 15 = **95**.
- `K_FONT_PUT`: set the index 12, 16-byte inner loop 12, advance the pointer 12, glyph counter 6, set-up 8 =
  **50**.
- `K_DEC_STR`: cannot share `PRINT_DEC`'s digit loop. `PRINT_DEC` pushes the digits on the hardware stack
  (`PHA` in its `@gen` loop) and pops them to print, so a subroutine that generated them would return with
  them under its own return address; sharing would mean rewriting both around a buffer. A standalone
  routine that shares only `DIV10_32` and the `$35-$39` workspace: point at and copy the value (`STA`/`STX
  JUMP_VECTOR` 4, `LDY #0` 2, a 4-byte copy loop 10) 16, `STZ DEC32_CNT` 2, the generate loop (`JSR
  DIV10_32`, `ORA #'0'`, `PHA`, `INC`, the four-byte zero test, `BNE`) 18, the pop loop into
  `(MON_MSG_PTR),Y` 10, the terminator 4, `RTS` 1 = **51**.
- NMI: `LDA #0 / TAX / JSR RASTER_IRQ` 6 (disables the raster interrupt, as part 1 required), `JSR
  CLEAR_SCREEN` 3 (ROM font, set 0, sprites off, default colours and a homed cursor, so the monitor is
  readable; it runs after the raster is off, so no band handler can race its `VREG_CMD_PARAM` write), `STZ
  MOUSE_CTL` 3 (releases capture so the host cursor returns), `STZ GUI_RETURN` 3 = **15**. The clear
  happens on every STOP, not only under the GUI, so a break from any program now lands the monitor on a
  blank screen; testing the capture bit first (`LDA MOUSE_CTL` / `BEQ`, 5 B) would keep today's behaviour
  for other programs, if that is wanted.
- RESET: `STZ GUI_RETURN` 3 = **3**. RESET clears only `$0200-$02E9` (the `CLEAR_MON_VAR_LOOP` in
  `kernel.asm`, `LDX #$EA`), so without it a flag left set before a reset would make the `DOS_WARM` hook
  (question 5) relaunch `DESK` after the next program quits. (Raising the loop's count from `$EA` to `$F5`
  would clear `$02E9-$02F4` for no bytes; either works, and the budget counts the explicit store.)

**Total 544 bytes of 1,209 free (45%), leaving 665.** The arithmetic: 190 + 40 + 100 + 95 + 50 + 51 + 15 +
3 = 544. The six jump slots take 18 of 178 bytes. **It fits**,
with the whole set promoted together. The set depends on the mouse device of part 1 (proposed
`$FED5-$FEDB`): `K_PTR_POLL`'s mouse path is five loads from it. Without that device the 32-byte mouse
path drops out and the keyboard path alone works.

### Primitives that stay private to the module

| Primitive | Why private |
|---|---|
| Tile mapper and band table | exists only because of the glyph-tiled model; no other program draws a 640x400 plane |
| Pixel fills, lines, pattern fills, frames | built on the tile mapper; 1.8 KB, which the kernel does not have room for |
| Proportional text renderer | 1.5 KB, same reason |
| Menus, dialogs, window records, process table | policy rather than mechanism, and large; the DOS and monitor have no use for them |
| Event flags and vectors | a few bytes of the module's state; the kernel keyboard buffer is the queue |
| Directory view and icon cache | desktop policy |

The test: a primitive is promoted only if a program that does not link the GUI could use it, it is small,
and its state fits the 23 free bytes. The pointer, cell and font routines pass. The rest fail at least one.

### DOS-side changes (outside the kernel ABI)

Three additions to the DOS ROM, all shipped; none touches the kernel ROM.

- The `DOS_WARM` hook (question 5), shipped in DOS 1.28: 30 bytes (20 of code and the 10-byte `"/DESK.PRG"` string), plus the 3-byte `STZ MODULE_BANK` that DOS 1.26 already carries on `DOS_WARM` entry.
- `FS_CHDIR`, shipped in DOS 1.27, appended to the DOS ABI at `$AF24` (the table ended at `$AF23`): about
  30 bytes (`_DOS_DO_OPEN` less its shell argument parsing). Shipped with it: `mfc.inc` exports
  `DOS_CWD_NAME` and the `DOS_ENTRY` field offsets.
- `FS_NEWDRAWER` at `$AF27` and `FS_DROPDRAWER` at `$AF2A`, shipped in DOS 1.29 (the table now ends at
  `$AF2C`): 73 bytes, 67 of code and 6 of table, against an estimate of about 40. The work moved out of the
  shell's `NEWDRAWER` and `DROPDRAWER`, which now call it; the growth is the reason codes and the shell's
  table from code to message. Shipped with it: `mfc.inc` exports the six `FS_E_*` codes and `DOS_PTR2`.

The three together are 136 bytes. With DOS 1.29, `dos.map` (map) gives `CODE` `$8800-$AAB5` (`$22B6`) and
`DOSJUMP` sits at `$AF00`, so `$AF00 - $AAB6 = $044A` = **1,098 bytes** free.

## Question 5: Filesystem integration

### How the desktop reads a directory

`FS_DIR_FIRST` and `FS_DIR_NEXT` each return carry clear with the next entry in `DOS_ENTRY` (32 bytes,
name in the first 11), or carry set at the end. They share **one cursor** with `FS_OPEN`: `_FS_OPEN` calls
`_FS_DIR_FIRST_TGT` itself, and `programs/common/glue/dir.s` documents the consequence. So the desktop
works in two passes and never interleaves them.

1. **Enumerate.** `FS_DIR_FIRST`, then `FS_DIR_NEXT` until carry set, copying from `DOS_ENTRY` into a
   16-byte record (11 name, 1 attribute, 3 size, 1 spare). A page holds 24 records, 384 bytes of the state
   page. A larger directory re-enumerates and skips the first 24 x k entries.
2. **Decorate.** For each `.PRG` record, `FS_OPEN` it, read the first 96 bytes with `FS_GETB` (the GUI
   header, question 6) into the dialog copy buffer (`DLG_BUF`, free while no menu or dialog is open), draw
   the icon and name from there, then `FS_CLOSE`. No icon is kept in RAM.

The decorate pass (`WIN_DECORATE`, bd_6502kern-kra) starts once the window is drawn whole with default icons
and 8.3 names (ruling 157). It skips a file under 96 bytes without opening it, and changes a slot only for
the `"GUI"` magic, version 1 and a 2 x 2 icon. The display name replaces the 8.3 label, cut to the whole
characters that fit the slot's 96 pixels; an empty display name keeps the 8.3 label. A double-click still loads
the file by its 8.3 name. All 96 bytes are read before anything is drawn, so a file for which `FS_GETB` reports the
end of the data inside the header keeps the default icon and its 8.3 name. No other damage is detected.

**A click made during the fill is not lost** (bd_6502kern-ijl). The main loop does the pass a file at a time
(`WIN_FILL_STEP`) and looks for a press after each one, with no file open, so a click then does what it does at
any time:

- A double-click on a `.PRG` launches it, and the fill is abandoned.
- A double-click on a drawer, or a click on the close box, shows the other directory, whose listing gets a fill
  of its own.
- A click on a menu title drops its menu. The fill stops while the menu is open and resumes when it closes.
  It stops for a dialog too.

A press is still one flag with no queue (question 3), so two presses made while one file is being read count as
one.

**The selection** (slice 8, bd_6502kern-vj4). One press on an icon selects it, and at most one icon is selected. Its
slot's name row, all 12 cells, changes from the window's `$F0` (black on white) to `$0F` (white on black). Only colour
changes, and the icon's own four cells keep theirs: a program's icon has colours of its own that are only in its file, so
DESK could not put them back.

- A press on the icon's 2 x 2 cells or anywhere on the name row selects it, and counts toward a double-click. A
  press on another icon moves the selection.
- A press on the window's empty body, its title row or info line, or outside the window clears it. So does a new
  listing: another drawer, the close box, or the desktop coming back from a program.
- A press on a menu title, or anywhere while a menu or a dialog is open, leaves it as it is.
- A double-click opens a drawer or runs a `.PRG` as before. If that fails, or on any other file, the icon stays
  selected.
- An icon can be selected before the fill reaches it: `WIN_HEADER` redraws the name row's pixels and leaves its
  colours, so the highlight stays.

`SEL_SLOT` (`$0489`) holds the slot, or `$FF`. `GUI_DIR_WINDOW`, where every listing is shown, stores the `$FF`, which
is also the byte's start value and all the selection adds to start-up (6 cycles, ruling 193).

Drawers (the DOS's one level of subdirectories, attribute `$10`) show as folder icons and do not nest.
Entering one calls `FS_CHDIR` (shipped in DOS 1.27); going back calls it with an empty name. On entry the desktop
reads the current drawer's name (`DOS_CWD_NAME`, 9 bytes in `dos.asm`, exported by `mfc.inc` since DOS 1.27) and on quit
restores it with `FS_CHDIR`. That is what "DOS state intact" requires of a program that moves the current
directory.

### Icons

- A **GUI header** (question 6) carries a 2 x 2 cell icon: 4 glyphs x 16 bytes = 64 bytes of pixels and 4
  attribute bytes, 16x32 pixels.
- A plain `.PRG` gets a "program" default. A `.TXT` gets "text" and a `.BAS` "basic". Defaults are small
  glyph sets in the module ROM.
- A drawer gets the folder.

### Launching a `.PRG` and returning

The desktop does **not** call the shell. It loads the program itself, because the shell's loader
(`_DOS_RUN_FILE`) is not in the ABI and never returns: it resets the stack and pushes `DOS_WARM` as the
program's return address (part 1). The desktop's own loader is `GUI_LAUNCH` in bank 2 (slice 5,
bd_6502kern-e6c): `FS_OPEN`, two `FS_GETB` for the load address, the bounds check, the teardown, a store
loop and the `JSR`. A double-click on a `.PRG`'s icon runs it; a double-click on any other file does nothing.

1. Tear the GUI down as quit does (part 1: `K_RASTER_IRQ` with 0, then `kCmdFontReset`), but clear with
   `JSR K_CLEAR_SCREEN` (`$FF0C`) rather than leaving through `K_RETURN_MODULE`, because the desktop
   must stay mapped and keep its stack. The program starts on a text screen in the default colours with
   the cursor home and no handler left pointing into bank 2.
2. Set `GUI_RETURN` (`$02F4`) to 1.
3. `FS_OPEN` the name, read the 2-byte header, stream the body to the load address. The bounds are
   checked first, before step 1 (ruling 144): a body that starts below `$0800` (user RAM's start) or
   would pass `$87FF` (stores above it land in the DOS ROM and are silently discarded) is refused, the
   file closed and the desktop left as it was, `GUI_RETURN` still 0. A body starting exactly at `$0800`
   or ending exactly at `$87FF` runs.
4. `JSR` the load address. Bank 2 stays mapped while the program runs, because a plain program does not touch `MODULE_BANK`.
5. **Return, two cases, both into the desktop's cold start with `GUI_RETURN` 2.** 2 means "returning"
   on both paths (ruling 145). A program that ends in `RTS` returns to the instruction after the `JSR`, in
   bank 2; the loader sets `GUI_RETURN` to 2 and re-enters the cold start (consequence 3 below). Every
   cold start of the desktop clears the flag, so it is set only while a launched program runs and on
   the way back. A program that ends in
   `JMP DOS_WARM`, which is every program using the glue's `QUITDOS` and so most of `programs/`, lands in
   the DOS. `DOS_WARM` itself first writes `MODULE_BANK = 0` (`STZ`, 3 bytes, DOS 1.26), so bank 2 is
   unmapped on entry, on both the hook and the no-hook path. The `DOS_WARM` hook (DOS 1.28), 30
   bytes with its path string, comes after it: if `GUI_RETURN` is non-zero, set it to 2 ("returning") and run
   `"/DESK.PRG"` from root through `_DOS_RUN_FILE`, leaving the current drawer as it is; if that load
   fails, clear the flag and land at `]`. The DESK stub maps bank 2 itself. The desktop starts from cold. The user sees the program quit
   and the desktop reappear.
6. STOP clears `GUI_RETURN` (the NMI line, question 4), so a break into the monitor and `Q` returns to a
   plain `]` prompt rather than starting another desktop. That prompt also has the window back at RAM,
   because `DOS_WARM` unmapped bank 2.

**Without the hook** the desktop still works. An `RTS` program returns to it, and a `QUITDOS` program
returns to `]` with `MODULE_BANK` already 0 (the `DOS_WARM` store), so the next program finds scratch RAM in `$B000-$EFFF`; the user types `DESK`. The hook (DOS 1.28) makes the return seamless.

### The `$0400-$07FF` page: a plain `.PRG` may overwrite it

**Settled: yes, it may, and the desktop is designed to survive it.** The evidence:

- Nothing prevents it. `_DOS_RUN_FILE` stores the body at whatever address the header gives
  (`STA (DOS_PTR),Y`), with no range check, and RAM has no write protection. The catalog's `.cfg` files
  start at `$0800`, but that is a convention.
- `architecture.md` calls the page scratch for any program that uses neither the monitor snapshot nor the
  assembler. A program that uses it is within its rights.

Consequences:

1. The desktop assumes the page is **destroyed** by any launch and keeps nothing there that must outlive it.
2. State that must survive is outside the page. The current drawer the DOS already holds
   (`DOS_CWD_CLUS`, `DOS_CWD_NAME`), and so the desktop comes back on the drawer the program was launched
   from. `GUI_RETURN` is in the kernel variables. `START_NAME`, the drawer the desktop first started in
   (which File > Quit restores), is page 2's `$02F5-$02FD` (ruling 144), above the range RESET and STOP
   clear (`$0200-$02F4`). The cold-start rule: entered with `GUI_RETURN` 2, the desktop keeps
   `START_NAME` and clears the flag; entered with any other value, it saves `START_NAME` fresh from
   `DOS_CWD_NAME` and the flag is 0. So after STOP or RESET, typing `DESK` saves it fresh.
3. After any return the desktop rebuilds from the DOS and the disk: re-enumerate, reload the icons,
   redraw. The cost is unmeasured. A rough bound: 24 icons x 96 header bytes at an assumed 40 cycles a byte
   is 92,160 cycles = 23 ms, plus the directory walks and `FS_OPEN`'s own scan per file, whose cost is not
   known. Slice 5 times it ("Slice 0 measurements", the return row; no budget this slice). Selection and
   window position are lost; that is accepted.
4. The `DESK` stub is entered once and never returned to (part 1), and every re-entry loads it from disk
   again, so a program that overwrites `$0800` breaks nothing.
5. A **GUI-aware** application (question 6) declares in its header that it leaves `$0400-$07FF` alone. For
   those the desktop could keep its state and resume without a rebuild. That is an optimisation for later,
   not part of the first slices.

### Writing and managing files

The file menu (rename, delete, new drawer, copy) uses the existing calls. `FS_DELETE` and `FS_RENAME`
(`A/X` = old name, `DOS_PTR2` = new) are in the DOS ABI, and `mfc.inc` names both the entry and
`DOS_PTR2` (`$3E-$3F`). COPY has no ABI entry (it is a shell command that
reads the source into user RAM and writes it out), so the desktop does the same with `FS_OPEN`, `FS_GETB`
and `FS_PUTB` in a loop, within the 32 KB limit, and reports `FILE TOO BIG` as the shell does. New drawer
is `FS_NEWDRAWER` and deleting an empty drawer is `FS_DROPDRAWER` (DOS 1.29). Both work only from root, and
a refusal gives its reason in A, so the desktop can say which it was. Slice 8 (question 7)
builds the file menu. It also needs a selection to act on, which
a single press makes ("The selection", above). Copying between drawers is left for later: slice 8's copy is a
duplicate under a new name in the same drawer. Nothing it writes is
a format the DOS cannot read back, so a disk edited on the desktop mounts on the host like any other.

## Question 6: Application model

### What a GUI application is

**A `.PRG` with a GUI header, linked against a thin cc65 library.**

- *The header* is data in the file. The desktop reads it, without running the program, to draw the icon
  and decide how to launch it.
- *The library*, `libmfcgui`, is the application-side call layer: C wrappers to open the toolkit, show a
  dialog, show a menu bar, run the event loop, quit it and close (`programs/common/mfcgui.h`), built on the pattern of `libmfcglue`
  (`docs/cc65_to_prg.md`).

Rejected: **a header alone**, because every application would hand-write the call sequence into bank 2;
**a library alone**, because the desktop could not show an icon or tell a GUI program from a text one
without running it; **a ROM module** (like BASIC), because ROM banks are fixed at build time and the point
of a `.PRG` is that it loads from disk.

### The file layout

Offsets are into the `.PRG` file as stored (the first two bytes are the load address that `mkprg` adds).

```
offset  size  meaning
0       2     load address ($0800, as for every program; added by mkprg)
2       3     JMP to the real entry
5       3     "GUI" magic
8       1     format version (1)
9       1     flags: bit 0 leaves $0400-$07FF alone; bit 1 needs the pointer device;
                     bit 2 standalone (maps bank 2 itself when launched from ]); rest zero
10      1     icon width in cells (2)
11      1     icon height in cells (2)
12      4     icon attributes, one per cell
16      64    icon glyphs, 16 bytes each, row-major
80      16    display name, NUL padded
96      ...   code
```

The header is 96 bytes; the desktop reads those 96 bytes with `FS_GETB`. This follows the idea of the GEOS
file header, an icon and a type carried in the file (`O_GHIC_WIDTH`, `O_GHIC_HEIGHT`, `O_GHIC_PIC`,
`O_GHGEOS_TYPE` in `const.inc`). It is a **rewrite** with a smaller layout, since GEOS's header is a
separate record and MFC's FAT16 has no such record. A file with no `"GUI"` at offset 5 is a plain program.

### Entering and leaving the toolkit

The toolkit's entry table is the first bytes of module bank 2: 3-byte `JMP`s from `$B000`, built in slice 6
(bd_6502kern-wgh). The addresses are the contract, and new entries go at the end. `programs/common/mfc.inc`
names the slots, every reason code and `MODULE_BANK`; the `gui_abi` test
(`tests/scripts/check_gui_abi.cmake`) fails if any of them differs from the built module, or if a code's
C name in `programs/common/mfcgui.h` differs from `mfc.inc`.

| Address | Name | In | Out |
|---|---|---|---|
| `$B000` | `GUI_DESKTOP` | none | The desktop itself, as `DESK.PRG` starts it. It does not return |
| `$B003` | `GUI_OPEN` | none | Carry clear: the plain desktop shows (no menu bar, window or icons), with the pointer on it and the nine bands running. Carry set: `SYSTEM/DESK.FNT` is missing or not a font, and the text screen, the bands and the font sets are as they were |
| `$B006` | `GUI_CLOSE` | none | The raster interrupt off, the pointer hidden and the mouse released, CP437 in every font set, and the text screen cleared in the default colours with the cursor home |
| `$B009` | `GUI_DIALOG` | A/X = the address (low/high) of a dialog table (question 3, "Dialogs") in RAM | Carry clear: A = `DLG_R_OK` or `DLG_R_CANCEL`, the button clicked, or the one with the focus when Return was pressed: the default's (`DB_DEFAULT`'s; without one OK, or Cancel in a dialog with no OK button) until Tab moves it. A text field's buffer holds the text as typed; its caret does not blink in a program's dialog. Carry set: A = the reason it was refused (`DLG_E_*`), with nothing changed |
| `$B00C` | `GUI_SHOW_BAR` | A/X = the address (low/high) of a menu bar table (question 3, "Menus") in RAM | Carry clear, A = 0: the bar is drawn and coloured on row 0. Carry set: A = the reason it was refused (`MENU_E_*`), with nothing changed |
| `$B00F` | `GUI_RUN` | none | The event loop, the desktop's own: a press drops a title's menu or runs an item's routine, with the menu closed first. It returns once a routine has called `GUI_END_RUN` |
| `$B012` | `GUI_END_RUN` | none | `GUI_RUN` returns when the routine calling this returns |

| Entry | Registers | Zero page written |
|---|---|---|
| `GUI_OPEN` | A, X, Y | `$18-$1D`, `$33-$34` (`RASTER_VEC`), `$3A-$3F` (the DOS, reading the font), `$45-$5A` |
| `GUI_CLOSE` | A, X, Y | `$1A-$1D`, `$33-$34` |
| `GUI_SHOW_BAR` | A, X, Y | `$18-$1D` (`JUMP_VECTOR` and the kernel's cell scratch, in colouring the bar), `$45-$5A` |
| `GUI_RUN` | A, X, Y | `$18-$1D` (as `GUI_SHOW_BAR`, in colouring a title and its items), `$45-$5A`; `$1F` and `$21-$22` (the kernel's pager bytes, which reading a Return clears); and whatever the routines it runs write |
| `GUI_END_RUN` | A | none |
| `GUI_DIALOG` | A, X, Y | `$45-$5A`; `$1F` and `$21-$22` (the kernel's pager bytes, which reading a Return clears). Not `$18-$1D`: it writes its colours itself, not through the kernel |

A program uses it like this. The bank it found matters: from `]` that is 0, but under the desktop it is 2, and
a program that returns there with 0 mapped returns into RAM.

```
        LDA MODULE_BANK
        PHA                     ; the bank it found
        LDA #2
        STA MODULE_BANK         ; the toolkit
        JSR GUI_OPEN
        BCS @out                ; no font file: still the text screen
        LDA #<table
        LDX #>table
        JSR GUI_DIALOG          ; A = the button
        JSR GUI_CLOSE
@out:   PLA
        STA MODULE_BANK         ; the caller's to restore: bank 2 cannot unmap itself
```

What a program must keep to:

- **It leaves `$7000-$77FF` alone while the toolkit is open.** The toolkit keeps its font there (`FONT_RAM`),
  and it is the only part of `$0800-$87FF` that open, dialog and close write. A GUI program therefore has
  **26 KB, `$0800-$6FFF`** (26,624 bytes), for its header, code, data and BSS. The shared linker config,
  `programs/common/gui/mfcgui.cfg`, ends `MAIN` at `$6FFF`, so a program that passes it fails to link
  instead of having its end overwritten by the font when it opens the toolkit. The config also ends cc65's
  heap at `$7000` (its `__STACKSIZE__` spans `$7000` to the stack's top at `$8700`), so `malloc` returns
  nothing at or above `$7000`.
- **Its C stack must stay under 2 KB, `$7F00-$86FF`.** The stack grows down from `$8700`, and nothing checks it:
  the config's `__STACKSIZE__` of `$1700` only ends the heap at `$7000`, and does not stop the stack growing
  below `$7F00` and into the toolkit's font.
- **`$0400-$07FF` belongs to the toolkit while it is open**, so the program must not use that page, and
  does not expect its own data there to survive: open overwrites it.
- **It calls close (`gui_close`) before it exits.** Otherwise the bands and the raster handler are left
  running.
- **Bank 2 stays mapped from open to close**, because the band handler is in it and runs every frame. For the
  same reason interrupts stay on: the bands, the pointer and the dialog's loop need them.
- `GUI_DIALOG`, `GUI_SHOW_BAR` and `GUI_RUN` are called only between an open that returned carry clear and
  the close.
- It does not open again before it closes.
- Open reads a file, so the program has none open when it calls it. It also takes all sixteen font sets,
  sprite 16 and sprite pattern slot 0, and close does not put a program's own back.

Open and close do not touch `START_NAME` or `GUI_RETURN`. Those are the desktop's: they bring it back, on its
drawer, when a program it launched ends, by RTS or by `JMP DOS_WARM`. STOP while the toolkit is open lands in a
readable monitor, as it does from the desktop, because open shows the pointer before it installs the band
handler.

The library's `gui_open` wraps this: it maps bank 2, checks the module's identity block at `$EFF0`
(`"MFC"` plus the name) and calls `GUI_OPEN`. It returns 0, or non-zero when there is no GUI ROM or no
font, with `MODULE_BANK` as it was. Its `gui_close` calls `GUI_CLOSE` and restores the bank it found, and is
called only after a `gui_open` that returned 0. `gui_dialog` returns the button clicked, `GUI_OK` or
`GUI_CANCEL`, or the `GUI_E_*` reason the table was refused; a button runs no routine. `gui_menubar`,
`gui_run` and `gui_quit` call `GUI_SHOW_BAR`, `GUI_RUN` and `GUI_END_RUN`: an item's routine is a C function
with no arguments, run from inside `gui_run`. A **standalone**
application (flag bit 2) can therefore be started from `]` without the desktop, which is how it is
developed.

### A minimal "hello window"

A dialog described as a data table, the shape of GEOS's `DoDlgBox` description but with no coordinates:
the program says what the dialog contains, and the toolkit sizes, centres and lays it out (question 3,
"Menus and dialog boxes as data tables"). This is `programs/hello/hello.c`, which builds `HELLO.PRG`:

```c
#include "mfcgui.h"

static const GuiDialog hello = {
    GUI_CENTRE,                          /* or GUI_AT(column, row) */
    {
        GUI_TITLE("Hello"),              /* the title row */
        GUI_TEXT("Hello, window"),       /* one line, under the title */
        GUI_BUTTON(GUI_OK),              /* the button row, centred */
        GUI_END
    }
};

void main(void)
{
    if (gui_open() != 0) return;         /* no GUI ROM, or no font */
    gui_dialog(&hello);                  /* returns the button clicked */
    gui_close();                         /* text screen, and the bank as found */
}
```

and the header it ships under, `programs/hello/hello_hdr.s` (`mkprg` adds the load address, which makes the
first 96 bytes of the file):

```
.import __STARTUP_RUN__                 ; crt0's entry

.segment "GUIHDR"
        jmp     __STARTUP_RUN__
        .byte   "GUI", 1, %00000100     ; magic, version, flags: standalone
        .byte   2, 2                    ; icon: 2 x 2 cells
        .byte   $0F, $0F, $0F, $0F      ; attributes
        ; The icon, a window saying "Hi": four 8x16 cells, row-major.
        .byte   $00,$00,$00,$00,$7F,$7F,$7F,$7F,$7F,$40,$40,$40,$40,$40,$40,$59
        .byte   $00,$00,$00,$00,$FE,$FE,$FE,$FE,$FE,$02,$02,$02,$02,$02,$02,$9A
        .byte   $59,$59,$59,$5F,$5F,$59,$59,$59,$40,$40,$40,$7F,$00,$00,$00,$00
        .byte   $82,$9A,$9A,$9A,$9A,$9A,$9A,$9A,$02,$02,$02,$FE,$00,$00,$00,$00
        .byte   "HELLO", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0    ; display name, 16
```

![The hello window, centred (mockup drawn before the 2026-12-13 revision, at 26 cells by 7 rows)](images/gui/4-hello-window.png)

The toolkit lays it out by the dialog rules in question 3: the title row, a blank row, the text, a
blank row, the button row and a blank row make 6 rows. The width is the wider of the text line and the
8-cell button, plus two cells each side, in whole cells. It is then centred, rounded to the cell grid.
Everything lands on the grid (question 1) because the toolkit, not the program, chose it. The mockup
shows the same parts at an earlier, hand-picked size.

The build is a catalog entry (`programs/catalog.txt`: `sources`, `config`, `include`, `program`), with the
standard `$0800` start and the C stack at `$8700`, but with **the GUI `.cfg`**,
`programs/common/gui/mfcgui.cfg`, which `libmfcgui` ships and every GUI application shares. The header has
to be the first bytes of the image, and the standard configs (`programs/edit/edit.cfg` and the rest, based
on cc65's `none.cfg`) start `MAIN` with the `STARTUP` segment, where crt0 puts its entry. The GUI config
puts a `GUIHDR` segment ahead of it and marks `STARTUP` `define = yes`, so the header's `JMP` can name
`__STARTUP_RUN__`, crt0's entry. It also ends `MAIN` at `$6FFF`, for the 26 KB limit above.
`cc65_to_prg.md`, "Writing a GUI program", is the how-to.

## Question 7: Phasing

Every slice is demonstrable alone. Sizes are **estimates**: lines of new C++ or assembly, and bytes of
ROM. Slice 0 is the measurement part 1 asked for, and its code does not merge.

| # | Slice | Demonstrable result | Size |
|---|---|---|---|
| 0 | **Measurement** | A throwaway program times (a) a full 4 KB region redraw through `VREG_FONT_DATA`, (b) the nine-band split's per-frame cost, (c) a 240-glyph band copy into a spare set through a RAM buffer, (d) how often a band switch lands a line late. The numbers replace the part 1 estimates | about 150 lines, not merged; 1 day |
| 1 | **Pointer** | `DESK` runs. The screen becomes a grey desktop pattern in the nine-band framebuffer and a **pointer follows the host mouse**. The keyboard fallback works in the console build | `Mouse` device about 190 lines of C++ plus `tests/test_mouse.cpp` about 120; kernel `K_PTR_POLL`, `K_PTR_SHOW` 230 B; module about 1.8 KB (tile mapper, band handler, fills) |
| 2 | **Menu bar** | A menu bar with proportional text. Clicking a title drops a menu, clicking an item calls its routine, and `Quit` returns to `]` | module about 3 KB (text 1.5 KB, menus 1.2 KB, hit testing and flags); kernel `K_CELL_FILL`, `K_CELL_BLIT`, `K_FONT_PUT` 245 B |
| 3 | **Dialog box** | An OK/Cancel dialog from a data table, drawn over the desktop and removed with the screen intact (the spare-font-set overlay, measured against slice 0) | module about 1.4 KB |
| 4 | **Desktop lists a directory** | A window shows the disk's files and drawers as icons with names. Opening a drawer shows its files, and quitting restores the previous drawer | module about 2.5 KB; `FS_CHDIR` (DOS) about 30 B; `K_DEC_STR` 51 B |
| 5 | **Launch and return** | Double-click a `.PRG`: the screen goes to text, the program runs, and quitting brings the desktop back | loader about 40 B plus teardown, and the 3 B `STZ GUI_RETURN` on quit and on cold start; `GUI_RETURN`, the NMI additions and the RESET line (kernel 18 B); the DOS hook 30 B (after the `STZ MODULE_BANK` that `DOS_WARM` now does on entry, DOS 1.26, so both paths return with the window unmapped) |
| 6 | **Application model** | First, DESK moves to content-only menu and dialog tables, with the toolkit computing layout and refusing tables over its limits (question 3). Then `HELLO.PRG` with the GUI header shows its icon on the desktop and opens its dialog, from the desktop and standalone. **Shipped:** the content-only tables, the entry table at `$B000`, the header's icon and name in the directory window, `libmfcgui` (`gui_open`, `gui_close`, `gui_dialog`, `gui_menubar`, `gui_run`, `gui_quit`) with its linker config and 26 KB limit, and `HELLO.PRG` | layout routines about 600 B (**estimate**), less the geometry they replace; `libmfcgui` about 400 lines of C and assembly (**estimate**); the entry table |
| 7 | **Processes** | The desktop shows a clock from the timer table. **Shipped:** the timer table (4 processes, counted down once a frame, run from the main loop and the dialog's), and DESK's menu bar clock, `HH:MM` in 24 hours | 305 B (adapted from `process1.s`, `process2.s`) |
| 8 | **File menu** | A click selects an icon, which is shown highlighted. The File menu renames the selection, deletes it (after a confirm dialog; a drawer must be empty), duplicates it under a new name in the same drawer, and makes a new drawer. The text field a name is typed in carries the blinking caret, driven by slice 7's timer table (ruling 182). The window re-lists after each, and every refusal (name taken, disk full, `FILE TOO BIG`, drawer not empty) is shown in a dialog | Selection highlighting; a text-field dialog command for names (question 3's "later controls"); `FS_NEWDRAWER` and `FS_DROPDRAWER` appended to the DOS ABI (the shell's `NEWDRAWER` and `DROPDRAWER` aren't in it), a `DOS_VERSION` bump, and `DOS_PTR2` in `mfc.inc`; the duplicate loop on `FS_OPEN`, `FS_GETB` and `FS_PUTB` within 32 KB. Module about 1.5 KB, DOS about 40 B (**estimates**); about 4 beads |

Slices 0 to 2 are the minimum that shows a GUI. The kernel set is **one set**: the brief says a promoted
related set moves together, so the implementation beads land it as a whole with slice 1 and the entries
are ready for the slices after. Each kernel change bumps the kernel version and the DOS change bumps
`DOS_VERSION`, per the repository's convention.

If slice 0 shows that the raster bands or the strided font addressing make a redraw too slow, the fallback
is the character-cell model (option B in question 1). The data tables in questions 3 and 6 survive that
change.

### Slice 0 pass criteria: what "too slow" means

Slice 0 passes or fails against these budgets. They come from how responsive a user interface feels:
about 100 ms reads as instant, and about 1 s still keeps the user's train of thought. The estimate
column is the arithmetic from question 1 and part 2. Times are wall-clock at 4 MHz and 60 Hz, so one
frame is 16.7 ms.

| Operation | Estimate | Budget | Fails if over |
|---|---|---|---|
| Drop a menu (160x112) | 7.8 ms | 100 ms (6 frames) | 100 ms |
| Open a dialog (320x160), including saving what is under it | 22 ms plus the save, about 2 frames | 200 ms | 200 ms |
| Close a dialog (restore the screen) | about 1 frame | 100 ms | 100 ms |
| A 40-character line of proportional text | 16 ms | 50 ms | 50 ms |
| Full-screen redraw (repaint the desktop) | 112 ms | 500 ms | 1 s |
| The nine-band split, as CPU per frame | 1.4% | 5% | 10% |
| Late band switches, idle, with no sound playing | none expected | 0 in 10 s | any repeatable visible glitch |
| Late band switches, with a beep or chime playing | an occasional single line | rare, one line | a glitch visible on every sound |

What a result means:

- **Every budget met:** build option A as designed.
- **A miss within 2x:** tune before changing course: unroll the loops, cut read-modify-writes, and draw
  only dirty rectangles.
- **A miss by more than 2x after tuning,** on menus, dialogs or text, falls back to the character-cell model
  (option B). A miss on full-screen redraws alone does not, because a full redraw is rare: start, quit and
  return from a program.
- **Late band switches that tuning cannot remove** (a visible glitch while idle) point to option C, the bitmap
  mode, rather than B. C has no raster bands, so it removes the problem, and the mapping routine in question 1
  makes it a drop-in replacement.

The estimates sit 5 to 10 times under their budgets, so option A has headroom. The least certain figures are
the read-modify-write costs and the band timing, and those are what slice 0 measures.

### Slice 0 measurements

Measured on the emulated machine with a throwaway program (bd_6502kern-1yr). The program and the
harness are in commit `e1171a04ab94ef005f035be450363c2a023f0536`, which a later commit on the branch deletes them from, so the
merged tree has no code. To reproduce every number below, from that commit:

```
git checkout e1171a04ab94ef005f035be450363c2a023f0536
cmake --preset dev
cmake --build --preset dev --target slice0_measure
(cd cmake-build-debug/bin && ./slice0_measure)
```

**Method.** The five drawing times are wall-clock at 4 MHz and 60 Hz as the pass criteria define them:
the CPU's own cycle counter (`CPU6502::getCycles`, with the clock at `kDefaultClockHz`, 4 MHz) from the
routine's first instruction to its `RTS`, with the nine-band split and the jiffy IRQ running (the real
kernel ROM's `IRQ_HANDLER`, `K_RASTER_IRQ`, and a band handler that sets the font first and the next
compare line after). Cycles become ms at 4,000 cycles a ms and frames at 66,666 cycles (16.7 ms). Each
figure is the minimum and maximum of 8 runs, each starting at a different point in the frame; the
result word uses the maximum. Every drawing routine goes through `VREG_FONT_DATA` in the nine-band
glyph-tiled layout of Question 1 (option A): a cell's 16 bytes are contiguous, a region buffer is in
tile order, and each routine seeks once per cell row (or per band) and then copies. After each routine
the font RAM was compared with the expected result, so the routines do what they say. The shape of each:

- **Menu (160x112):** 20x7 cells, 2,240 bytes from a RAM buffer, 7 seeks, a `LDA (zp),Y` / `STA port` /
  `INY` / `BNE` loop (14 cycles a byte).
- **Dialog open (320x160):** 40x10 cells. Read the 6,400 bytes under it into RAM (`LDA port` / `STA (zp),Y`,
  15 cycles a byte), then draw 6,400 bytes from a RAM buffer.
- **Dialog close:** write the 6,400 saved bytes back, as the menu does.
- **40-character proportional line:** 40 glyphs 3 to 8 pixels wide at pixel positions that advance by each
  glyph's width (so most are not byte-aligned; a glyph that is aligned still does both read-modify-writes).
  Each of 16 pixel rows is two read-modify-writes through the port (seek, read, `AND`, `ORA`, seek, write),
  with the shifts from two 2 KB lookup tables.
- **Full-screen redraw:** all 32,000 bytes, one seek and one copy per band (3,840 bytes; 1,280 for the last)
  from a single 3,840-byte RAM buffer.

**Harness control.** A loop whose count follows from the 65C02 timings, run by the same stepping with
interrupts masked: a nested `DEX`/`BNE` delay measures 5,067 cycles against 5,067 by arithmetic, and a
256-byte `LDA (zp),Y` / `STA port` / `INY` / `BNE` copy measures 3,601 against 3,601 (both +0.000%, inside 1%).

| Operation | Estimate | Budget | Fails if over | Measured (min to max of 8 runs) | Result |
|---|---|---|---|---|---|
| Drop a menu (160x112) | 7.8 ms | 100 ms (6 frames) | 100 ms | 33,694 to 33,743 cycles = 8.42 to 8.44 ms (0.51 frame) | met |
| Drop a menu (160x112) in DESK, saving what it covers into the spare sets, bd_6502kern-7cg (`GUI_OPEN_MENU`: the save, clear, colours and 7 items of proportional text) | about 9 ms for the save on top of the drop (the planner's estimate) | 100 ms (6 frames) | 100 ms | 323,410 to 323,722 cycles = 80.85 to 80.93 ms (4.86 frames); the same drop without the save measured 279,296 cycles = 69.82 ms, so the save is about 44,000 cycles = 11 ms | met |
| Close a menu (160x112) in DESK, restoring what it covered, bd_6502kern-7cg (`GUI_CLOSE_MENU`) | about 9 ms (the planner's estimate) | 100 ms (6 frames) | 100 ms | 44,059 to 44,493 cycles = 11.01 to 11.12 ms (0.67 frame). Both rows: 8 frame phases with the band split and jiffy IRQ running, `MenuSaveTest.A160By112DropAndCloseFitTheirBudgetsFromEightFramePhases` | met |
| Open a dialog (320x160), including saving what is under it | 22 ms plus the save, about 2 frames | 200 ms | 200 ms | 193,153 to 193,382 cycles = 48.29 to 48.35 ms (2.90 frames) | met |
| Close a dialog (restore the screen) | about 1 frame | 100 ms | 100 ms | 94,308 to 94,470 cycles = 23.58 to 23.62 ms (1.42 frames) | met |
| Open a dialog (320x160) over the spare-font-set overlay, slice 3 (4 bands copied) | about 105 ms of copying plus the drawing (Question 3) | 200 ms | 200 ms | 691,733 to 750,065 cycles = 172.93 to 187.52 ms (10.38 to 11.25 frames); the band switch at 685,830 to 744,162 cycles | met |
| Close a dialog (320x160) over the overlay, slice 3 (4 bands switched back) | about 1 frame | 100 ms | 100 ms | 9,974 to 68,314 cycles = 2.49 to 17.08 ms (0.15 to 1.02 frames) | met |
| Open a dialog (320x160) over the overlay, after bd_6502kern-417 (only the 560 glyphs outside the dialog copied, through an unrolled bounce) | slice 3's figure less about 43 ms (the uncovered glyphs only) and 25-42 ms (the unrolled bounce), the PR #25 review's estimate | 200 ms | 200 ms | 442,317 to 500,650 cycles = 110.58 to 125.16 ms (6.63 to 7.51 frames); the band switch at 435,829 to 494,162 cycles | met |
| Close a dialog (320x160) over the overlay, after bd_6502kern-417 (unchanged code) | about 1 frame | 100 ms | 100 ms | 9,981 to 68,315 cycles = 2.50 to 17.08 ms (0.15 to 1.02 frames) | met |
| A 40-character line of proportional text | 16 ms | 50 ms | 50 ms | 104,990 to 105,267 cycles = 26.25 to 26.32 ms (1.58 frames) | met |
| Full-screen redraw (repaint the desktop) | 112 ms | 500 ms | 1 s | 457,604 to 457,767 cycles = 114.40 to 114.44 ms (6.87 frames) | met |
| DESK's entry to the directory window fully drawn, 24-entry root, slice 4, bd_6502kern-ij5 (font load, desktop, bar, pointer, bands, then the enumerate pass, the window and 24 icons with labels and the count) | none (ruling 112 set the budget at the full-redraw row's) | 500 ms | 500 ms | 1,970,580 to 1,971,682 cycles = 492.64 to 492.92 ms (29.6 frames) | met |
| DESK's entry to the window drawn whole with default icons, a drawer of 24 `.PRG` files with GUI headers, slice 6, bd_6502kern-kra (to the entry of `WIN_DECORATE`) | none | 500 ms | 500 ms | 1,819,827 to 1,820,795 cycles = 454.96 to 455.20 ms (27.3 frames), 8 frame phases (bd_6502kern-ijl; 453.91 to 454.19 ms in bd_6502kern-kra) | met |
| From there to the last of the 24 icons and display names filled in, same runs (`HeaderTest.TwentyFourHeadedPrgsFillInAfterTheWindowIsDrawnWithinItsBudget`) | about 580 ms (the planner's estimate) | none (ruling 157) | none | 3,294,622 to 3,294,932 cycles = 823.66 to 823.73 ms (49.4 frames), with a look for a press after each file (bd_6502kern-ijl; 801.02 to 801.11 ms before it) | recorded |
| The same entry to the window drawn, 24-entry root, slice 7, bd_6502kern-8mp (the timer table set up, but no process running yet) | none | 494.00 ms (ruling 182) | 494.00 ms | 1,974,401 to 1,975,590 cycles = 493.60 to 493.90 ms (29.6 frames) | met |
| DESK's entry to the clock first shown, same root, slice 7 (`ClockTest.DeskEntryToTheClockFirstShownIsMeasured`) | none | none | none | 1,995,027 to 1,996,271 cycles = 498.76 to 499.07 ms (29.9 frames) | recorded |
| Return from a launched program to DESK at rest, slice 5, bd_6502kern-e6c (from the program's exit instruction to `GUI_IDLE`: the cold start's font load, desktop, bar, pointer, bands and a 1-entry drawer's window; `LaunchTest.AProgramEndingInRtsBringsTheDesktopBackOnItsDrawer` and `LaunchTest.AProgramEndingInJmpDosWarmBringsTheDesktopBackOnItsDrawer`) | none | none this slice (ruling 144) | none | RTS: 689,553 cycles = 172.39 ms (10.3 frames). JMP `DOS_WARM` (the hook loads `/DESK.PRG` first): 694,886 cycles = 173.72 ms (10.4 frames). One run each | recorded |
| The nine-band split, as CPU per frame | 1.4% | 5% | 10% | 1,025 to 1,027 cycles a frame = 1.54% of 66,667 | met |
| The band interrupts in DESK, pointer poll included, slice 7, with the clock's process counted down (`DeskTest.TheBandInterruptsCostUnderFivePercentOfAFrame`; `PointerTest.BandInterruptsIncludingThePollCostUnderFivePercentOfAFrame`, with a mouse attached) | none | 5% | 5% | 1,305.5 and 1,317.5 cycles a frame = 1.96% and 1.98%, over 600 frames; 1,211.0 and 1,223.0 before slice 7, so the countdown is 94.5 cycles a frame | met |
| Late band switches, idle, with no sound playing | none expected | 0 in 10 s | any repeatable visible glitch | 0 late of 24,000 switches in 3,000 frames (5 runs of 600 frames, 50 s) | met |
| Late band switches, with a beep or chime playing | an occasional single line | rare, one line | a glitch visible on every sound | 0 of 50 sounds had a late switch (25 beeps, 25 chimes); most lines any switch was late: 0 | met |

**The band-split row.** The cycles are those of the band IRQs, 600 frames in each of 8 runs: from the 7-cycle
interrupt entry to the `RTI`, for every interrupt in which the band handler ran, with any jiffy work in the
same interrupt taken off (none had any: 0 of 43,166 coincided). That is 9 interrupts a frame (5,391 to 5,400
in 600 frames), each 114 to 115 cycles. The estimate of about 91 assumed a handler of about 20 cycles; this one
is table-driven, about 49 with its `RTS`, which accounts for the difference. The jiffy IRQ alone measured 66
cycles with no sound playing.

**The slice 3 rows (the overlay).** Measured in DESK itself by `DialogTest.OpeningAndClosingTheDemoDialogFitTheirBudgets`
(`tests/test_gui_desk.cpp`, bd_6502kern-2tl), not by the slice 0 program: `GUI_DLG_OPEN` and `GUI_DLG_CLOSE` on the
File menu's 320x160 demo dialog (cells 20-59 by rows 7-16, so bands 2-5), with the nine-band split and the jiffy IRQ
running, from the call to the `RTS`, 8 runs each starting a different eighth of the way into a frame. The open
copies the 4 bands it touches (3,840 bytes each, through the 128-byte buffer), saves the covered cells' colours,
draws the dialog (its cells cleared, the title, one line of text, the OK label), then waits for the blanking lines
(line 400) and switches the 4 `BAND_SET` entries and writes the dialog's colours there. The close waits for the
blanking lines, switches the bands back and restores the colours from the set tails. The wait is up to one frame,
which is most of the spread in both rows (the close's own work is about 10,000 cycles). The open is about 3.6 times
the slice 0 save-to-RAM figure and uses 94% of its budget. By Question 3's arithmetic the whole-band copies are about 418,000 cycles of it
(4 x 104,520; not measured apart), so copying only the cells the dialog does not cover is the tuning left if a
later dialog needs the room. (Since bd_6502kern-rnt the demo dialog is sized from its text and is smaller; the test
opens a 320x160 one from a content table of its own.)

**After bd_6502kern-417.** That tuning is done, before slice 4 adds windows under menus and dialogs. The open now
copies only the glyphs of each touched band that lie outside the dialog's cells: the cells under it are cleared and
drawn over before the bands switch, so copying them was wasted. For the demo that is 560 of the 4 bands' 960 glyphs
(8,960 bytes, not 15,360). The bounce through the state-page buffer is unrolled: byte k of a chunk is `LDA port /
STA DLG_BUF+k`, then `LDA DLG_BUF+k / STA port`, 8 cycles a byte each way against 14 and 13 for the indexed loops,
entered part-way in for a run that is not a whole 128-byte chunk; the buffer is still 128 bytes. The 2tl tests of the
restore on close pass unchanged. On d7c's head the open measured 717,308 to 775,642 cycles = 179.33 to 193.91 ms (97%
of the budget); now 442,317 to 500,650 cycles = 110.58 to 125.16 ms (63%), by the same test. The close is unchanged.

**The slice 4 row (the directory window).** Measured in DESK by
`WindowTest.DeskEntryToTheWindowDrawnFitsTheFullRedrawBudget` (`tests/test_gui_desk.cpp`, bd_6502kern-ij5): from the
module's entry (`$B000`) to `GUI_IDLE`, for a root of 24 entries (DESK.PRG, 22 files named like `NAME00.DAT` and
the SYSTEM drawer), 8 runs each started a different eighth of the way into a frame, with the jiffy IRQ running
throughout and the nine-band split from `GUI_INIT`'s install on (the window is drawn over the running bands). The
parts (slice 4's one-off figures, **superseded** by "Where the start-up goes" below), measured once each
from the idle loop: the font load about 411,000 cycles, the enumerate pass about 173,000 (the
DOS rereads the directory sector for every entry), the window's frame about 179,000 and the 24 icons, labels and count
about 1,013,000 (the labels' proportional text is most of it). The first build measured 669 ms, over the budget, so
three shared routines were made faster without changing what they draw: `GUI_PAINT_DESKTOP` and the pattern and clear
paths of `GUI_RECT_PIXELS` write a cell's 16 bytes unrolled (the pattern from `PAT_BUF`); `GUI_GLYPH` reads the one or
two cells under a glyph into a buffer, merges the 16 rows there and writes them back, one seek a cell each way instead
of two a row; and `GUI_INIT` paints the desktop only around the window (`GUI_PAINT_AROUND`), whose cells the window
clears anyway. By the existing tests, a full desktop repaint is now 275,620 cycles = 68.91 ms (was 114 ms here, and
567,000 cycles in DESK with the bands running) and the 40-character line 150,522 cycles = 37.63 ms (167,711 = 41.93 ms
on this branch's base, with the bands running). The margin is small (7 ms): labels longer than the test's 10
characters, or a slower enumerate, would pass the 500 ms budget. Since bd_6502kern-kra the test fails over 500 ms
(it failed over 1 s). Since bd_6502kern-ijl it measures 1,972,285 to 1,973,453 cycles = 493.07 to 493.36 ms (492.55 to
492.82 ms just before): the decorate pass's walk of 24 records that open no file is inside it. Slice 7 adds the timer
table's set-up and the interrupt's look at it, and measures 1,974,401 to 1,975,590 cycles = 493.60 to 493.90 ms; the
test also fails over 494.00 ms (ruling 182). That left 410 cycles. Since bd_6502kern-4o3 (the blit ramp is a ROM
table) it measures 1,969,121 to 1,970,317 cycles = 492.28 to 492.58 ms. Since bd_6502kern-vj4 (the selection) it
measures 1,969,539 to 1,970,735 cycles = 492.38 to 492.68 ms, which leaves 5,265 cycles under 494.00 ms: 6 of the 418
more are the selection byte's store, and the rest is the code after it moving. Since bd_6502kern-kd4 (the text field,
none of which runs at start-up) it measures 1,968,629 to 1,969,819 cycles = 492.16 to 492.45 ms, which leaves 6,181
cycles: the 916 fewer come only from code moving. Since bd_6502kern-159 (the default button and the focus, none of
which runs at start-up) it measures 1,968,503 to 1,969,692 cycles = 492.13 to 492.42 ms, which leaves 6,308 cycles; the
127 fewer are code moving too. Code that only moves the drawing loops
across page boundaries can cost about that headroom. The clock's first drawing
comes after the test's end point.

**Where the start-up goes (bd_6502kern-e6r).** Printed by
`StartUpProfileTest.DesksStartUpCyclesAreSplitByPart` (`tests/test_gui_desk.cpp`), for the same entry, end point, 24-entry
root and 8 frame phases as the slice 4 row, on the module as bd_6502kern-4o3 left it. A part runs from the program counter's
arrival at its first instruction to its arrival at the next part's, so it includes the call that leaves it. Interrupts,
from entry to `RTI`, are on their own line and in no part. Every part measured the same in all 8 runs; only the
interrupts differ (26,434 to 27,630), so the column below is the slowest run's, and it adds up to that run's total. This
table supersedes the one-off figures in the slice 4 paragraph above.

| Part | Cycles | ms | Share |
|---|---|---|---|
| The font load (`GUI_LOAD_FONT`) | 397,951 | 99.49 | 20.2% |
| The rest of `GUI_SETUP` (and `GUI_INIT` before it) | 544 | 0.14 | 0.0% |
| The desktop painted around the window | 84,923 | 21.23 | 4.3% |
| The menu bar (pixels and colours) | 33,363 | 8.34 | 1.7% |
| `GUI_PRESENT` (the cell plane) | 80,071 | 20.02 | 4.1% |
| The pointer | 2,042 | 0.51 | 0.1% |
| The timer table's set-up and the band handler's install | 246 | 0.06 | 0.0% |
| The directory read (`WIN_LIST`) | 164,494 | 41.12 | 8.3% |
| The window's frame (`WIN_DRAW`, from `WIN_OPEN`) | 175,166 | 43.79 | 8.9% |
| The 24 icons | 50,194 | 12.55 | 2.5% |
| The 24 labels | 918,334 | 229.58 | 46.6% |
| The count line | 29,602 | 7.40 | 1.5% |
| The walk from `WIN_DECORATE` to `GUI_IDLE` | 5,757 | 1.44 | 0.3% |
| Interrupts | 27,630 | 6.91 | 1.4% |
| **Total** | **1,970,317** | **492.58** | **100%** |

**Candidate cuts.** The ramp's table is built; the others are not. The breakdowns behind the figures (inside the font
load, the directory read and the labels) were counted once, at the first phase, on the module as slice 7 left it, by a
throwaway test that is not in the tree.

| Candidate | Most it could save | Measured or estimate | How the figure was reached | DOS change |
|---|---|---|---|---|
| `GLYPH_RAMP` as a page-aligned ROM table | **built** (bd_6502kern-4o3): saved 5,273 cycles | measured | The slowest run fell from 1,975,590 to 1,970,317. The fill was 3,361 of that; the other 1,912 came from the code after it moving. The table takes 240 bytes of ROM at `$EE00`, with no padding in `CODE`, and frees 240 bytes of the state page | no |
| A faster font load | about 210,000 cycles | **estimate** | The 397,951 are 163,688 in `FS_OPEN` (its directory scan is the next row's), 182,959 in 1,593 `FS_GETB` calls and 51,304 in the module's loop, name copy and close. A bulk copy of the 1,592 bytes at 15 cycles a byte is 23,880; the last two figures less that is 210,383. So the name copy and `FS_CLOSE` are assumed free | yes, a bulk read. Without one only the module's own 51,304 could be trimmed |
| A directory read that does not reread the sector for each entry | about 285,000 cycles: 141,000 in `WIN_LIST` and 144,000 in the font load's `FS_OPEN` | **estimate** | The cycles spent today skipping to each entry's slot after a reread (140,120 in `WIN_LIST`, 143,246 in `FS_OPEN`) and reading the sector again (under 1,700 in both: the emulated device loads a sector at once). It assumes the DOS's new bookkeeping costs nothing. The figure depends on the disk: here `SYSTEM` is the root's last of 24 entries | yes |
| Cheaper labels | at most 918,334 cycles (no labels at all); about 820,000 with fixed-width labels on whole cells | the bound is measured; the 820,000 is an **estimate** | The labels' line above. About 890,000 of it is `GUI_GLYPH`, about 3,800 a character for 234 characters. A character copied straight into one cell is about 300 cycles, about 70,000 in all, so 890,000 less 70,000. It changes how the labels look. What a faster proportional `GUI_GLYPH` would save is not estimated | no |

The font-load and directory rows count no cycle twice.

**Left for after slice 8 (ruling 193).** The 24 labels were 46.5% of start-up as bd_6502kern-e6r measured it. A later
bead is to make proportional text drawing faster without changing how it looks, measured first.

**How far start-up moves when code only shifts.** The start-up maximum over 8 runs
(`WindowTest.DeskEntryToTheWindowDrawnFitsTheFullRedrawBudget`), with `$EA` padding in a scratch build, measured by
bd_6502kern-e6r before the ramp moved to ROM. Unpadded it was 1,975,590.

| Padding | Before `GUI_GLYPH` | Before `ICON_PRG` |
|---|---|---|
| 1 byte | 1,975,614 (+24) | 1,975,612 (+22) |
| 64 bytes | 1,970,007 (-5,583) | 1,974,798 (-792) |
| 128 bytes | 1,970,764 (-4,826) | 1,974,798 (-792) |

In these six builds start-up rose by at most 24 cycles and fell by as much as 5,583. That is what these shifts did, not
a bound: a build that falls by 5,583 shows the placement can be worth that much, and the 6,308 cycles of headroom left
now are little more than that.

**The largest dialog whose colour writes fit the blanking lines.** The open writes the dialog's colours just after
it switches the bands, and the close restores them just after it switches back; both start at line 400 and must end
before line 500, or the next frame shows the new glyphs in part of the old colours. That is 13,333 cycles (100 of 500
lines in 66,666), less 300 for band 0's interrupt, the wait's poll and the switch itself: 13,033. A cycle model of
each, fitted to the emulator on 17 shapes from 16x1 to 80x10 at the top and the bottom of the screen and at or above
every measured figure, is in `src/kernel/gui/gui.asm` ("The colour writes in the blanking lines"); the close is the
larger from two rows up, and both grow toward the bottom of the screen. **The largest is 80 columns by 9 rows** (full
width), anywhere on the screen; a narrower dialog may be taller, at most 12 rows at 60 columns and 17 at 40. 80 by 10
does not fit at the bottom (its close measured 13,119 cycles, ending on line 499). `GUI_DLG_OPEN`
holds every table to those rows in three steps by width: 17 up to 40 columns, 12 up to 60, 9 up to 80. Assembly
fails if the model stops agreeing with those figures.

**The late-switch rows.** Every frame, `VIC::frameBands()` gives the lines on which the eight font switches
landed. Band k should begin on its compare line, 48 k, and a switch is late if its band begins on a later
line; each switch's font set was also checked. No frame had fewer than 9 bands and no switch carried the wrong
set. The beeps are the kernel's `BEEP` (9 frames each) and the chimes are started as the kernel's boot
does it (`CHIME_ON`, `CHIME_IDX`, `CHIME_WAIT`; 89 frames each); a frame counts as having a sound if one was
playing in it or in the frame before. As a check that the count can see a late switch, the same count with a
main line that holds `SEI` for about 700 cycles at a time found 422 of 480 switches late, by up to 5 lines.
The emulator raises the jiffy IRQ on the frame boundary (line 0) and the first compare line is 48, so the jiffy half
of `IRQ_HANDLER`, with or without a beep or chime, never overlapped a compare in these runs; the zeros are a
property of that arrangement.

**Figures with no budget.** Same method; no result word.

| Figure | Estimate | Measured (min to max of 8 runs) |
|---|---|---|
| A full 4 KB region redraw through `VREG_FONT_DATA` (16x16 cells, 128x256 pixels, from a RAM buffer) | 57,344 cycles = 14.3 ms | 59,557 to 59,786 cycles = 14.89 to 14.95 ms |
| A 240-glyph band copy (3,840 bytes from a RAM buffer into the spare set 9, through the port) | none | 54,854 to 55,083 cycles = 13.71 to 13.77 ms |
| The same copy loop, writing RAM instead of the port | none | 54,740 to 55,017 cycles = 13.69 to 13.75 ms |

"A port access costs the same as a RAM access" held: the two loops, run with interrupts masked, took the same 53,990
cycles, and the emulator times a store by its addressing mode, not its target, so this confirms the model
and not any hardware.

The results fall under the first bullet of "What a result means", **Every budget met: build option A as designed.**

## Licensing plan for the implementation beads

Nothing from mist64/geos is adapted in this spike, so there is **no README or `vendor/` change here**.
The plan an implementation bead carries, from the brief:

- Credit Berkeley Softworks and the reverse-engineers (Maciej Witkowiak, Michael Steil) in the README
  "Acknowledgments", and note that the 8-bit GEOS freeware release (2003 for Apple II, 2004 for C64/128)
  is the basis for the reuse. No formal open-source licence was ever published.
- Keep the original source of each adapted routine under `vendor/geos/`, with its README notice. Only the
  adapted parts need it, which are the six files `mouse/mouse1.s`, `graph/graphicsstring.s`,
  `graph/pattern.s`, `process/process1.s`, `process/process2.s` and `process/process3c.s`.
- FreeGEOS (PC/GEOS, Apache 2.0) is x86 and a design reference only; no code is taken from it.
- Parts marked "rewrite" copy no GEOS code. They follow its ideas and data layouts and need only the credit.
