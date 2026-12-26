/*
 * mfcgui.h -- libmfcgui, the GUI toolkit (module bank 2) as a cc65 program sees it.
 * docs/cc65_to_prg.md, "Writing a GUI program"; docs/gui_os_design.md, Question 6.
 *
 * A GUI program keeps to two rules:
 *   - Call gui_close before the program exits. Otherwise the raster bands and the
 *     raster handler are left running.
 *   - $0400-$07FF belongs to the toolkit while it is open, so the program must not
 *     use that page.
 *
 * The toolkit also keeps its font at $7000-$77FF. The shared linker config,
 * programs/common/gui/mfcgui.cfg, ends a program at $6FFF.
 */

#ifndef MFCGUI_H
#define MFCGUI_H

/* ---- what gui_dialog returns ------------------------------------------------
 * The button clicked, or why the table was refused (nothing on screen changed).
 * The values are mfc.inc's DLG_R_*, DLG_E_* and MENU_E_*; the gui_abi test fails
 * if one differs. */
#define GUI_OK          1
#define GUI_CANCEL      2

#define GUI_E_TALL      0x20    /* dialog too tall for its width */
#define GUI_E_NOBUTTON  0x21    /* no button */
#define GUI_E_COMMAND   0x22    /* unknown command */
#define GUI_E_NOEND     0x23    /* no end byte */
#define GUI_E_WIDE      0x24    /* dialog too wide */
#define GUI_E_OPEN      0x25    /* a dialog is already open */

/* Why a menu table is refused. */
#define GUI_E_TITLES    0x10    /* too many titles in a bar */
#define GUI_E_BAR_WIDE  0x11    /* bar too wide */
#define GUI_E_DROP_SIZE 0x12    /* drop-down empty or too wide */
#define GUI_E_ITEMS     0x13    /* too many items in a drop-down */
#define GUI_E_ORIENT    0x14    /* wrong orientation */

/* ---- dialog tables ----------------------------------------------------------
 * A constant table of what the dialog holds; the toolkit sizes it and lays it
 * out. The only coordinate is the optional one in GUI_AT.
 *
 *   static const GuiDialog hello = {
 *       GUI_CENTRE,
 *       { GUI_TITLE("Hello"), GUI_TEXT("Hello, window"),
 *         GUI_BUTTON(GUI_OK), GUI_END }
 *   };
 */
typedef struct {
    unsigned char command;
    const char *text;
} GuiItem;

typedef struct {
    unsigned char form, column, row;
    GuiItem item[];
} GuiDialog;

#define GUI_CENTRE          0x80, 0, 0              /* centred on the screen */
#define GUI_AT(column, row) 0x00, (column), (row)   /* top-left cell */

#define GUI_TITLE(text)     { 0x20, (text) }        /* the title row */
#define GUI_TEXT(text)      { 11, (text) }          /* one line of text */
#define GUI_BUTTON(button)  { (button), 0 }         /* GUI_OK or GUI_CANCEL */
#define GUI_END             { 0, 0 }                /* ends the table */

/* ---- calls ------------------------------------------------------------------ */

/* Map the toolkit and show the plain desktop with its pointer. Returns 0, or
 * non-zero when there is no GUI ROM or no SYSTEM/DESK.FNT, with MODULE_BANK as
 * it was. Have no file open. */
unsigned char gui_open(void);

/* Back to a cleared text screen, and MODULE_BANK as gui_open found it. Only after
 * a gui_open that returned 0. */
void gui_close(void);

/* Show the dialog and wait for a button. Returns GUI_OK or GUI_CANCEL, or the
 * GUI_E_* reason it was refused. Only between gui_open and gui_close. */
unsigned char __fastcall__ gui_dialog(const GuiDialog *dialog);

#endif
