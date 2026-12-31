# GEOS (reference source, adapted routines)

Original source files from **GEOS KERNAL** by **Berkeley Softworks**, as reverse-engineered
into assembler source by **Maciej Witkowiak** and **Michael Steil**
(<https://github.com/mist64/geos>). They are kept here unmodified, as the reference for the
routines MFC's desktop (`src/kernel/gui/`) adapts. Nothing here is built or linked.

| File here | Upstream path | Adapted into |
|---|---|---|
| `graph/pattern.s` | `kernal/graph/pattern.s` | `GUI_SETPATTERN` in `src/kernel/gui/gui.asm` (`_SetPattern`: pattern number times 8 into a pattern table; the table's contents are new art) |
| `mouse/mouse1.s` | `kernal/mouse/mouse1.s` | `GUI_INREGION` in `src/kernel/gui/gui.asm` (`_IsMseInRegion`: the same four-edge inclusive compares in the same order, on a point in memory, with y widened to 16 bits for 400 lines) |
| `process/process1.s` | `kernal/process/process1.s` | `GUI_PROC_INIT` and `GUI_PROCS_RUN` in `src/kernel/gui/gui.asm` (`_InitProcesses`: every process frozen, then the table's intervals copied; `_ExecuteProcesses`: from the main loop, the due mark cleared and the routine called, last entry first; with 4 fixed entries, byte intervals and a bit a process for each flag) |
| `process/process2.s` | `kernal/process/process2.s` | `GUI_PROC_TICK` in `src/kernel/gui/gui.asm` (`_ProcessTimers`: each process that is not frozen counted down, marked due at 0 and its count restarted; without the `wheels_screensaver` block) |

## Provenance and licensing

No formal open-source licence was ever published for GEOS. Reuse here rests on the 8-bit GEOS
**freeware release** (2003 for the Apple II, 2004 for the C64/C128), which is the basis for the
reverse-engineered source above. Credit is given to Berkeley Softworks and to the
reverse-engineers in the top-level `README.md` ("Acknowledgments"), and each adapted routine
keeps its original here so the derivation can be checked. Only adapted routines are kept; parts
of the desktop that follow GEOS's ideas and data layouts without copying its code carry the credit
only. See `docs/gui_os_design.md`, "Licensing plan for the implementation beads".
