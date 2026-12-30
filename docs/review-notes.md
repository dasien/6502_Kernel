# Review notes

What a reviewer of a change in this repository needs to know that the diff will not tell them. This file is
listed in `.abacus/config.json` `doctrine_docs`, so the `evidence-review` skills read it. Every entry below is
something a past review found, or missed.

## Measurements and budgets

- Measured figures are printed by tests on **`[ MEASURE ]`** lines (run `ctest -R <test> -V` to see them), and
  recorded with `RecordProperty`.
- Budgets are the table in `docs/gui_os_design.md`, **"Slice 0 pass criteria"**: menu drop 100 ms, dialog
  open 200 ms, dialog close 100 ms, a 40-character line 50 ms, a full redraw 500 ms, band IRQs 5% of a frame
  (4 MHz; 66,666 cycles a frame).
- "Record the figure in the close reason" is met only by quoting the number (u0w, hm7 and acl all missed it).

## Tests that look like tests but can't fail

- **The return path's clear.** `K_RETURN_MODULE` and the monitor's cold entry run `CLEAR_SCREEN`.
  `VIC::cmdClear` turns the raster off, selects the ROM font and set 0, and turns every sprite off. An
  end-state assertion of any of those after quitting proves nothing about the code under test (3n3, v9n,
  u0w). Font **RAM contents** are *not* reset by the clear, so a CP437 check on font RAM does depend on the
  code under test.
- **Harnesses that don't advance frames.** `runInstructions` (and `type()` built on it) never ends a frame. Code
  waiting on `K_WAIT_FRAME` never runs, so "the key did nothing" passes whether or not it did (acl). Use the
  frame-clock helpers (`startClock`, `runFrames`), and assert that the key was *read* (the keyboard buffer is
  empty).
- **Source-text checks** (searching `gui.asm` for `'Q'`) miss the same thing written as `#$51`.
- **Narrow restore checks.** A restore test that compares only colours and `BAND_SET` misses damage to font
  sets. Compare `planes()` before and after (d7c).
- **Filtered test output.** When running a control, read the real `[  FAILED  ]` lines for every fixture
  (`DeskTest`, `PointerTest`, `MenuTest`, `DialogTest`...), not one fixture's.

## Paths that interrupt or tear down code the change leaves running

- **IRQ:** the jiffy timer every frame, and raster compares. A handler installed with `K_RASTER_IRQ` runs at
  each compare line until it's removed.
- **NMI from the STOP key:** `NMI_HANDLER_BREAK` resets the stack and maps the monitor (bank 4) over the
  `$B000-$EFFF` window. It clears the screen and removes the raster handler only while `PTR_SHOWN` is set.
- **Leaving a module:** `K_RETURN_MODULE` (clears the screen, unmaps the bank, `DOS_WARM`), and `DOS_WARM` itself
  (which zeroes `MODULE_BANK`).
- **RESET:** clears zero page and page 2 up to `$02F4`.
- **A `.PRG` launched from DESK** may overwrite user RAM and the `$0400-$07FF` state page.

## Bug patterns in this codebase

- **The VIC font port auto-increments** (`VREG_FONT_DATA`, `$FE64`). A read-modify-write must seek again
  before the write.
- **`VREG_CMD_PARAM` is shared with the band IRQ.** A main-line parameterised command (such as `kCmdFontSet`)
  must run under `PHP`/`SEI`...`PLP`.
- **A handler in module bank 2 can't survive STOP.** The NMI maps bank 4 over it, so anything that installs a
  raster handler must have the kernel's STOP path turn it off (DESK sets `PTR_SHOWN` before installing the
  bands; u0w missed this).
- **Colour is per 8x16 cell.** Every colour boundary, highlight and window edge lies on the cell grid (x a
  multiple of 8, y of 16). Text is only drawn at y a multiple of 16 and x < 640 (hm7).
- **Font-set switches only take effect at band boundaries.** Switch bands in the blanking lines, under `SEI`, and
  write colours in the same blanking window. For a **banded** frame, the Qt renderer pairs that frame's pixels
  (`frameBands`) with a **colour snapshot** the VIC takes as the visible lines end: before the first VIC write after
  line 400, or at `endFrame` (`getFrameColorAt`). **Unsplit and presented** frames paint glyphs and colours
  **live** (`getColorAt`). A change that moves colour writes into the visible lines, or reads colours for a banded
  frame from the live plane, brings back the one-frame flash (wfc).
- **The kernel ABI preserves the registers its table in `docs/architecture.md` says.** Check a new entry's
  In/Out against that table and the design's question 4.
- **The memory map is authoritative in `docs/architecture.md`.** A new variable must land in a free range, and
  `CLAUDE.md`'s free-range statements must stay true. The GUI toolkit's bytes in `$0400-$07FF` are in the state
  page table in `docs/gui_os_design.md` ("Placement: bank 2 confirmed").

## Controls that are hard to find

- **"No frame shows a partial dialog":** remove the `JSR DLG_WAIT_BLANK` before the switch, in open or in close.
- **"The pointer is shown before the bands":** comment out `JSR GUI_POINTER` in `GUI_INIT`.
- **"Another key doesn't quit":** add `CMP #$41 / BNE / JMP GUI_QUIT` to DESK's key loop.
- **"Return is OK" / "ESC does nothing":** change the `CMP #$0D` in `GUI_DLG_IDLE`, or add `CMP #$1B` beside it.
- **Restore checks:** write one byte into live font set 0 (`STZ VREG_FONT_LO/HI`, `LDA #$FF`,
  `STA VREG_FONT_DATA`) on close.
