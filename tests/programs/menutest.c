/*
 * menutest.c -- MENUTEST.PRG, built by the test build for tests/test_gui_desk.cpp
 * and on no disk a user gets (it is not in programs/catalog.txt). A menu bar
 * through libmfcgui, whose items' routines record what they did in a mailbox the
 * test reads and writes.
 */
#include "mfcgui.h"

/* The mailbox, in user RAM clear of the program and the toolkit's font. */
#define MB ((volatile unsigned char *)0x6000)
#define MODE          MB[0]   /* in: which bar */
#define RESULT        MB[1]   /* what gui_menubar returned */
#define COUNTED       MB[2]   /* calls of on_count */
#define HOLD          MB[3]   /* in: on_count waits while this is not 0 */
#define DIALOGS       MB[4]   /* calls of on_dialog */
#define DIALOG_RESULT MB[5]   /* what gui_dialog returned to it */
#define QUITS         MB[6]   /* calls of on_quit */
#define RAN           MB[7]   /* gui_run has returned */
#define OTHERS        MB[8]   /* calls of on_other */

static const GuiDialog asked = {
    GUI_CENTRE,
    { GUI_TITLE("Asked"), GUI_TEXT("From a menu item"),
      GUI_BUTTON(GUI_OK), GUI_BUTTON(GUI_CANCEL), GUI_END }
};

void on_count(void)
{
    ++COUNTED;
    while (HOLD) { }
}

void on_dialog(void)
{
    DIALOG_RESULT = gui_dialog(&asked);
    ++DIALOGS;
}

void on_quit(void)
{
    ++QUITS;
    gui_quit();
}

void on_other(void)
{
    ++OTHERS;
}

static const GuiMenu file_menu = {
    GUI_DROPDOWN(3),
    { GUI_ITEM("Count", on_count), GUI_ITEM("Dialog", on_dialog), GUI_ITEM("Quit", on_quit) }
};

static const GuiMenu tools_menu = {
    GUI_DROPDOWN(1),
    { GUI_ITEM("Other", on_other) }
};

static const GuiMenu bar = {
    GUI_BAR(2),
    { GUI_SUBMENU("File", file_menu), GUI_SUBMENU("Tools", tools_menu) }
};

/* 16 titles: one more than a bar may have. */
#define T GUI_SUBMENU("T", tools_menu)
static const GuiMenu too_many = {
    GUI_BAR(16),
    { T, T, T, T, T, T, T, T, T, T, T, T, T, T, T, T }
};

/* Titles that total more than 80 cells. */
#define W GUI_SUBMENU("MMMMMMMMMMMM", tools_menu)
static const GuiMenu too_wide = {
    GUI_BAR(6),
    { W, W, W, W, W, W }
};

/* A good bar with two drop-downs over a limit: 21 items, and over 80 cells. */
#define I GUI_ITEM("x", on_other)
static const GuiMenu long_menu = {
    GUI_DROPDOWN(21),
    { I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I }
};
static const GuiMenu broad_menu = {
    GUI_DROPDOWN(1),
    { GUI_ITEM("MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM"
               "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM", on_other) }
};
static const GuiMenu over_bar = {
    GUI_BAR(3),
    { GUI_SUBMENU("File", file_menu), GUI_SUBMENU("Long", long_menu),
      GUI_SUBMENU("Broad", broad_menu) }
};

/* A second bar, shorter than the first. */
static const GuiMenu second_bar = {
    GUI_BAR(1),
    { GUI_SUBMENU("Go", tools_menu) }
};

/* By MODE; 0 is no bar. */
#define TWO_BARS 5                      /* bar, then second_bar */
static const GuiMenu *const bars[] = { 0, &bar, &too_many, &too_wide, &over_bar, &bar };

void main(void)
{
    if (gui_open() != 0) return;
    if (MODE != 0) RESULT = gui_menubar(bars[MODE]);
    if (MODE == TWO_BARS) RESULT = gui_menubar(&second_bar);
    gui_run();
    ++RAN;
    gui_close();
}
