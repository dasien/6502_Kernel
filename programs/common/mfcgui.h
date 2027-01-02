/*
 * mfcgui.h -- libmfcgui, the GUI toolkit (module bank 2) as a cc65 program sees it.
 * docs/cc65_to_prg.md, "Writing a GUI program"; docs/gui_os_design.md, Question 6.
 *
 * A GUI program keeps to these rules:
 *   - Do not call gui_open again before gui_close.
 *   - Call gui_close before the program exits. Otherwise the raster bands and the
 *     raster handler are left running.
 *   - $0400-$07FF belongs to the toolkit while it is open, so the program must not
 *     use that page.
 *   - The C stack must stay under 2 KB ($7F00-$86FF). It grows down from $8700 and
 *     nothing checks it: the __STACKSIZE__ of $1700 in mfcgui.cfg only ends the
 *     heap at $7000, and does not stop the stack growing into the font below $7F00.
 *
 * The toolkit also keeps its font at $7000-$77FF. The shared linker config,
 * programs/common/gui/mfcgui.cfg, ends a program at $6FFF and ends the heap
 * there too: malloc returns nothing at or above $7000.
 */

#ifndef MFCGUI_H
#define MFCGUI_H

/* ---- what gui_dialog returns ------------------------------------------------
 * The button pressed, or why the table was refused (nothing on screen changed).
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
#define GUI_E_FIELDS    0x26    /* more than one GUI_FIELD */
#define GUI_E_DEFAULT   0x27    /* GUI_DEFAULT names a button it does not have */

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
 *
 * GUI_FIELD(buffer) is a text field for a file name, one to a dialog. The buffer
 * is 13 bytes of RAM (char name[13], not const): up to 12 characters, an 8.3 name
 * with its dot, and a NUL. Its text when the dialog opens is the field's initial
 * text, so make it "" for an empty field; text with no NUL in the 13 bytes is cut
 * to 12 characters. When gui_dialog returns, it holds the text as typed, in
 * capitals, whichever button closed the dialog. The field takes only characters a
 * DOS name may hold, but does not check that they make a valid name. The caret
 * doesn't blink in a program's dialog yet.
 *
 * GUI_DEFAULT(button) makes GUI_OK or GUI_CANCEL the default button, which has a
 * border. Without it the default is OK, or Cancel in a dialog with no OK button.
 * Return presses the button that has the focus, marked by a dotted line under its
 * label: the default when the dialog opens. Tab moves the focus to the other
 * button. Use GUI_DEFAULT(GUI_CANCEL) where OK destroys something. The button
 * itself still needs its GUI_BUTTON.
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
#define GUI_FIELD(buffer)   { 13, (buffer) }        /* a text field: char buffer[13] */
#define GUI_BUTTON(button)  { (button), 0 }         /* GUI_OK or GUI_CANCEL */
#define GUI_DEFAULT(button) { 0x22, (const char *)(button) }  /* the default button */
#define GUI_END             { 0, 0 }                /* ends the table */

/* ---- menu tables ------------------------------------------------------------
 * Constant tables of titles and items, with no coordinates: the toolkit lays
 * them out. The count in GUI_BAR or GUI_DROPDOWN is the number of items that
 * follow. A bar has at most 15 titles that fit 80 columns; a drop-down has 1 to
 * 20 items. An item's routine runs after its menu has closed, from inside
 * gui_run. It must not call gui_close, and must not call gui_run.
 *
 *   static void on_quit(void) { gui_quit(); }
 *   static const GuiMenu file_menu = {
 *       GUI_DROPDOWN(1), { GUI_ITEM("Quit", on_quit) }
 *   };
 *   static const GuiMenu bar = {
 *       GUI_BAR(1), { GUI_SUBMENU("File", file_menu) }
 *   };
 */
typedef struct {
    const char *text;
    unsigned char type;
    const void *target;
} GuiMenuItem;

typedef struct {
    unsigned char count;
    GuiMenuItem item[];
} GuiMenu;

#define GUI_BAR(titles)          (titles)           /* a menu bar */
#define GUI_DROPDOWN(items)      (0x80 | (items))   /* a drop-down */
#define GUI_ITEM(text, routine)  { (text), 0x00, (const void *)(routine) }
#define GUI_SUBMENU(title, menu) { (title), 0x80, &(menu) }

/* ---- calls ------------------------------------------------------------------ */

/* Map the toolkit and show the plain desktop with its pointer. Returns 0, or
 * non-zero when there is no GUI ROM or no SYSTEM/DESK.FNT, with MODULE_BANK as
 * it was. Have no file open. */
unsigned char gui_open(void);

/* Back to a cleared text screen, and MODULE_BANK as gui_open found it. Only after
 * a gui_open that returned 0. */
void gui_close(void);

/* Show the dialog and wait for a button, clicked or pressed with Return. Returns
 * GUI_OK or GUI_CANCEL, or the GUI_E_* reason it was refused. Only between
 * gui_open and gui_close. */
unsigned char __fastcall__ gui_dialog(const GuiDialog *dialog);

/* Draw the menu bar across the top row. Returns 0, or the GUI_E_* reason it was
 * refused, with the screen as it was. A drop-down over a limit is found when its
 * title is clicked: nothing drops. Only between gui_open and gui_close. */
unsigned char __fastcall__ gui_menubar(const GuiMenu *bar);

/* Run the menus until an item's routine calls gui_quit. With no bar, a click
 * does nothing. Only between gui_open and gui_close. */
void gui_run(void);

/* From an item's routine: gui_run returns once the routine has. */
void gui_quit(void);

#endif
