/*
 * OV01 original TU 9: 0x00a26018..0x00a2c3a0 (91 functions)
 */
#include "common.h"
#include "x1_release.h"
#include "ov01/actor.h"
#include "ov01/data_eth_name_get.h"
#include "shared.h"
#include "ov01/battle_init.h"
#include "ov01/calc.h"
#include "ov01/data_unit_org_get.h"
#include "ov01/gr_gp_init.h"
#include "ov01/menu.h"
#include "x1_battle_ui.h"
#include "x1_run_report.h"
#include "x1_boot.h"
#include "x1_field_screens.h"
#include "zohar/zlog.h"
#include "x1_picture.h"
#include "zohar/zr.h"
#include "x1_text.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"
#include "main/xgl_pad.h"

/* The pad's direction bits: PAD_UP | PAD_RIGHT | PAD_DOWN | PAD_LEFT. */
#define PAD_DPAD_MASK 0xF000

extern const signed char x1_menu0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyzText[];
extern const signed char x1_menuJpText4[];
void x1_menuStatSprite(GrPacket *packet, int x, int y, int width, int height, int srcX, int srcY);
extern int x1_rnd(int max);

/*
 * statTbl: an array of pointers, indexed by charaId, each pointing at a
 * 0-terminated run of 0xC-byte entries. menuStatIconChk reads each entry's
 * flags word as a bitmask tested against the statFlags mask argument.
 */
typedef struct StatIconEntry {
    int flags; /* +0x00 */
    int srcX;  /* +0x04 */
    int srcY;  /* +0x08 */
} StatIconEntry;
static StatIconEntry *statTbl[8];

typedef struct MenuRGBA {
    unsigned char r;
    unsigned char g;
    unsigned char b;
    unsigned char a;
} MenuRGBA;

/* The shared sprite colour, the word 0x80808080. */
extern const MenuRGBA x1_menuNeutralGray;
void x1_menuStatSpriteRGB(GrPacket *packet, int x, int y, int width, int height, int srcX, int srcY, const MenuRGBA *rgba);

/* ---- Drawing ----
 *
 * The original built each draw of this file as a packet of the battle's primitive builder
 * (gr_gp_init.c): register writes that chose the texture window, its palette, the blend and
 * the filter, then sprites, lines and quads, sent when the function was done. The port draws
 * the same primitives into the frame being built, through the 2D interface of the render
 * services, with the same corners, colors, texture regions, blend and order. The packet
 * argument of the drawing functions is kept for their callers and no longer used.
 *
 * menuDraw holds what the register writes chose, for the draws that follow them, as the
 * original's drawing state stayed set between packets. Positions are pixels of the 512 by
 * 448 picture. The original added the origin of the picture in its drawing space and gave
 * positions with 4 fraction bits, which x1_screen_vertex takes. Texture positions are
 * texels of the window the original sampled.
 */

/* The depth of every draw of the interface: the original's 16777212.0 written as an integer. */
#define SPRITE_Z 16777212.0f
#define MENU_DEPTH 0xFFFFFCu

/* The windows of the status sheets: 1024 by 256 texels of 8-bit indices, read with a buffer
 * width of 16 (1024 texels). */
#define MENU_TEXTURE_BUFFER_WIDTH 16

/* The blend codes of the original: four selectors of two bits, A, B, C and D of
 * (A - B) * C + D (0 source, 1 destination, 2 nothing, and for C 2 the constant). */
#define MENU_BLEND_OPAQUE 0x00
#define MENU_BLEND_NORMAL 0x44

static struct {
    const void *sheet;       /* the set whose upload is in the texture area (menuTexTrans, menuStatTexTrans) */
    unsigned int base;       /* the window's base, in blocks from the set's load address */
    unsigned int palette;    /* the palette's base, likewise */
    unsigned int blendCode;  /* MENU_BLEND_ and the codes below */
    unsigned int blendFix;   /* the constant of a blend with C = 2 */
    int linear;              /* the texture is filtered when enlarged or reduced */
} menuDraw;

/* The named blend of a blend code, as far as the interface uses them. */
static int menuBlendName(unsigned int code) {
    unsigned int a = code & 3, b = (code >> 2) & 3, c = (code >> 4) & 3, d = (code >> 6) & 3;

    if (a == b) {
        return d == 0 ? ZR_BLEND_NONE : d == 1 ? ZR_BLEND_KEEP : ZR_BLEND_ZERO;
    }
    if (a == 0 && b == 1 && d == 1) {
        return c == 2 ? ZR_BLEND_FIXED : ZR_BLEND_NORMAL;
    }
    if (a == 0 && b == 2 && d == 1) {
        return c == 2 ? ZR_BLEND_FIXED_ADD : ZR_BLEND_ADD;
    }
    if (a == 2 && b == 0 && d == 1) {
        return c == 2 ? ZR_BLEND_FIXED_SUBTRACT : ZR_BLEND_SUBTRACT;
    }
    if (a == 1 && b == 2 && d == 0) {
        return c == 2 ? ZR_BLEND_DARKEN_FIXED_ADD : ZR_BLEND_NORMAL;
    }
    return ZR_BLEND_NORMAL;
}

/* The register block of the *EnvMake functions: the window of the uploaded sheet at texture
 * base tbp read through the palette at cbp, the blend, no filter. The bases are those of
 * dataXtxAdrGet, blocks of the texture memory. */
static void menuDrawEnv(unsigned int tbp, unsigned int cbp, unsigned int blendCode) {
    menuDraw.base = tbp - X1_BATTLE_UI_SET_AREA;
    menuDraw.palette = cbp - X1_BATTLE_UI_SET_AREA;
    menuDraw.blendCode = blendCode;
    menuDraw.blendFix = 0;
    menuDraw.linear = 0;
}

/* The draw state: the alpha test lets through what is not fully transparent and the depth
 * test passes everything (the original's test setting 0x3000D). The original wrote no depth
 * buffer register here. The menus are drawn by object tasks, which run as a final packet
 * callback of the render step (objExec2) after nmlModelFlush and the 2D effect pass: the
 * first ends with ZBUF_1 writing the depth and the second, when it draws, ends with
 * SGsRestoreEnv doing the same, and no object task writes ZBUF_1. So the depth is written. */
static void menuDrawState(ZrState *state, ZrImage *image) {
    zr_state_default(state);
    state->blend = menuBlendName(menuDraw.blendCode);
    state->fixed_alpha = menuDraw.blendFix;
    state->alpha_test = ZR_ATEST_NOTEQUAL;
    state->alpha_ref = 0;
    state->depth_test = ZR_DEPTH_ALWAYS;
    state->depth_write = 1;
    state->texture_function = ZR_TFX_MODULATE;
    state->texture_alpha = 1;
    state->filter_linear = menuDraw.linear != 0;
    if (image != 0) {
        state->texture.kind = ZR_TEXTURE_IMAGE;
        state->texture.image = image;
    }
}

typedef struct MenuTexture {
    ZrImage *image;
    int left, top, width, height;
} MenuTexture;

/* The image of the current window, or 0 when there is no frame or no such picture. */
static ZrFrame *menuDrawBegin(MenuTexture *texture) {
    ZrFrame *frame = x1_screen_frame();

    memset(texture, 0, sizeof(*texture));
    if (frame == 0) {
        return 0;
    }
    if (menuDraw.sheet != 0) {
        texture->image =
            x1_battle_ui_texture_at(menuDraw.sheet, menuDraw.base, MENU_TEXTURE_BUFFER_WIDTH,
                                    X1_TEXTURE_FORMAT_INDEX_8, menuDraw.palette, &texture->left, &texture->top,
                                    &texture->width, &texture->height);
    }
    return frame;
}

static uint32_t menuRgba(const MenuRGBA *color) {
    return x1_screen_rgba(color->r, color->g, color->b, color->a);
}

/* A vertex at (x, y) with 4 fraction bits counted from the picture's corner and the texel
 * (u, v) of the window. */
static void menuVertex(Zr2dVertex *vertex, int x, int y, uint32_t rgba, const MenuTexture *texture, float u,
                       float v) {
    float s = 0.0f;
    float t = 0.0f;

    if (texture != 0 && texture->image != 0) {
        s = (u - (float)texture->left) / (float)texture->width;
        t = (v - (float)texture->top) / (float)texture->height;
    }
    x1_screen_vertex(vertex, x + X1_SCREEN_ORIGIN_X, y + X1_SCREEN_ORIGIN_Y, MENU_DEPTH, rgba, s, t);
}

/* One textured sprite between the pixels (x0, y0) and (x1, y1), with the texels (u0, v0) and
 * (u1, v1) at its corners: what grPutSpr wrote. */
static void menuSprite(int x0, int y0, int x1, int y1, int u0, int v0, int u1, int v1, const MenuRGBA *color) {
    MenuTexture texture;
    ZrFrame *frame = menuDrawBegin(&texture);
    ZrState state;
    Zr2dVertex corners[2];
    uint32_t rgba = menuRgba(color);

    if (frame == 0 || texture.image == 0) {
        return;
    }
    /* PORT: a button of the status sheet is drawn from the picture with the buttons of the set
     * the player chose (x1_battle_ui_buttons). */
    menuDrawState(&state, x1_battle_ui_buttons(texture.image, u0, v0, u1, v1));
    zr_2d_set_state(frame, &state);
    menuVertex(&corners[0], x0 * 16, y0 * 16, rgba, &texture, (float)u0, (float)v0);
    menuVertex(&corners[1], x1 * 16, y1 * 16, rgba, &texture, (float)u1, (float)v1);
    zr_2d_sprite(frame, corners);
}

/* A quad of four corners in strip order, positions in pixels: textured with the texels u, v
 * (grPutFT4), or of one color (grPutF4). */
static void menuQuad(const float x[4], const float y[4], const float *u, const float *v, const MenuRGBA *color,
                     int wholePixels) {
    MenuTexture texture;
    ZrFrame *frame = menuDrawBegin(&texture);
    ZrState state;
    Zr2dVertex corners[4];
    uint32_t rgba = menuRgba(color);
    int i;

    if (frame == 0 || (u != 0 && texture.image == 0)) {
        return;
    }
    menuDrawState(&state, u != 0 ? texture.image : 0);
    zr_2d_set_state(frame, &state);
    for (i = 0; i < 4; i++) {
        /* grPutF4 took whole pixels, grPutFT4 the position with its fraction. */
        int px = wholePixels ? (int)x[i] * 16 : (int)(x[i] * 16.0f);
        int py = wholePixels ? (int)y[i] * 16 : (int)(y[i] * 16.0f);

        menuVertex(&corners[i], px, py, rgba, u != 0 ? &texture : 0, u != 0 ? u[i] : 0.0f, v != 0 ? v[i] : 0.0f);
    }
    zr_2d_strip(frame, corners, 4);
}

static void menuDrawBlend(unsigned int code, unsigned int fix);
static void menuDrawFilter(int linear);

/* A line of one color between two pixels (grPutF2). */
static void menuLine(int x0, int y0, int x1, int y1, const MenuRGBA *color) {
    MenuTexture texture;
    ZrFrame *frame = menuDrawBegin(&texture);
    ZrState state;
    Zr2dVertex ends[2];
    uint32_t rgba = menuRgba(color);

    if (frame == 0) {
        return;
    }
    menuDrawState(&state, 0);
    zr_2d_set_state(frame, &state);
    menuVertex(&ends[0], x0 * 16, y0 * 16, rgba, 0, 0.0f, 0.0f);
    menuVertex(&ends[1], x1 * 16, y1 * 16, rgba, 0, 0.0f, 0.0f);
    zr_2d_lines(frame, ends, 2);
}

void x1_menuATBEnvMake(void *packet);
void x1_menuEventTimerDispSub(ObjectTask *task, GrPacket *packet);

/*
 * One entry of a battle window's command list (0xC bytes). The ether and item
 * result functions read the chosen entry's id.
 */
typedef struct MenuWinCommand {
    const char *name;     /* +0x00: string-table entry (ether and item windows) */
    const char *help;     /* +0x04: string-table entry */
    signed char disabled; /* +0x08 */
    unsigned char amount; /* +0x09: EP cost (ether window) or owned count (item window) */
    short id;             /* +0x0A */
} MenuWinCommand;

/*
 * The ether/item window's parameter record: eBattleWinOpen's argument and
 * eBattleWinMain's (same layout as EndouBattleWindowParams). The result
 * functions load the command list, store the pad word and read the selection
 * (-1 for none).
 */
typedef struct MenuBattleWin {
    int x;                    /* +0x00 */
    int y;                    /* +0x04 */
    int color;                /* +0x08 */
    int unk0C;                /* +0x0C */
    int w;                    /* +0x10 */
    MenuWinCommand *commands; /* +0x14 */
    const char *title;        /* +0x18 */
    int buttons;              /* +0x1C */
    int selection;            /* +0x20 */
    unsigned char unmodeled_24[4];
} MenuBattleWin;

/* Keep source-owned local BSS objects in their original address order;
 * intervening original-only storage remains C-owned between runs. */
static ObjectTask *pMenuBat;
static ObjectTask *pPreObj;
static ObjectTask *pAtbObj;
static ObjectTask *pKeyGuideObj;
static ObjectTask *pBoostObj;
static ObjectTask *pCritObj;
static ObjectTask *pStatObj[4];
static ObjectTask *pStockObj[5];
static float ETRotDist;
static int eventTimer;
static int eventTimerX;
static float RingRot;
static int mapHDist;
static int menuResBat;
static MenuBattleWin ethWin;
static MenuBattleWin itmWin;
/* The ether or the item window is open: the logic draws it, once per logic frame. */
static int menuWinOpen;
/* The list window that is open. */
static MenuBattleWin *menuWinCurrent;
/* The buttons a list window took on drawn frames without a logic frame's start, kept until the
 * logic reads them (menuListResultFrame). */
static int menuListLatched;

extern unsigned int x1_objSerialGet(const void *task);

/*
 * The interface between two logic frames. The rings turn, the map panel opens, the gauges fill
 * and the damage numbers bounce in the objects' steps, once per logic frame. A picture inside a
 * logic frame draws each of them at the part of its step that the picture reaches, from the
 * value the step found to the value it left (x1_menuShowBegin), and the logic's values are put
 * back after the draw (x1_menuShowEnd). A picture at the end of a logic frame, and every picture
 * of a loop of whole logic frames, draws the logic's values.
 */
typedef struct MenuShowFloat {
    uint64_t frame; /* the logic frame, plus one, the step kept `from` in */
    float from;
    float logic;
} MenuShowFloat;

typedef struct MenuShowStat {
    uint64_t frame;
    unsigned int serial; /* the status object it was kept for */
    float from[4];       /* ap, hp, ep, bp */
    float logic[4];
} MenuShowStat;

#define MENU_SHOW_DMG_COUNT 16

typedef struct MenuShowDmg {
    uint64_t frame;
    ObjectTask *task;
    unsigned int serial;
    int from;
    int logic;
    int countFrom; /* the countdown the step found */
} MenuShowDmg;

/* A stock face's width as its step found it, for the pictures inside the logic frame. */
typedef struct MenuShowStock {
    uint64_t frame; /* the logic frame, plus one, the step kept `from` in */
    int from;
} MenuShowStock;

static MenuShowFloat showETRot;
static MenuShowFloat showRingRot;
static MenuShowFloat showMapH;
static MenuShowStat showStat[4];
static MenuShowDmg showDmg[MENU_SHOW_DMG_COUNT];
static MenuShowStock showStock[5];
static float showReached = 1.0f; /* the part of the logic frame the draw in progress shows */
static int showActive;           /* the draw in progress shows values between two logic frames */

/* The logic frame, plus one, that the step running now belongs to. */
static uint64_t menuShowFrame(void) {
    return x1_xglStepLogicFrame() + 1;
}

/* The logic frame, plus one, that the picture being drawn on the render thread belongs to. */
static uint64_t menuShowDrawFrame(void) {
    return x1_xglStepDrawLogicFrame() + 1;
}

/* An angle part of the way from `from` to `to`, the short way round. */
static float menuShowAngle(float from, float to, float reached) {
    float difference = to - from;

    if (difference > 3.1415927f) {
        difference -= 6.2831855f;
    } else if (difference < -3.1415927f) {
        difference += 6.2831855f;
    }
    return from + difference * reached;
}

extern int x1_frameCntGet(void);

/* Twice the logic frame count that a pulse reads. A picture inside a logic frame reads it part of
 * the way from the count before the step to the count after it. */
static int menuShowCountTwice(void) {
    if (!showActive) {
        return x1_frameCntGet() * 2;
    }
    return (int)floorf(((float)(x1_frameCntGet() - 1) + showReached) * 2.0f);
}

void x1_menuInitBat(void) {
    pMenuBat = 0;
}

/*
 * The battle menu's command tables, one 0x10-byte row per menu line, indexed
 * by menuSel. menuBatObjFree reads the command id at +0x04, which
 * menuCmdExecChk checks. chaTbl serves units without CALC_UNIT_FLAG_IS_AGWS,
 * agwsTbl units with it.
 */
typedef struct MenuBatCmdEntry {
    int iconRow; /* +0x00: menuBatObjDraw's icon row, times 0x14 */
    int command; /* +0x04 */
    int offsetX; /* +0x08: clamps the line's x offset (menuBatObjDraw) */
    int offsetY; /* +0x0C: clamps the line's y offset (menuBatObjDraw) */
} MenuBatCmdEntry;
static MenuBatCmdEntry chaTbl_00A3F038[5];
static MenuBatCmdEntry agwsTbl_00A3F088[5];

/* Work block of the battle menu task. */
typedef struct MenuBatWork {
    unsigned char unmodeled_00[0x80];
    BattleUnit *unit; /* +0x80: the unit the menu commands */
    unsigned char unmodeled_84[0x90 - 0x80 - sizeof(BattleUnit *)];
    Vector4 pos; /* +0x90: the window's screen origin (menuOpenBat stores x = 8, z = 292, y = 0) */
    unsigned char unmodeled_A0[0xF0 - 0xA0];
    Vector4 splinePoints[2]; /* +0xF0: calcSpline's output, the lines' offset (menuBatObjDraw) */
} MenuBatWork;
_Static_assert(offsetof(MenuBatWork, pos) == 0x90, "the movement block of an object's work starts at +0x90");

/* The highlighted menu line (0..4, wrapping) and its animation counter. */
static int menuSel;
static int menuSelCnt;
void x1_menuBatObj(ObjectTask *task);

/* The task scheduler calls its step with the task's prefix, which starts the object task, and
 * ignores the result. These steps adapt the menu objects' functions to that slot. */
struct XglTaskPrefix;
#define MENU_OBJ_STEP(step, call)                                                                                      \
    static int step(struct XglTaskPrefix *prefix) {                                                                    \
        ObjectTask *task = (ObjectTask *)prefix;                                                                       \
        (void)task;                                                                                                    \
        call;                                                                                                          \
        return 0;                                                                                                      \
    }
MENU_OBJ_STEP(menuBatObjStep, x1_menuBatObj(task))
void x1_menuBatObjDraw(ObjectTask *task);
int x1_sndSysSePlay(int soundId);
static Vector4 cPoint[4];
/* The spline that brings the lines of the command menu in (calc.c). */
static CalcSpline sSp;
extern ObjectTask *x1_objEntry2(int (*schedulerCallback)(struct XglTaskPrefix *task), void (*callback)(ObjectTask *task));
extern void x1_objStdInit(ObjectTask *task);

/* Opens the battle command menu for unit. */
void x1_menuOpenBat(BattleUnit *unit) {
    ObjectTask *task;
    Vector4 *pos;
    MenuBatCmdEntry *table;
    float x;
    float y;

    menuResBat = 0;
    menuSel = 0;
    menuSelCnt = 0;
    task = x1_objEntry2(menuBatObjStep, x1_menuBatObjDraw);
    x1_objStdInit(task);
    pos = &((MenuBatWork *)task->work)->pos;
    pos->x = 8.0f;
    pos->z = 292.0f;
    pos->y = 0.0f;
    if (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) {
        table = agwsTbl_00A3F088;
    } else {
        table = chaTbl_00A3F038;
    }
    table += 4;
    x = table->offsetX;
    y = table->offsetY;
    cPoint[0].x = 0.0f;
    cPoint[0].z = 0.0f;
    cPoint[1].x = 0.0f;
    cPoint[1].z = 0.0f;
    cPoint[2].x = x;
    cPoint[2].z = y;
    cPoint[3].x = x;
    cPoint[3].z = y;
    x1_calcSplineInit(&sSp, cPoint, 4, 4);
    pMenuBat = task;
    ((MenuBatWork *)task->work)->unit = unit;
    x1_sndSysSePlay(7);
}

void x1_objRemove(ObjectTask *task);
int x1_sndSysSePlay(int soundId);

void x1_menuCloseBat(void) {
    menuResBat = 0;
    x1_objRemove(pMenuBat);
    pMenuBat = 0;
    x1_sndSysSePlay(8);
}

int x1_menuResultBat(void) {
    return menuResBat;
}

/* The ether or the item window is open. */
int x1_menuWinOpenChk(void) {
    return menuWinOpen;
}

int x1_menuOpenChkBat(void) {
    return pMenuBat != 0;
}

/* The port's battle pilot (x1_battle_pilot.h): the highlighted line of the command menu (-1
 * while it is closed) and the highlighted lines of the ether and item windows. */
void x1_menuPilotView(int *batLine, int *ethLine, int *itmLine) {
    *batLine = pMenuBat != 0 ? menuSel : -1;
    *ethLine = ethWin.selection;
    *itmLine = itmWin.selection;
}

/* obj.c (ov01/tu001): returns the address of the command entry the task's
 * work block currently selects. */
void *x1_objCmdPtrGet(ObjectTask *task);
void x1_menuBatObjFree(ObjectTask *task);

/* Battle menu task callback: runs the pad handling in menuBatObjFree. */
void x1_menuBatObj(ObjectTask *task) {
    void *work;

    x1_objCmdPtrGet(task);
    x1_menuBatObjFree(task);
    /* The original keeps the call and epilogue for this last call rather than a
     * tail jump: a post-call read blocks the compiler's sibcall lowering and
     * is then removed as dead code. */
    work = task->work;
}

extern int x1_dataPadRead(int padNo);
extern int x1_dataPadReadFrame(int padNo);
int x1_menuCmdExecChk(BattleUnit *unit, int command);

/*
 * Reads the pad for the battle menu: moves the highlighted line, plays the
 * cursor sound, and on a confirmed command sets menuResBat to its id.
 *
 * It runs once per drawn frame: from the menu's step on the frame that holds a logic frame's
 * start, and from x1_menuBatFrame on the others, with the buttons of the frame
 * (dataPadReadFrame), so a press acts in the frame it is made in. A chosen command stays in
 * menuResBat until the logic has read it: only the step of a logic frame, which runs after the
 * logic, clears it.
 */
void x1_menuBatObjFree(ObjectTask *task) {
    BattleUnit *unit;
    MenuBatCmdEntry *table;

    if (!x1_Step.tick && menuResBat != 0) {
        x1_StepPadTaken(0, PAD_CROSS, PAD_CROSS);
        return;
    }
    unit = ((MenuBatWork *)task->work)->unit;
    if (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) {
        table = agwsTbl_00A3F088;
    } else {
        table = chaTbl_00A3F038;
    }
    if (x1_dataPadReadFrame(1) & PAD_DOWN) {
        /* A local, not a literal: the original keeps the 4 in a register for the comparison. */
        int lastLine = 4;

        menuSel++;
        if (menuSel > lastLine) {
            menuSel = 0;
        }
        menuSelCnt = 0;
        x1_sndSysSePlay(SE_CURSOR);
    } else if (x1_dataPadReadFrame(1) & PAD_UP) {
        menuSel--;
        if (menuSel < 0) {
            menuSel = 4;
        }
        menuSelCnt = 0;
        x1_sndSysSePlay(SE_CURSOR);
    }
    if (x1_dataPadReadFrame(1) & PAD_CIRCLE) {
        if (x1_menuCmdExecChk(unit, table[menuSel].command) != 0) {
            menuResBat = table[menuSel].command;
            x1_sndSysSePlay(SE_DECIDE);
        } else {
            x1_sndSysSePlay(SE_BUZZER);
        }
        return;
    }
    if (x1_dataPadReadFrame(1) & PAD_CROSS) {
        x1_sndSysSePlay(SE_CANCEL);
    }
    if (x1_Step.tick) {
        menuResBat = 0;
    }
}

/* The command menu's buttons on a drawn frame that holds no logic frame's start. */
void x1_menuBatFrame(void) {
    if (pMenuBat != 0) {
        x1_menuBatObjFree(pMenuBat);
    }
}

extern const MenuRGBA x1_menuStartGray;
void x1_menuTexTrans(void);
static float menuShowReached(void);

/* The command window's fly-in on the pictures of a logic frame (menuBatObjDraw). */
static ObjectTask *batFlyTask;
static unsigned int batFlySerial;
static Vector4 batFlyFrom;
static Vector4 batFlyTo;
static Vector4 batFlyShown;
void x1_menuEnvMake(void *packet);

/*
 * Draws the battle command window: five lines, with the highlighted one
 * stepping through its animation frames and then showing its command icon.
 */
void x1_menuBatObjDraw(ObjectTask *task) {
    GrPacket *packet = 0;
    MenuRGBA col;
    MenuBatCmdEntry *table;
    int *anchor; /* the current line's offsetY; its offsetX is anchor[-1] */
    MenuBatWork *work;
    float fx;
    float fy;
    int i;
    int y;
    int x;
    BattleUnit *unit;
    int cx;
    int cy;
    int t;

    work = task->work;
    fx = work->pos.x;
    fy = work->pos.z;
    unit = work->unit;
    col = x1_menuStartGray;
    /* The command window keeps its distance to the left edge of the picture. */
    x1_frame_anchor_set(ZR_ANCHOR_LEFT);
    /* The fly-in point this picture shows. The step of the spline belongs to the frame that holds
     * a logic frame's start: it shows the way from the point that the logic frame before showed
     * to the point the spline stands at, and the frames after it in the logic frame go on along
     * that way. */
    if (batFlyTask != task || batFlySerial != x1_objSerialGet(task)) {
        batFlyTask = task;
        batFlySerial = x1_objSerialGet(task);
        batFlyFrom = work->splinePoints[0];
        batFlyTo = work->splinePoints[0];
    }
    if (x1_StepDrawTick) {
        batFlyFrom = batFlyTo;
        batFlyTo = work->splinePoints[0];
    }
    batFlyShown = work->splinePoints[0];
    {
        float reached = menuShowReached();

        if (reached < 1.0f) {
            batFlyShown.x = batFlyFrom.x + (batFlyTo.x - batFlyFrom.x) * reached;
            batFlyShown.z = batFlyFrom.z + (batFlyTo.z - batFlyFrom.z) * reached;
        } else {
            batFlyShown.x = batFlyTo.x;
            batFlyShown.z = batFlyTo.z;
        }
    }
    x = (int)fx;
    y = (int)fy;
    if (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) {
        table = agwsTbl_00A3F088;
    } else {
        table = chaTbl_00A3F038;
    }
    x1_menuTexTrans();
    x1_menuEnvMake(packet);
    /* Lines from the bottom (4) up to the top (0). */
    i = 4;
    anchor = &table[4].offsetY;
    do {
        cx = (int)batFlyShown.x;
        if (!(batFlyShown.x < (float)anchor[-1])) {
            cx = anchor[-1];
        }
        cy = (int)batFlyShown.z;
        if (!(batFlyShown.z < (float)anchor[0])) {
            cy = anchor[0];
        }
        if (menuSel == i) {
            x1_menuStatSprite(packet, x + cx, y + cy, 0x8E, 0x20, 0, menuSelCnt << 5);
            if (menuSelCnt == 3) {
                if (x1_menuCmdExecChk(unit, table[menuSel].command) != 0) {
                    x1_menuStatSprite(packet, x + cx + 0x1B, y + cy + 7, 0x69, 0x14, 0x8F, table[menuSel].iconRow * 0x14);
                } else {
                    x1_menuStatSpriteRGB(packet, x + cx + 0x1B, y + cy + 7, 0x69, 0x14, 0x8F,
                                      table[menuSel].iconRow * 0x14, &col);
                }
            } else if (x1_StepDrawTick) {
                /* The highlighted line's animation goes on once per logic frame: a frame that
                 * starts none draws it as it stands. */
                t = menuSelCnt + 1;
                menuSelCnt = t;
                if (t >= 4) {
                    menuSelCnt = 3;
                }
            }
        } else {
            x1_menuStatSprite(packet, x + cx, y + cy, 0x8E, 0x20, 0, 0);
        }
        i -= 1;
        anchor -= 4;
    } while (i >= 0);
    /* The lines fly in by one step of the spline per logic frame. */
    if (x1_StepDrawTick) {
        x1_calcSpline(&sSp, &work->splinePoints[0], 2);
    }
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

extern int x1_dataItmBoxChk(int id);
extern int x1_curPosProcInit(BattleUnit *unit, int mode);
extern int x1_calcDblActChk(BattleUnit *unit);
int x1_menuEtherNumChk(BattleUnit *unit);

/* Whether a battle menu command can run for this unit. */
int x1_menuCmdExecChk(BattleUnit *unit, int command) {
    int i;
    int n;
    int ret;
    short baseCharaId;

    switch (command) {
    case 1:
        if (x1_calcStatGet(unit, 1, 0x1000) == 0) {
            if (x1_menuEtherNumChk(unit) != 0) {
                ret = 1;
                break;
            }
        }
        ret = 0;
        break;
    case 2:
        n = 0;
        i = 1;
        do {
            n += x1_dataItmBoxChk(i++);
        } while (i < 0x23);
        if (n != 0) {
            if (!(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS)) {
                ret = 1;
                break;
            }
        }
        ret = 0;
        break;
    case 5: ret = x1_curPosProcInit(unit, 6) != 0; break;
    case 4:
        if (x1_cfEventGet() & 4) {
            goto zero;
        }
        if (!(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) && (x1_calcUPGet(unit)->flags & 0x20)) {
            goto zero;
        }
        if ((x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) && (x1_calcUPGet(unit)->linkedUnit->flags & 0x20)) {
            goto zero;
        }
        if (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) {
            goto one;
        }
        baseCharaId = x1_calcUPGet(unit)->baseCharaId;
        ret = 0;
        if (baseCharaId != 0) {
            goto one;
        }
        break;
    case 6: ret = x1_calcDblActChk(unit) != 0; break;
    case 3:
    one:
        ret = 1;
        break;
    default:
    zero:
        ret = 0;
        break;
    }
    return ret;
}

/* Counts the unit's ether slots that hold an ether. */
int x1_menuEtherNumChk(BattleUnit *unit) {
    int count;
    int slot;

    count = 0;
    for (slot = 0; slot < 12; slot++) {
        if (x1_calcUPGet(unit)->etherId[slot] != 0) {
            count++;
        }
    }
    return count;
}

/*
 * One line of the ether window: name and help are string-table words, the
 * window stores the disabled flag at +0x8, the EP cost at +0x9 and the id
 * (0 when the line is disabled) at +0xA.
 */
static MenuWinCommand ethBw[13];
EthRecord *x1_dataEthGet(int id);
int x1_calcTakeEpGet(BattleUnit *unit, int tecId);
int x1_calcEthEnableChk(BattleUnit *unit, int id);
void x1_eBattleWinOpen(void *window);

/* Fills the ether window's command list from the unit's ethers and opens the window. */
void x1_menuOpenEth(BattleUnit *unit) {
    MenuWinCommand *e;
    short *p;
    int i;
    int n;
    int id;
    signed char dis;
    int ok;

    i = 0xB;
    n = 0;
    e = ethBw;
    p = x1_calcUPGet(unit)->etherId;
    do {
        id = *p;
        p++;
        if (id != 0) {
            e->name = x1_dataEthNameGet(id)[0];
            e->help = x1_dataEthNameGet(id)[1];
            e->amount = x1_calcTakeEpGet(unit, x1_dataEthGet(id)->tecId);
            ok = x1_calcEthEnableChk(unit, id);
            dis = 0;
            if (ok == 0) {
                dis = 1;
                id = 0;
            }
            e->id = id;
            n++;
            e->disabled = dis;
            e++;
        }
    } while (--i >= 0);
    ethBw[n].name = 0;
    ethWin.x = 0x10;
    ethWin.y = 0x6C;
    ethWin.color = 0xFFFFFD;
    ethWin.w = 0xF0;
    ethWin.title = x1_text(X1_TEXT_OV01_MENU_ETHER_LIST_TEXT);
    ethWin.commands = ethBw;
    ethWin.unk0C = 0;
    x1_eBattleWinOpen(&ethWin);
    menuWinOpen = 1;
    menuWinCurrent = &ethWin;
    menuListLatched = 0;
    x1_sndSysSePlay(7);
}

void x1_eBattleWinClose(void *window);

void x1_menuCloseEth(void) {
    x1_eBattleWinClose(&ethWin);
    menuWinOpen = 0;
    x1_sndSysSePlay(8);
}

void x1_eBattleWinMain(void *window);
extern int x1_dataPadFrameMode(void);
extern void x1_eBattleWinMainFrame(void *window, int input, int wrap_pressed, int pressed, int handle);
extern int x1_eBattleWinFrameSelect(int input, int wrap_pressed);
extern int x1_manListCancelFrame(void);

/*
 * The list windows take their buttons once per drawn frame when the frame pads serve the menus
 * (dataPadFrameMode). On a drawn frame without a logic frame's start, x1_menuListFrame moves the
 * cursor with the frame's buttons, plays the sounds of a choice and keeps the pressed buttons
 * for the logic. On the frame of a logic frame's start, menuListResultFrame takes that frame's
 * buttons, hands the logic the kept ones with them and prints the window. After a choice
 * (circle, cross or triangle) the window waits for the logic: the cursor stays where it was
 * chosen and further presses wait for the next logic frame. A press is handled once: the
 * windows read only the frame pads, never the logic frame's pad, which carries the presses made
 * between two logic frames.
 */
#define MENU_LIST_CHOICE (PAD_CIRCLE | PAD_CROSS | PAD_TRIANGLE)

/* The sound of a choice in a list window, as the results play it. */
static void menuListSound(MenuBattleWin *win, int selection, int buttons) {
    if (selection == -1) {
        return;
    }
    if (buttons & PAD_CIRCLE) {
        if (win->commands[selection].id != 0) {
            x1_sndSysSePlay(SE_DECIDE);
        } else {
            x1_sndSysSePlay(SE_BUZZER);
        }
    } else if (buttons & PAD_CROSS) {
        x1_sndSysSePlay(SE_CANCEL);
    }
}

/* The result of a list window on the frame of a logic frame's start, with the frame pads. */
static int menuListResultFrame(MenuBattleWin *win, int *id) {
    const XglPadRecord *pad = &x1_PadFrame[0];
    int frameButtons = (pad->direction_pressed & ~PAD_DPAD_MASK) | (pad->direction_repeated & PAD_DPAD_MASK);
    int handle = (menuListLatched & MENU_LIST_CHOICE) == 0;
    int buttons = menuListLatched | (handle ? frameButtons : 0);

    menuListLatched = 0;
    win->buttons = buttons;
    x1_eBattleWinMainFrame(win, pad->direction_repeated, pad->direction_pressed, pad->pressed, handle);
    if (win->selection == -1) {
        *id = win->selection;
    } else {
        *id = win->commands[win->selection].id;
        if (handle) {
            menuListSound(win, win->selection, frameButtons);
        }
    }
    return buttons;
}

/* A list window's buttons on a drawn frame that holds no logic frame's start. */
void x1_menuListFrame(void) {
    const XglPadRecord *pad = &x1_PadFrame[0];
    int pressed;
    int selection;

    if (!menuWinOpen || menuWinCurrent == 0 || !x1_dataPadFrameMode()) {
        return;
    }
    if (menuListLatched & MENU_LIST_CHOICE) {
        return;
    }
    selection = x1_eBattleWinFrameSelect(pad->direction_repeated, pad->direction_pressed);
    pressed = pad->direction_pressed & ~PAD_DPAD_MASK;
    menuListSound(menuWinCurrent, selection, pressed);
    /* A cancel alone closes the list at once, as the state machine's cancel branch does. */
    if ((pressed & MENU_LIST_CHOICE) == PAD_CROSS && x1_manListCancelFrame()) {
        pressed &= ~PAD_CROSS;
    }
    menuListLatched |= pressed;
}

/*
 * The ether window's result: pad 2's direction bits (0xF000) replace pad 1's
 * before eBattleWinMain reads them. Stores the chosen ether's id (0 for an
 * unusable line, -1 for no selection) to *ethId and plays the decide, buzzer
 * or cancel sound. Returns the button word.
 */
int x1_menuResultEth(int *ethId) {
    int held;
    int buttons;

    if (x1_dataPadFrameMode()) {
        return menuListResultFrame(&ethWin, ethId);
    }
    held = x1_dataPadRead(2) & PAD_DPAD_MASK;
    buttons = x1_dataPadRead(1) & ~PAD_DPAD_MASK;
    buttons |= held;
    ethWin.buttons = buttons;
    x1_eBattleWinMain(&ethWin);
    if (ethWin.selection == -1) {
        *ethId = ethWin.selection;
    } else {
        *ethId = ethWin.commands[ethWin.selection].id;
        if (buttons & PAD_CIRCLE) {
            if (*ethId != 0) {
                x1_sndSysSePlay(SE_DECIDE);
            } else {
                x1_sndSysSePlay(SE_BUZZER);
            }
        } else if (buttons & PAD_CROSS) {
            x1_sndSysSePlay(SE_CANCEL);
        }
    }
    return buttons;
}

/*
 * One line of the item window: a MenuWinCommand, with the owned count (the
 * dataItmBoxChk result) at +0x9 in place of the EP cost.
 */
static MenuWinCommand itmBw[101];
int x1_calcItmEnableChk(BattleUnit *unit, int id);

/* Fills the item window's command list from the owned items and opens the window. */
void x1_menuOpenItm(BattleUnit *unit) {
    MenuWinCommand *e;
    int i;
    int n;
    int cnt;
    int id;
    signed char dis;
    int ok;

    i = 1;
    e = itmBw;
    n = 0;
    x1_calcUPGet(unit);
    do {
        id = i;
        cnt = x1_dataItmBoxChk(i);
        if (cnt > 0) {
            e->name = x1_dataItmNameGet(i)[0];
            e->help = x1_dataItmNameGet(i)[1];
            e->amount = cnt;
            ok = x1_calcItmEnableChk(unit, i);
            dis = 0;
            if (ok == 0) {
                dis = 1;
                id = 0;
            }
            e->id = id;
            n++;
            e->disabled = dis;
            e++;
        }
        i++;
    } while (i < 0x24);
    itmBw[n].name = 0;
    itmWin.x = 0x10;
    itmWin.y = 0x6C;
    itmWin.color = 0xFFFFFD;
    itmWin.w = 0xF0;
    itmWin.title = x1_text(X1_TEXT_OV01_MENU_ITEMS_LIST_TEXT);
    itmWin.commands = itmBw;
    itmWin.unk0C = 0;
    x1_eBattleWinOpen(&itmWin);
    menuWinOpen = 1;
    menuWinCurrent = &itmWin;
    menuListLatched = 0;
    x1_sndSysSePlay(7);
}

void x1_menuCloseItm(void) {
    x1_eBattleWinClose(&itmWin);
    menuWinOpen = 0;
    x1_sndSysSePlay(8);
}

/* Item-window counterpart of menuResultEth: stores the chosen item id to *itmId. */
int x1_menuResultItm(int *itmId) {
    int held;
    int buttons;

    if (x1_dataPadFrameMode()) {
        return menuListResultFrame(&itmWin, itmId);
    }
    held = x1_dataPadRead(2) & PAD_DPAD_MASK;
    buttons = x1_dataPadRead(1) & ~PAD_DPAD_MASK;
    buttons |= held;
    itmWin.buttons = buttons;
    x1_eBattleWinMain(&itmWin);
    if (itmWin.selection == -1) {
        *itmId = itmWin.selection;
    } else {
        *itmId = itmWin.commands[itmWin.selection].id;
        if (buttons & PAD_CIRCLE) {
            if (*itmId != 0) {
                x1_sndSysSePlay(SE_DECIDE);
            } else {
                x1_sndSysSePlay(SE_BUZZER);
            }
        } else if (buttons & PAD_CROSS) {
            x1_sndSysSePlay(SE_CANCEL);
        }
    }
    return buttons;
}

/*
 * The +0x90 movement block of an object's work record: the current position
 * and the target objStdMove moves it toward. Shared by the stock faces
 * (MenuStockWork) and the critical indicator (MenuCritWork).
 */
typedef struct MenuObjTransform {
    Vector4 position; /* +0x00 */
    float ap;         /* +0x10: the status window's displayed values */
    float hp;         /* +0x14 */
    float ep;         /* +0x18 */
    unsigned char unmodeled_1c[0x14];
    float bp; /* +0x30 */
    unsigned char unmodeled_34[0x2C];
    Vector4 target;                   /* +0x60: where the object moves to */
    unsigned char unmodeled_70[0x10]; /* +0x70: tail of the record, not accessed here */
} MenuObjTransform;

/*
 * The critical-indicator object's work, shared by menuCritObj and
 * menuCritObjDraw: menuStatDispCreate registers both on the same task and
 * menuCritDispOn writes the work. +0x80 is an int count, stored by
 * menuCritDispOn and tested by menuCritObjDraw and menuCritObj.
 */
typedef struct MenuCritWork {
    u32 flags; /* +0x00: bit 2 hides the indicator */
    unsigned char unmodeled_04[0x7C];
    int count; /* +0x80: 0 draws the banner without a digit */
    unsigned char unmodeled_84[0xC];
    MenuObjTransform transform; /* +0x90: menuCritObjDraw reads
                                 * position.x/z; menuCritDispOn
                                 * takes work+0x90 once and seeds both points */
} MenuCritWork;

/* Bit of MenuCritWork.flags that hides the indicator: menuCritDispOff sets
 * it and menuCritObjDraw skips drawing while it is set. An enum constant
 * rather than a macro. */
enum MenuCritWorkFlag { MENU_CRIT_HIDDEN = 0x4 };

/* The indicator's work record. */
static __inline__ MenuCritWork *menuCritWorkGet(ObjectTask *task) {
    return task->work;
}

typedef struct MenuStockWork {
    u32 flags; /* +0x00: bit 0x4 hides the face */
    unsigned char unmodeled_04[0x6C];
    int frameCount; /* +0x70: menuStockObj adds 1 every
                     * update; command 3 moves the face
                     * only once it is nonzero */
    unsigned char unmodeled_74[4];
    struct {
        int value;
    } width;       /* +0x78: menuStockStart seeds 4;
                    * menuStockObj adds 4 while it is below
                    * 0x14 and writes 0x14 otherwise;
                    * menuStockObjDraw passes it as the
                    * sprite width */
    int stockSlot; /* +0x7C: menuStockDead indexes
                    * actStockGet() with it */
    int index;     /* +0x80: the face's pStockObj slot;
                    * menuStockDead decrements every later
                    * face's index by one */
    unsigned char unmodeled_84[0xC];
    MenuObjTransform transform; /* +0x90: menuStockDead writes its target */
} MenuStockWork;

/* Screen x/z of each stock face, read as int pairs. menuStockDead also indexes
 * this table. */
typedef struct MenuStockPos {
    int x;
    int z;
} MenuStockPos;
extern MenuStockPos x1_stockPosTbl[5];

void *x1_objCmdTailGet(ObjectTask *task);

/* Bit of MenuStockWork.flags that hides a face: menuStockStart sets it for
 * the fifth face and clears it for the other four; menuStockObjDraw tests it. */
enum MenuStockWorkFlag { MENU_STOCK_HIDDEN = 0x4 };

/* A stock face's work record. */
static __inline__ MenuStockWork *menuStockWorkGet(ObjectTask *task) {
    return task->work;
}

/*
 * The status window's +0x90 block (the same span as MenuObjTransform in the
 * other objects): the window position, then the displayed values that
 * menuPlStatPut truncates to ints.
 */
typedef struct MenuStatDisplay {
    Vector4 position; /* +0x00 */
    float ap;         /* +0x10 */
    float hp;         /* +0x14 */
    float ep;         /* +0x18 */
    unsigned char unmodeled_1c[0x30 - 0x1C];
    float bp; /* +0x30 */
} MenuStatDisplay;

/*
 * The status-icon task's own work record, as far as menuStatObjDraw,
 * menuStatNamePut and menuPlStatPut read it. menuStatNamePut reads the
 * character id and the icon slot (+0x78, +0x7c) and passes them to
 * menuStatIconChk/dataStatNameGet as the character id and the icon slot to
 * check. menuStatObjDraw reads +0x80 and compares it against actUnitGet()'s
 * BattleUnit *, showing the name popup only for the currently active unit.
 */
typedef struct MenuStatObjWork MenuStatObjWork;
struct MenuStatObjWork {
    unsigned char unmodeled_00[0x78];
    int charaId;      /* +0x78 */
    int iconSlot;     /* +0x7C */
    BattleUnit *unit; /* +0x80 */
    unsigned char unmodeled_84[0x90 - 0x80 - sizeof(BattleUnit *)];
    MenuStatDisplay display; /* +0x90 */
};
_Static_assert(offsetof(MenuStatObjWork, display) == 0x90, "the movement block of an object's work starts at +0x90");

/*
 * objCmdPtrGet's return record as this TU reads it: the selector word at
 * +0x00 and the argument at +0x04.
 */
typedef struct MenuCmdEntryView MenuCmdEntryView;
struct MenuCmdEntryView {
    int selector; /* +0x00 */
    int argument; /* +0x04: menuATBObj counts it down under selector 1 */
};

/*
 * The battle map's height value. menuStatDispCreate starts it at 0x40 along
 * with mapHDist, and menuATBObj steps it by 8 per update toward mapHDist.
 * menuMapHSet moves mapHDist to one of the two rest values. menuMapDisp
 * offsets the map by 0x40 - mapH; menuATBObjDraw draws the map item and
 * target line only while it is 0x40, and menuCritObjDraw draws the critical
 * indicator only while it is 0x14.
 */
static int mapH;

/* The two values mapH rests at: menuMapHSet(nonzero) selects MENU_MAP_H_SET,
 * and menuMapHSet(0) and menuStatDispCreate select MENU_MAP_H_RESET. */
enum MenuMapH { MENU_MAP_H_SET = 0x14, MENU_MAP_H_RESET = 0x40 };

static float ETRot;

void x1_menuATBObj(ObjectTask *task);
void x1_menuATBObjDraw(ObjectTask *task);
void x1_menuKeyGuideObj(void);
void x1_menuKeyGuideObjDraw(ObjectTask *guideTask);
void x1_menuBoostObj(ObjectTask *task);
void x1_menuBoostObjDraw(ObjectTask *task);
int x1_menuCritObj(ObjectTask *task);
void x1_menuCritObjDraw(ObjectTask *task);
void x1_menuStockObj(ObjectTask *task);
void x1_menuStockObjDraw(ObjectTask *task);
void x1_menuStatObj(ObjectTask *task);
void x1_menuStatObjDraw(ObjectTask *task);
void x1_menuStatPreObj(void);
MENU_OBJ_STEP(menuStatPreObjStep, x1_menuStatPreObj())
MENU_OBJ_STEP(menuATBObjStep, x1_menuATBObj(task))
MENU_OBJ_STEP(menuKeyGuideObjStep, x1_menuKeyGuideObj())
MENU_OBJ_STEP(menuBoostObjStep, x1_menuBoostObj(task))
MENU_OBJ_STEP(menuCritObjStep, x1_menuCritObj(task))
MENU_OBJ_STEP(menuStockObjStep, x1_menuStockObj(task))
MENU_OBJ_STEP(menuStatObjStep, x1_menuStatObj(task))
void x1_menuStatPreObjDraw(ObjectTask *task);
extern void x1_menuTimeSet(int time);
extern int x1_unitTblGet(int side, BattleUnit ***table);
/* The z every status icon starts at. Its own enum type keeps that read out of
 * the int alias set of the task work stores. */
enum MenuStatStartZ { MENU_STAT_START_Z = -88 };
extern const enum MenuStatStartZ x1_menuStatStartZ;

/* The common head of an on-screen object's work record: the flag word and
 * the +0x90 movement block. */
typedef struct MenuObjWork {
    u32 flags; /* +0x00: bit 2 hides the object */
    unsigned char unmodeled_04[0x8C];
    MenuObjTransform transform; /* +0x90 */
} MenuObjWork;

/* The views of this file share the work slot of obj.c (0x110 bytes) and its movement block. */
#define MENU_WORK_SLOT_SIZE 0x110
_Static_assert(offsetof(MenuObjWork, transform) == 0x90 && sizeof(MenuObjWork) <= MENU_WORK_SLOT_SIZE,
               "an object's work view moved");
_Static_assert(offsetof(MenuCritWork, transform) == 0x90 && sizeof(MenuCritWork) <= MENU_WORK_SLOT_SIZE,
               "an object's work view moved");
_Static_assert(offsetof(MenuStockWork, transform) == 0x90 && sizeof(MenuStockWork) <= MENU_WORK_SLOT_SIZE,
               "an object's work view moved");
_Static_assert(sizeof(MenuStatObjWork) <= MENU_WORK_SLOT_SIZE, "an object's work view moved");

void x1_objStdInit(ObjectTask *task);
void *x1_objCmdPush(ObjectTask *task);

static __inline__ MenuStatObjWork *menuStatWorkGet(ObjectTask *task) {
    return task->work;
}

/*
 * Creates the battle status display: the ATB, key guide, boost and critical
 * objects, five stock faces, and one status object per unit in unit table 0.
 */
void x1_menuStatDispCreate(void) {
    MenuCmdEntryView *entry;
    MenuObjTransform *transform;
    ObjectTask *task;
    BattleUnit **units;
    float x;
    float stockX;
    float stockZ;
    int count;
    int i;
    int offset;
    const enum MenuStatStartZ *startZ = &x1_menuStatStartZ;

    pPreObj = x1_objEntry2(menuStatPreObjStep, x1_menuStatPreObjDraw);
    x1_objStdInit(pPreObj);

    /* Fixed-position objects. */
    pAtbObj = x1_objEntry2(menuATBObjStep, x1_menuATBObjDraw);
    x = 376.0f;
    x1_objStdInit(pAtbObj);
    transform = &((MenuObjWork *)pAtbObj->work)->transform;
    transform->position.x = x;
    transform->position.y = 0.0f;
    transform->position.z = 608.0f;
    entry = x1_objCmdPush(pAtbObj);
    entry->selector = 1;
    entry->argument = 10;
    entry = x1_objCmdPush(pAtbObj);
    entry->selector = 2;
    transform->target.x = x;
    transform->target.y = 0.0f;
    transform->target.z = 300.0f;
    mapH = mapHDist = 64;
    RingRot = 0.0f;
    x1_menuTimeSet(x1_rnd(3));
    ETRot = ETRotDist;

    pKeyGuideObj = x1_objEntry2(menuKeyGuideObjStep, x1_menuKeyGuideObjDraw);
    x1_objStdInit(pKeyGuideObj);
    transform = &((MenuObjWork *)pKeyGuideObj->work)->transform;
    transform->position.x = 8.0f;
    transform->position.y = 0.0f;
    transform->position.z = 292.0f;

    pBoostObj = x1_objEntry2(menuBoostObjStep, x1_menuBoostObjDraw);
    x1_objStdInit(pBoostObj);
    transform = &((MenuObjWork *)pBoostObj->work)->transform;
    transform->position.x = 260.0f;
    transform->position.y = 0.0f;
    transform->position.z = 404.0f;
    ((MenuObjWork *)pBoostObj->work)->flags |= MENU_CRIT_HIDDEN;

    pCritObj = x1_objEntry2(menuCritObjStep, x1_menuCritObjDraw);
    x1_objStdInit(pCritObj);
    menuCritWorkGet(pCritObj)->count = -1;
    transform = &menuCritWorkGet(pCritObj)->transform;
    transform->position.x = 576.0f;
    transform->position.y = 0.0f;
    transform->position.z = 310.0f;
    menuCritWorkGet(pCritObj)->flags |= MENU_CRIT_HIDDEN;

    /* Stock faces; the fifth one starts hidden. */
    for (i = 0; i < 5; i++) {
        task = x1_objEntry2(menuStockObjStep, x1_menuStockObjDraw);
        x1_objStdInit(task);
        transform = &menuStockWorkGet(task)->transform;
        stockX = x1_stockPosTbl[i].x;
        stockZ = x1_stockPosTbl[i].z;
        menuStockWorkGet(task)->index = i;
        transform->position.y = 0.0f;
        transform->position.x = stockX;
        menuStockWorkGet(task)->stockSlot = i;
        transform->position.z = stockZ;
        if (i >= 4) {
            menuStockWorkGet(task)->flags |= MENU_STOCK_HIDDEN;
        }
        pStockObj[i] = task;
    }

    /* One status object per unit. */
    count = x1_unitTblGet(0, &units);
    offset = 0;
    for (i = 0; i < count; i++) {
        BattleUnit *unit = units[i];

        if (unit == 0) {
            pStatObj[i] = 0;
        } else {
            task = x1_objEntry2(menuStatObjStep, x1_menuStatObjDraw);
            x = offset;
            x1_objStdInit(task);
            offset += 172;
            transform = (MenuObjTransform *)&menuStatWorkGet(task)->display;
            pStatObj[i] = task;
            transform->ap = 0;
            transform->hp = x1_calcUPGet(unit)->currentHp;
            transform->ep = x1_calcUPGet(unit)->currentEp;
            transform->bp = 0;
            menuStatWorkGet(task)->charaId = 7;
            transform->position.z = *startZ;
            menuStatWorkGet(task)->iconSlot = 0x8000;
            transform->position.x = x;
            transform->position.y = 0;
            menuStatWorkGet(task)->unit = unit;
            entry = x1_objCmdPush(task);
            entry->selector = 1;
            entry->argument = 10;
            entry = x1_objCmdPush(task);
            entry->selector = 2;
            transform->target.z = 16.0f;
            transform->target.x = x;
            transform->target.y = 0;
        }
    }
}

/* Removes the status display objects and closes the battle, ether and item windows. */
void x1_menuStatDispRemove(void) {
    int i;

    if (pPreObj != 0) {
        x1_objRemove(pPreObj);
        pPreObj = 0;
    }
    if (pAtbObj != 0) {
        x1_objRemove(pAtbObj);
        pAtbObj = 0;
    }
    if (pKeyGuideObj != 0) {
        x1_objRemove(pKeyGuideObj);
        pKeyGuideObj = 0;
    }
    if (pBoostObj != 0) {
        x1_objRemove(pBoostObj);
        pBoostObj = 0;
    }
    if (pCritObj != 0) {
        x1_objRemove(pCritObj);
        pCritObj = 0;
    }
    for (i = 0; i < 5; i++) {
        if (pStockObj[i] != 0) {
            x1_objRemove(pStockObj[i]);
            pStockObj[i] = 0;
        }
    }
    for (i = 0; i < 3; i++) {
        if (pStatObj[i] != 0) {
            x1_objRemove(pStatObj[i]);
            pStatObj[i] = 0;
        }
    }
    if (pMenuBat != 0) {
        x1_menuCloseBat();
    }
    x1_menuCloseEth();
    x1_menuCloseItm();
}

/* Empty body, as in the original. */
void x1_menuStatPreObj(void) {}

void x1_menuStatTexTrans(void);

void x1_menuStatPreObjDraw(ObjectTask *task) {
    x1_menuStatTexTrans();
}

int x1_objCmdNext(ObjectTask *task);
void x1_objHatoVec(ObjectTask *task, int direction);
int x1_objStdMove(ObjectTask *task);

/*
 * The ATB gauge object's update: runs its queued command (1 waits out the
 * argument count, 2 moves the gauge), steps mapH by 8 toward mapHDist inside
 * the two rest heights, and turns the event-timer ring (ETRot) by 8 degrees
 * per update toward ETRotDist, snapping once within one step.
 */
void x1_menuATBObj(ObjectTask *task) {
    MenuCmdEntryView *entry;
    float step;
    float twoPi;
    float rot;
    float distance;

    showETRot.frame = menuShowFrame();
    showETRot.from = ETRot;
    showMapH.frame = showETRot.frame;
    showMapH.from = (float)mapH;
    entry = x1_objCmdPtrGet(task);
    /* Unsigned switch; the case 2 body is written ahead of case 1 to match the
     * original's layout. */
    switch ((unsigned int)entry->selector) {
    case 0: break;
    case 2:
        x1_objHatoVec(task, 8);
        if (x1_objStdMove(task) != 0) {
            x1_objCmdNext(task);
        }
        break;
    case 1:
        entry->argument--;
        if (entry->argument < 0) {
            x1_objCmdNext(task);
        }
        break;
    }
    if (mapH != mapHDist) {
        if (mapH > mapHDist) {
            mapH -= 8;
        } else {
            mapH += 8;
        }
        if (mapH > MENU_MAP_H_RESET) {
            mapH = MENU_MAP_H_RESET;
        }
        if (mapH < MENU_MAP_H_SET) {
            mapH = MENU_MAP_H_SET;
        }
    }
    step = 0.13962634f;
    if (ETRot != ETRotDist) {
        twoPi = 6.2831855f;
        rot = ETRot + step;
        ETRot = rot;
        if (rot > twoPi) {
            ETRot = rot - twoPi;
        }
        distance = ETRot - ETRotDist;
        /* The absolute value sits inside the condition, as in the original,
         * which tests against step on both arms. */
        if (((distance < 0.0f) ? -distance : distance) < step) {
            ETRot = ETRotDist;
        }
    }
}

/* Empty body, as in the original. */
void x1_menuKeyGuideObj(void) {}

void x1_menuKeyGuideDisp(ObjectTask *guideTask, BattleUnit *unitTask, int phase);

void x1_menuKeyGuideObjDraw(ObjectTask *guideTask) {
    BattleUnit *unit;
    int phase;

    unit = x1_manWorkGet()->unitTask;
    phase = x1_manWorkGet()->controlPhase;
    /* The key guide lies in the same place as the command window: at the left edge. */
    x1_frame_anchor_set(ZR_ANCHOR_LEFT);
    x1_menuKeyGuideDisp(guideTask, unit, phase);
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

int x1_menuStatIconChk(int charaId, int iconSlot);
extern int x1_calcStatGetNorm(BattleUnit *unit, int category, int flag);

/*
 * Per-frame update of a unit's status object: runs its command, eases the
 * displayed ap/hp/ep/bp values toward the unit's values, and cycles the
 * status icon once its countdown runs out.
 */
void x1_menuStatObj(ObjectTask *arg0) {
    MenuCmdEntryView *cmd;
    BattleUnit *unit;
    CalcUnitParam *up;
    MenuStatDisplay *display;
    f32 *p0;
    f32 *p1;
    f32 *p2;
    f32 *p3;
    f32 d0;
    f32 n0;
    f32 d1;
    f32 n1;
    f32 d2;
    f32 n2;
    f32 d3;
    f32 n3;
    int i;
    int j;
    int idx;
    int ret;
    int cur;
    int bit;

    display = &((MenuStatObjWork *)arg0->work)->display;
    for (i = 0; i < 4; i++) {
        if (pStatObj[i] == arg0) {
            showStat[i].frame = menuShowFrame();
            showStat[i].serial = x1_objSerialGet(arg0);
            showStat[i].from[0] = display->ap;
            showStat[i].from[1] = display->hp;
            showStat[i].from[2] = display->ep;
            showStat[i].from[3] = display->bp;
        }
    }
    cmd = x1_objCmdPtrGet(arg0);
    switch ((unsigned int)cmd->selector) {
    case 0: break;
    case 2:
        x1_objHatoVec(arg0, 8);
        if (x1_objStdMove(arg0) != 0) {
            cmd->argument = 0;
            x1_objCmdNext(arg0);
        }
        return;
    case 1:
        if (--cmd->argument < 0) {
            cmd->argument = 0;
            x1_objCmdNext(arg0);
        }
        return;
    }
    /* Each displayed value snaps when it is within 0.5 of the target, and
     * otherwise moves a fixed fraction of the way there. */
    p0 = &display->ap;
    p1 = &display->hp;
    p2 = &display->ep;
    p3 = &display->bp;
    unit = ((MenuStatObjWork *)arg0->work)->unit;
    up = x1_calcUPGet(unit);

    d0 = up->dblActKind - *p0;
    if (d0 < 0.0f) {
        n0 = -d0;
        if (n0 < 0.5f)
            goto snap0;
        goto lerp0;
    }
    if (d0 < 0.5f) {
    snap0:
        *p0 = up->dblActKind;
    } else {
    lerp0:
        *p0 = *p0 + (up->dblActKind - *p0) * 0.25f;
    }
    d1 = up->currentHp - *p1;
    if (d1 < 0.0f) {
        n1 = -d1;
        if (n1 < 0.5f)
            goto snap1;
        goto lerp1;
    }
    if (d1 < 0.5f) {
    snap1:
        *p1 = up->currentHp;
    } else {
    lerp1:
        *p1 = *p1 + (up->currentHp - *p1) * 0.125f;
    }
    d2 = up->currentEp - *p2;
    if (d2 < 0.0f) {
        n2 = -d2;
        if (n2 < 0.5f)
            goto snap2;
        goto lerp2;
    }
    if (d2 < 0.5f) {
    snap2:
        *p2 = up->currentEp;
    } else {
    lerp2:
        *p2 = *p2 + (up->currentEp - *p2) * 0.125f;
    }
    d3 = up->bpGauge - *p3;
    if (d3 < 0.0f) {
        n3 = -d3;
        if (n3 < 0.5f)
            goto snap3;
        goto lerp3;
    }
    if (d3 < 0.5f) {
    snap3:
        *p3 = up->bpGauge;
    } else {
    lerp3:
        *p3 = *p3 + (up->bpGauge - *p3) * 0.125f;
    }
    /* Without any status bits, the object resets to character 7 and icon 0x8000. */
    j = 0;
    for (i = 0; i < 7; i++) {
        j |= x1_calcStatGetNorm(unit, i, 0x7FFF);
    }
    if (j == 0) {
        ((MenuStatObjWork *)arg0->work)->charaId = 7;
        ((MenuStatObjWork *)arg0->work)->iconSlot = 0x8000;
        return;
    }
    cur = ((MenuStatObjWork *)arg0->work)->charaId;
    bit = ((MenuStatObjWork *)arg0->work)->iconSlot & 0xFFFF;
    /* When the countdown is spent, pick the next icon: first the current
     * unit's next bit, then the other units in turn. */
    if (cmd->argument <= 0 && bit != 0) {
        cmd->argument = 0x1E;
        ret = -1;
        if (x1_menuStatIconChk(cur, x1_calcStatGetNorm(unit, cur, bit)) == -1) {
            ((MenuStatObjWork *)arg0->work)->charaId = 7;
            ((MenuStatObjWork *)arg0->work)->iconSlot = 0x8000;
        }
        for (i = 0; i < 8; i++) {
            idx = (cur + i) % 8;
            for (j = bit >> 1; j != 0; j >>= 1) {
                ret = x1_menuStatIconChk(idx, x1_calcStatGetNorm(unit, idx, j));
                if (ret != -1) {
                    ((MenuStatObjWork *)arg0->work)->charaId = idx;
                    ((MenuStatObjWork *)arg0->work)->iconSlot = j;
                    break;
                }
            }
            if (ret != -1)
                break;
            bit = 0x8000;
        }
        if (ret == -1) {
            for (j = 0x4000; j != 0; j >>= 1) {
                if (x1_menuStatIconChk(cur, x1_calcStatGetNorm(unit, cur, j)) != -1) {
                    ((MenuStatObjWork *)arg0->work)->charaId = cur;
                    ((MenuStatObjWork *)arg0->work)->iconSlot = j;
                    break;
                }
            }
        }
    }
    cmd->argument--;
}

/* Advances the boost ring's rotation by one step. */
void x1_menuBoostObj(ObjectTask *task) {
    float twoPi;
    float rot;

    showRingRot.frame = menuShowFrame();
    showRingRot.from = RingRot;
    x1_objCmdPtrGet(task);
    twoPi = 6.2831855f;
    rot = RingRot - 0.034906585f;
    RingRot = rot;
    if (rot > twoPi) {
        RingRot = rot - twoPi;
    }
}

/* actStockGet returns the action-stock table; menuBoostObjDraw tests its
 * entries 4 and 5 for null. */
extern BattleUnit **x1_actStockGet(void);
void x1_menuBoostObjDrawCha(ObjectTask *task);
void x1_menuBoostObjDrawSel(ObjectTask *task);

void x1_menuBoostObjDraw(ObjectTask *task) {
    if (x1_actStockGet()[4] == 0 && x1_actStockGet()[5] == 0) {
        x1_menuBoostObjDrawSel(task);
        return;
    }
    x1_menuBoostObjDrawCha(task);
}

extern void x1_xglMatrixUnit(float matrix[4][4]);
extern void x1_xglVectorMulMat(float *dst, float mtx[4][4], void *src);
extern void x1_grRotMatrix(float dst[4][4], float src[4][4], float *rot);
extern BattleUnit **x1_actStockGet(void);
void x1_menuATBEnvPalSet(GrPacket *packet, int palette);
void x1_faceUVGet(BattleUnit *unit, int *srcX, int *srcY);
typedef struct BoostFT4 {
    AlignedVector4 vertex[4];
    unsigned char col[4];
    float u[4];
    float v[4];
} BoostFT4;
typedef struct BoostFT4Pair {
    BoostFT4 e[2];
} BoostFT4Pair;
extern const BoostFT4Pair x1_boostFT4Pair;

/* A textured quad of the ring: the four corners of vtx in strip order, its color and its
 * texels (grPutFT4). */
static void menuQuadFT4(const BoostFT4 *vtx) {
    float x[4];
    float y[4];
    MenuRGBA color;
    int i;

    for (i = 0; i < 4; i++) {
        x[i] = vtx->vertex[i].x;
        y[i] = vtx->vertex[i].y;
    }
    color.r = vtx->col[0];
    color.g = vtx->col[1];
    color.b = vtx->col[2];
    color.a = vtx->col[3];
    menuQuad(x, y, vtx->u, vtx->v, &color, 0);
}

/* Draws the boost ring, rotated by RingRot, around the selected unit's face. */
void x1_menuBoostObjDrawCha(ObjectTask *task) {
    GrPacket *packet = 0;
    float mtx[4][4];
    float rot[4];
    float vec[4];
    BoostFT4 vtx;
    BattleUnit *sel = 0;
    BoostFT4Pair tbl = x1_boostFT4Pair;
    int fw;
    int fh;

    int mode;
    int x;
    int y;
    int j;
    int n;
    int k;

    /* Entry 5 selects the unit; entry 4 overrides it with mode 2. */
    mode = 0;
    if (x1_actStockGet()[5] != 0) {
        sel = x1_actStockGet()[5];
    }
    if (x1_actStockGet()[4] != 0) {
        mode = 2;
        sel = x1_actStockGet()[4];
    }
    if (sel != 0) {
        x1_menuATBEnvMake(packet);
        {
            Vector4 *pos = &((MenuObjWork *)task->work)->transform.position;
            x = (int)pos->x;
            y = (int)pos->z;
        }
        menuDrawBlend(MENU_BLEND_NORMAL, 0);
        menuDrawFilter(1);
        x1_menuATBEnvPalSet(packet, mode);
        x1_xglMatrixUnit(mtx);
        rot[0] = 0;
        rot[1] = 0;
        rot[2] = RingRot;
        rot[3] = 0;
        x1_grRotMatrix(mtx, mtx, rot);
        /* Two ring quads, each vertex rotated and offset to the window origin. */
        for (j = 0, n = 0; j < 2; j++, n += 7) {
            Vector4 *src = tbl.e[j].vertex;
            for (k = 0; k < 4; k++) {
                x1_xglVectorMulMat(vec, mtx, src);
                memcpy(vtx.col, tbl.e[j].col, sizeof(vtx.col));
                {
                    Vector4 *dst = &vtx.vertex[k];
                    dst->x = (float)(x + 0x32) + vec[0];
                    dst->y = (float)(y - 0x16) + vec[1];
                    dst->z = 16777212.0f;
                }
                vtx.u[k] = tbl.e[j].u[k];
                vtx.v[k] = tbl.e[j].v[k];
                src++;
            }
            menuQuadFT4(&vtx);
        }
        menuDrawBlend(MENU_BLEND_OPAQUE, 0);
        menuDrawFilter(0);
        x1_menuATBEnvPalSet(packet, 1);
        x1_faceUVGet(sel, &fw, &fh);
        x1_menuStatSprite(packet, x, y, 0x5E, 0x20, 0x9A, 0x60);
        x1_menuStatSprite(packet, x + 0x28, y - 0x22, 0x14, 0x18, fw, fh);
        x1_menuStatSprite(packet, x + 0x26, y - 0x24, 0x18, 0x1C, 0xC0, 0x20);
    }
}

extern int x1_unitTblGet(int side, BattleUnit ***table);
extern int x1_calcBoostChk(BattleUnit *unit, int mode);
typedef struct BoostOfs3 {
    int v[3];
} BoostOfs3;
typedef struct BoostCol3 {
    MenuRGBA c[3];
} BoostCol3;
extern const BoostOfs3 x1_boostOffsetsFirst;
extern const BoostOfs3 x1_boostOffsetsSecond;
extern const BoostCol3 x1_boostColors;

/* Draws the boost window frame and the face of each unit whose calcBoostChk passes. */
void x1_menuBoostObjDrawSel(ObjectTask *task) {
    GrPacket *packet = 0;
    BoostOfs3 xo = x1_boostOffsetsFirst;
    BoostOfs3 yo = x1_boostOffsetsSecond;
    BoostCol3 col = x1_boostColors;
    BattleUnit **units;
    int i;
    int n;
    int x;
    int y;
    int fw;
    int fh;

    if (!(((MenuObjWork *)task->work)->flags & 4)) {
        x1_menuATBEnvMake(packet);
        {
            Vector4 *pos = &((MenuObjWork *)task->work)->transform.position;
            x = (int)pos->x;
            y = (int)pos->z;
        }
        x1_menuStatSprite(packet, x, y, 0x5E, 0x20, 0x9A, 0x60);
        x1_menuStatSprite(packet, x + 0x24, y - 0x14, 0x18, 0xE, 0x80, 0x20);
        i = 0;
        n = x1_unitTblGet(0, &units);
        if (n > 0) {
            do {
                if (units[i] != 0 && x1_calcBoostChk(units[i], 1) != 0) {
                    x1_faceUVGet(units[i], &fw, &fh);
                    x1_menuStatSprite(packet, x + xo.v[i], y + yo.v[i], 0x14, 0x18, fw, fh);
                    x1_menuStatSpriteRGB(packet, x + xo.v[i] - 2, y + yo.v[i] - 4, 0x18, 0x20, 0x80, 0, &col.c[i]);
                }
                i++;
            } while (i < n);
        }
    }
}

/*
 * The boost-ring display object. Its work record's first word is a flag set;
 * bit 2 (0x4) hides the object.
 */
extern ObjectTask *pBoostObj;

void x1_menuBoostDisp(int enabled) {
    if (enabled != 0) {
        ((MenuObjWork *)pBoostObj->work)->flags &= ~4; /* clear hidden bit 2 */
        return;
    }
    ((MenuObjWork *)pBoostObj->work)->flags |= 4; /* set hidden bit 2 */
}

void *x1_objCmdPush(ObjectTask *task);

/*
 * Shows the critical indicator with count: unless it is already showing that
 * count, queues command 1 (move in from x 576 to x 376 at z 310) and clears
 * the hidden bit. The three constants stay locals, in the original's load order.
 */
void x1_menuCritDispOn(int count) {
    MenuCmdEntryView *entry;
    MenuObjTransform *transform;
    float startX;
    float z;
    float endX;

    if ((menuCritWorkGet(pCritObj)->flags & MENU_CRIT_HIDDEN) == 0 && menuCritWorkGet(pCritObj)->count == count) {
        return;
    }
    entry = x1_objCmdPush(pCritObj);
    startX = 576.0f;
    z = 310.0f;
    endX = 376.0f;
    transform = &menuCritWorkGet(pCritObj)->transform;
    entry->selector = 1;
    menuCritWorkGet(pCritObj)->count = count;
    transform->position.x = startX;
    transform->position.y = 0.0f;
    transform->position.z = z;
    transform->target.x = endX;
    transform->target.y = 0.0f;
    transform->target.z = z;
    menuCritWorkGet(pCritObj)->flags &= ~MENU_CRIT_HIDDEN;
}

void x1_menuCritDispOff(void) {
    menuCritWorkGet(pCritObj)->flags |= MENU_CRIT_HIDDEN;
}
/* The work slot holds the address of the indicator's MenuCritWork.
 * menuCritObj reads the slot once and keeps the record in a local;
 * menuCritObjDraw loads the slot afresh before each read, so every access
 * there casts the slot itself instead of caching it. */

/* Critical indicator callback: runs its move command, then advances the queue. */
int x1_menuCritObj(ObjectTask *task) {
    MenuCmdEntryView *entry;
    MenuCritWork *work;
    int result;

    result = 1;
    entry = x1_objCmdPtrGet(task);
    if (entry->selector == 1) {
        work = task->work;
        x1_objHatoVec(task, (work->count == 0) ? 4 : 2);
        result = x1_objStdMove(task);
        if (result != 0) {
            result = x1_objCmdNext(task);
        }
    }
    return result;
}

void x1_menuStatIconEnvMake(void *packet);

/*
 * Draws the critical banner and, for a nonzero count, its digit cell (0x18
 * wide). The digit's sheet offset is computed in its own statement ahead of
 * the first call: the original keeps it live across that call, and one
 * combined (count - 1) * 0x18 + 0xB1 expression would fold to a different form.
 */
void x1_menuCritObjDraw(ObjectTask *task) {
    GrPacket *packet = 0;
    int x;
    int z;
    int count;
    int digit;
    int digitX;

    if ((((MenuCritWork *)task->work)->flags & MENU_CRIT_HIDDEN) == 0 && mapH == MENU_MAP_H_SET) {
        /* The indicator slides in from beyond the right edge and rests at the ATB window's column. */
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        x1_menuStatIconEnvMake(packet);
        x = (int)((MenuCritWork *)task->work)->transform.position.x;
        z = (int)((MenuCritWork *)task->work)->transform.position.z;
        x1_menuStatSprite(packet, x, z, 0x84, 0x18, 0x7C, 0);
        count = ((MenuCritWork *)task->work)->count;
        if (count == 0) {
            x1_menuStatSprite(packet, x + 0x12, z + 4, 0x61, 0x10, 0x9B, 0x19);
        } else {
            digit = count - 1;
            digitX = digit * 0x18;
            x1_menuStatSprite(packet, x + 0x12, z + 4, 0x41, 0x10, 0xB1, 0x2A);
            x1_menuStatSprite(packet, x + 0x53, z + 4, 0x18, 0x10, digitX + 0xB1, 0x3B);
        }
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
    }
}

static int selX;
static int selY;
void x1_menuEventTimerDisp(ObjectTask *task, GrPacket *packet);
void x1_menuMapDisp(ObjectTask *task, GrPacket *packet);
void x1_menuMapItemDisp(ObjectTask *task, GrPacket *packet);
void x1_menuTgtLineDisp(ObjectTask *task, GrPacket *packet);

/*
 * Draws the ATB window: the event timer ring and the map, plus the map item
 * and target line while the map is at its reset height.
 */
void x1_menuATBObjDraw(ObjectTask *task) {
    GrPacket *packet = 0;
    int h;

    selX = selY = 0;
    /* The event timer, the map and the turn order's faces form one group at the right edge. */
    x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
    x1_menuEventTimerDisp(task, packet);
    x1_menuMapDisp(task, packet);
    h = mapH;
    if (h == MENU_MAP_H_RESET) {
        x1_menuMapItemDisp(task, packet);
        if (mapH == h) {
            x1_menuTgtLineDisp(task, packet);
        }
    }
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

/* Sets the rest height mapH moves toward: nonzero selects MENU_MAP_H_SET. */
void x1_menuMapHSet(int enable) {
    if (enable != 0) {
        mapHDist = MENU_MAP_H_SET;
        return;
    }
    mapHDist = MENU_MAP_H_RESET;
}

int x1_curSelGrpGet(void);
void x1_menuStatSprite2(GrPacket *packet, int x, int y, int width, int height, int srcLeft, int srcTop, int srcRight,
                     int srcBottom);
void x1_menuStatSprite2RGB(GrPacket *packet, int x, int y, int width, int height, int srcLeft, int srcTop, int srcRight,
                        int srcBottom, const MenuRGBA *rgba);
extern const MenuRGBA x1_menuBlueRedColors[2];

/* Draws the battle map panel at the ATB window's position, sized by mapH. */
void x1_menuMapDisp(ObjectTask *task, GrPacket *packet) {
    int sp20;
    int h;
    int d;
    int x;
    int y;
    int a;
    int b;
    int y23;
    int y22;
    int x17;
    int x19;
    int x20;
    int yb;
    MenuRGBA col[2];

    h = mapH;
    d = 0x40 - h;
    y22 = (int)((MenuObjWork *)task->work)->transform.position.z;
    y = y22;
    x = (int)((MenuObjWork *)task->work)->transform.position.x;
    sp20 = 0x35;
    __builtin_memcpy(col, x1_menuBlueRedColors, 8);
    y23 = y + 0x4C;
    y22 = y + d;
    x17 = x + 63;
    sp20 = 0x35 - d;
    x1_menuATBEnvMake(packet);
    menuDrawFilter(1);
    menuDrawBlend(MENU_BLEND_NORMAL, 0);
    x1_menuATBEnvPalSet(packet, 0);
    x1_menuStatSprite2(packet, x, y22, 0x40, h, 1, 1, 0x40, h);
    x1_menuStatSprite2(packet, x17, y22, 0x40, h, 0x40, 1, 0, h);
    x1_menuStatSprite2(packet, x, y23, 0x40, h, 1, h, 0x40, 0);
    x1_menuStatSprite2(packet, x17, y23, 0x40, h, 0x40, h, 0, 0);
    if (x1_curSelGrpGet() == 0) {
        a = 0;
        b = 1;
    } else {
        a = 1;
        b = 0;
    }
    x19 = x + 0x34;
    x20 = x + 0x40;
    yb = y23 + sp20;
    x1_menuStatSprite2RGB(packet, x19, y22, 0xC, 0xA, 0, 0x40, 0xC, 0x4A, &col[a]);
    x1_menuStatSprite2RGB(packet, x20, y22, 0xC, 0xA, 0xC, 0x40, 0, 0x4A, &col[a]);
    x1_menuStatSprite2RGB(packet, x19, yb, 0xC, 0xA, 0, 0x4B, 0xC, 0x55, &col[b]);
    x1_menuStatSprite2RGB(packet, x20, yb, 0xC, 0xA, 0xC, 0x4B, 0, 0x55, &col[b]);
}

void x1_menuATBEnvPalSet(GrPacket *packet, int palette);
void x1_menuMapItemDispSub(ObjectTask *task, GrPacket *packet, int index, int x, int z);

/*
 * task->work's +0x90 block is the map item's world position (MenuObjTransform);
 * only x and z feed this draw call.
 */
void x1_menuMapItemDisp(ObjectTask *task, GrPacket *packet) {
    MenuObjWork *work;
    int x;
    int z;
    int zFar;

    work = task->work;
    z = (int)work->transform.position.z;
    x = (int)work->transform.position.x;
    menuDrawBlend(MENU_BLEND_OPAQUE, 0);
    zFar = z + 0x4C;
    menuDrawFilter(0);
    x1_menuATBEnvPalSet(packet, 1);
    x1_menuMapItemDispSub(task, packet, 0, x, zFar);
    x1_menuMapItemDispSub(task, packet, 1, x, z);
}

/* The target line's screen end point; 0 means unset. */
static int selX;
static int selY;

BattleUnit *x1_tgtUnitGet(void);
extern int x1_calcLineChk(BattleUnit *unit);
extern int x1_calcSkillEquChkAll(int skillId);
void x1_menuSelLine(GrPacket *packet, int x0, int y0, int x1, int y1, int blocked);
void x1_menuNumPut(GrPacket *packet, int x, int y, int value, int x1_digits, int style);
void x1_menuStatEnvMake(void *packet);

/*
 * Draws the line from the ATB gauge to the selected target, an enemy mark
 * for an enemy target, and the target's HP: style 1 while it is below
 * 10000 and skill 0x41 is equipped, style 3 otherwise.
 */
void x1_menuTgtLineDisp(ObjectTask *task, GrPacket *packet) {
    MenuObjWork *work;
    BattleUnit *target;
    CalcUnitParam *up;
    int x;
    int y;
    int srcX;
    int srcY;
    int hp;
    int style;

    work = task->work;
    x = (int)work->transform.position.x;
    y = (int)work->transform.position.z;
    if (selX != 0 && selY != 0) {
        target = x1_tgtUnitGet();
        x1_menuSelLine(packet, x + 0x80, y - 4, selX + 8, selY + 8, x1_calcLineChk(target) == 0);
        if (target->work->flags & ACTOR_FLAG_ENEMY) {
            up = x1_calcUPGet(target);
            if (up->flags & 0x4000) {
                srcX = 0xF0;
                srcY = 0x20;
            } else if (up->flags & 0x2000) {
                srcX = 0xE0;
                srcY = 0x30;
            } else {
                srcX = 0xF0;
                srcY = 0x30;
            }
            x1_menuStatSprite(packet, x + 0x70, y - 0x12, 0x10, 0x10, srcX, srcY);
        }
        hp = x1_calcUPGet(target)->currentHp;
        if (hp < 10000 && x1_calcSkillEquChkAll(0x41) != 0) {
            style = 1;
        } else {
            style = 3;
        }
        x1_menuStatEnvMake(packet);
        x1_menuNumPut(packet, x + 0x48, y - 0x12, hp, 4, style);
    }
}

extern BattleUnit **x1_actStockGet(void);

/*
 * Seeds the five stock faces: slot index, command 2, screen position from
 * stockPosTbl, width 4, and only the fifth face hidden. x and z are read
 * before the width store: the original loads both table words first, and the
 * union width (see MenuStockWork) is stored with alias set 0.
 */
void x1_menuStockStart(void) {
    ObjectTask *task;
    Vector4 *position;
    MenuCmdEntryView *entry;
    float x;
    float z;
    int i;

    for (i = 0; i < 5; i++) {
        task = pStockObj[i];
        position = &menuStockWorkGet(task)->transform.position;
        entry = x1_objCmdTailGet(task);
        menuStockWorkGet(task)->index = i;
        entry->selector = 2;
        position->y = 0.0f;
        x = x1_stockPosTbl[i].x;
        z = x1_stockPosTbl[i].z;
        menuStockWorkGet(task)->width.value = 4;
        position->x = x;
        position->z = z;
        if (i >= 4) {
            menuStockWorkGet(task)->flags |= MENU_STOCK_HIDDEN;
        } else {
            menuStockWorkGet(task)->flags &= ~MENU_STOCK_HIDDEN;
        }
    }
}

/*
 * Moves the first four stock faces one position left (command 1 toward
 * stockPosTbl[index - 1]); a face already at position 0 stays there and is
 * hidden. Every record access goes through menuStockWorkGet, because the
 * original reloads the work slot after the int store to index.
 */
void x1_menuStockNext(void) {
    ObjectTask *task;
    MenuObjTransform *transform;
    MenuCmdEntryView *entry;
    int index;
    int i;

    for (i = 0; i < 4; i++) {
        task = pStockObj[i];
        transform = &menuStockWorkGet(task)->transform;
        entry = x1_objCmdTailGet(task);
        index = menuStockWorkGet(task)->index;
        if (index <= 0) {
            menuStockWorkGet(task)->index = 0;
            menuStockWorkGet(task)->flags |= MENU_STOCK_HIDDEN;
        } else {
            index--;
            transform->target.y = 0.0f;
            menuStockWorkGet(task)->index = index;
            entry->selector = 1;
            transform->target.x = x1_stockPosTbl[index].x;
            transform->target.z = x1_stockPosTbl[index].z;
        }
    }
}

/*
 * Brings in the boost face (pStockObj[4]): command 3, shown from its
 * stockPosTbl slot and moving to the first one. The target is written before
 * the position, and the work slot is re-read through menuStockWorkGet after
 * the command store.
 */
void x1_menuStockBoost(void) {
    ObjectTask *task;
    MenuObjTransform *transform;
    MenuCmdEntryView *entry;

    task = pStockObj[4];
    transform = &menuStockWorkGet(task)->transform;
    entry = x1_objCmdTailGet(task);
    entry->selector = 3;
    transform->target.y = 0.0f;
    transform->position.y = 0.0f;
    transform->target.x = x1_stockPosTbl[0].x;
    transform->target.z = x1_stockPosTbl[0].z;
    transform->position.x = x1_stockPosTbl[4].x;
    transform->position.z = x1_stockPosTbl[4].z;
    menuStockWorkGet(task)->flags &= ~MENU_STOCK_HIDDEN;
}

/*
 * menuStockDead's typed view of the action-stock record actStockGet returns.
 * Indexing this member array, rather than the published int *, keeps the
 * original's address-computation order.
 */
typedef struct MenuActStockView {
    BattleUnit *stock[4]; /* +0x00: the queued unit per stock slot */
} MenuActStockView;

extern const char x1_menuStockDeadText[]; /* "** StockDead %d %d\n" */

/*
 * A dead unit's face leaves the gauge: unless its action-stock slot is
 * still occupied, every later face is sent one position left. printf takes
 * only dead and i: passing the decremented index as well adds a copy.
 */
void x1_menuStockDead(int dead) {
    ObjectTask *task;
    MenuCmdEntryView *entry;
    MenuObjTransform *transform;
    MenuStockWork *work;
    int index;
    int i;

    if (((MenuActStockView *)x1_actStockGet())->stock[((MenuStockWork *)pStockObj[dead]->work)->stockSlot] == 0) {
        for (i = dead + 1; i < 4; i++) {
            task = pStockObj[i];
            entry = x1_objCmdTailGet(task);
            work = task->work;
            index = work->index;
            transform = &work->transform;
            if (index > 0) {
                index--;
                transform->target.y = 0.0f;
                work->index = index;
                entry->selector = 1;
                transform->target.x = x1_stockPosTbl[index].x;
                transform->target.z = x1_stockPosTbl[index].z;
                printf(x1_menuStockDeadText, dead, i);
            }
        }
    }
}

/*
 * Per-frame update of a stock face: runs its command (1 slides left, 3 slides
 * in once frameCount is set) and grows its width toward 0x14.
 */
void x1_menuStockObj(ObjectTask *task) {
    MenuCmdEntryView *entry;
    MenuStockWork *stock;

    entry = x1_objCmdPtrGet(task);
    {
        /* The width as the step finds it, for the pictures inside the logic frame. */
        int slot;

        for (slot = 0; slot < 5; slot++) {
            if (pStockObj[slot] == task) {
                showStock[slot].frame = menuShowFrame();
                showStock[slot].from = ((MenuStockWork *)task->work)->width.value;
            }
        }
    }
    /* Unsigned switch, which reproduces the original's equality chain; a
     * signed selector would split it differently. */
    switch ((unsigned int)entry->selector) {
    case 0: break;
    case 1:
        x1_objHatoVec(task, 2);
        if (x1_objStdMove(task) != 0) {
            x1_objCmdNext(task);
        }
        break;
    case 2: break;
    case 3:
        if (((MenuStockWork *)task->work)->frameCount != 0) {
            x1_objHatoVec(task, 2);
            if (x1_objStdMove(task) != 0) {
                x1_objCmdNext(task);
            }
        }
        break;
    }
    /* Not a clamp: a width below 0x14 grows by 4 (so 0x12 becomes 0x16),
     * any other value is replaced by 0x14. */
    stock = ((MenuStockWork *)task->work);
    stock->width.value = (stock->width.value < 0x14) ? stock->width.value + 4 : 0x14;
    ((MenuStockWork *)task->work)->frameCount++;
}

/*
 * menuStockObjDraw's bounded view of the record actStockGet returns (the
 * MenuActStockView stock array, then the words this function reads).
 */
typedef struct MenuActStockDrawView {
    BattleUnit *stock[4];  /* +0x00 */
    BattleUnit *boost[2];  /* +0x10: battle_init.c ActStock.boost */
    int count;             /* +0x18: 0 draws no face */
    int picked;            /* +0x1C: subtracted from count */
    BattleUnit *boostUnit; /* +0x20: face 4's unit */
    int boostState;        /* +0x24: compared with 2 */
} MenuActStockDrawView;

/* The face's unit must be present (bit 0x1) and not down (bit 0x80). */
#define MENU_STOCK_ACTOR_MASK 0x81
#define MENU_STOCK_ACTOR_PRESENT 0x1

/* The boost face: pStockObj[4], hidden by menuStockStart. */
#define MENU_STOCK_BOOST_FACE 4
#define MENU_STOCK_BOOST_STATE 2

extern int x1_frameCntGet(void);
void x1_faceUVGet(BattleUnit *unit, int *srcX, int *srcY);
void x1_menuStatSprite2(GrPacket *packet, int x, int y, int width, int height, int srcLeft, int srcTop, int srcRight,
                     int srcBottom);
void x1_menuStatSprite2RGB(GrPacket *packet, int x, int y, int width, int height, int srcLeft, int srcTop, int srcRight,
                        int srcBottom, const MenuRGBA *rgba);

/*
 * Draws one stock face beside the ATB gauge: the face of the unit queued in
 * its action-stock slot (the boost unit for face 4), raised by 4 for the
 * current target, and its frame; faces 0 and 4 get a pulsing frame.
 * Ordering notes: faces is computed before the count test, and the pulse is
 * stored as b, g, r to match the original's store order.
 */
void x1_menuStockObjDraw(ObjectTask *task) {
    GrPacket *packet = 0;
    MenuRGBA color = {0, 0, 0, 0x80};
    int srcX;
    int srcY;
    MenuActStockDrawView *stock;
    MenuStockWork *work;
    BattleUnit *unit;
    int index;
    int slot;
    int faces;
    int y;
    int width;
    int x;
    int raise;
    int faceX;
    int faceY;
    int inset;
    int pulse;
    int shown;

    if (((MenuStockWork *)task->work)->flags & MENU_STOCK_HIDDEN) {
        return;
    }
    /* Skip the face when there is no count, no slot for it, or the boost
     * state hides it. */
    stock = (MenuActStockDrawView *)x1_actStockGet();
    work = task->work;
    faces = stock->count - stock->picked + 1;
    index = work->index;
    slot = work->stockSlot;
    if (stock->count == 0) {
        return;
    }
    if (index >= faces && index != MENU_STOCK_BOOST_FACE) {
        return;
    }
    if (index == 0 && stock->boostState == MENU_STOCK_BOOST_STATE) {
        return;
    }
    if (index == MENU_STOCK_BOOST_FACE) {
        if (stock->boostState != MENU_STOCK_BOOST_STATE) {
            return;
        }
        unit = stock->boostUnit;
    } else {
        unit = stock->stock[slot];
    }
    if (unit == 0) {
        return;
    }
    if ((unit->work->flags & MENU_STOCK_ACTOR_MASK) != MENU_STOCK_ACTOR_PRESENT) {
        return;
    }
    /* The face position is relative to the ATB window origin. */
    x = (int)work->transform.position.x;
    y = (int)work->transform.position.z;
    x += ((MenuObjWork *)pAtbObj->work)->transform.position.x;
    y += ((MenuObjWork *)pAtbObj->work)->transform.position.z;
    /* The faces are placed from the ATB window's origin and keep its anchor. */
    x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
    x1_menuATBEnvMake(packet);
    x1_faceUVGet(unit, &srcX, &srcY);
    raise = -4;
    if (unit != x1_tgtUnitGet()) {
        raise = 0;
    }
    faceY = y + raise;
    width = ((MenuStockWork *)task->work)->width.value;
    if (showActive) {
        /* The width grows by a step per logic frame: a picture inside one shows part of it. */
        for (shown = 0; shown < 5; shown++) {
            if (pStockObj[shown] == task && showStock[shown].frame == menuShowDrawFrame()) {
                width = showStock[shown].from + (int)((float)(width - showStock[shown].from) * showReached);
            }
        }
    }
    inset = 10 - width / 2;
    faceX = x + inset;
    x1_menuStatSprite2(packet, faceX, faceY, width, 0x18, srcX, srcY, srcX + 0x14, srcY + 0x18);
    if (index == 0 || index == MENU_STOCK_BOOST_FACE) {
        pulse = menuShowCountTwice() & 0x7F;
        if (pulse >= 0x40) {
            pulse = 0x7F - pulse;
        }
        color.b = pulse + 0x80;
        color.g = pulse + 0x80;
        color.r = pulse + 0x80;
        x1_menuStatSprite2RGB(packet, faceX - 4, faceY - 4, width + 8, 0x20, 0xD8, 0x40, 0xF4, 0x61, &color);
    } else {
        x1_menuStatSprite2(packet, faceX - 2, faceY - 2, width + 4, 0x1C, 0xC0, 0x20, 0xD9, 0x3D);
    }
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

/*
 * The 3x11 face-icon sheet's per-character source cell: chrId<32 indexes a
 * grid of 21x25 cells (column = chrId%3, row = chrId/3); chrId>=32 (no face
 * tile) leaves the row at 0 and picks one of three fixed columns from
 * CalcUnitParam.flags: bit 0x4000 selects sheet x 0xC0, else bit 0x2000
 * selects 0xD5, else 0xEA. Neither bit has an established name, so they stay
 * numeric.
 */
int x1_menuStatChrIdGet(BattleUnit *unit);

void x1_faceUVGet(BattleUnit *unit, int *srcX, int *srcY) {
    int chrId;
    CalcUnitParam *up;
    u16 flags;

    chrId = x1_menuStatChrIdGet(unit);
    if (chrId < 0x20) {
        *srcX = (chrId % 3) * 21 + 0x40;
        *srcY = (chrId / 3) * 25;
        return;
    }
    up = x1_calcUPGet(unit);
    *srcY = 0;
    flags = up->flags;
    if (flags & 0x4000) {
        *srcX = 0xC0;
    } else if (flags & 0x2000) {
        *srcX = 0xD5;
    } else {
        *srcX = 0xEA;
    }
}

extern const MenuRGBA x1_menuGreenYellowRedColors[3];
/* The position table entries are four floats. */
extern void *x1_dataPosTblGet(int index);

/*
 * Draws the map markers of one unit list at (x, z). Index 0 uses one marker
 * sprite and the other lists another. The target's marker position is stored
 * to selX/selY.
 */
void x1_menuMapItemDispSub(ObjectTask *task, GrPacket *packet, int index, int x, int z) {
    MenuRGBA col[3];
    BattleUnit **tbl;
    BattleUnit *unit;
    int n;
    int i;
    int tmp;
    int id;
    int c;
    int pos;
    int sprite;
    int px;
    int py;
    int dy;

    __builtin_memcpy(col, x1_menuGreenYellowRedColors, 12);
    n = x1_unitTblGet(index, &tbl);
    for (i = 0; i < n; i++) {
        unit = tbl[i];
        if (unit == 0) {
            continue;
        }
        if (unit->work->flags & 0x80) {
            continue;
        }
        id = x1_calcUPGet(unit)->posId;
        if (x1_calcStatGetNorm(tbl[i], 2, 0x100) != 0 || x1_calcStatGetNorm(tbl[i], 2, 0x80) != 0 ||
            x1_calcStatGetNorm(tbl[i], 6, 0x4000) != 0 || x1_calcStatGetNorm(tbl[i], 6, 0x2000) != 0) {
            c = 1;
        } else if (x1_calcStatGetNorm(tbl[i], 0, 0x1000) != 0 || x1_calcStatGetNorm(tbl[i], 4, 0x800) != 0) {
            c = 2;
        } else {
            c = 0;
        }
        if (index == 0) {
            tmp = (int)(-((float *)x1_dataPosTblGet(id))[2] * 128.0f / 12.0f + 64.0f - 8.0f);
            dy = (int)(((float *)x1_dataPosTblGet(id))[0] * 64.0f * 0.125f - 8.0f);
            py = z + dy;
            px = x + tmp;
            x1_menuStatSpriteRGB(packet, px, py, 0x10, 0x10, 0xC0, 0x3E, &col[c]);
        } else {
            if (id < 0) {
                id = -id;
            }
            pos = 0x1C;
            if (id != 0x23) {
                pos = id;
            }
            sprite = pos;
            if (pos == 0x20 || pos == 0x22) {
                sprite = 0x1E;
            } else if (pos == 0x1F || pos == 0x21) {
                sprite = 0x1D;
            }
            tmp = (int)(-((float *)x1_dataPosTblGet(sprite))[2] * 128.0f / 14.0f + 64.0f - 8.0f);
            dy = (int)(64.0f - ((float *)x1_dataPosTblGet(pos))[0] * 64.0f * 0.0625f - 8.0f);
            py = z + dy;
            px = x + tmp;
            x1_menuStatSprite2RGB(packet, px, py, 0x10, 0x10, 0xC0, 0x4E, 0xD0, 0x3E, &col[c]);
        }
        if (tbl[i] == x1_tgtUnitGet()) {
            int *xs = &selX;
            int *ys = &selY;

            *ys = py;
            *xs = px;
        }
    }
}

/*
 * The target line: a 0x3A-pixel stub left of (x0, y0), then on to (x1, y1);
 * green, or magenta when the line is blocked. The depth is written as an
 * integer constant, which the original converts at run time.
 */
void x1_menuSelLine(GrPacket *packet, int x0, int y0, int x1, int y1, int blocked) {
    MenuRGBA color;

    (void)packet;
    color.a = 0x80;
    if (blocked == 0) {
        color.r = 0;
        color.g = 0xFF;
        color.b = 0x80;
    } else {
        color.r = 0xF0;
        color.g = 0;
        color.b = 0x80;
    }
    menuLine(x0, y0, x0 - 0x3A, y0, &color);
    menuLine(x0 - 0x3A, y0, x1, y1, &color);
}

void x1_menuEventTimerDisp(ObjectTask *task, GrPacket *packet) {
    MenuObjWork *work;
    int x;
    int y;

    work = task->work;
    x = work->transform.position.x;
    y = work->transform.position.z;
    x1_menuATBEnvMake(packet);
    x1_menuEventTimerDispSub(task, packet);
    x -= 0x18;
    y += 0x38;
    x1_menuStatSprite(packet, x, y, 0x18, 0x4E, 0x80, 0x32);
}

extern float x1_xglSin(float angle);
extern float x1_xglCos(float angle);

/*
 * Draws the event timer ring: twelve quads on a circle of radius 28, rotated
 * by ETRot. A quad is drawn only when its first vertex lies above its third.
 */
void x1_menuEventTimerDispSub(ObjectTask *task, GrPacket *packet) {
    float ring[12][4];
    float *point;
    Vector4 *dst;
    Vector4 corner;
    BoostFT4 vtx;
    float mtx[4][4];
    float rot[4];
    float pos[4];
    MenuObjWork *work;
    float radius = 28.0f;
    float halfWidth = 9.0f;
    float angleStep = 0.5235988f;
    int cellSize = 15;
    int originX;
    int originY;
    int i;
    int j;
    int row;
    int col;
    int idx;
    int cellRow;
    int uBase[4] = {154, 174, 174, 154};
    int vBase[4] = {48, 48, 1, 1};

    /* Read the work slot as a word, like menuCritWorkGet: a pointer-typed load
     * of task->work is hoisted above the table copies above. */
    work = task->work;
    originX = (int)work->transform.position.x;
    originY = (int)work->transform.position.z;
    originY += 101;
    originX -= 13;
    for (i = 0, point = ring[0]; i < 12; i++, point += 4) {
        point[0] = 0;
        point[1] = radius * x1_xglSin(angleStep * (float)i);
        point[2] = -(radius * x1_xglCos(angleStep * (float)i));
        point[3] = 1.0f;
    }
    x1_xglMatrixUnit(mtx);
    rot[0] = ETRot - 0.7853982f;
    rot[1] = 0;
    rot[2] = 0;
    rot[3] = 1.0f;
    x1_grRotMatrix(mtx, mtx, rot);
    vtx.col[0] = 0x80;
    vtx.col[1] = 0x80;
    vtx.col[2] = 0x80;
    vtx.col[3] = 0x80;
    /* Each cell's four vertices; its UVs come from its row and column in the sheet. */
    for (i = 0; i < 12; i++) {
        for (j = 0; j < 4; j++) {
            row = j >> 1;
            col = j & 1;
            idx = (i + row) % 12;
            cellRow = i / 3;
            corner.x = halfWidth;
            if (col == 0) {
                corner.x = -halfWidth;
            }
            corner.y = ring[idx][1];
            corner.z = ring[idx][2];
            corner.w = ring[idx][3];
            x1_xglVectorMulMat(pos, mtx, &corner);
            dst = &vtx.vertex[j];
            dst->x = (float)originX + pos[0];
            dst->y = (float)originY + pos[1];
            dst->z = 16777212.0f;
            vtx.u[j] = (float)(uBase[cellRow] + col * 18);
            vtx.v[j] = (float)(vBase[cellRow] + i % 3 * cellSize) + (float)(row * cellSize);
        }
        if (vtx.vertex[0].y < vtx.vertex[2].y) {
            menuQuadFT4(&vtx);
        }
    }
}

/*
 * Sets the event timer, picks its X tier from a random roll, and sets the
 * ring's target rotation (a quarter turn per timer step).
 */
void x1_menuTimeSet(int time) {
    int timerRoll;

    eventTimer = time;
    timerRoll = x1_rnd(100);
    if (timerRoll >= 0x60) {
        eventTimerX = 10;
    } else if (timerRoll >= 0x3D) {
        eventTimerX = 4;
    } else {
        eventTimerX = 2;
    }

    x1_run_report_battle_note(X1_BATTLE_NOTE_SLOT, 0, eventTimer, eventTimerX, 0);
    ETRotDist = (float)eventTimer * 1.5707964f;
    if (ETRotDist > 6.2831855f) {
        ETRotDist -= 6.2831855f;
    }
}

/* Advances the event timer through 0..3, updates the ring target, and returns the timer. */
int x1_menuTimeNext(void) {
    eventTimer++;
    if (eventTimer >= 4) {
        eventTimer = 0;
    }
    x1_menuTimeSet(eventTimer);
    return eventTimer;
}

int x1_menuTimeGet(void) {
    return eventTimer;
}

int x1_menuTimeXGet(void) {
    return eventTimerX;
}

extern BattleUnit *x1_actUnitGet(void);
void x1_menuPlStatPut(ObjectTask *task, GrPacket *packet, BattleUnit *unit);
void x1_menuStatNamePut(ObjectTask *task);

void x1_menuStatObjDraw(ObjectTask *task) {
    GrPacket *packet = 0;
    MenuStatObjWork *work;
    BattleUnit *unit;

    work = task->work;
    unit = work->unit;
    /* The party's status windows keep their distance to the left edge as one group. */
    x1_frame_anchor_set(ZR_ANCHOR_LEFT);
    x1_menuPlStatPut(task, packet, unit);
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
    if (unit == x1_actUnitGet()) {
        x1_menuStatNamePut(task);
    }
}

/*
 * Returns the unit's charaId minus 1. An AGWS unit, or a non-AGWS unit with a
 * charaId in 0xBB..0xC2, reports its linked unit's charaId instead.
 */
int x1_menuStatChrIdGet(BattleUnit *unit) {
    int charaId;
    CalcUnitParam *up;

    up = x1_calcUPGet(unit);
    charaId = up->charaId;
    if (!(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS)) {
        if (x1_calcUPGet(unit)->charaId >= 0xBB) {
            if (x1_calcUPGet(unit)->charaId < 0xC3) {
                charaId = up->linkedUnit->charaId;
            }
        }
    } else {
        charaId = up->linkedUnit->charaId;
    }
    return charaId - 1;
}

/* calc.c: nonzero while the unit's HP sits in the low range. */
extern int x1_calcIdol2Chk(BattleUnit *unit);
void x1_menuFaceEnvMake(void *packet);
void x1_menuApBarPut(GrPacket *packet, int x, int y, int amount, BattleUnit *unit);
void x1_menuBpBarPut(GrPacket *packet, int x, int y, int length);
void x1_menuStatIconPut(GrPacket *packet, int x, int y, int charaId, int statFlags);

/*
 * Draws one party member's status window at the work position: the frame,
 * the face, the value labels, HP/EP, the AP and BP bars, and the status icon
 * when an icon slot is selected.
 */
void x1_menuPlStatPut(ObjectTask *task, GrPacket *packet, BattleUnit *unit) {
    /* The spilled locals keep the original's slots in declaration order
     * (0x10 up, 0x14 charaId, 0x18 iconSlot, 0x1C ap, 0x20 ep, 0x24 bp). */
    CalcUnitParam *up;
    MenuStatObjWork *work;
    int charaId;
    int iconSlot;
    float *ap;
    float *hp;
    float *ep;
    float *bp;
    int x;
    int z;
    int chrId;
    int faceU;
    int faceV;
    int pulse;

    up = x1_calcUPGet(unit);
    work = task->work;
    z = work->display.position.z;
    x = work->display.position.x;
    hp = &work->display.hp;
    ep = &work->display.ep;
    bp = &work->display.bp;
    charaId = work->charaId;
    iconSlot = work->iconSlot;
    /* Last read of work: the scheduler hoists the instruction that frees it. */
    ap = &work->display.ap;
    /* x is reassigned rather than written as (int)x - 8 inline: the original
     * keeps x - 8 live and adds every window offset to it, while the
     * one-expression form folds the -8 into each offset. */
    x -= 8;
    chrId = x1_menuStatChrIdGet(unit);
    faceU = (chrId % 6) * 40;
    faceV = (chrId / 6) * 80;
    x1_menuFaceEnvMake(packet);
    pulse = menuShowCountTwice() & 0xFF;
    if (pulse >= 0x80) {
        pulse = 0xFF - pulse;
    }
    /* The highlight of the acting unit: Cs * FIX + Cd, FIX pulsing between 10 and 137. */
    menuDrawBlend(0x68, pulse + 10);
    if (x1_actUnitGet() == unit) {
        x1_menuStatSprite2(packet, x + 0xC, z - 0xC, 0xA0, 0x58, 0xC8, 0xA0, 0xFF, 0xF0);
    }
    menuDrawBlend(MENU_BLEND_OPAQUE, 0);
    x1_menuStatSprite(packet, x + 0x10, z - 8, 0x28, 0x50, faceU, faceV);
    x1_menuStatEnvMake(packet);
    x1_menuStatSprite(packet, x + 0x30, z, 0x12, 0xC, 0, 0xAE);
    x1_menuStatSprite(packet, x + 0x30, z + 0x10, 0x12, 0xC, 0x12, 0xAE);
    x1_menuStatSprite(packet, x + 0x30, z + 0x22, 0x12, 0xC, 0x24, 0xAE);
    x1_menuStatSprite(packet, x + 0x30, z + 0x32, 0x12, 0xC, 0x36, 0xAE);
    x1_menuNumPut(packet, x + 0x42, z, (int)*hp, 4, (x1_calcIdol2Chk(unit) != 0) ? 2 : 0);
    x1_menuStatSprite(packet, x + 0x76, z + 2, 8, 0x10, 0x7A, 0x90);
    x1_menuNumPut(packet, x + 0x7E, z + 2, up->maxHp, 4, 1);
    x1_menuNumPut(packet, x + 0x5A, z + 0x11, (int)*ep, 2, 0);
    x1_menuStatSprite(packet, x + 0x76, z + 0x13, 8, 0x10, 0x7A, 0x90);
    x1_menuNumPut(packet, x + 0x7E, z + 0x13, up->maxEp, 2, 1);
    x1_menuApBarPut(packet, x + 0x42, z + 0x22, (int)*ap, unit);
    x1_menuStatSprite(packet, x + 0x44, z + 0x30, 0x3C, 0x10, 0x30, 0xF0);
    x1_menuNumPut(packet, x + 0x82, z + 0x30, up->bcValue, 1, 1);
    x1_menuBpBarPut(packet, x, z, (int)*bp);
    if (iconSlot != 0) {
        x1_menuStatIconEnvMake(packet);
        x1_menuStatIconPut(packet, x, z, charaId, iconSlot);
    }
}

typedef struct NumPutCol {
    MenuRGBA c[2];
} NumPutCol;
extern const NumPutCol x1_numPutCol;

void x1_menuNumPut(GrPacket *packet, int x, int y, int value, int x1_digits, int style) {
    NumPutCol col = x1_numPutCol;
    int colorRow;
    int srcY;
    int width;
    int advance;
    int height;
    int scale;
    int digit;
    int i;

    colorRow = 0;
    if (style == 1) {
        srcY = 160;
        width = 10;
        advance = 10;
        height = 13;
    } else if (style == 2) {
        srcY = 144;
        width = 12;
        advance = 12;
        height = 16;
        colorRow = 1;
    } else if (style == 3) {
        advance = 10;
        for (i = 0; i < 4; i++) {
            x1_menuStatSpriteRGB(packet, x + i * advance, y, 10, 13, advance * 10, 160, &col.c[colorRow]);
        }
        return;
    } else {
        srcY = 144;
        width = 12;
        advance = 12;
        height = 16;
    }
    scale = 1;
    for (i = 0; i < x1_digits - 1; i++) {
        scale *= 10;
    }
    for (i = 0; i < x1_digits; i++) {
        digit = value / scale;
        value %= scale;
        x1_menuStatSpriteRGB(packet, x + i * advance, y, width, height, width * digit, srcY, &col.c[colorRow]);
        scale /= 10;
    }
}

/*
 * Draws the six-cell AP bar; a cell shows its filled source while amount is
 * still positive. The unit argument is passed by menuPlStatPut but never read.
 */
void x1_menuApBarPut(GrPacket *packet, int x, int y, int amount, BattleUnit *unit) {
    int i;
    int xPosition;

    xPosition = x;
    for (i = 0; i < 6; i++) {
        int sourceX;

        sourceX = 24;
        if (amount > 0) {
            sourceX = 0;
        }
        x1_menuStatSprite(packet, xPosition, y, 24, 16, sourceX, 240);
        amount--;
        xPosition += 16;
    }
}

/*
 * The BP bar: a quad 4 pixels high and length pixels long, at
 * (x + 0x49, y + 0x36), in the fixed colour (0xFF, 0x20, 0x80).
 */
void x1_menuBpBarPut(GrPacket *packet, int x, int y, int length) {
    MenuRGBA color;
    float xs[4];
    float ys[4];

    (void)packet;
    color.r = 0xFF;
    color.g = 0x20;
    color.b = 0x80;
    color.a = 0x80;
    xs[0] = x + 0x49;
    ys[0] = y + 0x36;
    xs[1] = x + length + 0x49;
    ys[1] = y + 0x36;
    xs[2] = x + 0x49;
    ys[2] = y + 0x3A;
    xs[3] = x + length + 0x49;
    ys[3] = y + 0x3A;
    menuQuad(xs, ys, 0, 0, &color, 1);
}

/*
 * Index of the first icon entry of the character's table whose flags share a
 * bit with statFlags (a status flag mask), or -1 when none does.
 */
int x1_menuStatIconChk(int charaId, int statFlags) {
    StatIconEntry *icons;
    int index;

    icons = statTbl[charaId];
    if (icons == 0 || statFlags == 0) {
        return -1;
    }
    for (index = 0; icons[index].flags != 0; index++) {
        if (icons[index].flags & statFlags) {
            return index;
        }
    }
    return -1;
}

int x1_menuStatIconChk(int charaId, int statFlags);

void x1_menuStatIconPut(GrPacket *packet, int x, int y, int charaId, int statFlags) {
    StatIconEntry *icons;
    int index;

    icons = statTbl[charaId];
    index = x1_menuStatIconChk(charaId, statFlags);
    if (index != -1) {
        x1_menuStatSprite(packet, x + 0x90, y + 0x32, 0x16, 0x18, icons[index].srcX, icons[index].srcY);
    }
}

/*
 * Argument record of eBattleWinOpen2. flags and target are confirmed for this
 * callee; the other field names follow the sibling window's record
 * (BattleMsgOpenParams in src/ov01/cmd.c). iconGraphic is an extra word that
 * this call adds.
 */
struct StatNameOpenParams {
    int textId;              /* +0x00: 8 at this call site */
    int speaker;             /* +0x04: 0x68 at this call site */
    int flags;               /* +0x08: 0x00FFFFFD */
    int priority;            /* +0x0C: 0x800000B0 at this call site */
    const char *target;      /* +0x10: dataStatNameGet's resolved name */
    const char *iconGraphic; /* +0x14: menuStatusText */
};
void x1_eBattleWinOpen2(struct StatNameOpenParams *params);
int x1_menuStatIconChk(int charaId, int iconSlot);
extern void x1_eBattleWinMain2(void);

/* Opens the status-name window for the unit's icon while the battle menu is open. */
void x1_menuStatNamePut(ObjectTask *task) {
    struct StatNameOpenParams params;
    MenuStatObjWork *work;
    int charaId;
    int icon;

    work = task->work;
    charaId = work->charaId;
    icon = x1_menuStatIconChk(charaId, work->iconSlot);
    if (icon != -1 && x1_menuOpenChkBat() != 0) {
        params.textId = 8;
        params.speaker = 0x68;
        params.flags = 0xFFFFFD;
        params.priority = 0x800000B0;
        params.target = *x1_dataStatNameGet(charaId, icon);
        params.iconGraphic = x1_text(X1_TEXT_OV01_MENU_STATUS_TEXT);
        x1_eBattleWinOpen2(&params);
        x1_eBattleWinMain2();
    }
}

/*
 * One line of a key guide list: the pad button icon (uvTbl index, + 4 for its
 * dimmed variant) and the key command it triggers; a 0 button ends the list.
 */
typedef struct KeyGuideLine {
    int button; /* +0x00 */
    int key;    /* +0x04 */
} KeyGuideLine;

/*
 * One row of keyGuideTblChr/keyGuideTblAgws (8 bytes): the guide lines and the
 * 0-terminated button icon list of one guide mode.
 */
typedef struct KeyGuideMode {
    KeyGuideLine *lines; /* +0x00 */
    int *buttons;        /* +0x04 */
} KeyGuideMode;

static KeyGuideMode keyGuideTblChr[13];
static KeyGuideMode keyGuideTblAgws[13];

/* The battle actor flag the key guide requires. */
#define ACTOR_FLAG_KEY_GUIDE 0x8u

/* Control phase with no guide. */
#define KEY_GUIDE_PHASE_NONE 0x1A
/* First control phase that needs calcTuigekiChk. */
#define KEY_GUIDE_PHASE_TUIGEKI 0xB
/* Key command without a check. */
#define KEY_CMD_NO_CHECK 0x1C

extern int x1_menuChk(void);
extern int x1_calcTuigekiChk(BattleUnit *unit);
extern int x1_keyCmdChk(BattleUnit *unit, BattleUnit *target, int key);
extern int x1_battleCtrlHelpGet(void);
void x1_keyGideDisp(GrPacket *packet, int x, int y, int button);
void x1_menuKeyGuideHelp(GrPacket *packet, BattleUnit *unit, int key, int x, int y);
void x1_menuKeyGuideVal(GrPacket *packet, BattleUnit *unit, int key, int x, int y);

/*
 * Draws the key guide of phase for unitTask: the button icons of the phase in
 * a row, then each guide line with its button (dimmed while keyCmdChk gives
 * 1, skipped for 2 or more or a negative result) and, unless the help display
 * is in state 2, its help text and values; then the guide footer. guideTask is
 * the key guide object's own task, which holds the draw position. Each table
 * is read in its own branch, lines before buttons, and both lists are walked
 * by index, as the original's code shape requires.
 */
void x1_menuKeyGuideDisp(ObjectTask *guideTask, BattleUnit *unitTask, int phase) {
    GrPacket *packet = 0;
    MenuObjWork *work;
    BattleUnit *target;
    KeyGuideLine *lines;
    int *buttons;
    int x;
    int y;
    int i;
    int check;
    int icon;

    if (unitTask == 0) {
        return;
    }
    if ((unitTask->work->flags & ACTOR_FLAG_KEY_GUIDE) == 0) {
        return;
    }
    if (x1_menuChk() != 0) {
        return;
    }
    if (phase == KEY_GUIDE_PHASE_NONE) {
        return;
    }
    if (phase >= KEY_GUIDE_PHASE_TUIGEKI && x1_calcTuigekiChk(unitTask) == 0) {
        return;
    }
    work = guideTask->work;
    x = (int)work->transform.position.x;
    y = (int)work->transform.position.z;
    x1_menuStatEnvMake(packet);
    target = x1_tgtUnitGet();
    if (x1_calcUPGet(unitTask)->flags & CALC_UNIT_FLAG_IS_AGWS) {
        lines = keyGuideTblAgws[phase].lines;
        buttons = keyGuideTblAgws[phase].buttons;
    } else {
        lines = keyGuideTblChr[phase].lines;
        buttons = keyGuideTblChr[phase].buttons;
    }
    if (buttons != 0) {
        for (i = 0; buttons[i] != 0; i++) {
            x1_keyGideDisp(packet, x, y, buttons[i]);
            x += 0x18;
        }
    }
    if (lines != 0) {
        for (i = 0; lines[i].button != 0; i++) {
            if (lines[i].key == 0 || lines[i].key == KEY_CMD_NO_CHECK) {
                check = 0;
            } else {
                check = x1_keyCmdChk(unitTask, target, lines[i].key);
            }
            if (check < 2) {
                if (check >= 0) {
                    if (check == 0) {
                        icon = lines[i].button;
                    } else {
                        icon = lines[i].button + 4;
                    }
                    x1_keyGideDisp(packet, x, y, icon);
                    if (x1_battleCtrlHelpGet() != 2) {
                        x1_menuKeyGuideHelp(packet, unitTask, lines[i].key, x, y);
                        x1_menuKeyGuideVal(packet, unitTask, lines[i].key, x, y);
                    }
                    x += 4;
                    y += 0x1C;
                }
            }
        }
    }
    x1_menuStatSprite(packet, 8, 0x1A8, 0xB2, 0xB, 0x4C, 0xAF);
}

/*
 * One pad button icon's cell in the menu sheet: keyGideDisp passes its
 * srcX/srcY and width/height to menuStatSprite.
 */
typedef struct UvTblEntry {
    int srcX;   /* +0x00 */
    int srcY;   /* +0x04 */
    int width;  /* +0x08 */
    int height; /* +0x0C */
} UvTblEntry;

static UvTblEntry uvTbl[8];

/*
 * Draws pad button icon button (1-based: uvTbl[0] is button 1) at (x, y).
 * The index is decremented in its own statement, as the original does before
 * the table index.
 */
void x1_keyGideDisp(GrPacket *packet, int x, int y, int button) {
    button--;
    x1_menuStatSprite(packet, x, y, uvTbl[button].width, uvTbl[button].height, uvTbl[button].srcX, uvTbl[button].srcY);
}

/* The guide frame's colour table, three RGBA entries. */
typedef struct GuideFrameCol {
    MenuRGBA c[3];
} GuideFrameCol;
extern const GuideFrameCol x1_guideFrameCol;

void x1_menuGuideFrameDisp(GrPacket *packet, int x, int y, int width, int sel) {
    GuideFrameCol col;

    col = x1_guideFrameCol;
    /* Cd * FIX + Cs with FIX 0x20: the frame darkens what is behind it to a quarter. */
    menuDrawBlend(0x29, 0x20);
    x1_menuStatSprite2RGB(packet, x, y, width, 0xC, 0x84, 0xC4, 0xBC, 0xCF, &col.c[sel]);
    x1_menuStatSprite2RGB(packet, x + width, y, width + 1, 0xC, 0xBC, 0xC4, 0x84, 0xCF, &col.c[sel]);
    x1_menuStatSprite2RGB(packet, x, y + 0xC, width, 0xC, 0x84, 0xCF, 0xBC, 0xC4, &col.c[sel]);
    x1_menuStatSprite2RGB(packet, x + width, y + 0xC, width + 1, 0xC, 0xBC, 0xCF, 0x84, 0xC4, &col.c[sel]);
}

void x1_menuGuideFrameDisp(GrPacket *packet, int x, int y, int width, int sel);
void x1_menuFontEnvMake(void *packet);
void x1_menuFontPut(GrPacket *packet, int x, int y, const char *text);

/*
 * Draws a unit's name: a frame, then the name right-aligned by its
 * length. isEnemy selects the enemy or the player name table.
 */
void x1_monsNameDisp(void *packet, BattleUnit *unitTask, int x, int y, int isEnemy) {
    const char *name;
    int len;

    x1_menuStatEnvMake(packet);
    x1_menuGuideFrameDisp(packet, x, y, 0x50, 2);
    x = x + 2;
    y = y + 3;
    x1_menuFontEnvMake(packet);
    if (isEnemy == 1) {
        name = *x1_dataEnemyNameGet(x1_calcUPGet(unitTask)->charaId);
    } else {
        name = *x1_dataPlayerNameGet(x1_calcUPGet(unitTask)->charaId);
    }
    len = strlen(name);
    x1_menuFontPut(packet, x + (0x10 - len) * 5, y, name);
}

extern TecRecord *x1_dataTecGet(int tecId);

static const char *atr1Name[3];
static const char *atr2Name[4];
static const char *atr3Name[6];
extern const char x1_menuJpText2[];
extern const char x1_menuJpText3[];
extern int x1_keyCmd2wno(BattleUnit *unit, int key);
extern int x1_keyCmd2tid(BattleUnit *unit, int key);

/*
 * Draws the help text of a key guide command: the technique or weapon name,
 * or the attribute string when help mode is on.
 */
void x1_menuKeyGuideHelp(GrPacket *packet, BattleUnit *task, int cmd, int x, int y) {
    char sp[32];
    const char *text;
    CalcUnitParam *up;
    int tx;
    int ty;
    int tid;
    int sel;
    int h;
    int a;
    int i;
    int b;

    tx = x + 0x18;
    if (cmd != 0 && cmd != 0x1C) {
        sel = x1_dataTecGet(x1_keyCmd2tid(task, cmd))->extraRow != 0;
    } else {
        sel = 2;
    }
    ty = y + 3;
    x1_menuGuideFrameDisp(packet, tx, y, 0x56, sel);
    x1_menuFontEnvMake(packet);
    tx += 2;
    text = x1_text(X1_TEXT_OV01_MENU_END_TEXT);
    if (cmd != 0 && cmd != 0x1C) {
        tid = x1_keyCmd2tid(task, cmd);
        text = x1_menuJpText2;
        if (x1_battleCtrlHelpGet() == 0) {
            if ((unsigned)(tid - 1) < 0x2C) {
                text = *x1_dataNrmNameGet(tid);
            } else if ((unsigned)(tid - 0x2D) < 0x36) {
                text = *x1_dataSpcNameGet(tid);
            } else if ((unsigned)(tid - 0x2DC) < 0x8C) {
                up = x1_calcUPGet(task);
                text = *x1_dataWepNameGet(up->weaponId[x1_keyCmd2wno(task, cmd)]);
            }
        } else {
            /* Help mode: builds the attribute string from the technique's fields. */
            sp[0] = 0;
            text = sp;
            b = x1_dataTecGet(tid)->attr & 3;
            if (b == 1) {
                i = 1;
                goto atr1_have;
            }
            if (b < 2) {
                if (b == 0) {
                    i = 0;
                    goto atr1_have;
                }
            }
            i = 2;
        atr1_have:;
            strcat(sp, atr1Name[i]);
            strcat(sp, x1_menuJpText3);
            a = x1_dataTecGet(tid)->attr2 & 0xE0;
            switch (a) {
            case 0x40: i = 1; break;
            case 0x20: i = 2; break;
            case 0x80: i = 0; break;
            default: i = 3; break;
            }
            strcat(sp, atr2Name[i]);
            strcat(sp, x1_menuJpText3);
            h = x1_dataTecGet(tid)->attr2 & 0x1F;
            switch (h) {
            case 16: i = 0; break;
            case 8: i = 1; break;
            case 4: i = 2; break;
            case 2: i = 3; break;
            case 1: i = 4; break;
            default: i = 5; break;
            }
            strcat(sp, atr3Name[i]);
        }
    } else if (cmd == 0x1C) {
        text = x1_text(X1_TEXT_OV01_MENU_TEXT);
    }
    x1_menuFontPut(packet, tx + ((0x11 - strlen(text)) * 5), ty, text);
    x1_menuStatEnvMake(packet);
}

/* keyCmd2wno and keyCmd2tid (ov01 battle_init.c) give the weapon slot and the
 * technique id a key command selects for a unit; -1 means no weapon slot. */

extern WpnRecord *x1_dataWpnGet(int weaponId);

/* Technique kind whose AP cost is fixed at 6 instead of the weapon's. */
#define TEC_KIND_FIXED_AP 6

/*
 * The value panel of one key guide entry: the weapon slot's count, the EP
 * cost and the AP cost of the command bound to key. For a unit without
 * CALC_UNIT_FLAG_IS_AGWS, a technique command shows only for TEC_KIND_FIXED_AP
 * techniques. The frame position is a variable stepped to the value row
 * (valueX += 8, valueY += 6), as the original does. The AP cell sits in a
 * do { } while (0) block: the original calls grCloseSpr without a tail call
 * and sets the sprite's arguments in order; a plain statement list gives a
 * tail call and another argument order.
 */
void x1_menuKeyGuideVal(GrPacket *packet, BattleUnit *unit, int key, int x, int y) {
    WpnRecord *weapon;
    int slot;
    int tecId;
    int apCost;
    int valueX;
    int valueY;

    slot = x1_keyCmd2wno(unit, key);
    if (slot == -1) {
        return;
    }
    tecId = x1_keyCmd2tid(unit, key);
    if ((x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) == 0) {
        if (tecId == 0) {
            return;
        }
        if (x1_dataTecGet(tecId)->kind != TEC_KIND_FIXED_AP) {
            return;
        }
    }
    weapon = x1_dataWpnGet(x1_calcUPGet(unit)->weaponId[slot]);
    valueX = x + 0xC6;
    valueY = y;
    x1_menuGuideFrameDisp(packet, valueX, valueY, 0x38, x1_dataTecGet(tecId)->extraRow != 0);
    valueX += 8;
    valueY += 6;
    menuDrawBlend(MENU_BLEND_OPAQUE, 0);
    if (weapon->equipped != 0) {
        x1_menuNumPut(packet, valueX, valueY, x1_calcUPGet(unit)->wpnSlotValue[slot], 2, 1);
    }
    x1_menuStatSprite(packet, x + 0xE6, valueY, 0x12, 0xC, 0x12, 0xAE);
    x1_menuNumPut(packet, x + 0xF8, valueY, x1_calcTakeEpGet(unit, weapon->tecId), 2, 1);
    if (x1_dataTecGet(tecId)->kind == TEC_KIND_FIXED_AP) {
        apCost = 6;
    } else {
        apCost = weapon->apCost;
    }
    x1_menuStatSprite(packet, valueX + 0x42, valueY, 0x12, 0xC, 0x24, 0xAE);
    x1_menuNumPut(packet, valueX + 0x54, valueY, apCost, 1, 1);
}

/* obj.c (ov01/tu001): allocates a task from the free list and stores the
 * caller's callback into its ->exec slot. */
extern ObjectTask *x1_objEntry2(int (*schedulerCallback)(struct XglTaskPrefix *task), void (*callback)(ObjectTask *task));
extern void x1_objStdInit(ObjectTask *task);

void x1_objDmgNum(ObjectTask *task);
MENU_OBJ_STEP(objDmgNumStep, x1_objDmgNum(task))
void x1_objDmgNumDraw(ObjectTask *task);

/* The work block of an objDmgNum/objDmgNumDraw task. Only the fields that
 * objDmgNumCreate writes are known; the span before them is not used here. */
typedef struct {
    unsigned char unmodeled_00[0x70];
    int countdown; /* +0x70: objDmgNumCreate always sets 30 */
    int value;     /* +0x74 */
    int flags;     /* +0x78 */
    int dy;        /* +0x7C: objDmgNum stores the vertical offset here */
    BattleUnit *target; /* +0x80: the unit the number belongs to */
    unsigned char unmodeled_84[0x90 - 0x80 - sizeof(BattleUnit *)];
    Vector4 position; /* +0x90: objDmgNum passes it to sefGetNullPosition */
} DmgNumWork;
_Static_assert(offsetof(DmgNumWork, position) == 0x90, "the movement block of an object's work starts at +0x90");

/* Creates a damage number task for target that shows value; the low byte of flags selects the display type, the next
 * byte the message icon. */
ObjectTask *x1_objDmgNumCreate(void *target, int value, int flags) {
    ObjectTask *task;
    DmgNumWork *work;

    task = x1_objEntry2(objDmgNumStep, x1_objDmgNumDraw);
    if (task != 0) {
        work = task->work;
        x1_objStdInit(task);
        work->target = target;
        work->value = value;
        work->flags = flags;
        work->countdown = 30;
    }
    return task;
}

extern void x1_sefGetNullPosition(Vector4 *position, void *x1_actor, int part, int flag);
extern int x1_grBBCalc(ObjectTask *task, int *screenX, int *screenY);

/*
 * Moves the damage number to the target's null position with the vertical
 * offset for the current countdown step, and removes the task when it ends.
 */
void x1_objDmgNum(ObjectTask *task) {
    int ofs[30] = {
        0, 8, 14, 8, 0, -8, -14, -3, 0, 3, 6, 5, 0, -3, -5, -3, 0, 3, 4, 2, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0,
    };
    DmgNumWork *work;

    work = task->work;
    {
        /* The bounce as the step finds it, for the pictures inside the logic frame. */
        MenuShowDmg *record = 0;
        int k;

        for (k = 0; k < MENU_SHOW_DMG_COUNT; k++) {
            if (showDmg[k].task == task && showDmg[k].serial == x1_objSerialGet(task)) {
                record = &showDmg[k];
                break;
            }
        }
        for (k = 0; record == 0 && k < MENU_SHOW_DMG_COUNT; k++) {
            if (showDmg[k].task == 0 || showDmg[k].serial != x1_objSerialGet(showDmg[k].task) ||
                showDmg[k].frame + 1 < menuShowFrame()) {
                record = &showDmg[k];
            }
        }
        if (record != 0) {
            record->task = task;
            record->serial = x1_objSerialGet(task);
            record->frame = menuShowFrame();
            record->from = work->dy;
            record->countFrom = work->countdown;
        }
    }
    x1_sefGetNullPosition(&work->position, work->target->x1_actor, 15, 0);
    /* On the last step (countdown 0) the original reads ofs[30], the stack word at sp+0x78 of its
     * 0xA0-byte frame (the table is copied to sp+0, the saved s0 is at sp+0x80). Nothing in the
     * function writes that word: it holds what an earlier call left there. The value never shows:
     * the same call frees the work block and removes the task, so objDmgNumDraw never reads it.
     * The port stores 0, where the table comes to rest. */
    if (work->countdown <= 0 || work->countdown > 30) {
        work->dy = 0;
    } else {
        work->dy = ofs[30 - work->countdown];
    }
    if (work->countdown-- <= 0) {
        x1_objRemove(task);
    }
}

void x1_dmgMsgPut(GrPacket *packet, int x, int y, int id);
void x1_dmgNumPut(GrPacket *packet, int x, int y, int num, int type);

/* Draws the damage number and its message icon while grBBCalc returns nonzero for the task. */
void x1_objDmgNumDraw(ObjectTask *task) {
    GrPacket *packet = 0;
    DmgNumWork *work;
    int x;
    int y;
    int flags;
    int type;
    int bits;
    int ofs;
    int id;
    int dy;

    work = task->work;
    if (x1_grBBCalc(task, &x, &y) != 0) {
        x1_menuStatTexTrans();
        x1_menuStatEnvMake(packet);
        flags = work->flags;
        type = flags & 0xFF;
        ofs = work->countdown - 8;
        bits = (flags >> 8) & 0xFF;
        ofs = (ofs >= 0) ? -ofs : 0;
        if (showActive) {
            /* The icon slides in by a pixel per logic frame: a picture inside one shows part of it. */
            int k;

            for (k = 0; k < MENU_SHOW_DMG_COUNT; k++) {
                MenuShowDmg *record = &showDmg[k];

                if (record->task == task && record->frame == menuShowDrawFrame() &&
                    record->serial == x1_objSerialGet(task)) {
                    int before = record->countFrom - 8;

                    before = (before >= 0) ? -before : 0;
                    ofs = before + (int)((float)(ofs - before) * showReached);
                    break;
                }
            }
        }
        dy = work->dy;
        switch (type) {
        case 0: x1_dmgMsgPut(packet, x, y + dy, 2); break;
        case 1:
        case 2:
        case 3:
        case 4:
        case 7:
        case 8:
        case 9:
        case 10: x1_dmgNumPut(packet, x, y + dy, work->value, type); break;
        }
        id = -1;
        if (bits & 1) {
            id = 0;
        } else if (bits & 2) {
            id = 3;
        } else if (bits & 4) {
            id = 1;
        } else if (bits & 8) {
            id = 4;
        }
        if (id != -1) {
            x1_dmgMsgPut(packet, x + ofs, y, id);
        }
    }
}

/* Five message cells, copied whole before indexing. */
typedef struct DmgMsgUVTbl {
    UvTblEntry e[5];
} DmgMsgUVTbl;
extern const DmgMsgUVTbl x1_dmgMsgUVTbl;

void x1_dmgMsgPut(GrPacket *packet, int x, int y, int id) {
    DmgMsgUVTbl tbl = x1_dmgMsgUVTbl;

    x1_menuStatSprite(packet, x - 0x12, y - 0xE, tbl.e[id].width, tbl.e[id].height, tbl.e[id].srcX, tbl.e[id].srcY);
}

void x1_menuStatSpriteRGB(GrPacket *packet, int x, int y, int width, int height, int srcX, int srcY, const MenuRGBA *rgba);

/* Draws num as up to four decimal digits, centred on x. */
void x1_dmgNumPut(GrPacket *packet, int x, int y, int num, int type) {
    MenuRGBA col[4] = {
        {0xFF, 0xFF, 0xFF, 0x80}, {0x00, 0xFF, 0x00, 0x80}, {0x00, 0xFF, 0xFF, 0x80}, {0x00, 0xFF, 0x00, 0x80}};
    int place;
    int divisor;
    int x1_digits;
    int colorRow;
    int penX;
    int digitU;
    int slotX;
    int digitWidth;

    digitWidth = 0xF;
    if (num > 9999) {
        num = 9999;
    } else if (num < 0) {
        num = 0;
    }
    place = 1;
    divisor = 1000;
    x1_digits = 0;
    do {
        if (num >= place) {
            x1_digits += 1;
        }
        place *= 10;
    } while (place <= divisor);
    if (x1_digits == 0) {
        x1_digits = 1;
    }
    switch (type) {
    case 1: colorRow = 0; break;
    case 2: colorRow = 1; break;
    case 3:
    case 9:
    case 10: colorRow = 2; break;
    case 4: colorRow = 3; break;
    default: colorRow = 0; break;
    }
    place = 4;
    penX = x - ((x1_digits * digitWidth) / 2);
    do {
        digitU = (num / divisor) * digitWidth;
        num = num % divisor;
        if (x1_digits >= place) {
            slotX = penX;
            penX += digitWidth;
            x1_menuStatSpriteRGB(packet, slotX, y, digitWidth, 0x16, digitU, 0x6A, &col[colorRow]);
        }
        place -= 1;
        divisor = divisor / 10;
    } while (place > 0);
}

/* Returns the index of text[0] in the single-byte font table, or -1 when it is absent. */
int x1_menuFontIdxGet(const signed char *text) {
    static const signed char *font = x1_menu0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyzText;
    int index;

    for (index = 0; index < 230; index++) {
        if (text[0] == font[index]) {
            return index;
        }
    }
    return -1;
}

/* Returns 175 plus the index of the two-byte glyph at text in the table menuJpText4, or -1 when absent. */
int x1_menuDFontIdxGet(const signed char *text) {
    static const signed char *font = x1_menuJpText4;
    int index;

    for (index = 0; index < 230; index++) {
        if (text[0] == font[index * 2] && text[1] == font[index * 2 + 1]) {
            return index + 175;
        }
    }
    return -1;
}

/* The font sheet is a 25-column grid of 0xA x 0x12 (10x18) glyph cells. */
#define FONT_GLYPH_COLUMNS 25
#define FONT_GLYPH_WIDTH 0xA
#define FONT_GLYPH_HEIGHT 0x12

void x1_menuFontPutSub(GrPacket *packet, int x, int y, int charCode) {
    int row;
    int col;

    row = charCode / FONT_GLYPH_COLUMNS;
    col = charCode % FONT_GLYPH_COLUMNS;
    x1_menuStatSprite(packet, x, y, FONT_GLYPH_WIDTH, FONT_GLYPH_HEIGHT, col * FONT_GLYPH_WIDTH, row * FONT_GLYPH_HEIGHT);
}

extern int sscanf(const char *string, const char *format, ...);
extern const char x1_menuJpText5[]; /* "%X": menuFontPut parses a '#'-escaped hex glyph code */

/*
 * Draws text one glyph per FONT_GLYPH_WIDTH: "#XX" is a hex glyph code, a byte
 * with bit 7 set starts a two-byte glyph, anything else is a single-byte one.
 * The loop indexes text[consumed] and takes the glyph cursor at the top of
 * the body: the original tests text[0] through the text register and reloads
 * the byte through the cursor (a cursor-driven loop shares that load).
 */
/*
 * The battle font of the Japanese release: 202 glyphs of 16 by 18 pixels, 16 in a row of the
 * sheet, in the order of this table of EUC-JP codes. It has katakana, full-width digits and
 * capital letters, a few small letters and signs, and the kanji of the technique names. The
 * table is the one the Japanese program carries.
 */
static const unsigned short menuFontJapan[] = {
    0xA5A1, 0xA5A2, 0xA5A3, 0xA5A4, 0xA5A5, 0xA5A6, 0xA5A7, 0xA5A8, 0xA5A9, 0xA5AA, 0xA5AB, 0xA5AC, 0xA5AD, 0xA5AE,
    0xA5AF, 0xA5B0, 0xA5B1, 0xA5B2, 0xA5B3, 0xA5B4, 0xA5B5, 0xA5B6, 0xA5B7, 0xA5B8, 0xA5B9, 0xA5BA, 0xA5BB, 0xA5BC,
    0xA5BD, 0xA5BE, 0xA5BF, 0xA5C0, 0xA5C1, 0xA5C2, 0xA5C3, 0xA5C4, 0xA5C5, 0xA5C6, 0xA5C7, 0xA5C8, 0xA5C9, 0xA5CA,
    0xA5CB, 0xA5CC, 0xA5CD, 0xA5CE, 0xA5CF, 0xA5D0, 0xA5D1, 0xA5D2, 0xA5D3, 0xA5D4, 0xA5D5, 0xA5D6, 0xA5D7, 0xA5D8,
    0xA5D9, 0xA5DA, 0xA5DB, 0xA5DC, 0xA5DD, 0xA5DE, 0xA5DF, 0xA5E0, 0xA5E1, 0xA5E2, 0xA5E3, 0xA5E4, 0xA5E5, 0xA5E6,
    0xA5E7, 0xA5E8, 0xA5E9, 0xA5EA, 0xA5EB, 0xA5EC, 0xA5ED, 0xA5EE, 0xA5EF, 0xA5F2, 0xA5F3, 0xA5F4, 0xA1BC, 0xA4CE,
    0xA4A4, 0xA1A1, 0xA3B0, 0xA3B1, 0xA3B2, 0xA3B3, 0xA3B4, 0xA3B5, 0xA3B6, 0xA3B7, 0xA3B8, 0xA3B9, 0xA3C1, 0xA3C2,
    0xA3C3, 0xA3C4, 0xA3C5, 0xA3C6, 0xA3C7, 0xA3C8, 0xA3C9, 0xA3CA, 0xA3CB, 0xA3CC, 0xA3CD, 0xA3CE, 0xA3CF, 0xA3D0,
    0xA3D1, 0xA3D2, 0xA3D3, 0xA3D4, 0xA3D5, 0xA3D6, 0xA3D7, 0xA3D8, 0xA3D9, 0xA3DA, 0xA1BF, 0xA1A6, 0xA1DD, 0xA6C1,
    0xA6C2, 0xA1A1, 0xB5A4, 0xBEB8, 0xC8AF, 0xCFA2, 0xB4C4, 0xBBC2, 0xA5CB, 0xC6CD, 0xC9B4, 0xB1DF, 0xB7EE, 0xC8F4,
    0xCDEB, 0xCAEE, 0xBBA7, 0xC7C8, 0xC6B0, 0xB2FC, 0xCBE2, 0xC9B9, 0xCCE6, 0xBFC0, 0xC1E4, 0xB5D3, 0xC6AE, 0xC1B0,
    0xC1D5, 0xB6CA, 0xBFC0, 0xC8EB, 0xBEAE, 0xCCEB, 0xCDF2, 0xBAC7, 0xB8E5, 0xB8F2, 0xB6C1, 0xC1DB, 0xC5B7, 0xBBC8,
    0xC4C3, 0xBAB2, 0xB2CE, 0xB6B8, 0xBBED, 0xC7D1, 0xB4FE, 0xCAAA, 0xB9E6, 0xCABC, 0xBBCE, 0xBCB0, 0xCBAE, 0xB7B3,
    0xB9C3, 0xB2B5, 0xB6E1, 0xC0DC, 0xC4BE, 0xC0FE, 0xBEE5, 0xB6F5, 0xC2C7, 0xB1EA, 0xCEE4, 0xBDAA, 0xCEBB, 0xA3E9,
    0xA3E7, 0xA3F2, 0xA3E1, 0xA3F4, 0xA1A5, 0xA3F5,
};

#define JAPAN_FONT_COLUMNS 16
#define JAPAN_FONT_GLYPH_WIDTH 16
/* The columns of a cell's sides that a full-width glyph leaves empty, left out when it is narrowed. */
#define JAPAN_FONT_MARGIN 2

/* The glyph of the Japanese battle font for an EUC-JP code, or -1. */
static int menu_font_japan_index(unsigned int code) {
    unsigned int index;

    for (index = 0; index < sizeof(menuFontJapan) / sizeof(menuFontJapan[0]); index++) {
        if (menuFontJapan[index] == code)
            return (int)index;
    }
    return -1;
}

/*
 * The full-width code that an English text's character takes in the Japanese battle font: the
 * font has the capital letters only, so a small letter takes its capital. 0 for a character
 * the font does not have, which leaves its cell empty.
 */
static unsigned int menu_font_japan_code(unsigned char character) {
    if (character >= '0' && character <= '9')
        return 0xa3b0 + (character - '0');
    if (character >= 'A' && character <= 'Z')
        return 0xa3c1 + (character - 'A');
    if (character >= 'a' && character <= 'z')
        return 0xa3c1 + (character - 'a');
    switch (character) {
    case '/': return 0xa1bf;
    case '.': return 0xa1a5;
    case '-': return 0xa1dd;
    default: return 0;
    }
}

/*
 * menuFontPut with the Japanese battle font, for the English texts of the battle: each character
 * in the cell of the North American font, 10 pixels wide, with its full-width glyph, less the
 * empty columns at its sides, narrowed into it. Two-byte codes are looked up as they are; a "#XX" glyph code of the
 * North American font has no glyph here and leaves its cell empty.
 */
static void menu_font_put_japanese(int x, int y, const char *text) {
    int consumed;

    for (consumed = 0; text[consumed] != '\0'; consumed++, x += FONT_GLYPH_WIDTH) {
        const unsigned char *x1_cursor = (const unsigned char *)&text[consumed];
        unsigned int code;
        int glyph;

        if (*x1_cursor == '#') {
            consumed += x1_cursor[1] && x1_cursor[2] ? 2 : 0;
            continue;
        }
        if ((*x1_cursor & 0x80) && x1_cursor[1]) {
            consumed++;
            code = (x1_cursor[0] << 8) + x1_cursor[1];
        } else {
            code = menu_font_japan_code(*x1_cursor);
        }
        glyph = code ? menu_font_japan_index(code) : -1;
        if (glyph >= 0) {
            int u = (glyph % JAPAN_FONT_COLUMNS) * JAPAN_FONT_GLYPH_WIDTH;
            int v = (glyph / JAPAN_FONT_COLUMNS) * FONT_GLYPH_HEIGHT;

            x1_menuStatSprite2(0, x, y, FONT_GLYPH_WIDTH, FONT_GLYPH_HEIGHT, u + JAPAN_FONT_MARGIN, v,
                               u + JAPAN_FONT_GLYPH_WIDTH - JAPAN_FONT_MARGIN + 1, v + FONT_GLYPH_HEIGHT + 1);
        }
    }
}

void x1_menuFontPut(GrPacket *packet, int x, int y, const char *text) {
    char hex[3];
    u32 glyph; /* sscanf "%X" target; menuFontIdxGet/menuDFontIdxGet store
                * their index, -1 for none, into the same slot */
    int consumed;
    const char *x1_cursor;

    if (x1_release_is_japanese()) {
        menu_font_put_japanese(x, y, text);
        return;
    }
    for (consumed = 0; text[consumed] != '\0'; consumed++, x += FONT_GLYPH_WIDTH) {
        x1_cursor = &text[consumed];
        if (*x1_cursor == '#') {
            hex[0] = x1_cursor[1];
            consumed += 2;
            hex[1] = x1_cursor[2];
            hex[2] = '\0';
            sscanf(hex, x1_menuJpText5, &glyph);
        } else if (*x1_cursor & 0x80) {
            consumed++;
            glyph = x1_menuDFontIdxGet((const signed char *)x1_cursor);
        } else {
            glyph = x1_menuFontIdxGet((const signed char *)x1_cursor);
        }
        if ((int)glyph != -1) {
            x1_menuFontPutSub(packet, x, y, (int)glyph);
        }
    }
}

/*
 * The cursor object's transform: the work's +0x90..+0x110 tail that grBBCalc
 * reads through the cursor task, with the same position and offset layout as
 * TransformState in src/ov01/gr_gp_init.c (position at +0x90, offset at
 * +0xa0). menuActCurPut saves and restores all 0x80 bytes with aligned copies,
 * so the storage is eight-byte aligned: the union gives it that alignment, as
 * in include/ov01/m_ef_create.h.
 */
typedef union MenuCursorTransform {
    struct {
        Vector4 position; /* +0x00 */
        Vector4 offset;   /* +0x10 */
        unsigned char unmodeled_20[0x60];
    } fields;
    u64 storage[0x80 / sizeof(u64)];
} MenuCursorTransform;

typedef struct MenuCursorWork {
    unsigned char unmodeled_00[0x90];
    MenuCursorTransform transform; /* +0x90 */
} MenuCursorWork;

/* Same prototype as in src/ov01/cmd.h and src/ov01/m_cam.c. */
extern void x1_sefGetNullPosition(Vector4 *position, void *x1_actor, int part, int flag);
/* gr_gp_init.c: the screen position of an object task's origin. */
extern int x1_grBBCalc(ObjectTask *task, int *screenX, int *screenY);

/*
 * Draws the action cursor over a player unit: the cursor's transform is
 * moved to the unit's null position, raised by 1.3, projected to the screen,
 * and restored afterwards. Enemy units (ACTOR_FLAG_ENEMY) get none.
 */
void x1_menuActCurPut(GrPacket *packet, ObjectTask *x1_cursor, BattleUnit *unit, int frame) {
    MenuCursorTransform saved;
    int screenX;
    int screenY;
    MenuCursorTransform *transform;

    if (unit == 0 || (unit->work->flags & ACTOR_FLAG_ENEMY)) {
        return;
    }
    transform = &((MenuCursorWork *)x1_cursor->work)->transform;
    saved = *transform;
    x1_sefGetNullPosition(&transform->fields.position, unit->x1_actor, 0, 0);
    transform->fields.offset.y = 1.3f;
    if (x1_grBBCalc(x1_cursor, &screenX, &screenY) != 0) {
        x1_menuStatEnvMake(packet);
        x1_menuStatSprite(packet, screenX - 8, screenY - 8, 16, 16, (frame % 8) * 16, 0x80);
    }
    *transform = saved;
}

/* Adds a width x height sprite at (x, y) sampled from (srcX, srcY), in the neutral gray colour.
 * The texels reach one past the far edge (srcX + width + 1), as the original's did. */
void x1_menuStatSprite(GrPacket *packet, int x, int y, int width, int height, int srcX, int srcY) {
    (void)packet;
    menuSprite(x, y, x + width, y + height, srcX, srcY, srcX + width + 1, srcY + height + 1, &x1_menuNeutralGray);
}

/* Adds a sprite at (x, y) sampled from the texture rectangle srcLeft..srcRight, srcTop..srcBottom, in the neutral gray
 * colour. */
void x1_menuStatSprite2(GrPacket *packet, int x, int y, int width, int height, int srcLeft, int srcTop, int srcRight,
                     int srcBottom) {
    (void)packet;
    menuSprite(x, y, x + width, y + height, srcLeft, srcTop, srcRight, srcBottom, &x1_menuNeutralGray);
}

/* Same as menuStatSprite, with the colour taken from rgba. */
void x1_menuStatSpriteRGB(GrPacket *packet, int x, int y, int width, int height, int srcX, int srcY,
                       const MenuRGBA *rgba) {
    (void)packet;
    menuSprite(x, y, x + width, y + height, srcX, srcY, srcX + width + 1, srcY + height + 1, rgba);
}

/* Same as menuStatSprite2, with the colour taken from rgba. */
void x1_menuStatSprite2RGB(GrPacket *packet, int x, int y, int width, int height, int srcLeft, int srcTop, int srcRight,
                        int srcBottom, const MenuRGBA *rgba) {
    (void)packet;
    menuSprite(x, y, x + width, y + height, srcLeft, srcTop, srcRight, srcBottom, rgba);
}

/* The status texture files of data_unit_org_get.c, in the order of its xtxFile table (0 the
 * status sheet, 1 the menu sheet, 2 the cursors), and the addresses of their texture windows
 * and palettes. */
extern char x1_unitOrgDataYamamotoStatStatXtxText[32];
extern char x1_unitOrgDataYamamotoStatManuXtxText[32];
extern unsigned short x1_dataXtxAdrGet(int index);

/*
 * Uploads the status texture file index into the texture area, which the texture bases of
 * the *EnvMake functions then read. The original sent the set's rectangles with
 * xglPacketTextureTrans and flushed the texture cache. The port opens the twin of the set for
 * the buffer the file was read to, and the draws that follow take their pictures from it.
 */
static void menuSheetUpload(int index, const char *path) {
    void *buffer = x1_dataXtxFileAdrGet(index);

    if (buffer == 0) {
        return;
    }
    if (x1_picture_set_path(buffer) == 0 || strcmp(x1_picture_set_path(buffer), path) != 0) {
        x1_picture_set_load(buffer, path);
    }
    menuDraw.sheet = buffer;
}

/* Transfers the menu sheet (xtx entry 1). */
void x1_menuTexTrans(void) {
    menuSheetUpload(1, x1_unitOrgDataYamamotoStatManuXtxText);
}

/* Transfers the status sheet (xtx entry 0). */
void x1_menuStatTexTrans(void) {
    menuSheetUpload(0, x1_unitOrgDataYamamotoStatStatXtxText);
}

/*
 * The six *EnvMake functions below wrote one register block each: the texture window at the
 * texture base of one dataXtxAdrGet index read as 8-bit indices through the palette of
 * another, 1024 by 256 texels with a buffer width of 16, the texture's alpha in use; the
 * blend (menuFontEnvMake mixes (Cs - Cd) * As + Cd, the others draw opaque); the test setting
 * 0x3000D; no filter and the repeat mode of both axes. The packet argument is not used.
 */

void x1_menuEnvMake(void *packet) {
    (void)packet;
    menuDrawEnv(x1_dataXtxAdrGet(0xD), x1_dataXtxAdrGet(0xE), MENU_BLEND_OPAQUE);
}

void x1_menuStatEnvMake(void *packet) {
    (void)packet;
    menuDrawEnv(x1_dataXtxAdrGet(0), x1_dataXtxAdrGet(3), MENU_BLEND_OPAQUE);
}

void x1_menuFaceEnvMake(void *packet) {
    (void)packet;
    menuDrawEnv(x1_dataXtxAdrGet(0x8), x1_dataXtxAdrGet(0x9), MENU_BLEND_OPAQUE);
}

void x1_menuATBEnvMake(void *packet) {
    (void)packet;
    menuDrawEnv(x1_dataXtxAdrGet(4), x1_dataXtxAdrGet(7), MENU_BLEND_OPAQUE);
}

void x1_menuFontEnvMake(void *packet) {
    (void)packet;
    menuDrawEnv(x1_dataXtxAdrGet(0xB), x1_dataXtxAdrGet(0xC), MENU_BLEND_NORMAL);
}

void x1_menuStatIconEnvMake(void *packet) {
    (void)packet;
    menuDrawEnv(x1_dataXtxAdrGet(0), x1_dataXtxAdrGet(1), MENU_BLEND_OPAQUE);
}

/* Selects the palette of the ATB window: palette 0, 1 or, for any other value, 2. */
void x1_menuATBEnvPalSet(GrPacket *packet, int palette) {
    unsigned short cbp;

    (void)packet;
    if (palette == 0) {
        cbp = x1_dataXtxAdrGet(5);
    } else if (palette == 1) {
        cbp = x1_dataXtxAdrGet(7);
    } else {
        cbp = x1_dataXtxAdrGet(10);
    }
    menuDraw.base = x1_dataXtxAdrGet(4) - X1_BATTLE_UI_SET_AREA;
    menuDraw.palette = cbp - X1_BATTLE_UI_SET_AREA;
}

/* The blend of the draws that follow, as the original's write of the blend register set it:
 * the code and, for a blend with a constant, the constant. */
static void menuDrawBlend(unsigned int code, unsigned int fix) {
    menuDraw.blendCode = code;
    menuDraw.blendFix = fix;
}

/* The filter of the draws that follow, as the write of the filter register set it (0x60:
 * filtered when enlarged and when reduced, 0: not filtered). */
static void menuDrawFilter(int linear) {
    menuDraw.linear = linear;
}

const signed char x1_menu0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyzText[232] =
    " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz                                                   "
    "                                 .    '                      /                   -                                "
    " ";

const signed char x1_menuJpText4[40] = "\241\277\241\241\241\246\241\241\241\260\241\241\241\241\241\241\241\241\241\241"
                                    "\241\241\241\241\241\241\241\241\241\241\241\241";


static MenuBatCmdEntry chaTbl_00A3F038[5] = {{.iconRow = 0, .command = 1, .offsetX = 0, .offsetY = 0},
                                             {.iconRow = 1, .command = 2, .offsetX = 4, .offsetY = 28},
                                             {.iconRow = 2, .command = 5, .offsetX = 8, .offsetY = 56},
                                             {.iconRow = 3, .command = 4, .offsetX = 12, .offsetY = 84},
                                             {.iconRow = 5, .command = 3, .offsetX = 16, .offsetY = 112}};

static MenuBatCmdEntry agwsTbl_00A3F088[5] = {{.iconRow = 6, .command = 6, .offsetX = 0, .offsetY = 0},
                                              {.iconRow = 1, .command = 2, .offsetX = 4, .offsetY = 28},
                                              {.iconRow = 2, .command = 5, .offsetX = 8, .offsetY = 56},
                                              {.iconRow = 4, .command = 4, .offsetX = 12, .offsetY = 84},
                                              {.iconRow = 5, .command = 3, .offsetX = 16, .offsetY = 112}};

static StatIconEntry statBA[15] = {{0x2000, 0, 0},  {0x1000, 22, 0}, {0x0800, 44, 0}, {0x0400, 66, 0}, {0x0200, 66, 0},
                                   {0x0100, 66, 0}, {0x0080, 66, 0}, {0x0040, 66, 0}, {0x0020, 88, 0}, {0x0010, 88, 0},
                                   {0x0008, 88, 0}, {0x0004, 0, 24}, {0x0002, 0, 24}, {0x0001, 0, 24}, {0x0000, 0, 0}};

static StatIconEntry statMA[12] = {{0x4000, 22, 24}, {0x2000, 44, 24}, {0x1000, 0, 24}, {0x0800, 66, 0},
                                   {0x0400, 66, 24}, {0x0080, 88, 0},  {0x0040, 88, 0}, {0x0020, 44, 0},
                                   {0x0010, 88, 0},  {0x0008, 88, 0},  {0x0004, 0, 24}, {0x0000, 0, 0}};

static StatIconEntry statBB[13] = {{0x4000, 88, 48}, {0x2000, 0, 48},  {0x1000, 22, 48}, {0x0800, 22, 48},
                                   {0x0400, 22, 48}, {0x0200, 22, 48}, {0x0100, 44, 48}, {0x0080, 44, 48},
                                   {0x0040, 22, 48}, {0x0020, 22, 48}, {0x0010, 66, 48}, {0x0001, 88, 48},
                                   {0x0000, 0, 0}};

static StatIconEntry statMB[9] = {{0x0800, 110, 48}, {0x0400, 0, 72},  {0x0080, 22, 72},
                                  {0x0040, 44, 72},  {0x0020, 22, 48}, {0x0010, 22, 48},
                                  {0x0008, 66, 72},  {0x0004, 88, 72}, {0x0000, 0, 0}};

static StatIconEntry statAA1[14] = {{0x2000, 0, 0},  {0x1000, 66, 0}, {0x0800, 22, 0}, {0x0400, 66, 0},
                                    {0x0200, 66, 0}, {0x0100, 66, 0}, {0x0080, 88, 0}, {0x0040, 88, 24},
                                    {0x0020, 88, 0}, {0x0010, 88, 0}, {0x0004, 0, 24}, {0x0002, 0, 24},
                                    {0x0001, 0, 24}, {0x0000, 0, 0}};

static StatIconEntry statAA2[4] = {{0x4000, 110, 24}, {0x2000, 44, 24}, {0x1000, 22, 24}, {0x0000, 0, 0}};

static StatIconEntry statAB[5] = {
    {0x4000, 44, 48}, {0x2000, 44, 48}, {0x1000, 66, 48}, {0x0800, 110, 72}, {0x0000, 0, 0}};

static StatIconEntry *statTbl[8] = {statBA, statMA, statBB, statMB, statAA1, statAA2, statAB, 0};

static int keyDispL[2] = {5, 0};

static int keyDispU[2] = {6, 0};

static int keyDispLL[3] = {5, 5, 0};

static int keyDispLU[3] = {5, 6, 0};

static int keyDispUU[3] = {6, 6, 0};

static int keyDispUL[3] = {6, 5, 0};

static int keyDispLR[3] = {5, 8, 0};

static int keyDispUR[3] = {6, 8, 0};

static int keyDispR[2] = {8, 0};

static int keyDispRL[3] = {8, 5, 0};

static int keyDispRU[3] = {8, 6, 0};

static int keyDispRR[3] = {8, 8, 0};

static KeyGuideLine keyGuideNull[5] = {{1, 1}, {2, 2}, {4, 7}, {3, 28}, {0, 0}};

static KeyGuideLine keyGuideL[5] = {{1, 3}, {2, 4}, {4, 11}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideU[5] = {{1, 6}, {2, 5}, {4, 12}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideLL[3] = {{4, 13}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideLU[3] = {{4, 14}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideUU[3] = {{4, 15}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideUL[3] = {{4, 16}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideLR[3] = {{4, 17}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideUR[3] = {{4, 18}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideR[5] = {{1, 8}, {2, 9}, {4, 10}, {3, 0}, {0, 0}};

static KeyGuideLine keyGuideD[2] = {{3, 0}, {0, 0}};

static KeyGuideMode keyGuideTblChr[13] = {{keyGuideNull, 0},
                                          {keyGuideL, keyDispL},
                                          {keyGuideU, keyDispU},
                                          {keyGuideLL, keyDispLL},
                                          {keyGuideLU, keyDispLU},
                                          {keyGuideUU, keyDispUU},
                                          {keyGuideUL, keyDispUL},
                                          {0, 0},
                                          {0, 0},
                                          {0, 0},
                                          {0, 0},
                                          {keyGuideLR, keyDispLR},
                                          {keyGuideUR, keyDispUR}};

static KeyGuideMode keyGuideTblAgws[13] = {{keyGuideNull, 0},      {keyGuideL, keyDispL},  {keyGuideU, keyDispU},
                                           {keyGuideD, keyDispLL}, {keyGuideD, keyDispLU}, {keyGuideD, keyDispUU},
                                           {keyGuideD, keyDispUL}, {keyGuideR, keyDispR},  {keyGuideD, keyDispRL},
                                           {keyGuideD, keyDispRU}, {keyGuideD, keyDispRR}, {keyGuideD, keyDispLR},
                                           {keyGuideD, keyDispUR}};

static UvTblEntry uvTbl[8] = {
    {.srcX = 24, .srcY = 192, .width = 24, .height = 24}, {.srcX = 48, .srcY = 192, .width = 24, .height = 24},
    {.srcX = 72, .srcY = 192, .width = 24, .height = 24}, {.srcX = 0, .srcY = 192, .width = 24, .height = 24},
    {.srcX = 24, .srcY = 216, .width = 24, .height = 24}, {.srcX = 48, .srcY = 216, .width = 24, .height = 24},
    {.srcX = 72, .srcY = 216, .width = 24, .height = 24}, {.srcX = 0, .srcY = 216, .width = 24, .height = 24}};

static const char *atr1Name[3] = {X1_TEXT_CELL(X1_TEXT_OV01_MENU_NEAR_TEXT), X1_TEXT_CELL(X1_TEXT_OV01_MENU_LINE_TEXT),
                                  X1_TEXT_CELL(X1_TEXT_OV01_MENU_AIR_TEXT)};

static const char *atr2Name[4] = {X1_TEXT_CELL(X1_TEXT_OV01_MENU_HIT_TEXT), X1_TEXT_CELL(X1_TEXT_OV01_MENU_SLSH_TEXT),
                                  X1_TEXT_CELL(X1_TEXT_OV01_MENU_PRCE_TEXT), X1_TEXT_CELL(X1_TEXT_OV01_MENU_JP_TEXT)};

static const char *atr3Name[6] = {X1_TEXT_CELL(X1_TEXT_OV01_MENU_ICE_TEXT),  X1_TEXT_CELL(X1_TEXT_OV01_MENU_FIRE_TEXT),
                                  X1_TEXT_CELL(X1_TEXT_OV01_MENU_LTNG_TEXT), X1_TEXT_CELL(X1_TEXT_OV01_MENU_SPRT_TEXT),
                                  X1_TEXT_CELL(X1_TEXT_OV01_MENU_BEAM_TEXT), X1_TEXT_CELL(X1_TEXT_OV01_MENU_JP_TEXT)};

const MenuRGBA x1_menuStartGray = {0x40, 0x40, 0x40, 0x80};

const enum MenuStatStartZ x1_menuStatStartZ = MENU_STAT_START_Z;

const BoostFT4Pair x1_boostFT4Pair = {
    {{{{0.0f, -30.f, 0.0f, 1.0f}, {30.f, -30.f, 0.0f, 1.0f}, {0.0f, 30.f, 0.0f, 1.0f}, {30.f, 30.f, 0.0f, 1.0f}},
      {0x80, 0x80, 0x80, 0x80},
      {16.0f, 45.0f, 16.0f, 45.0f},
      {65.0f, 65.0f, 125.0f, 125.0f}},
     {{{-30.f, -30.f, 0.0f, 1.0f}, {0.0f, -30.f, 0.0f, 1.0f}, {-30.f, 30.f, 0.0f, 1.0f}, {0.0f, 30.f, 0.0f, 1.0f}},
      {0x80, 0x80, 0x80, 0x80},
      {45.0f, 16.0f, 45.0f, 16.0f},
      {125.0f, 125.0f, 65.0f, 65.0f}}}};

const BoostOfs3 x1_boostOffsetsFirst = {{12, 38, 64}};

const BoostOfs3 x1_boostOffsetsSecond = {{-28, -56, -28}};

const BoostCol3 x1_boostColors = {{{0x60, 0x0, 0x60, 0x80}, {0x0, 0x60, 0x0, 0x80}, {0x60, 0x0, 0x0, 0x80}}};

const MenuRGBA x1_menuBlueRedColors[2] = {{0x80, 0x80, 0xff, 0x80}, {0xff, 0x80, 0x80, 0x80}};

const char x1_menuStockDeadText[24] = "** StockDead %d %d\n";

const MenuRGBA x1_menuGreenYellowRedColors[3] = {{0x0, 0x80, 0x0, 0x80}, {0x80, 0x80, 0x0, 0x80}, {0x80, 0x0, 0x0, 0x80}};

const NumPutCol x1_numPutCol = {.c = {{.r = 255, .g = 255, .b = 255, .a = 128}, {.r = 255, .g = 0, .b = 0, .a = 128}}};

const GuideFrameCol x1_guideFrameCol = {.c = {{.r = 24, .g = 24, .b = 80, .a = 128},
                                           {.r = 80, .g = 24, .b = 64, .a = 128},
                                           {.r = 24, .g = 80, .b = 24, .a = 128}}};

const char x1_menuJpText2[8] = "";

const char x1_menuJpText3[8] = "/";

const DmgMsgUVTbl x1_dmgMsgUVTbl = {.e = {{.srcX = 132, .srcY = 209, .width = 43, .height = 14},
                                       {.srcX = 132, .srcY = 223, .width = 43, .height = 14},
                                       {.srcX = 132, .srcY = 237, .width = 43, .height = 14},
                                       {.srcX = 175, .srcY = 223, .width = 31, .height = 14},
                                       {.srcX = 175, .srcY = 209, .width = 31, .height = 14}}};

const char x1_menuJpText5[8] = "%X";

const MenuRGBA x1_menuNeutralGray = {0x80, 0x80, 0x80, 0x80};

static int selX;

static int selY;

static float ETRot;

static float ETRotDist;

static int mapH;

static int menuSel;

static int menuSelCnt;


static Vector4 cPoint[4];

static MenuWinCommand ethBw[13];

static MenuWinCommand itmBw[101];

/* The part of the logic frame that the picture being drawn reaches: 1 for a picture at the end of
 * one and in a loop of whole logic frames. */
static float menuShowReached(void) {
    float reached = x1_StepPhase;

    if (!(reached > 0.0f && reached < 1.0f)) {
        return 1.0f;
    }
    return reached;
}

/* Puts the shown values in place of the logic's for the draw of the battle's objects. */
void x1_menuShowBegin(void) {
    const uint64_t frame = menuShowDrawFrame();
    float reached = menuShowReached();
    int i;

    showReached = reached;
    showActive = reached < 1.0f;
    if (!showActive) {
        return;
    }
    if (showETRot.frame == frame) {
        showETRot.logic = ETRot;
        ETRot = menuShowAngle(showETRot.from, ETRot, reached);
    }
    if (showRingRot.frame == frame) {
        showRingRot.logic = RingRot;
        RingRot = menuShowAngle(showRingRot.from, RingRot, reached);
    }
    if (showMapH.frame == frame) {
        showMapH.logic = (float)mapH;
        mapH = (int)(showMapH.from + ((float)mapH - showMapH.from) * reached);
    }
    for (i = 0; i < 4; i++) {
        MenuStatDisplay *display;
        float *values[4];
        int k;

        if (showStat[i].frame != frame || pStatObj[i] == 0 || showStat[i].serial != x1_objSerialGet(pStatObj[i])) {
            showStat[i].frame = 0;
            continue;
        }
        display = &((MenuStatObjWork *)pStatObj[i]->work)->display;
        values[0] = &display->ap;
        values[1] = &display->hp;
        values[2] = &display->ep;
        values[3] = &display->bp;
        for (k = 0; k < 4; k++) {
            showStat[i].logic[k] = *values[k];
            *values[k] = showStat[i].from[k] + (*values[k] - showStat[i].from[k]) * reached;
        }
    }
    for (i = 0; i < MENU_SHOW_DMG_COUNT; i++) {
        MenuShowDmg *record = &showDmg[i];
        DmgNumWork *work;

        if (record->task == 0 || record->frame != frame || record->serial != x1_objSerialGet(record->task)) {
            continue;
        }
        work = record->task->work;
        record->logic = work->dy;
        work->dy = record->from + (int)((float)(work->dy - record->from) * reached);
    }
}

/* Puts the logic's values back after the draw. */
void x1_menuShowEnd(void) {
    const uint64_t frame = menuShowDrawFrame();
    int i;

    if (!showActive) {
        return;
    }
    showActive = 0;
    if (showETRot.frame == frame) {
        ETRot = showETRot.logic;
    }
    if (showRingRot.frame == frame) {
        RingRot = showRingRot.logic;
    }
    if (showMapH.frame == frame) {
        mapH = (int)showMapH.logic;
    }
    for (i = 0; i < 4; i++) {
        MenuStatDisplay *display;

        if (showStat[i].frame != frame || pStatObj[i] == 0 || showStat[i].serial != x1_objSerialGet(pStatObj[i])) {
            continue;
        }
        display = &((MenuStatObjWork *)pStatObj[i]->work)->display;
        display->ap = showStat[i].logic[0];
        display->hp = showStat[i].logic[1];
        display->ep = showStat[i].logic[2];
        display->bp = showStat[i].logic[3];
    }
    for (i = 0; i < MENU_SHOW_DMG_COUNT; i++) {
        MenuShowDmg *record = &showDmg[i];

        if (record->task == 0 || record->frame != frame || record->serial != x1_objSerialGet(record->task)) {
            continue;
        }
        ((DmgNumWork *)record->task->work)->dy = record->logic;
    }
}

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(atr1Name[0], X1_TEXT_OV01_MENU_NEAR_TEXT),
    X1_TEXT_POINTER_CELL(atr1Name[1], X1_TEXT_OV01_MENU_LINE_TEXT),
    X1_TEXT_POINTER_CELL(atr1Name[2], X1_TEXT_OV01_MENU_AIR_TEXT),
    X1_TEXT_POINTER_CELL(atr2Name[0], X1_TEXT_OV01_MENU_HIT_TEXT),
    X1_TEXT_POINTER_CELL(atr2Name[1], X1_TEXT_OV01_MENU_SLSH_TEXT),
    X1_TEXT_POINTER_CELL(atr2Name[2], X1_TEXT_OV01_MENU_PRCE_TEXT),
    X1_TEXT_POINTER_CELL(atr2Name[3], X1_TEXT_OV01_MENU_JP_TEXT),
    X1_TEXT_POINTER_CELL(atr3Name[0], X1_TEXT_OV01_MENU_ICE_TEXT),
    X1_TEXT_POINTER_CELL(atr3Name[1], X1_TEXT_OV01_MENU_FIRE_TEXT),
    X1_TEXT_POINTER_CELL(atr3Name[2], X1_TEXT_OV01_MENU_LTNG_TEXT),
    X1_TEXT_POINTER_CELL(atr3Name[3], X1_TEXT_OV01_MENU_SPRT_TEXT),
    X1_TEXT_POINTER_CELL(atr3Name[4], X1_TEXT_OV01_MENU_BEAM_TEXT),
    X1_TEXT_POINTER_CELL(atr3Name[5], X1_TEXT_OV01_MENU_JP_TEXT),
};
X1_TEXT_CELLS(x1_text_cells)

/* For the achievements (port/x1_achievements.c). */
const void *x1_achEventTimer(void) {
    return &eventTimer;
}
