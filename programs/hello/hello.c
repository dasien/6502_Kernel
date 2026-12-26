/*
 * hello.c -- the GUI sample: a dialog with a title, a line of text and an OK
 * button. cc65, linked with libmfcgui; its header is hello_hdr.s.
 * Runs from the desktop or from the ] prompt (HELLO).
 */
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
