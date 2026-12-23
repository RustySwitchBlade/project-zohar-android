/*
 * OV12 original TU 75: 0x00a40008..0x00a420e0 (46 functions)
 */
#include "common.h"
#include "shared.h"
#include "ov12/rg_piclist.h"
#include "main/xgl_pad.h"
#include "ov12/rg_debug_flags.h"
#include "ov12/rg_bxx.h"
#include "ov12/assert_prog.h"
#include "ov12/rg_error.h"
#include "ov12/rg_heap.h"
#include "ov12/xrg_hostfile.h"
#include "main/xgl_font.h"

/*
 * The debug editor object: bxx is the archive, list the edited picture list,
 * mode the editor state RgPicDebugControl dispatches on, index the selected
 * picture (-1 for none) and picId the archive picture being browsed.
 * CreateRgPicDebug allocates sizeof(RgPicDebug) == 0x14 bytes.
 */
typedef struct RgPicDebug {
    RgBxx *bxx;      /* 0x00 */
    RgPicList *list; /* 0x04 */
    int mode;        /* 0x08 */
    int index;       /* 0x0C */
    int picId;       /* 0x10 */
} RgPicDebug;

/* The fixed on-disk size of a serialized picture record. */
#define RG_PIC_BINARY_SIZE 0x100
/* The fixed on-disk header size of a serialized picture list. */
#define RG_PIC_LIST_BINARY_SIZE 0x40

/* RgPic.alpha values: the blend mode the picture draws with. */
#define RG_PIC_ALPHA_ADD 1
#define RG_PIC_ALPHA_LINEAR 2
#define RG_PIC_ALPHA_ALPHA 3
#define RG_PIC_ALPHA_COUNT 4

/* Default color of a picture: RgPicColor components. */
#define RG_PIC_DEFAULT_RGB 128
#define RG_PIC_DEFAULT_ALPHA 127

/* Placement of a picture added from the archive browser. */
#define RG_PIC_DEBUG_START_X 64
#define RG_PIC_DEBUG_START_Y 128
#define RG_PIC_DEBUG_STICK_THRESHOLD 80

/* Colors of the debug rectangle cycle through 0..32 in steps of 8. */
#define RG_PIC_NONTEX_COLOR_STEP 8
#define RG_PIC_NONTEX_COLOR_LIMIT 33

/* RgPicDebug.mode: the editor states RgPicDebugControl dispatches on. */
#define RG_PIC_DEBUG_BROWSE 0 /* pick an archive picture to add */
#define RG_PIC_DEBUG_EDIT 1   /* move/restyle the selected picture */
#define RG_PIC_DEBUG_DELETE 2 /* confirm deleting the selected picture */
#define RG_PIC_DEBUG_SAVE 3   /* confirm saving the list */
#define RG_PIC_DEBUG_LOAD 4   /* confirm loading the list */
#define RG_PIC_DEBUG_OFFSET 5 /* move the whole list */

/* L1 moves in steps of 8 and snaps both coordinates to that grid. */
#define PIC_DEBUG_COARSE_STEP 8

/* Gray level of the next rectangle drawn by _draw_nontex. */
static int s_nColor_0;
extern XglPadRecord x1_PadData[2];

/* Debug text strings, declared without a known array size. */
extern const char x1_picListDebugEditHelpText[];
extern const char x1_picListDebugPicNumberFormat[];
extern const char x1_picListDebugPicPositionFormat[];
extern const char x1_picListDebugSelectHelpText[];
extern const char x1_picListDebugTextureNameFormat[];
extern const char x1_picListDebugDeleteHelpText[];
extern const char x1_picListDebugSavePromptText[];
extern const char x1_picListDebugConfirmCancelHelpText[];
extern const char x1_picListDebugLoadPromptText[];
extern const char x1_picListDebugMoveImageHintText[];
extern const char x1_picListDebugOffsetFormat[];

RgPic *x1_CreateRgPic(RgBxx *bxx, const char *pszName);
RgPic *x1_CreateRgPicFromBinary(RgBxx *bxx, void *buffer);
void x1_RgPicWrite(RgPic *pic, int handle);
void x1_RgPicListWrite(RgPicList *pList, int handle);

const char x1_picListAssertPicNotNil[] = "pPic != NIL";

const char x1_picListSourcePath[] = "../rg_piclist.euc.c";

const char x1_picListAssertBxxNotNil[] = "pBxx != NIL";

const char x1_picListAssertNameNotNil[] = "pszName != NIL";

const char x1_picListAssertPaintNotNil[] = "pPaint != NIL";

const char x1_picListAssertListNotNil[] = "pList != NIL";

const char x1_picListAssertNumBelowPicMax[] = "pList->m_uNum < PIC_MAX";

const char x1_picListAssertDebugNotNil[] = "pDebug != NIL";

/* Draws the named archive texture with additive blending, if it exists. */
static void _draw_add(XrgPaint2D *paintId, RgBxx *bxx, const char *picName, int x, int y) {
    RgBxxPic *texture;

    texture = x1_RgBxxGetPic(bxx, picName);
    if (texture != 0) {
        x1_XrgPaint2DAlpha(paintId, XRG_PAINT2D_BLEND_ADD);
        x1_XrgPaint2DUseTexture(paintId, texture);
        x1_XrgPaint2DDrawXYWH(paintId, XRG_PAINT2D_MODE_PIC_SIZE, x, y, 0, 0);
    }
}

/* Draws the named archive texture with linear blending, if it exists. */
static void _draw_linear(XrgPaint2D *paintId, RgBxx *bxx, const char *picName, int x, int y) {
    RgBxxPic *texture;

    texture = x1_RgBxxGetPic(bxx, picName);
    if (texture != 0) {
        x1_XrgPaint2DAlpha(paintId, XRG_PAINT2D_BLEND_LINEAR);
        x1_XrgPaint2DUseTexture(paintId, texture);
        x1_XrgPaint2DDrawXYWH(paintId, XRG_PAINT2D_MODE_PIC_SIZE, x, y, 0, 0);
    }
}

/* Draws a flat gray rectangle; the gray level steps up on each call and wraps. */
static void _draw_nontex(XrgPaint2D *paintId, int x, int y, int width, int height) {
    RgPicColor color;
    RgPicColor fill;
    int level;

    memset(&fill, 0, sizeof(fill));
    level = s_nColor_0;
    fill.r = level;
    fill.g = level;
    fill.b = level;
    __builtin_memcpy(&color, &fill, sizeof(color));
    s_nColor_0 = level + RG_PIC_NONTEX_COLOR_STEP;
    if (s_nColor_0 >= RG_PIC_NONTEX_COLOR_LIMIT)
        s_nColor_0 = 0;
    x1_XrgPaint2DColor(paintId, &color);
    x1_XrgPaint2DAlpha(paintId, XRG_PAINT2D_BLEND_ADD);
    x1_XrgPaint2DDrawXYWH(paintId, 0, x, y, width, height);
}

int x1_RgPicGetWidth(RgPic *pic) {
    int width;

    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 81);

    width = 0;
    if (pic->tex != 0)
        width = pic->tex->width;
    return width;
}

int x1_RgPicGetHeight(RgPic *pic) {
    int height;

    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 93);

    height = 0;
    if (pic->tex != 0)
        height = pic->tex->height;
    return height;
}

/* Writes a picture record to the host handle when debug flag 3 is set. */
void x1_RgPicWrite(RgPic *pic, int handle) {
    unsigned char buffer[0x400];
    RgDebugFlags *debugFlags;
    unsigned char *x1_cursor;
    unsigned char *src;
    int remaining;

    debugFlags = x1_InstanceOfRgDebugFlags();
    if (debugFlags->flags[3] == 0)
        return;
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 110);

    /*
     * Serialize the fixed-size 32-bit binary layout directly from struct members
     * so 64-bit pointer size in pic->tex does not shift the offsets.
     */
    __builtin_memcpy(buffer, pic->name, 32);
    __builtin_memcpy(&buffer[32], &pic->x, 4);
    __builtin_memcpy(&buffer[36], &pic->y, 4);
    __builtin_memcpy(&buffer[40], &pic->alpha, 4);
    __builtin_memcpy(&buffer[44], &pic->dark, 4);
    __builtin_memcpy(&buffer[48], &pic->notDraw, 4);
    x1_cursor = &buffer[52];
    remaining = 203;
    do {
        *x1_cursor = 0;
        x1_cursor++;
    } while (remaining-- > 0);
    x1_XrgHostWrite(handle, buffer, RG_PIC_BINARY_SIZE);
}

int x1_RgPicBinarySize(void) {
    return RG_PIC_BINARY_SIZE;
}

const char x1_picListAssertBufferNotNil[] = "pBuf != NIL";

/* Creates a picture from a serialized record, or returns 0 when its texture is missing. */
RgPic *x1_CreateRgPicFromBinary(RgBxx *bxx, void *buffer) {
    unsigned char *src;
    RgPic *pic;
    RgBxxPic *tex;

    src = buffer;
    pic = x1_RgHeapAlloc(x1_InstanceOfRgHeap(), sizeof(RgPic), x1_picListSourcePath, 136);
    if (bxx == 0)
        x1_assert_prog(x1_picListAssertBxxNotNil, x1_picListSourcePath, 139);
    if (buffer == 0)
        x1_assert_prog(x1_picListAssertBufferNotNil, x1_picListSourcePath, 140);
    __builtin_memcpy(pic->name, src, 32);
    src += 32;
    __builtin_memcpy(&pic->x, src, 4);
    src += 4;
    __builtin_memcpy(&pic->y, src, 4);
    src += 4;
    __builtin_memcpy(&pic->alpha, src, 4);
    src += 4;
    __builtin_memcpy(&pic->dark, src, 4);
    src += 4;
    __builtin_memcpy(&pic->notDraw, src, 4);
    tex = x1_RgBxxGetPic(bxx, pic->name);
    pic->tex = tex;
    pic->ofsY = 0;
    pic->ofsX = 0;
    pic->color.b = RG_PIC_DEFAULT_RGB;
    pic->color.g = RG_PIC_DEFAULT_RGB;
    pic->color.r = RG_PIC_DEFAULT_RGB;
    pic->color.a = RG_PIC_DEFAULT_ALPHA;
    if (tex == 0) {
        x1_RgHeapFree(x1_InstanceOfRgHeap(), pic, x1_picListSourcePath, 153);
        pic = 0;
    }
    return pic;
}

/* Reads one serialized picture from the host handle, or returns 0 when debug flag 3 is clear. */
RgPic *x1_RgPicRead(int handle, RgBxx *bxx) {
    unsigned char buffer[0x400];
    RgDebugFlags *debugFlags;

    debugFlags = x1_InstanceOfRgDebugFlags();
    if (debugFlags->flags[3] == 0)
        return 0;
    if (bxx == 0)
        x1_assert_prog(x1_picListAssertBxxNotNil, x1_picListSourcePath, 165);
    x1_XrgHostRead(handle, buffer, x1_RgPicBinarySize());
    return x1_CreateRgPicFromBinary(bxx, buffer);
}

const char x1_picListAssertPicDataNotNil[] = "pPic->m_pPic != NIL";

/* Creates a picture that draws the named archive texture with default placement and color. */
RgPic *x1_CreateRgPic(RgBxx *bxx, const char *pszName) {
    RgPic *pic;

    pic = x1_RgHeapAlloc(x1_InstanceOfRgHeap(), sizeof(RgPic), x1_picListSourcePath, 177);
    if (bxx == 0)
        x1_assert_prog(x1_picListAssertBxxNotNil, x1_picListSourcePath, 178);
    if (pszName == 0)
        x1_assert_prog(x1_picListAssertNameNotNil, x1_picListSourcePath, 179);

    pic->tex = x1_RgBxxGetPic(bxx, pszName);
    if (pic->tex == 0)
        x1_assert_prog(x1_picListAssertPicDataNotNil, x1_picListSourcePath, 181);
    pic->alpha = RG_PIC_ALPHA_LINEAR;
    pic->color.a = RG_PIC_DEFAULT_ALPHA;
    pic->x = 0;
    pic->y = 0;
    pic->dark = 0;
    pic->notDraw = 0;
    pic->ofsY = 0;
    pic->ofsX = 0;
    pic->color.b = RG_PIC_DEFAULT_RGB;
    pic->color.g = RG_PIC_DEFAULT_RGB;
    pic->color.r = RG_PIC_DEFAULT_RGB;
    strcpy(pic->name, pszName);
    return pic;
}

void x1_DisposeRgPic(RgPic *pic) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 197);
    x1_RgHeapFree(x1_InstanceOfRgHeap(), pic, x1_picListSourcePath, 198);
}

char *x1_RgPicGetName(RgPic *pic) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 204);
    return pic->name;
}

int x1_RgPicGetAlpha(RgPic *pic) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 211);
    return pic->alpha;
}

void x1_RgPicSetAlpha(RgPic *pic, int alpha) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 218);
    pic->alpha = alpha;
}

int x1_RgPicGetX(RgPic *pic) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 225);
    return pic->x;
}

int x1_RgPicGetY(RgPic *pic) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 230);
    return pic->y;
}

void x1_RgPicSetOfsXY(RgPic *pic, int ofsX, int ofsY) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 237);
    pic->ofsX = ofsX;
    pic->ofsY = ofsY;
}

void x1_RgPicSetColor(RgPic *pic, const RgPicColor *color) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 245);
    pic->color.r = color->r;
    pic->color.g = color->g;
    pic->color.b = color->b;
    pic->color.a = color->a;
}

RgBxxPic *x1_RgPicGetTex(RgPic *pic) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 255);
    return pic->tex;
}

void x1_RgPicSetPos(RgPic *pic, int x, int y) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 262);
    pic->x = x;
    pic->y = y;
}

void x1_RgPicMove(RgPic *pic, int dx, int dy) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 270);
    pic->x += dx;
    pic->y += dy;
}

/*
 * The alpha field selects the blend mode: 1 adds, 2 is linear and 3 is alpha
 * blending. Any other value keeps the paint object's current blend mode.
 * A dark picture halves each color component before XrgPaint2DColor.
 */
void x1_RgPicDraw(RgPic *pic, XrgPaint2D *paint) {
    RgPicColor darkColor;

    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 280);
    if (paint == 0)
        x1_assert_prog(x1_picListAssertPaintNotNil, x1_picListSourcePath, 281);

    if (pic->notDraw == 0) {
        switch ((unsigned int)pic->alpha) {
        case RG_PIC_ALPHA_ADD: x1_XrgPaint2DAlpha(paint, XRG_PAINT2D_BLEND_ADD); break;
        case RG_PIC_ALPHA_ALPHA: x1_XrgPaint2DAlpha(paint, XRG_PAINT2D_BLEND_ALPHA); break;
        case RG_PIC_ALPHA_LINEAR: x1_XrgPaint2DAlpha(paint, XRG_PAINT2D_BLEND_LINEAR); break;
        }
        x1_XrgPaint2DUseTexture(paint, pic->tex);
        if (pic->dark != 0) {
            darkColor.r = pic->color.r / 2;
            darkColor.g = pic->color.g / 2;
            darkColor.b = pic->color.b / 2;
            darkColor.a = pic->color.a / 2;
            x1_XrgPaint2DColor(paint, &darkColor);
        } else {
            x1_XrgPaint2DColor(paint, &pic->color);
        }
        x1_XrgPaint2DDrawXYWH(paint, XRG_PAINT2D_MODE_PIC_SIZE, pic->x + pic->ofsX, pic->y + pic->ofsY, 0, 0);
    }
}

void x1_RgPicSetDark(RgPic *pic, int dark) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 318);
    pic->dark = dark;
}

void x1_RgPicNotDraw(RgPic *pic, int notDraw) {
    if (pic == 0)
        x1_assert_prog(x1_picListAssertPicNotNil, x1_picListSourcePath, 326);
    pic->notDraw = notDraw;
}

/* Creates an empty picture list for the archive, with drawing enabled. */
RgPicList *x1_CreateRgPicList(RgBxx *pBxx) {
    RgPicList *pList;

    pList = x1_RgHeapAlloc(x1_InstanceOfRgHeap(), sizeof(RgPicList), x1_picListSourcePath, 347);
    if (pBxx == 0)
        x1_assert_prog(x1_picListAssertBxxNotNil, x1_picListSourcePath, 348);
    pList->bxx = pBxx;
    pList->m_uNum = 0;
    pList->ofsX = 0;
    pList->ofsY = 0;
    pList->drawEnable = 1;
    return pList;
}

/* Frees every picture in the list, then the list itself. */
void x1_DisposeRgPicList(RgPicList *pList) {
    unsigned int i;

    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 362);
    for (i = 0; i < pList->m_uNum; i++)
        x1_DisposeRgPic(pList->pics[i]);
    x1_RgHeapFree(x1_InstanceOfRgHeap(), pList, x1_picListSourcePath, 365);
}

/* Adds a picture for the named texture at the end of the list and returns it. */
RgPic *x1_RgPicListAddPic(RgPicList *pList, const char *pszName) {
    RgPic *pic;

    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 373);
    if (pszName == 0)
        x1_assert_prog(x1_picListAssertNameNotNil, x1_picListSourcePath, 374);
    if (pList->m_uNum >= PIC_MAX)
        x1_assert_prog(x1_picListAssertNumBelowPicMax, x1_picListSourcePath, 375);

    pic = x1_CreateRgPic(pList->bxx, pszName);
    pList->pics[pList->m_uNum++] = pic;
    return pic;
}

/* Removes the picture at index, if any, and shifts the later pictures down. */
void x1_RgPicListDelPic(RgPicList *pList, int index) {
    unsigned int i;

    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 385);

    if (index >= 0 && index < pList->m_uNum) {
        x1_DisposeRgPic(pList->pics[index]);
        for (i = (unsigned int)index; i < pList->m_uNum - 1; i++)
            pList->pics[i] = pList->pics[i + 1];
        pList->m_uNum--;
    }
}

RgPic *x1_RgPicListGetPic(RgPicList *pList, int index) {
    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 399);

    if (index >= 0 && index < pList->m_uNum) {
        return pList->pics[index];
    }
    return 0;
}

unsigned int x1_RgPicListGetSize(RgPicList *pList) {
    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 410);
    return pList->m_uNum;
}

/* Draws every picture in the list, offset by the list offset, when drawing is enabled. */
void x1_RgPicListDraw(RgPicList *pList, XrgPaint2D *paint) {
    unsigned int i;

    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 419);

    if (pList->drawEnable != 0) {
        x1_XrgPaint2DOffset2DDot(paint, pList->ofsX, pList->ofsY);
        for (i = 0; i < pList->m_uNum; i++)
            x1_RgPicDraw(pList->pics[i], paint);
    }
}

void x1_RgPicListSetDrawEnable(RgPicList *pList, int enable) {
    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 431);
    pList->drawEnable = enable;
}

static int _BinarySizePicList(void) {
    return RG_PIC_LIST_BINARY_SIZE;
}

/* Writes the list header, then each picture record, when debug flag 3 is set. */
void x1_RgPicListWrite(RgPicList *pList, int handle) {
    unsigned char buffer[0x400];
    RgDebugFlags *debugFlags;
    unsigned char *dst;
    unsigned char *x1_cursor;
    int reserved;
    int size;
    int remaining;
    unsigned int i;

    debugFlags = x1_InstanceOfRgDebugFlags();
    if (debugFlags->flags[3] == 0)
        return;
    reserved = 0;
    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 452);

    dst = buffer;
    __builtin_memcpy(dst, &pList->m_uNum, 4);
    __builtin_memcpy(dst + 4, &pList->ofsX, 4);
    __builtin_memcpy(dst + 8, &pList->ofsY, 4);
    __builtin_memcpy(dst + 12, &reserved, 4);

    x1_cursor = &buffer[16];
    size = _BinarySizePicList();
    remaining = size - 17;
    if (size - 16 > 0) {
        do {
            *x1_cursor = 0;
            x1_cursor++;
        } while (remaining-- > 0);
    }
    x1_XrgHostWrite(handle, buffer, _BinarySizePicList());
    for (i = 0; i < pList->m_uNum; i++)
        x1_RgPicWrite(pList->pics[i], handle);
}

/* Creates a picture list from a serialized list, skipping pictures whose textures are missing. */
RgPicList *x1_CreateRgPicListFromBinary(RgBxx *bxx, void *buffer) {
    RgPicList *pList;
    unsigned char *x1_cursor;
    unsigned int num;
    int reserved;
    int size;
    int remaining;
    unsigned int i;
    RgPic *pic;

    pList = x1_CreateRgPicList(bxx);
    x1_cursor = buffer;
    __builtin_memcpy(&num, x1_cursor, 4);
    x1_cursor += 4;
    __builtin_memcpy(&pList->ofsX, x1_cursor, 4);
    x1_cursor += 4;
    __builtin_memcpy(&pList->ofsY, x1_cursor, 4);
    x1_cursor += 4;
    __builtin_memcpy(&reserved, x1_cursor, 4);
    x1_cursor += 4;

    size = _BinarySizePicList();
    remaining = size - 17;
    if (size - 16 > 0) {
        do {
            x1_cursor++;
        } while (remaining-- > 0);
    }
    for (i = 0; i < num; i++) {
        pic = x1_CreateRgPicFromBinary(bxx, x1_cursor);
        if (pic != 0) {
            pList->pics[pList->m_uNum++] = pic;
        }
        x1_cursor += x1_RgPicBinarySize();
    }
    return pList;
}

/* Reads a picture list from the host handle, or returns 0 when debug flag 3 is clear. */
RgPicList *x1_RgPicListRead(int handle, RgBxx *bxx) {
    unsigned char buffer[0x400];
    unsigned int num;
    int reserved;
    RgPicList *pList;
    RgPic *pic;
    unsigned int i;
    unsigned char *src;

    if (x1_InstanceOfRgDebugFlags()->flags[3] != 0) {
        pList = x1_CreateRgPicList(bxx);
        x1_XrgHostRead(handle, buffer, _BinarySizePicList());
        /*
         * The serialized header is four words: picture count, ofsX, ofsY
         * and a reserved word that is copied but never read. They are
         * copied through a plain pointer, so the moves stay unaligned
         * (lwl/lwr).
         */
        src = buffer;
        __builtin_memcpy(&num, src, 4);
        __builtin_memcpy(&pList->ofsX, src + 4, 4);
        __builtin_memcpy(&pList->ofsY, src + 8, 4);
        __builtin_memcpy(&reserved, src + 12, 4);
        for (i = 0; i < num; i++) {
            pic = x1_RgPicRead(handle, bxx);
            if (pic != 0) {
                pList->pics[pList->m_uNum++] = pic;
            }
        }
        return pList;
    }
    return 0;
}

int x1_RgPicListGetOfsX(RgPicList *pList) {
    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 528);
    return pList->ofsX;
}

int x1_RgPicListGetOfsY(RgPicList *pList) {
    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 534);
    return pList->ofsY;
}

void x1_RgPicListSetOffset(RgPicList *pList, int ofsX, int ofsY) {
    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 541);
    pList->ofsX = ofsX;
    pList->ofsY = ofsY;
}

void x1_RgPicListMoveAllPic(RgPicList *pList, int dx, int dy) {
    unsigned int i;

    if (pList == 0)
        x1_assert_prog(x1_picListAssertListNotNil, x1_picListSourcePath, 550);
    for (i = 0; i < pList->m_uNum; i++)
        x1_RgPicMove(pList->pics[i], dx, dy);
}

RgPicDebug *x1_CreateRgPicDebug(RgBxx *pBxx) {
    RgPicDebug *pDebug;

    if (pBxx == 0)
        x1_assert_prog(x1_picListAssertBxxNotNil, x1_picListSourcePath, 582);
    pDebug = x1_RgHeapAlloc(x1_InstanceOfRgHeap(), sizeof(RgPicDebug), x1_picListSourcePath, 583);
    pDebug->bxx = pBxx;
    pDebug->list = x1_CreateRgPicList(pBxx);
    pDebug->mode = RG_PIC_DEBUG_EDIT;
    pDebug->index = -1;
    pDebug->picId = 0;
    return pDebug;
}

void x1_DisposeRgPicDebug(RgPicDebug *pDebug) {
    if (pDebug == 0)
        x1_assert_prog(x1_picListAssertDebugNotNil, x1_picListSourcePath, 596);
    x1_DisposeRgPicList(pDebug->list);
    x1_RgHeapFree(x1_InstanceOfRgHeap(), pDebug, x1_picListSourcePath, 598);
}

/*
 * Moves the position by the held d-pad directions. With L1 held the steps are
 * coarse and both coordinates snap to the grid. The held buttons are read at
 * PadData+0x28 (lhu).
 */
void x1_RgPicDebugEditPosition(int *x, int *y) {
    u16 buttons;
    int step;
    int coarse;

    buttons = x1_PadData[0].buttons;
    coarse = 0;
    step = 1;
    if (buttons & PAD_L1) {
        step = PIC_DEBUG_COARSE_STEP;
        coarse = 1;
    }
    if (buttons & PAD_UP) {
        *y -= step;
    }
    if (buttons & PAD_DOWN) {
        *y += step;
    }
    if (buttons & PAD_LEFT) {
        *x -= step;
    }
    if (buttons & PAD_RIGHT) {
        *x += step;
    }
    if (coarse) {
        *x &= ~(PIC_DEBUG_COARSE_STEP - 1);
        *y &= ~(PIC_DEBUG_COARSE_STEP - 1);
    }
}

const char x1_picListHostPlacementFileName[] = "host0:place2d.bin";

const char x1_picListAssertDebugListNotNil[] = "pDebug->m_pList != NIL";

const char x1_picListUnknownDebugEditModeFormat[] = "unknown debug edit mode %d";

/* Handles the debug editor's pad input for the current mode and updates the list. */
void x1_RgPicDebugControl(RgPicDebug *pDebug) {
    RgPic *pic;
    RgPic *oldPic;
    RgPic *newPic;
    RgBxxPic *pBxxPic;
    unsigned int alpha;
    int mode;
    int buttons;
    int repeat;
    int stickX;
    int stickY;
    int x;
    int y;
    int dx;
    int dy;
    int ofsX;
    int ofsY;
    int offX;
    int offY;
    int texNum;
    int index;
    int last;
    int picIndex;
    int selected;
    int picId;
    int handle;

    buttons = x1_PadData[0].buttons;
    repeat = x1_PadData[0].repeated;
    stickY = x1_PadData[0].position[1] + x1_PadData[0].position[3];
    stickX = x1_PadData[0].position[0] + x1_PadData[0].position[2];

    if (pDebug == 0)
        x1_assert_prog(x1_picListAssertDebugNotNil, x1_picListSourcePath, 636);

    mode = pDebug->mode;
    if (mode == RG_PIC_DEBUG_EDIT) {
        /* Moves the selected picture, then cycles the selection through the list. */
        pic = x1_RgPicListGetPic(pDebug->list, pDebug->index);
        if (pic != 0) {
            x = x1_RgPicGetX(pic);
            y = x1_RgPicGetY(pic);
            x1_RgPicDebugEditPosition(&x, &y);
            if (repeat & PAD_R1) {
                alpha = x1_RgPicGetAlpha(pic) + 1;
                x1_RgPicSetAlpha(pic, alpha < RG_PIC_ALPHA_COUNT ? alpha : 0);
            }
            x1_RgPicSetPos(pic, x, y);
        }
        if (repeat & PAD_TRIANGLE)
            pDebug->index--;
        if (repeat & PAD_SQUARE)
            pDebug->index++;
        last = x1_RgPicListGetSize(pDebug->list) - 1;
        index = pDebug->index;
        if (index < 0)
            selected = 0;
        else if (index > last)
            selected = last;
        else
            selected = index;
        pDebug->index = selected;
        if (repeat & PAD_CIRCLE)
            pDebug->mode = RG_PIC_DEBUG_BROWSE;
        if (repeat & PAD_CROSS)
            pDebug->mode = RG_PIC_DEBUG_DELETE;
        if ((buttons & (PAD_L1 | PAD_L2)) == (PAD_L1 | PAD_L2))
            pDebug->mode = RG_PIC_DEBUG_SAVE;
        if ((buttons & (PAD_R1 | PAD_R2)) == (PAD_R1 | PAD_R2))
            pDebug->mode = RG_PIC_DEBUG_LOAD;
        if (repeat & PAD_START)
            pDebug->mode = RG_PIC_DEBUG_OFFSET;
    } else if (mode == RG_PIC_DEBUG_BROWSE) {
        /* Steps through the archive textures; CIRCLE adds the one shown. */
        texNum = x1_RgBxxGetTexNum(pDebug->bxx);
        if (texNum == 0)
            pDebug->mode = RG_PIC_DEBUG_EDIT;
        if (repeat & PAD_TRIANGLE)
            pDebug->picId--;
        else if (repeat & PAD_SQUARE)
            pDebug->picId++;
        last = texNum - 1;
        picIndex = pDebug->picId;
        if (picIndex < 0)
            picId = 0;
        else if (picIndex > last)
            picId = last;
        else
            picId = picIndex;
        pDebug->picId = picId;
        if (repeat & PAD_CIRCLE) {
            pBxxPic = x1_RgBxxGetPicID(pDebug->bxx, picId);
            if (pBxxPic != 0) {
                oldPic = x1_RgPicListGetPic(pDebug->list, pDebug->index);
                newPic = x1_RgPicListAddPic(pDebug->list, pBxxPic->name);
                if (newPic != 0) {
                    if (oldPic == 0) {
                        x1_RgPicSetPos(newPic, RG_PIC_DEBUG_START_X, RG_PIC_DEBUG_START_Y);
                    } else {
                        offX = 128 - x1_RgPicGetX(oldPic);
                        offY = 128 - x1_RgPicGetY(oldPic);
                        if (stickX < -RG_PIC_DEBUG_STICK_THRESHOLD) {
                            offX = -x1_RgPicGetWidth(newPic);
                            offY = 0;
                        } else if (stickX >= RG_PIC_DEBUG_STICK_THRESHOLD + 1) {
                            offX = x1_RgPicGetWidth(oldPic);
                            offY = 0;
                        } else if (stickY < -RG_PIC_DEBUG_STICK_THRESHOLD) {
                            offX = 0;
                            offY = -x1_RgPicGetHeight(newPic);
                        } else if (stickY >= RG_PIC_DEBUG_STICK_THRESHOLD + 1) {
                            offX = 0;
                            offY = x1_RgPicGetHeight(oldPic);
                        }
                        x1_RgPicSetPos(newPic, x1_RgPicGetX(oldPic) + offX, x1_RgPicGetY(oldPic) + offY);
                    }
                }
            }
            pDebug->mode = RG_PIC_DEBUG_EDIT;
            pDebug->index = x1_RgPicListGetSize(pDebug->list) - 1;
        }
        if (repeat & PAD_CROSS)
            pDebug->mode = RG_PIC_DEBUG_EDIT;
    } else if (mode == RG_PIC_DEBUG_DELETE) {
        if (repeat & PAD_CIRCLE) {
            int newIndex;

            x1_RgPicListDelPic(pDebug->list, pDebug->index);
            if (x1_RgPicListGetSize(pDebug->list)) {
                last = x1_RgPicListGetSize(pDebug->list) - 1;
                index = pDebug->index;
                if (0 > index)
                    newIndex = 0;
                else if (last < index)
                    newIndex = last;
                else
                    newIndex = index;
                pDebug->index = newIndex;
            } else {
                pDebug->index = -1;
            }
            pDebug->mode = RG_PIC_DEBUG_EDIT;
        }
        if (repeat & (PAD_START | PAD_CROSS))
            pDebug->mode = RG_PIC_DEBUG_EDIT;
    } else if (mode == RG_PIC_DEBUG_SAVE) {
        if (repeat & PAD_CIRCLE) {
            if (x1_InstanceOfRgDebugFlags()->flags[3] != 0) {
                handle = x1_XrgHostCreateOpen(x1_picListHostPlacementFileName);
                if (handle >= 0) {
                    x1_RgPicListWrite(pDebug->list, handle);
                    x1_XrgHostClose(handle);
                }
            }
            pDebug->mode = RG_PIC_DEBUG_EDIT;
        } else if (repeat & PAD_CROSS) {
            pDebug->mode = RG_PIC_DEBUG_EDIT;
        }
    } else if (mode == RG_PIC_DEBUG_LOAD) {
        if (repeat & PAD_CIRCLE) {
            if (x1_InstanceOfRgDebugFlags()->flags[3] != 0) {
                handle = x1_XrgHostReadOpen(x1_picListHostPlacementFileName);
                if (handle >= 0) {
                    x1_DisposeRgPicList(pDebug->list);
                    pDebug->list = x1_RgPicListRead(handle, pDebug->bxx);
                    if (pDebug->list == 0)
                        x1_assert_prog(x1_picListAssertDebugListNotNil, x1_picListSourcePath, 770);
                    x1_XrgHostClose(handle);
                    pDebug->index = x1_RgPicListGetSize(pDebug->list) - 1;
                }
            }
            pDebug->mode = RG_PIC_DEBUG_EDIT;
        } else if (repeat & PAD_CROSS) {
            pDebug->mode = RG_PIC_DEBUG_EDIT;
        }
    } else if (mode == RG_PIC_DEBUG_OFFSET) {
        /* Moves the whole list: its offset, or every picture while R1 is held. */
        ofsX = x1_RgPicListGetOfsX(pDebug->list);
        ofsY = x1_RgPicListGetOfsY(pDebug->list);
        if (buttons & PAD_R1) {
            dx = 0;
            dy = 0;
            x1_RgPicDebugEditPosition(&dx, &dy);
            x1_RgPicListMoveAllPic(pDebug->list, dx, dy);
        } else {
            x1_RgPicDebugEditPosition(&ofsX, &ofsY);
            x1_RgPicListSetOffset(pDebug->list, ofsX, ofsY);
        }
        if (repeat & PAD_CIRCLE)
            pDebug->mode = RG_PIC_DEBUG_EDIT;
    } else {
        x1_RgError(x1_picListUnknownDebugEditModeFormat, x1_picListSourcePath, 802, mode);
    }
}

/* Draws the debug editor overlay for the current mode, with its help text. */
void x1_RgPicDebugDisp(RgPicDebug *pDebug, XrgPaint2D *paint) {
    RgPic *pic;
    RgBxxPic *tex;
    RgBxxPic *pBxxPic;
    char *name;
    int x;
    int y;
    int alpha;
    unsigned int size;

    if (pDebug == 0)
        x1_assert_prog(x1_picListAssertDebugNotNil, x1_picListSourcePath, 812);

    switch (pDebug->mode) {
    case RG_PIC_DEBUG_EDIT:
        pic = x1_RgPicListGetPic(pDebug->list, pDebug->index);
        if (pic != 0) {
            tex = x1_RgPicGetTex(pic);
            x = x1_RgPicGetX(pic);
            y = x1_RgPicGetY(pic);
            size = x1_RgPicListGetSize(pDebug->list);
            x1_RgPicListDraw(pDebug->list, paint);
            x1_xglFontDebugPrintf(0, 8, x1_picListDebugEditHelpText);
            x1_xglFontDebugPrintf(0, 24, x1_picListDebugPicNumberFormat, pDebug->index, size);
            name = x1_RgPicGetName(pic);
            alpha = x1_RgPicGetAlpha(pic);
            x1_xglFontDebugPrintf(0, 36, x1_picListDebugPicPositionFormat, name, x, y, alpha);
            _draw_nontex(paint, x, y, tex->width, tex->height);
        }
        break;
    case RG_PIC_DEBUG_BROWSE:
        pBxxPic = x1_RgBxxGetPicID(pDebug->bxx, pDebug->picId);
        if (pBxxPic != 0) {
            x1_xglFontDebugPrintf(0, 8, x1_picListDebugSelectHelpText);
            x1_xglFontDebugPrintf(0, 32, x1_picListDebugTextureNameFormat, pDebug->picId, pBxxPic);
            _draw_linear(paint, pDebug->bxx, pBxxPic->name, RG_PIC_DEBUG_START_X, RG_PIC_DEBUG_START_Y);
        }
        break;
    case RG_PIC_DEBUG_DELETE:
        pic = x1_RgPicListGetPic(pDebug->list, pDebug->index);
        x1_xglFontDebugPrintf(0, 8, x1_picListDebugDeleteHelpText);
        if (pic != 0)
            x1_RgPicDraw(pic, paint);
        break;
    case RG_PIC_DEBUG_SAVE:
        x1_xglFontDebugPrintf(0, 8, x1_picListDebugSavePromptText);
        x1_xglFontDebugPrintf(0, 24, x1_picListDebugConfirmCancelHelpText);
        break;
    case RG_PIC_DEBUG_LOAD:
        x1_xglFontDebugPrintf(0, 8, x1_picListDebugLoadPromptText);
        x1_xglFontDebugPrintf(0, 24, x1_picListDebugConfirmCancelHelpText);
        break;
    case RG_PIC_DEBUG_OFFSET:
        x1_RgPicListDraw(pDebug->list, paint);
        x1_xglFontDebugPrintf(0, 8, x1_picListDebugMoveImageHintText);
        {
            int ofsX = x1_RgPicListGetOfsX(pDebug->list);
            int ofsY = x1_RgPicListGetOfsY(pDebug->list);
            x1_xglFontDebugPrintf(0, 24, x1_picListDebugOffsetFormat, ofsX, ofsY);
        }
        break;
    }
}

void x1_CreateRgPlacer2D(void) {}

static int s_nColor_0 = 32;

const char x1_picListDebugEditHelpText[40] = "\241\373\304\311\262\303\241\241\241\337\272\357\275\374\241\241\243\322\243"
                                          "\261\246\301\241\241\242\244\242\242\300\332\302\330";

const char x1_picListDebugPicNumberFormat[24] = "\263\250\310\326\271\346%3d\241\312\301\264\311\364\244\307%3d\241\313";

const char x1_picListDebugPicPositionFormat[24] = "%s\n%3d,%3d(a:%d)";

const char x1_picListDebugSelectHelpText[32] = "\241\373\267\350\304\352\241\241\241\337\245\255\245\343\245\363\245\273"
                                            "\245\353\241\241\242\244\242\242\301\252\302\362";

const char x1_picListDebugTextureNameFormat[16] = "TEX NAME %3d:%s";

const char x1_picListDebugDeleteHelpText[24] =
    "\241\373\272\357\275\374\241\241\241\337\245\255\245\343\245\363\245\273\245\353";

const char x1_picListDebugSavePromptText[24] = "\245\273\241\274\245\326\244\267\244\336\244\271\244\253\241\251";

const char x1_picListDebugConfirmCancelHelpText[24] =
    "\241\373\267\350\304\352\241\241\241\337\245\255\245\343\245\363\245\273\245\353";

const char x1_picListDebugLoadPromptText[24] = "\245\355\241\274\245\311\244\267\244\336\244\271\244\253\241\251";

const char x1_picListDebugMoveImageHintText[32] =
    "\241\373\275\252\244\357\244\352\241\241\243\322\243\261\263\250\274\253\302\316\260\334\306\260";

const char x1_picListDebugOffsetFormat[16] = "offset %3d %3d";
