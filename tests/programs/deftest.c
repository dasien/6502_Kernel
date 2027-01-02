/*
 * deftest.c -- DEFTEST.PRG, built by the test build for tests/test_gui_desk.cpp and on no
 * disk a user gets (it is not in programs/catalog.txt). One dialog whose default button is
 * Cancel, through libmfcgui; the test reads the globals by their labels.
 */
#include "mfcgui.h"

unsigned char result;
unsigned char done;

const GuiDialog ask = {
    GUI_CENTRE,
    { GUI_TITLE("Delete"), GUI_TEXT("Delete NOTES.TXT?"), GUI_DEFAULT(GUI_CANCEL),
      GUI_BUTTON(GUI_OK), GUI_BUTTON(GUI_CANCEL), GUI_END }
};

void main(void)
{
    if (gui_open() != 0) return;
    result = gui_dialog(&ask);
    done = 1;
    gui_close();
}
