/* Debug overlay: the panels of the debug content registry (zdbg_content.h) drawn over the
 * presented picture, and the calls that draw a panel's contents.
 *
 * All calls are for the main thread. */
#ifndef ZOHAR_ZDBG_H
#define ZOHAR_ZDBG_H

#include "zohar/zbase.h"
#include "zohar/zp.h"
#include "zohar/zr_gpu.h"

ZOHAR_EXTERN_C_BEGIN

typedef struct ZdbgOverlay ZdbgOverlay;

ZdbgOverlay *zdbg_overlay_create(ZpWindow *window, ZrGpuDevice *gpu);
void zdbg_overlay_destroy(ZdbgOverlay *o);
/* Adds a panel to the debug content registry (zdbg_content.h): the shorthand for a developer
 * panel of the group "other" whose id is its name. The overlay argument is not used. */
void zdbg_register_panel(ZdbgOverlay *o, const char *name, void (*draw)(void *user), void *user);
/* Makes the overlay show one panel that fills the window, without the menu bar and the
 * built-in panels. */
void zdbg_overlay_set_single_panel(ZdbgOverlay *o, const char *title, void (*draw)(void *user), void *user);
/* Opens the panels whose id or English title contains one of the words of a comma separated
 * list (case does not matter), arranged side by side so that a picture of the window shows all
 * of them. Every other panel is closed. Panels added later are matched as well. Returns the
 * number of panels opened. */
int zdbg_overlay_open_panels(ZdbgOverlay *o, const char *words);
/* Keeps the places and sizes of the panels and which of them are open in a text file: read now,
 * written again a few seconds after they change and by zdbg_overlay_save_layout. Without a file
 * (the default) nothing is kept and the panels start where they always start. Returns
 * Z_ERROR_IO when an existing file cannot be read; the layout is then the default one. */
int zdbg_overlay_set_layout_file(ZdbgOverlay *o, const char *path);
/* Writes the layout file now when the layout changed since it was last written. */
void zdbg_overlay_save_layout(ZdbgOverlay *o);
/* The short messages over the game picture, for what the player must read that the game itself
 * cannot say (a disc to make ready, an automatic save, a gamepad that came). They stand at the top
 * right, under the status line, one under the other in the order given. A count of 0 removes them.
 * They are drawn only where the problems' notice is (zdbg_overlay_set_marks), also while the panels
 * are hidden. */
void zdbg_overlay_set_notices(ZdbgOverlay *o, const char *const *texts, int count);
/* Shows or hides the debug panels and their menu bar. */
void zdbg_overlay_set_visible(ZdbgOverlay *o, bool visible);
bool zdbg_overlay_visible(const ZdbgOverlay *o);
/* What the entry Settings of the panels' menu bar does: the program opens its settings. Called while the
 * overlay is built. Without it there is no entry. */
void zdbg_overlay_set_settings(ZdbgOverlay *o, void (*open)(void *user), void *user);
/* A card over the picture with a title and a line under it: the achievements' popups. */
typedef struct ZdbgPopup {
    const char *title;
    const char *text;
    float alpha; /* 0 to 1, for the fading in and out */
    const char *icon; /* a PNG file drawn at the card's left, null or "" for none */
} ZdbgPopup;
/* The popups shown now, at a place: 0 to 2 top left, middle and right, 3 to 5 the same at the
 * bottom. A count of 0 removes them. Drawn where the notices are. */
void zdbg_overlay_set_popups(ZdbgOverlay *o, const ZdbgPopup *popups, int count, int place);
/* The achievements' indicators: a boxed icon for each challenge that runs, in a row at one of the six
 * places of the popups (0 to 5, the same numbers), and one card with the icon of the progress just
 * made at its own place (null for none). The icons are PNG files; one that cannot be read yet is
 * tried again. Drawn where the popups are, stacked with them at the same place. */
#define ZDBG_PLACES 6
void zdbg_overlay_set_indicators(ZdbgOverlay *o, const char *const *icons, int count, const ZdbgPopup *progress,
                                 const char *progress_icon, int indicator_place, int progress_place);
/* The popups' fonts, TrueType files for the title and the line under it. Without them, or when a
 * file cannot be read, the overlay's own font is used. */
void zdbg_overlay_set_popup_fonts(ZdbgOverlay *o, const char *title_path, const char *text_path);
/* Centered loading card with a title, optional detail line (e.g. "42 / 107") and a progress bar
 * (0.0 to 1.0). Pass progress < 0 or a null/empty title to hide it. Drawn even while the debug
 * panels are hidden. */
void zdbg_overlay_set_loading(ZdbgOverlay *o, const char *title, const char *detail, float progress);
/* A page drawn in one window at the centre, opened and closed apart from the debug panels: the
 * tester's bug note. title is a key of the interface strings (zstr.h) or a plain title. */
void zdbg_overlay_set_page(ZdbgOverlay *o, const char *title, void (*draw)(void *user), void *user);
void zdbg_overlay_set_page_open(ZdbgOverlay *o, bool open);
bool zdbg_overlay_page_open(const ZdbgOverlay *o);
/* Whether the overlay is drawn and takes input: the debug panels are shown or the page is open. */
bool zdbg_overlay_active(const ZdbgOverlay *o);
/* Whether the problems' notice (always) and their mark (with the tester tools on) may be drawn
 * over the picture, also while the panels are hidden (zdbg_problems.h). On by default; a run that
 * nobody watches turns it off. */
void zdbg_overlay_set_marks(ZdbgOverlay *o, bool allowed);
/* Whether zdbg_overlay_build draws anything now: the overlay is active, or a notice or a mark is
 * shown. */
bool zdbg_overlay_drawn(const ZdbgOverlay *o);
/* Whether zdbg_overlay_build needs to rebuild the overlay mesh now (false when a passive status or
 * notice overlay is already cached for the current text and window size). */
bool zdbg_overlay_needs_build(const ZdbgOverlay *o);
/* Whether the overlay takes the keyboard and the gamepad from the game: while the page
 * or a single panel is open, while the F1 overlay holds navigation focus, or while a text field
 * of a debug panel is being typed into. */
bool zdbg_overlay_takes_input(const ZdbgOverlay *o);
/* Whether a text field of the debug overlay is currently being typed into. */
bool zdbg_overlay_wants_text_input(const ZdbgOverlay *o);
/* Sets whether the F1 debug overlay captures gamepad/keyboard navigation (true) or passes them
 * through to the game while panels stay visible (false). */
void zdbg_overlay_set_nav_focus(ZdbgOverlay *o, bool focus);
bool zdbg_overlay_nav_focus(const ZdbgOverlay *o);
/* The overlay's font: a TrueType or OpenType file at a size in pixels (0 for the built-in
 * size), or null or "" for the built-in font, which has the Latin letters of ISO 8859-1 only. A
 * language in another script needs a font file that has its letters. It takes effect at the next
 * build. Returns Z_ERROR_NOT_FOUND, and keeps the font in use, for a file that cannot be read. */
int zdbg_overlay_set_font(ZdbgOverlay *o, const char *path, float size);
/* The rectangle of the window, in pixels, that the game picture takes: the layers of the world
 * drawing (zdbg_world.h) are fitted to it. Without it they are fitted to the whole window. */
void zdbg_overlay_set_picture_rect(ZdbgOverlay *o, int x, int y, int width, int height);
/* The picture's width in drawing units, for the pointer's place in the picture: ZR_GAME_WIDTH or more. */
void zdbg_overlay_set_picture_width(ZdbgOverlay *o, int units);
/* Hands an event to the overlay. Returns true when the overlay used it and the game must not. */
bool zdbg_overlay_event(ZdbgOverlay *o, const ZpEvent *event);
/* Builds this frame's overlay. The list stays valid until the next call. Null when hidden. */
const ZrGpuUiList *zdbg_overlay_build(ZdbgOverlay *o);

/* ---- Values, units and states, shared by panels, watch values and the console ---- */

typedef enum ZdbgUnit {
    ZDBG_UNIT_NONE = 0, /* a plain number */
    ZDBG_UNIT_MS,       /* milliseconds */
    ZDBG_UNIT_BYTES,    /* shown in B, KiB, MiB or GiB */
    ZDBG_UNIT_PERCENT,
    ZDBG_UNIT_FRAMES, /* logic frames of the game */
    ZDBG_UNIT_SECONDS,
    ZDBG_UNIT_PER_SECOND,
    ZDBG_UNIT_COUNT /* a whole number of things */
} ZdbgUnit;

/* What a value means for a reader. The colour is never the only signal: the text says it too. */
typedef enum ZdbgState {
    ZDBG_STATE_PLAIN = 0,   /* no judgement, the panel's text colour */
    ZDBG_STATE_GOOD = 1,    /* green: normal */
    ZDBG_STATE_WARNING = 2, /* yellow: worth a look */
    ZDBG_STATE_ERROR = 3,   /* red: wrong */
    ZDBG_STATE_INACTIVE = 4 /* grey: not applicable now */
} ZdbgState;

/* One entry of a list to choose from: the value given to the code, the name typed on the
 * command line and the console ("cf0210", "medical_kit"), and the label shown in a panel (plain
 * text, already in the reader's language, or null for the name). */
typedef struct ZdbgChoice {
    int value;
    const char *name;
    const char *label;
} ZdbgChoice;

/* A short line at the top right of the window, shown in the colour of the state even while the
 * debug panels are hidden: a mark that the program runs in an unusual way ("Paused"). Null or ""
 * removes it. It takes no input. */
void zdbg_overlay_set_status(ZdbgOverlay *o, const char *text, ZdbgState state);

/* A value with its unit, as panels show it: "4.20 ms", "27.9 MiB", "12 frames". */
void zdbg_format_value(double value, ZdbgUnit unit, char *out, size_t size);

/* ---- Drawing in a panel from C ----
 *
 * Thin wrappers of the interface library for the draw functions of panels that are written in
 * C. They are valid only inside a panel's draw function. A label may end in "##id" to tell
 * equal labels apart, and the part after the marks is not shown. */

void zdbg_text(const char *format, ...) ZOHAR_PRINTF(1, 2);
/* color: red in the low byte, then green, blue and alpha. */
void zdbg_text_colored(uint32_t rgba, const char *format, ...) ZOHAR_PRINTF(2, 3);
void zdbg_separator(void);
void zdbg_same_line(void);
bool zdbg_button(const char *label);
bool zdbg_checkbox(const char *label, bool *value);
/* Returns true when the user changed the value. */
bool zdbg_input_int(const char *label, int *value);
bool zdbg_input_text(const char *label, char *text, size_t size);
bool zdbg_selectable(const char *label, bool selected);
/* A bar filled to fraction (0 to 1) with the text on it. width 0 fills the panel's width. */
void zdbg_progress_bar(float fraction, float width, const char *text);
void zdbg_plot_lines(const char *label, const float *values, int count, int offset, float min, float max, float height);
void zdbg_push_id(int id);
void zdbg_pop_id(void);
/* A header that folds its contents. Returns true while open. */
bool zdbg_collapsing_header(const char *label, bool open_at_first);
/* Tables: begin, then one zdbg_table_column per column and zdbg_table_headers, then rows made of
 * zdbg_table_next_row and one zdbg_table_next_column per cell. zdbg_end_table only when begin
 * returned true. scroll_height > 0 makes the table scroll in a box of that height. */
bool zdbg_begin_table(const char *id, int columns, float scroll_height);
void zdbg_table_column(const char *name);
void zdbg_table_headers(void);
void zdbg_table_next_row(void);
void zdbg_table_next_column(void);
void zdbg_end_table(void);
/* A scrolling box. Returns true while it is drawn, and zdbg_end_child follows either way. */
bool zdbg_begin_child(const char *id, float width, float height);
void zdbg_end_child(void);
/* Scrolls the current box or panel to its end when it was at the end (a log that follows). */
void zdbg_scroll_to_end_if_at_end(void);

/* ---- Calls for panels that people other than their author read ----
 *
 * Text arguments are shown as given: a translated text is looked up first (zstr_get). */

/* Text broken at the panel's width. */
void zdbg_text_wrapped(const char *format, ...) ZOHAR_PRINTF(1, 2);
/* A tooltip for the item drawn last, shown while the mouse is over it (also when disabled). */
void zdbg_tooltip(const char *text);
/* A grey (?) mark with the text as its tooltip. */
void zdbg_help_mark(const char *text);
/* Text in the colour of a state. */
void zdbg_text_state(ZdbgState state, const char *format, ...) ZOHAR_PRINTF(2, 3);
/* A plot of values from 0 to max with a line across it at budget, the most a value should be
 * (the time a frame may take). overlay is shown over the plot, null for none. */
void zdbg_plot_budget(const char *label, const float *values, int count, int offset, float max, float budget,
                      float height, const char *overlay);
/* A small coloured label, for a verdict such as "too slow" beside a figure. */
void zdbg_badge(const char *text, ZdbgState state);
/* One row of a two-column table begun with zdbg_begin_table(id, 2, ...): the label in the first
 * column, the value in the second in the colour of the state. */
void zdbg_value_row(const char *label, const char *value_text, ZdbgState state);
/* A label and a bar filled to value / limit with "12 of 64" (with the unit) on it, coloured by
 * the state. A limit of 0 or less shows the value alone. */
void zdbg_meter(const char *label, double value, double limit, ZdbgUnit unit, ZdbgState state);
/* A list to choose from, with a filter field when it is long. *value is a ZdbgChoice value;
 * returns true when the reader chose another one. */
bool zdbg_combo(const char *label, const ZdbgChoice *choices, int count, int *value);
/* Items between these two calls are greyed and cannot be used when reason is not null, and the
 * reason is their tooltip. The calls pair even when reason is null. */
void zdbg_begin_disabled(const char *reason);
void zdbg_end_disabled(void);
/* A button that asks the question with Yes and No before it acts. Returns true on Yes. */
bool zdbg_confirm_button(const char *label, const char *question);

/* ---- Value editors ---- */

/* A slider from min to max, the value written with format ("%.2f"). Returns true while the
 * reader changes the value. */
bool zdbg_slider_float(const char *label, float *value, float min, float max, const char *format);
/* A colour swatch with red, green and blue (1 is full) that opens a colour picker. Values above
 * 1 are kept (a light may be brighter than white). Returns true while the reader changes it. */
bool zdbg_color_edit3(const char *label, float rgb[3]);
/* Puts the text on the system clipboard. */
void zdbg_copy_text(const char *text);

ZOHAR_EXTERN_C_END

#endif
