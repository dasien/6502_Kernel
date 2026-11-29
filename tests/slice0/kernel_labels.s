; Throwaway: the kernel again, with the labels the harness needs exported so ld65 -Ln lists them.
.include "kernel.asm"
.export IRQ_HANDLER, IRQ_TIMER, IRQ_HANDLER_DONE, BEEP, CHIME_TABLE, RASTER_DISPATCH
