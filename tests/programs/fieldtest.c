/*
 * fieldtest.c -- FIELDTEST.PRG, built by the test build for tests/test_gui_desk.cpp
 * and on no disk a user gets (it is not in programs/catalog.txt). One dialog with a
 * text field, through libmfcgui; the test reads the globals by their labels.
 */
#include "mfcgui.h"

char name[13] = "OLD.TXT";
unsigned char result;
unsigned char done;

const GuiDialog ask = {
    GUI_CENTRE,
    { GUI_TITLE("Rename"), GUI_TEXT("New name:"), GUI_FIELD(name),
      GUI_BUTTON(GUI_OK), GUI_BUTTON(GUI_CANCEL), GUI_END }
};

void main(void)
{
    if (gui_open() != 0) return;
    result = gui_dialog(&ask);
    done = 1;
    gui_close();
}
