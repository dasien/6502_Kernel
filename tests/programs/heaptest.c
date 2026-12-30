/*
 * heaptest.c -- HEAPTEST.PRG, built by the test build for tests/test_gui_desk.cpp
 * (not in programs/catalog.txt). With the toolkit open and a menu bar drawn, it
 * takes all the heap malloc will give and records each block for the test.
 */
#include <stdlib.h>
#include "mfcgui.h"

#define MAX_BLOCKS 128

unsigned block_start[MAX_BLOCKS];
unsigned block_size[MAX_BLOCKS];
unsigned char blocks;
unsigned char bar_result = 0xEE;
volatile unsigned char done;

void on_quit(void) { gui_quit(); }

static const GuiMenu file_menu = { GUI_DROPDOWN(1), { GUI_ITEM("Quit", on_quit) } };
static const GuiMenu bar = { GUI_BAR(1), { GUI_SUBMENU("File", file_menu) } };

void main(void)
{
    unsigned n;
    void *p;

    if (gui_open() != 0) return;
    bar_result = gui_menubar(&bar);
    /* Halving once malloc refuses, so the last blocks reach the heap's end. */
    for (n = 512; n != 0; n >>= 1) {
        while (blocks < MAX_BLOCKS && (p = malloc(n)) != 0) {
            block_start[blocks] = (unsigned)p;
            block_size[blocks] = n;
            ++blocks;
        }
    }
    done = 1;
    gui_run();
    gui_close();
}
