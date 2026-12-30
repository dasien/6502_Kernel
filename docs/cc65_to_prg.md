# Porting C programs to MFC-DOS `.PRG` with cc65

This documents the pipeline for compiling C into a disk program the DOS can
launch by name. Every catalog entry carrying a build recipe comes through it:
EDIT, TERM, IRC, GOPHER, the Sunless Vault, CHESS, KERNEL PANIC, VENTURE,
FRONTIER FORTUNE and the twelve Scott Adams adventures. Two shapes recur:

| Program       | Source            | Pattern                              |
|---------------|-------------------|--------------------------------------|
| `CHESS.PRG`   | `programs/micromax` | self-contained (engine + UI in C)  |
| Scott Adams   | `programs/scottfree`| engine in C + host-pre-parsed data |

## Toolchain

Install cc65 (`brew install cc65`). The pipeline uses the `none` target
(no host OS runtime) plus a custom `ld65` config, and produces a raw image that
runs at `$0800` in user RAM. A 2-byte little-endian load-address header is
prepended afterward to make the `.PRG`.

```
cc65 -t none --signed-chars -O -o <src>.s <src>.c       # once per source
ca65 -t none -o <src>.o <src>.s
cl65 -t none -C <prog>.cfg <objects...> -o <prog>.bin   # link
mkprg 0800 <prog>.bin NAME.PRG                          # 2-byte load header
```

CMake does all of this for you, driven by the program's entry in
`programs/catalog.txt`. The machinery lives in `tools/cmake/Programs.cmake`. There is
no per-program build script for anything the catalog builds. `ninja programs`
builds every `.PRG`, `ninja <name>_prg` builds a single one, and `ninja disk`
puts them on an image. The load address in the header is read out of the `.cfg`
file's `STARTADDRESS`, so the two cannot drift apart.

## The four pieces

1. The C source is ordinary C, but mind the cc65 gotchas described below.
2. **Glue** maps the kernel and DOS ABI onto the C runtime, and most of it is
   already written. `programs/common/glue/` builds `libmfcglue.lib`, which
   every program links: the kernel calls, the VIC port, the DOS file calls,
   the ACIA, the RNG. A program writes a `glue.s` of its own only for
   something the library has no business carrying, such as KERNEL PANIC's
   sprite control or GOPHER's assembly download loop. Four programs need no
   `glue.s` at all.
   Exports carry a leading underscore because that is the cc65 calling convention, so
   `OUTCH` is exported as `_OUTCH`. A char argument arrives in `A`, a char result
   returns in `A`, and an int result returns in `A` and `X`.
3. `<prog>.cfg` is the `ld65` memory map, covered below. Its `STARTADDRESS` is also
   where the `.PRG` load header comes from.
4. An entry in `programs/catalog.txt` names the `sources`, the `config` and the
   `program` line giving the `.PRG`. That is the whole build definition.

### Writing a local glue.s

Define the symbol in the program's own `glue.s` and it wins: `ld65` consults a
library only for symbols still undefined, so the library's copy is never
pulled. micro-Max and ScottFree both replace `INCH` that way, because reading
a key is where input policy lives.

The catch is that a library member is pulled **whole**. A symbol a program
might override therefore has to sit alone in its module, or overriding it
while calling something that shared its module fails on a duplicate symbol.
That is why `inch.s` and `quitdos.s` are modules of one routine each.

### Kernel / DOS ABI used by glue

The addresses are stated once, in `programs/common/mfc.inc`, which every glue
file includes. A test compares the overlap against `src/kernel/kernel_vars.inc`
so the program side and the ROM side cannot drift.

| Symbol            | Addr    | Use                                   |
|-------------------|---------|---------------------------------------|
| `K_PRINT_CHAR`    | `$FF00` | print A to screen                     |
| `K_PRINT_NEWLINE` | `$FF06` | newline                               |
| `K_GET_KEYSTROKE` | `$FF09` | non-blocking: C set + A=char, case preserved |
| `K_CLEAR_SCREEN`  | `$FF0C` | clear + home                          |
| `K_GET_JIFFIES`   | `$FF39` | 60 Hz tick counter, A=lo X=hi         |
| `K_WAIT_FRAME`    | `$FF42` | block until the next frame begins     |
| `K_RASTER_IRQ`    | `$FF45` | install (A/X) or remove (0) a raster-interrupt handler |
| `FS_OPEN`         | `$AF03` | open file by name (ptr in `DOS_PTR` `$3C`) |
| `FS_GETB`         | `$AF06` | read next byte of open file           |
| `FS_PUTB`         | `$AF09` | write byte (create/append)            |
| `FS_CLOSE`        | `$AF0C` | close                                 |
| `FS_DIR_FIRST/NEXT`| `$AF0F/$AF12` | enumerate the catalog          |
| `DOS_WARM`        | `$AF1E` | return to the `]` prompt              |

A program is entered with `JMP`, runs at `$0800`, and returns to DOS via
`JMP DOS_WARM` (or by `RTS` if launched that way).

### Pacing and painting

A program that animates has three questions to answer, and the library gives it
one call for each.

`wait_frame()` answers *when to start*. It returns as a frame begins.

`present()` answers *when it is done*. It tells the host the frame is finished,
and the host shows it at once. Without it the host can only show the plane at the
next boundary, which is a whole frame away for a program that started drawing
after the last one. In VENTURE that was 15 ms of every key press. After
`present()`, write nothing to the VIC until `wait_frame()` returns, because the
host reads the plane shortly after the present and anything written in the gap
can land in the picture. A program that never presents is still shown at every
boundary, as before.

`jiffies()` answers *how much time has passed*. `wait_frame()` says a frame started, not how
many went by, so it cannot make up a backlog after the host stalls. Keep a
fixed-timestep accumulator against the jiffy counter for that, as VENTURE and
KPANIC do:

```c
for (;;) {
    wait_frame();
    now = jiffies();
    for (catchup = 0; (unsigned)(now - last) >= tickrate && catchup < MAX_CATCHUP; catchup++) {
        step();
        last += tickrate;
    }
    draw();
    present();
}
```

A delay that is only a duration, a splash screen held for three seconds, needs
neither discipline. Compare `jiffies()` against a mark and leave it at that.

### Raster splits

`raster_line()` returns the line the beam is on, 0-399 drawn and 400-499 blanking,
and `wait_line(n)` busy-waits until it reaches `n`. A palette, fine-scroll or font
change made after `wait_line(n)` shows from line `n` down; `docs/video_design.md`
has the rules. A split program should not call `present()`: its frame is only whole
at the boundary.

To make the splits without waiting, describe them as a copper list -- four bytes an
entry: line low, line high, the register's `$FExx` low byte, the value -- and
`copper_start(list)`. The raster interrupt then makes each write on its line, frame
after frame. `copper_stop()` before leaving: the handler is in your program's memory.
`raster_compare(line)` sets the compare line directly, for a program with its own
assembly handler installed through `K_RASTER_IRQ`.

### Sprites

Select a sprite, then set its fields. Every setter takes one argument, so none
of them touches the C stack.

| Call | Does |
|---|---|
| `spr_sel(i)` | pick sprite `i` (0 to 16) for the calls that follow |
| `spr_x(col)`, `spr_y(row)` | position in cells |
| `spr_x_px(px)`, `spr_y_px(py)` | position in nominal pixels, 0 to 639 and 0 to 399 |
| `spr_glyph(g)`, `spr_attr(a)` | the glyph and its colour; for a bitmap sprite, `g` is the pattern slot |
| `spr_w(n)`, `spr_h(n)` | size, 1 to 8 cells, or slots for a bitmap sprite |
| `spr_mag(axes)` | bit 0 doubles X, bit 1 doubles Y |
| `spr_on(on)` | show or hide it, leaving everything else alone |
| `spr_bitmap(on)` | take the picture from pattern RAM rather than the font |

A bitmap sprite's pictures are loaded once, at start-up:

```c
spr_img_seek(SLOT_HERO);         /* slot n is bytes n*128 .. n*128+127 */
spr_img_load(hero_art);          /* 128 bytes: 16 rows of 8, left pixel high nibble */
spr_sel(0); spr_glyph(SLOT_HERO); spr_bitmap(1); spr_on(1);
```

`spr_img_load()` streams one slot and leaves the port at the next, so frames in
consecutive slots load with one seek. `spr_img_read()` and `spr_img_write()` move
a single byte. `docs/video_design.md` has the pattern format; SPRDEMO is a worked
example.

Draw the pictures in an `.art` file rather than typing bytes. One character is one
pixel: `.` is transparent and a hex digit is a palette slot.

```
# the hero, facing right
@sprite hero_art 16x16
......BBBB......
.....BBBBBB.....
...

@glyph wall 8x16
########
#......#
...
```

`generate = hero.art -> hero_art.c` in the catalog entry runs `spr2c` over it at
build time and compiles the result, so `hero_art` is an ordinary array to declare
`extern`. `@glyph` is a 1-bit soft-font character, `#` for ink, for
`vfseek`/`vfwrite`. The full format, the byte layout and the errors are in
`docs/video_design.md`, under "Drawing pictures". KPANIC, VENTURE and SPRDEMO all
draw this way.

### Memory map (`.cfg`)

User RAM is `$0800–$87FF` (32 KB). The standard layout:

```
$0800 ..   code + rodata + data + bss   (the loaded image, writable)
$8700      C stack top (2 KB, grows down)   __STACKSTART__ / __STACKSIZE__
$0080      cc65 zero-page runtime          __ZPSTART__ (free in a .PRG:
                                            BASIC/monitor aren't resident)
```

`__STACKSTART__` must stay at or below `$8700`, because the DOS ROM begins at `$8800`
and a stack placed above that writes into ROM, where the stores are silently
discarded. The whole image plus the stack has to fit in the 32 KB, and that is tighter
than it looks. FRONTIER, the largest, uses about 26 KB of it.

A heap is needed only if the program calls `malloc`. Neither current port does. Chess
uses fixed arrays, and Scott Adams links its data in, as described below, so no heap
is configured.

## Writing a GUI program

A GUI program is a `.PRG` with a GUI header, linked with `libmfcgui`: the desktop shows its icon and
name, and it can show a menu bar and open dialogs, started from the desktop or from the `]` prompt. `programs/hello` is the
whole of a small one, `HELLO.PRG`. `docs/gui_os_design.md`, question 6, has the design.

Four rules:

- **Do not call `gui_open` again before `gui_close`.**
- **Call `gui_close` before the program exits.** Otherwise the bands and the raster handler are left
  running.
- **`$0400-$07FF` belongs to the toolkit while it is open**, so the program must not use that page.
- **Keep the C stack under 2 KB, `$7F00-$86FF`.** It grows down from `$8700` and nothing checks it. The
  config's `__STACKSIZE__` of `$1700` only ends the heap at `$7000`: it does not stop the stack growing
  below `$7F00` and into the toolkit's font.

### The header

A second source file, such as `hello_hdr.s`, holds a `GUIHDR` segment. With the two-byte load address
`mkprg` adds, it is the first 96 bytes of the file:

```
.import __STARTUP_RUN__                 ; crt0's entry
.segment "GUIHDR"
        jmp     __STARTUP_RUN__
        .byte   "GUI", 1, %00000100     ; magic, version, flags: standalone
        .byte   2, 2                    ; icon: 2 x 2 cells
        .byte   $0F, $0F, $0F, $0F      ; attributes, one a cell
        .res    64                      ; icon glyphs: four 8x16 cells, row-major
        .byte   "HELLO", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0    ; display name, 16 bytes
```

### The linker config

Use the shared `programs/common/gui/mfcgui.cfg` rather than a `.cfg` of the program's own. It puts the
header ahead of the cc65 start-up code, keeps the C stack at `$8700` and ends `MAIN` at `$6FFF`. The
catalog entry:

```
[hello]
dir     = programs/hello
sources = hello.c hello_hdr.s
config  = ../common/gui/mfcgui.cfg
include = ../common
program = HELLO.PRG -> HELLO.PRG
```

### The calls

`#include "mfcgui.h"`. Every program links `libmfcgui.lib`, and one that names none of these links none
of it.

| Call | Does |
|---|---|
| `gui_open()` | maps the toolkit (bank 2) and shows the plain desktop and pointer. Returns 0, or non-zero when there is no GUI ROM or no `SYSTEM/DESK.FNT`, with `MODULE_BANK` as it was. Have no file open |
| `gui_dialog(&table)` | shows a dialog and waits. Returns `GUI_OK` or `GUI_CANCEL`, or a `GUI_E_*` reason it was refused |
| `gui_menubar(&bar)` | draws the menu bar on the top row. Returns 0, or a `GUI_E_*` reason it was refused |
| `gui_run()` | runs the menus until an item's routine calls `gui_quit`. With no bar, a click does nothing |
| `gui_quit()` | from an item's routine: `gui_run` returns once the routine has |
| `gui_close()` | a cleared text screen, and `MODULE_BANK` as `gui_open` found it. Only after a `gui_open` that returned 0 |

A dialog is a constant table of content, with no coordinates but the optional one in `GUI_AT`:

```c
static const GuiDialog hello = {
    GUI_CENTRE,                 /* or GUI_AT(column, row) */
    { GUI_TITLE("Hello"), GUI_TEXT("Hello, window"), GUI_BUTTON(GUI_OK), GUI_END }
};
```

### A menu bar

A menu bar and its drop-downs are constant tables too, with no coordinates. The count in `GUI_BAR` or
`GUI_DROPDOWN` is the number of entries that follow. An item's routine takes no arguments and returns
nothing. It runs after its menu has closed, with the screen as it was, and may open a dialog. It must not
call `gui_close`, and must not call `gui_run`.

```c
#include "mfcgui.h"

static const GuiDialog about = {
    GUI_CENTRE,
    { GUI_TITLE("About"), GUI_TEXT("A menu bar"), GUI_BUTTON(GUI_OK), GUI_END }
};

static void on_about(void) { gui_dialog(&about); }
static void on_quit(void)  { gui_quit(); }

static const GuiMenu file_menu = {
    GUI_DROPDOWN(2),
    { GUI_ITEM("About", on_about), GUI_ITEM("Quit", on_quit) }
};

static const GuiMenu bar = {
    GUI_BAR(1),
    { GUI_SUBMENU("File", file_menu) }
};

void main(void)
{
    if (gui_open() != 0) return;
    if (gui_menubar(&bar) == 0) gui_run();   /* returns after on_quit */
    gui_close();
}
```

A bar over its limits (15 titles, 80 columns) is refused by `gui_menubar`. A drop-down over its limits
(1 to 20 items, 80 columns) drops nothing when its title is clicked.

### The 26 KB limit

A GUI program has `$0800-$6FFF`, 26,624 bytes, for its header, code, data and BSS. The toolkit loads
its font at `$7000` while it is open, so the config ends `MAIN` there and a larger program fails to
link. The config ends cc65's heap there too, so `malloc` returns nothing at or above `$7000`.

## Two data patterns

### Self-contained (chess)
Everything is in the C/asm. The build just compiles, links and prepends the header.

### Host-pre-parsed data (Scott Adams, and sprite art)
The game database is parsed on the host at build time, not on the 6502.
`dat2c` reads a Scott Adams `.dat` and emits a C file of initialized tables
(`Items[]`, `Rooms[]`, `Actions[]`, strings, …). That C is compiled together
with the engine, so the 6502 binary carries no parser, no `fscanf`, no heap,
and the tables live in the loaded (writable) image as the working copy.

```
dat/advNN.dat ──(host: dat2c)──▶ game_data.c ──┐
                                                ├─ cl65 + libmfcglue ─▶ NAME.PRG
scott.c + glue.s ───────────────────────────────┘
```

A catalog entry asks for this with a `generate` line, and the twelve adventures are
twelve entries over one engine and one `ld65` config, differing only in which `.dat`
they name. Because one source directory then backs twelve builds, each entry compiles
into its own directory under the build tree.

The same `generate` line runs `spr2c` when its input is an `.art` file, which is
how the games' pictures are built -- see Sprites, above. The tool is chosen by the
input's extension.

This pattern is the right call whenever a program would otherwise parse a large text
database at run time. It trades a little disk space, since the engine is duplicated
into each game `.PRG`, for far less code and RAM on the target, and it sidesteps
cc65's weaker `scanf` and heap support entirely.

## cc65 gotchas (learned the hard way)

- `--signed-chars` is mandatory. cc65 defaults `char` to unsigned where most C
  assumes signed, and omitting the flag breaks logic silently. It cost a day on
  micro-Max's move generator. Always pass it.
- `int` is 16-bit, so shifts past bit 15 are undefined. `1 << 16` evaluates to `0`,
  and `1 << 15` is negative and sign-extends when widened to `long`. Write `1L << n`
  for 32-bit bit sets such as Scott Adams's `BitFlags`.
- cc65 caps a function's local frame, and a large automatic array such as
  `char buf[256]` trips it with "Too many local variables." Hoist big buffers out to
  `static` file scope.
- The C library has more in it than you would expect. `strcasecmp` and `strncasecmp`
  are already in cc65's `<string.h>`, so redefining them gives you conflicting types.
  The `printf` family is heavy, though, so prefer hand-rolled number and word output
  when size matters.
- K&R-style functions warn about implicit int and about control reaching the end of a
  non-void function, but they compile correctly. It is not worth rewriting ported code
  to silence those.

## Build & test loop

```
cd cmake-build-debug && ninja <prog>_prg         # -> <build>/programs/<prog>/NAME.PRG
ninja disk                                       # ...or rebuild the whole image
# then relaunch the GUI, or drive it headlessly from a temp test in
# tests/test_monitor_integration.cpp (mountDisk + addKeypress + screen dump)
```

Headless screen dumps mask the reverse-video bit, which is bit 7, so account for that
when reading them. In chess, for example, the White pieces show as blank or lowercase
in a dump.
