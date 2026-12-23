#ifndef INCLUDE_OV02_TYA_UML_H
#define INCLUDE_OV02_TYA_UML_H

#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/menu_top_command_check.h"
#include "main/open_close_main.h"
#include "zohar/zr.h"

/* Picture slots of a UML page: slot 0 is the background tile, 1 to 7 are placed pictures. */
#define TYA_UML_IMAGE_COUNT 8

/*
 * One picture of the loaded page. The original kept the decoded 16-bit pixels behind the
 * text with a transfer header in front and uploaded them into texture memory before each
 * draw. The port keeps the picture as a runtime image of the render services, owned by the
 * slot (x1_picture.h, the slot's address is the key). A null picture is an empty slot.
 */
typedef struct TyaUmlImage {
    s16 x;           /* position in the page, from the picture table */
    s16 y;
    u16 width;       /* size of the decoded picture in pixels */
    s16 height;
    ZrImage *picture;
} TyaUmlImage;

/* Line marks a page can record: the "@*" codes of its text (see TyaUmlDispParam.marks). */
#define TYA_UML_MARK_COUNT 10

/*
 * The display parameters of a UML page view, set by tyaUmlDispParamReset. The render
 * rectangle is in the coordinates of the original drawing space (the picture's origin at
 * OV02_GS_ORIGIN_X, OV02_GS_ORIGIN_Y). clip_x and clip_y are the scroll position of the
 * page inside it. The text's draw callbacks write back what the last draw measured: the
 * height of the whole text in clip_height and the line positions of its "@*" codes in
 * marks. color is the ordering bucket of the view's draws (the text, the windows and the
 * cursors take color + 1 up to color + 15).
 */
typedef struct TyaUmlDispParam {
    int resource_id; /* 0x00: the page number, negative for none */
    u8 unmodeled_04[4];
    s16 render_x;
    s16 render_y;
    s16 render_width;
    s16 render_height;
    u64 color;
    s16 clip_x;
    s16 clip_y;
    s16 clip_width;
    s16 clip_height;        /* 0x1E: set to the height of the text by its last draw */
    int loaded_resource_id; /* 0x20: the page in the buffer */
    int bufferUsed;
    u8 mark_count;          /* 0x28: entries of marks the last draw stored */
    u8 render_scrolling;
    s16 marks[TYA_UML_MARK_COUNT]; /* 0x2C: positions of the "@*" codes, from the top of the text */
} TyaUmlDispParam;

/*
 * The keyword browser tyaUmlDatabaseMain drives: the display parameters of its list and
 * page view, the window, menu panel and two scroll cursors of the screen that owns it, and
 * the browser's own state.
 */
typedef struct TyaUmlDatabase {
    TyaUmlDispParam display; /* 0x00 */
    WindowDX *window;
    MenuTopMenuPanel *menu;
    ECursolMainData *cursorA;
    ECursolMainData *cursorB;
    s16 state;                /* 0x50: selects the step of tyaUmlDatabaseMain */
    s16 lastEntry;            /* 0x52: text lines read by dbheader_load, minus one */
    s16 listCursor;           /* 0x54 */
    s16 indexCursor;          /* 0x56: highlighted entry of the index bar */
    s16 foundCount;           /* 0x58: text records that had text */
    s16 fileIndex;            /* 0x5A */
    s16 topRow;               /* 0x5C */
    s16 rowsPerPage;          /* 0x5E */
} TyaUmlDatabase;

/* Functions and data used by other translation units. */
extern TyaUmlImage x1_image[TYA_UML_IMAGE_COUNT];
int x1_tyaUmlDispMain(TyaUmlDispParam *parameter);
int x1_tyaUmlDatabaseMain(TyaUmlDatabase *database);
int x1_tyaUmlDispParamReset(TyaUmlDispParam *parameter, int mode);
/* Gives the page loader its 1 MiB work area (the start of the U.M.N. arena). */
void x1_tyaUmlDispInit2(u8 *work_buffer);
/* The same with the loader's own work area. */
void x1_tyaUmlDispInit(void);
/* Releases all cached decoded UML pages, the cached database keyword list and GPU images. */
void x1_tyaUmlDispCacheClear(void);

#endif /* INCLUDE_OV02_TYA_UML_H */
