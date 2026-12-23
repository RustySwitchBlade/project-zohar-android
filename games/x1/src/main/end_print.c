#include "common.h"
#include "shared.h"
#include "main/end_print.h"
#include "end_print.h"
#include "main/xgl_jpeg.h"
#include "main/xgl_packet.h"
#include "main/xgl_render.h"
#include "main/xgl_2.h"
#include "x1_battle_ui.h"
#include "x1_boot.h"
#include "x1_field_screens.h"
#include "x1_frame.h"
#include "x1_picture.h"
#include "x1_save_picture.h"
#include "x1_window.h"
#include "zohar/zr.h"

/*
 * The print module of the menus: windows, sprites of the window texture, numbers, tag text,
 * lines, ribbons and circles, queued behind the font's text and drawn when the font queue is
 * flushed.
 *
 * The original built hardware packets in the work area of the font's draw cursor. The port
 * draws the same primitives into the frame the cursor carries, through the 2D interface of
 * the render services: the same corners, colors, texture rectangles, tests, blend and order.
 * Positions stay in the original's drawing space, where the picture starts at (1792, 1824)
 * and positions have 4 fraction bits. x1_screen_vertex takes the origin out.
 */

#ifndef NULL
#define NULL ((void *)0)
#endif

#define SPRITE_UV(u, v, width, height) {(u), (v), (width), (height)}

/* Size of the screen the print routines clip to. */
#define END_PRINT_SCREEN_WIDTH 512
#define END_PRINT_SCREEN_HEIGHT 448

/* Positions have 4 fraction bits. Pixel (0, 0) of the picture is at (0x700, 0x720) of the
 * drawing space, and a pixel's corner lies half a pixel before its centre. */
#define END_PRINT_SPACE_ORIGIN_X 0x700
#define END_PRINT_SPACE_ORIGIN_Y 0x720
#define END_PRINT_SPACE_OFFSET_X (END_PRINT_SPACE_ORIGIN_X * 16 - 8)
#define END_PRINT_SPACE_OFFSET_Y (END_PRINT_SPACE_ORIGIN_Y * 16 - 8)

/* Depths have 24 bits. */
#define END_PRINT_DEPTH_MASK 0xFFFFFF

/* Window frame: 3 pixel border pieces (win_uv[0..7]) around interior tiles of
 * up to 128 pixels (win_uv[8]). */
#define WINDOW_BORDER 3
#define WINDOW_BORDER_BOTH_SIDES (WINDOW_BORDER * 2)
#define WINDOW_TILE_SIZE 128
#define WINDOW_BORDER_PIECES 8
#define WINDOW_INTERIOR_UV 8

/* UV-table high byte already shifted: base values of the packed uv word. */
#define TAG_UV_UPPER_A ((END_PRINT_UV_TAG << 8) + 0)
#define TAG_UV_LOWER_A ((END_PRINT_UV_TAG << 8) + 26)
#define NUM_UV_DIGIT_0 ((END_PRINT_UV_NUM << 8) + 0)
#define NUM_UV_SLASH ((END_PRINT_UV_NUM << 8) + 3)
#define NUM_UV_COLON ((END_PRINT_UV_NUM << 8) + 4)
#define NUM_UV_MINUS ((END_PRINT_UV_NUM << 8) + 6)
#define NUM_UV_PERIOD ((END_PRINT_UV_NUM << 8) + 9)

/* PrintNumberInfo.flags: low nibble selects the digit style (added to the
 * NUM table entry), bit 4 right-aligns the number. */
#define PRINT_NUMBER_STYLE_MASK 0xF
#define PRINT_NUMBER_RIGHT_ALIGN 0x10

/* Palette addresses (uv_clut) passed to endPrintInfoSet by the text/number and window printers.
 * They are word addresses of texture memory: the palette's block is the address >> 6. */
#define CLUT_TAG_NUM 0xFDB00
#define CLUT_WINDOW 0xFDE00

/* The window texture as endPrintInfoSet reads it: 8-bit indices from block 0 of the window
 * texture area, 1024 texels a row. With palette address 0 it reads the area as 32-bit pixels
 * in rows of 128, which is where a save thumbnail lies. */
#define WINDOW_TEXTURE_BUFFER_WIDTH 16
#define THUMBNAIL_TEXTURE_BUFFER_WIDTH 2

/* A save thumbnail: 128 by 112 pixels. Its sprite shows texels (0, 0) to (128, 102) on 128
 * by 94 pixels of the screen. */
#define THUMBNAIL_WIDTH 128
#define THUMBNAIL_HEIGHT 112
#define THUMBNAIL_SPRITE_U 128
#define THUMBNAIL_SPRITE_V 102
#define THUMBNAIL_SPRITE_WIDTH 128
#define THUMBNAIL_SPRITE_HEIGHT 94

/* A JPEG picture decoded by endDecodeJpeg: the whole screen. */
#define JPEG_PICTURE_WIDTH 512
#define JPEG_PICTURE_HEIGHT 448

/* The capture slot that stands for the original's back buffer: the picture buffer that
 * endPrintDirectFrameCopy copied the screen to, that DrawBackSet drew into and that the back
 * sprites read. */
#define END_PRINT_CAPTURE_BACK X1_FRAME_CAPTURE_END_BACK

/* Tag text: a leading byte 1 right-aligns the string (the loop first measures
 * it), byte 3 is followed by a custom advance in pixels, a space advances 8. */
#define TAG_TEXT_RIGHT_ALIGN 1
#define TAG_TEXT_ADVANCE_CODE 3
#define TAG_TEXT_SPACE_WIDTH 8

#define PRINT_COLOR(c) x1_screen_rgba((c)[0], (c)[1], (c)[2], (c)[3])

typedef struct SpriteUv {
    short u;      /* +0x00 */
    short v;      /* +0x02 */
    short width;  /* +0x04 */
    short height; /* +0x06 */
} SpriteUv;

/* uv_clut: the UV table of each END_PRINT_UV_ value and the address of its palette. */
typedef struct UvClutEntry {
    const SpriteUv *uv;
    int clut;
} UvClutEntry;

typedef struct PrintPointInfo {
    short x;                /* +0x00 */
    short y;                /* +0x02 */
    int depth;              /* +0x04 */
    unsigned char color[4]; /* +0x08..+0x0b */
} PrintPointInfo;

/* The circle of PrintCircle and endPrintDirectCircle (menu_para_pt_rate_get.c names the same
 * record DirectCircle). */
typedef struct PrintCircleInfo {
    short x;                     /* +0x00 */
    short y;                     /* +0x02 */
    int depth;                   /* +0x04 */
    unsigned char color[4];      /* +0x08..+0x0b */
    int radius;                  /* +0x0c */
    int pointCount;              /* +0x10 */
    unsigned char pointColor[4]; /* +0x14..+0x17 */
} PrintCircleInfo;

/*
 * endDecodeJpeg's record: a decode request of the JPEG coder, set up here for a picture of
 * the whole screen from source into destination. destination receives 32-bit pixels.
 */
typedef struct EndDecodeJpegContext {
    unsigned char unmodeled_00[8];
    short width;
    short height;
    unsigned char unmodeled_0c[4];
    JpegDecodeControl decode;
    unsigned char *source;
    unsigned char *destination;
} EndDecodeJpegContext;

typedef struct PrintTagFontInfo {
    short x;                /* +0x00 */
    unsigned short y;       /* +0x02 */
    int depth;              /* +0x04 */
    unsigned char color[4]; /* +0x08..+0x0b */
    unsigned char *text;    /* +0x0c */
} PrintTagFontInfo;

typedef struct PrintNumberInfo {
    short x;                /* +0x00 */
    unsigned short y;       /* +0x02 */
    int depth;              /* +0x04 */
    unsigned char color[4]; /* +0x08..+0x0b */
    int value;              /* +0x0c */
    unsigned short x1_digits;  /* +0x10 */
    unsigned short flags;   /* +0x12 */
} PrintNumberInfo;

/* A point of PrintLine2 and endPrintDirectLine, in the drawing space. */
typedef struct PrintLinePoint {
    int x;                          /* +0x00 */
    int y;                          /* +0x04 */
    int z;                          /* +0x08 */
    int terminator;                 /* +0x0c */
    unsigned char color[4];         /* +0x10..+0x13 */
    unsigned char unmodeled_14[12]; /* +0x14..+0x1f */
} PrintLinePoint;

typedef struct PrintRect {
    short x;      /* +0x00 */
    short y;      /* +0x02 */
    int depth;    /* +0x04 */
    short width;  /* +0x08 */
    short height; /* +0x0a */
} PrintRect;

/* A save thumbnail: x1_image is its 128 by 112 pixels, RGBA, alpha on the original scale. */
typedef struct PrintThumbnailInfo {
    short x;                       /* +0x00 */
    short y;                       /* +0x02 */
    int depth;                     /* +0x04 */
    unsigned char unmodeled_08[4]; /* +0x08..+0x0b */
    const void *x1_image;          /* +0x0c */
} PrintThumbnailInfo;

typedef struct PrintBackQuadVertex {
    int x;            /* +0x00 */
    int y;            /* +0x04 */
    int z;            /* +0x08 */
    int unmodeled_0c; /* +0x0c */
} PrintBackQuadVertex;

typedef struct PrintBackQuad {
    PrintBackQuadVertex vertex[4]; /* +0x00..+0x3f */
    float uv[4];                   /* +0x40..+0x4f */
} PrintBackQuad;

typedef struct PrintBackSpriteInfo {
    short x;                /* +0x00 */
    short y;                /* +0x02 */
    int depth;              /* +0x04 */
    unsigned char color[4]; /* +0x08..+0x0b */
    short width;            /* +0x0c */
    short height;           /* +0x0e */
    short u;                /* +0x10 */
    short v;                /* +0x12 */
} PrintBackSpriteInfo;

/* endPrintJpeg's record: x1_image is a picture decoded by endDecodeJpeg, 512 by 448 pixels. */
typedef struct PrintJpegInfo {
    short x;                          /* +0x00 */
    short y;                          /* +0x02 */
    int depth;                        /* +0x04 */
    short width;                      /* +0x08 */
    short height;                     /* +0x0a */
    short offsetX;                    /* +0x0c */
    short offsetY;                    /* +0x0e */
    unsigned char unmodeled_10[0x24]; /* +0x10..+0x33 */
    const unsigned char *x1_image;    /* +0x34 */
} PrintJpegInfo;

enum { QUAD_X, QUAD_Y, QUAD_DEPTH };

/* PrintSpriteQuad.coordinateMode: vertex 0 plus the UV entry's size, or all four corners given. */
enum { QUAD_MODE_ORIGIN_SIZE, QUAD_MODE_CORNERS };
#define QUAD_FLAG_DEFAULT_COLOR 1

typedef struct PrintSpriteVertex {
    int position[3];
    unsigned char unmodeled_0c[4];
} PrintSpriteVertex;

typedef struct PrintSpriteColor {
    unsigned char red;
    unsigned char green;
    unsigned char blue;
    unsigned char alpha;
} PrintSpriteColor;

typedef struct PrintSpriteQuad {
    unsigned char flags;
    signed char coordinateMode;
    unsigned short uv;
    unsigned char unmodeled_04[12];
    PrintSpriteVertex vertices[4];
    PrintSpriteColor colors[4];
} PrintSpriteQuad;

typedef struct PrintFrameInfo {
    short x, y;
    int depth;
    short width, height;
    unsigned char color[4];
} PrintFrameInfo;

typedef struct PrintUnsignedFrameInfo {
    unsigned short x, y;
    int depth;
    unsigned short width, height;
    unsigned char color[4];
} PrintUnsignedFrameInfo;

typedef struct EtherLineEndpoint {
    float x;
    float y;
    float depth;
    unsigned char unmodeled_0c[4];
    unsigned char color[4];
    unsigned char unmodeled_14[12];
} EtherLineEndpoint;

/* The tests the print primitives were drawn with. The alpha test of most is "alpha greater
 * than 0" with the depth test "greater or equal". */
typedef enum PrintTest {
    PRINT_TEST_ALPHA_DEPTH,        /* alpha > 0, depth >= */
    PRINT_TEST_ALPHA_DEPTH_KEEP_Z, /* the same, a pixel that fails the alpha test still writes depth */
    PRINT_TEST_ALPHA,              /* alpha > 0, every depth */
    PRINT_TEST_NONE,               /* every pixel */
    PRINT_TEST_COLOR_ONLY,         /* every pixel writes color and alpha only */
    PRINT_TEST_DEPTH_ONLY,         /* every pixel writes depth only */
    PRINT_TEST_DEPTH               /* every alpha, depth >= */
} PrintTest;

extern void x1_eMessageSpriteReset(void);
unsigned char *x1_WindowTexAddrGet(int index);
void x1_endPrintExtFuncPack(void (*func)(FontDrawCursor *context, void *param), void *param);

static void endPrintInfoSet(FontDrawCursor *context, int clut, int flag);
static void subPrintSprite(FontDrawCursor *context, PrintSpriteInfo *sprite);
static void subPrintLine(FontDrawCursor *context, PrintPointInfo *line);
static void subPrintRibbon(FontDrawCursor *context, PrintPointInfo *ribbon);
static void PrintCircleCore(ZrFrame *frame, PrintCircleInfo *circle);

static const SpriteUv cur_uv[4] = {SPRITE_UV(0, 192, 16, 16), SPRITE_UV(64, 160, 16, 16), SPRITE_UV(0, 176, 16, 16),
                                   SPRITE_UV(64, 176, 16, 16)};

static const SpriteUv others_uv[25] = {
    SPRITE_UV(199, 227, 8, 16),  SPRITE_UV(200, 243, 7, 13), SPRITE_UV(16, 192, 18, 12),  SPRITE_UV(34, 192, 18, 12),
    SPRITE_UV(88, 192, 18, 12),  SPRITE_UV(70, 192, 18, 12), SPRITE_UV(143, 217, 47, 10), SPRITE_UV(122, 192, 11, 16),
    SPRITE_UV(188, 243, 10, 13), SPRITE_UV(218, 0, 29, 20),  SPRITE_UV(218, 20, 29, 20),  SPRITE_UV(209, 194, 43, 62),
    SPRITE_UV(160, 80, 16, 16),  SPRITE_UV(218, 40, 22, 22), SPRITE_UV(218, 62, 22, 22),  SPRITE_UV(160, 0, 29, 20),
    SPRITE_UV(160, 20, 29, 20),  SPRITE_UV(160, 40, 29, 20), SPRITE_UV(160, 60, 29, 20),  SPRITE_UV(189, 0, 29, 20),
    SPRITE_UV(189, 20, 29, 20),  SPRITE_UV(189, 40, 29, 20), SPRITE_UV(189, 60, 29, 20),  SPRITE_UV(0, 192, 16, 16),
    SPRITE_UV(176, 80, 8, 8)};

static const SpriteUv pad_uv[8] = {SPRITE_UV(0, 208, 22, 24),   SPRITE_UV(22, 208, 22, 24),  SPRITE_UV(44, 208, 22, 24),
                                   SPRITE_UV(66, 208, 22, 24),  SPRITE_UV(198, 132, 29, 20), SPRITE_UV(198, 92, 29, 20),
                                   SPRITE_UV(227, 132, 29, 20), SPRITE_UV(227, 92, 29, 20)};

static const SpriteUv icom_uv[47] = {
    SPRITE_UV(388, 67, 20, 24),  SPRITE_UV(408, 67, 20, 24),  SPRITE_UV(428, 67, 20, 24),  SPRITE_UV(448, 67, 20, 24),
    SPRITE_UV(468, 67, 20, 24),  SPRITE_UV(488, 67, 20, 24),  SPRITE_UV(388, 91, 20, 24),  SPRITE_UV(408, 91, 20, 24),
    SPRITE_UV(428, 91, 20, 24),  SPRITE_UV(448, 91, 20, 24),  SPRITE_UV(468, 91, 20, 24),  SPRITE_UV(488, 91, 20, 24),
    SPRITE_UV(388, 115, 20, 24), SPRITE_UV(408, 115, 20, 24), SPRITE_UV(428, 115, 20, 24), SPRITE_UV(388, 139, 20, 24),
    SPRITE_UV(408, 139, 20, 24), SPRITE_UV(428, 139, 20, 24), SPRITE_UV(448, 139, 20, 24), SPRITE_UV(468, 139, 20, 24),
    SPRITE_UV(488, 139, 20, 24), SPRITE_UV(388, 163, 20, 24), SPRITE_UV(408, 163, 20, 24), SPRITE_UV(428, 163, 20, 24),
    SPRITE_UV(448, 163, 20, 24), SPRITE_UV(468, 163, 20, 24), SPRITE_UV(488, 163, 20, 24), SPRITE_UV(388, 187, 20, 24),
    SPRITE_UV(428, 187, 20, 24), SPRITE_UV(408, 187, 20, 24), SPRITE_UV(448, 187, 20, 24), SPRITE_UV(484, 187, 16, 16),
    SPRITE_UV(468, 187, 16, 16), SPRITE_UV(388, 211, 20, 24), SPRITE_UV(256, 162, 20, 24), SPRITE_UV(276, 162, 20, 24),
    SPRITE_UV(296, 162, 20, 24), SPRITE_UV(316, 162, 20, 24), SPRITE_UV(336, 162, 20, 24), SPRITE_UV(356, 162, 20, 24),
    SPRITE_UV(276, 186, 20, 24), SPRITE_UV(296, 186, 20, 24), SPRITE_UV(256, 186, 20, 24), SPRITE_UV(209, 232, 32, 24),
    SPRITE_UV(448, 115, 20, 24), SPRITE_UV(388, 67, 20, 24),  SPRITE_UV(408, 67, 20, 24)};

static const SpriteUv face_puti_uv[10] = {
    SPRITE_UV(896, 0, 20, 24),  SPRITE_UV(916, 0, 20, 24),  SPRITE_UV(936, 0, 20, 24),  SPRITE_UV(956, 0, 20, 24),
    SPRITE_UV(896, 24, 20, 24), SPRITE_UV(916, 24, 20, 24), SPRITE_UV(936, 24, 20, 24), SPRITE_UV(976, 24, 20, 24),
    SPRITE_UV(976, 0, 20, 24),  SPRITE_UV(996, 0, 20, 24)};

static const SpriteUv tag_uv[52] = {
    SPRITE_UV(253, 0, 10, 16),  SPRITE_UV(263, 0, 10, 16), SPRITE_UV(273, 0, 10, 16),  SPRITE_UV(283, 0, 10, 16),
    SPRITE_UV(293, 0, 9, 16),   SPRITE_UV(302, 0, 9, 16),  SPRITE_UV(311, 0, 10, 16),  SPRITE_UV(321, 0, 10, 16),
    SPRITE_UV(331, 0, 6, 16),   SPRITE_UV(337, 0, 8, 16),  SPRITE_UV(345, 0, 10, 16),  SPRITE_UV(355, 0, 9, 16),
    SPRITE_UV(364, 0, 13, 16),  SPRITE_UV(377, 0, 12, 16), SPRITE_UV(389, 0, 10, 16),  SPRITE_UV(399, 0, 9, 16),
    SPRITE_UV(408, 0, 10, 16),  SPRITE_UV(418, 0, 10, 16), SPRITE_UV(428, 0, 10, 16),  SPRITE_UV(438, 0, 10, 16),
    SPRITE_UV(448, 0, 10, 16),  SPRITE_UV(458, 0, 10, 16), SPRITE_UV(468, 0, 13, 16),  SPRITE_UV(481, 0, 10, 16),
    SPRITE_UV(491, 0, 10, 16),  SPRITE_UV(501, 0, 11, 16), SPRITE_UV(253, 16, 8, 11),  SPRITE_UV(261, 16, 8, 11),
    SPRITE_UV(269, 16, 8, 11),  SPRITE_UV(277, 16, 8, 11), SPRITE_UV(285, 16, 7, 11),  SPRITE_UV(292, 16, 7, 11),
    SPRITE_UV(299, 16, 8, 11),  SPRITE_UV(307, 16, 8, 11), SPRITE_UV(315, 16, 5, 11),  SPRITE_UV(320, 16, 6, 11),
    SPRITE_UV(326, 16, 8, 11),  SPRITE_UV(334, 16, 7, 11), SPRITE_UV(341, 16, 10, 11), SPRITE_UV(351, 16, 9, 11),
    SPRITE_UV(360, 16, 8, 11),  SPRITE_UV(368, 16, 8, 11), SPRITE_UV(376, 16, 8, 11),  SPRITE_UV(384, 16, 8, 11),
    SPRITE_UV(392, 16, 8, 11),  SPRITE_UV(400, 16, 7, 11), SPRITE_UV(407, 16, 8, 11),  SPRITE_UV(415, 16, 9, 11),
    SPRITE_UV(424, 16, 11, 11), SPRITE_UV(435, 16, 9, 11), SPRITE_UV(444, 16, 8, 11),  SPRITE_UV(452, 16, 8, 11)};

static const SpriteUv win_uv[12] = {
    SPRITE_UV(141, 141, 3, 3), SPRITE_UV(0, 141, 128, 3),   SPRITE_UV(144, 141, 3, 3),   SPRITE_UV(141, 0, 3, 128),
    SPRITE_UV(144, 0, 3, 128), SPRITE_UV(141, 144, 3, 3),   SPRITE_UV(0, 144, 128, 3),   SPRITE_UV(144, 144, 3, 3),
    SPRITE_UV(0, 0, 128, 128), SPRITE_UV(154, 208, 44, 19), SPRITE_UV(316, 187, 20, 24), SPRITE_UV(512, 186, 165, 24)};

static const SpriteUv num_uv[10] = {
    SPRITE_UV(88, 227, 11, 16),  SPRITE_UV(88, 243, 10, 13), SPRITE_UV(199, 227, 8, 16), SPRITE_UV(200, 243, 7, 13),
    SPRITE_UV(188, 243, 10, 13), SPRITE_UV(88, 211, 11, 16), SPRITE_UV(99, 211, 11, 16), SPRITE_UV(121, 211, 11, 16),
    SPRITE_UV(132, 211, 11, 16), SPRITE_UV(143, 211, 4, 4)};

static const SpriteUv pad2_uv[22] = {
    SPRITE_UV(256, 67, 22, 24),  SPRITE_UV(278, 67, 22, 24),  SPRITE_UV(300, 67, 22, 24),  SPRITE_UV(322, 67, 22, 24),
    SPRITE_UV(344, 67, 22, 24),  SPRITE_UV(366, 67, 22, 24),  SPRITE_UV(256, 91, 22, 24),  SPRITE_UV(278, 91, 22, 24),
    SPRITE_UV(300, 91, 22, 24),  SPRITE_UV(322, 91, 22, 24),  SPRITE_UV(344, 91, 22, 24),  SPRITE_UV(366, 91, 22, 24),
    SPRITE_UV(256, 115, 22, 24), SPRITE_UV(278, 115, 22, 24), SPRITE_UV(300, 115, 22, 24), SPRITE_UV(322, 115, 22, 24),
    SPRITE_UV(344, 115, 22, 24), SPRITE_UV(366, 115, 22, 24), SPRITE_UV(256, 139, 22, 24), SPRITE_UV(278, 139, 22, 24),
    SPRITE_UV(300, 139, 22, 24), SPRITE_UV(322, 139, 22, 24)};

static const SpriteUv face_agws_uv[14] = {
    SPRITE_UV(768, 93, 63, 48),  SPRITE_UV(832, 93, 63, 48),  SPRITE_UV(896, 93, 63, 48),  SPRITE_UV(960, 93, 63, 48),
    SPRITE_UV(768, 141, 63, 48), SPRITE_UV(832, 141, 63, 48), SPRITE_UV(896, 141, 63, 48), SPRITE_UV(960, 141, 63, 48),
    SPRITE_UV(768, 93, 63, 32),  SPRITE_UV(832, 93, 63, 32),  SPRITE_UV(896, 93, 63, 32),  SPRITE_UV(960, 93, 63, 32),
    SPRITE_UV(768, 141, 63, 32), SPRITE_UV(832, 141, 63, 32)};

static const SpriteUv others2_uv[3] = {SPRITE_UV(0, 208, 384, 48), SPRITE_UV(0, 201, 500, 7),
                                       SPRITE_UV(230, 56, 10, 72)};

static const SpriteUv face00_uv[2] = {SPRITE_UV(512, 0, 64, 93), SPRITE_UV(576, 0, 64, 93)};

static const SpriteUv face01_uv[2] = {SPRITE_UV(640, 0, 64, 93), SPRITE_UV(704, 0, 64, 93)};

static const SpriteUv face02_uv[2] = {SPRITE_UV(512, 93, 64, 93), SPRITE_UV(576, 93, 64, 93)};

static const SpriteUv face03_uv[2] = {SPRITE_UV(640, 93, 64, 93), SPRITE_UV(704, 93, 64, 93)};

static const SpriteUv face04_uv[2] = {SPRITE_UV(768, 0, 64, 93), SPRITE_UV(832, 0, 64, 93)};

static const SpriteUv ether_uv[5] = {SPRITE_UV(0, 0, 38, 48), SPRITE_UV(38, 0, 38, 48), SPRITE_UV(76, 0, 38, 48),
                                     SPRITE_UV(160, 0, 13, 16), SPRITE_UV(114, 0, 46, 56)};

static const SpriteUv seg_uv[24] = {
    SPRITE_UV(0, 48, 72, 58),   SPRITE_UV(0, 106, 72, 58),  SPRITE_UV(72, 56, 46, 57),   SPRITE_UV(160, 16, 10, 22),
    SPRITE_UV(173, 0, 28, 25),  SPRITE_UV(221, 0, 20, 24),  SPRITE_UV(201, 0, 20, 24),   SPRITE_UV(72, 56, 46, 57),
    SPRITE_UV(118, 56, 42, 53), SPRITE_UV(160, 56, 18, 61), SPRITE_UV(178, 56, 14, 57),  SPRITE_UV(192, 56, 21, 72),
    SPRITE_UV(213, 56, 17, 68), SPRITE_UV(72, 113, 34, 34), SPRITE_UV(106, 113, 30, 30), SPRITE_UV(0, 183, 47, 9),
    SPRITE_UV(47, 183, 47, 9),  SPRITE_UV(94, 183, 43, 9),  SPRITE_UV(0, 192, 47, 9),    SPRITE_UV(47, 192, 47, 9),
    SPRITE_UV(94, 192, 43, 9),  SPRITE_UV(256, 0, 88, 169), SPRITE_UV(512, 0, 240, 48),  SPRITE_UV(512, 48, 240, 24)};

static const SpriteUv umn_uv[12] = {
    SPRITE_UV(0, 0, 102, 128),  SPRITE_UV(102, 0, 102, 128), SPRITE_UV(0, 128, 102, 128), SPRITE_UV(102, 128, 102, 128),
    SPRITE_UV(256, 48, 20, 24), SPRITE_UV(276, 48, 20, 24),  SPRITE_UV(296, 48, 20, 24),  SPRITE_UV(316, 48, 20, 24),
    SPRITE_UV(256, 0, 38, 48),  SPRITE_UV(294, 0, 38, 48),   SPRITE_UV(332, 0, 38, 48),   SPRITE_UV(512, 0, 511, 96)};

static const SpriteUv btl_msg_uv[23] = {
    SPRITE_UV(256, 47, 22, 24),  SPRITE_UV(278, 47, 22, 24),  SPRITE_UV(300, 47, 22, 24),  SPRITE_UV(322, 47, 22, 24),
    SPRITE_UV(344, 47, 22, 24),  SPRITE_UV(256, 71, 22, 24),  SPRITE_UV(278, 71, 22, 24),  SPRITE_UV(300, 71, 22, 24),
    SPRITE_UV(322, 71, 22, 24),  SPRITE_UV(344, 71, 22, 24),  SPRITE_UV(366, 71, 22, 24),  SPRITE_UV(256, 95, 22, 24),
    SPRITE_UV(278, 95, 22, 24),  SPRITE_UV(300, 95, 22, 24),  SPRITE_UV(322, 95, 22, 24),  SPRITE_UV(344, 95, 22, 24),
    SPRITE_UV(366, 95, 22, 24),  SPRITE_UV(256, 119, 22, 24), SPRITE_UV(278, 119, 22, 24), SPRITE_UV(300, 119, 22, 24),
    SPRITE_UV(322, 119, 22, 24), SPRITE_UV(344, 119, 22, 24), SPRITE_UV(366, 119, 22, 24)};

static const SpriteUv btl_msg_uv2[8] = {
    SPRITE_UV(353, 143, 22, 24), SPRITE_UV(375, 143, 22, 24), SPRITE_UV(397, 143, 22, 24), SPRITE_UV(419, 143, 22, 24),
    SPRITE_UV(281, 143, 18, 46), SPRITE_UV(299, 143, 18, 46), SPRITE_UV(317, 143, 18, 46), SPRITE_UV(335, 143, 18, 46)};

static const SpriteUv btl_msg_uv3[6] = {SPRITE_UV(160, 0, 20, 24),  SPRITE_UV(180, 0, 20, 24),
                                        SPRITE_UV(200, 0, 20, 24),  SPRITE_UV(160, 24, 9, 10),
                                        SPRITE_UV(169, 24, 13, 10), SPRITE_UV(182, 24, 11, 10)};

static const SpriteUv umn2_uv[4] = {SPRITE_UV(370, 0, 38, 40), SPRITE_UV(408, 0, 40, 40), SPRITE_UV(370, 40, 38, 40),
                                    SPRITE_UV(408, 40, 38, 40)};

static const SpriteUv umn3_uv[4] = {SPRITE_UV(448, 0, 22, 26), SPRITE_UV(470, 0, 22, 26), SPRITE_UV(448, 26, 22, 26),
                                    SPRITE_UV(470, 26, 22, 26)};

static const SpriteUv name_uv[1] = {SPRITE_UV(256, 210, 105, 24)};

static const SpriteUv thumnail_uv[1] = {SPRITE_UV(0, 0, 128, 112)};

static UvClutEntry uv_clut[26] = {
    {cur_uv, 0x000FDE00},       {others_uv, 0x000FDE00},    {pad_uv, 0x000FDE00},      {icom_uv, 0x000FDF00},
    {face_puti_uv, 0x000FEF00}, {tag_uv, 0x000FDB00},       {win_uv, 0x000FDE00},      {num_uv, 0x000FDB00},
    {pad2_uv, 0x000FDF00},      {face_agws_uv, 0x000FEE00}, {name_uv, 0x000FDB00},     {others2_uv, 0x000FDF00},
    {face00_uv, 0x000FE300},    {face01_uv, 0x000FE600},    {face02_uv, 0x000FE700},   {face03_uv, 0x000FEA00},
    {face04_uv, 0x000FEB00},    {thumnail_uv, 0},           {ether_uv, 0x000FDE00},    {seg_uv, 0x000FDB00},
    {umn_uv, 0x000FDE00},       {btl_msg_uv, 0x000FDA00},   {btl_msg_uv2, 0x000FD700}, {btl_msg_uv3, 0x000FD600},
    {umn2_uv, 0x000FDF00},      {umn3_uv, 0x000FDB00},
};

/* 511 callback entries plus one terminal entry. */
#define PRINT_FUNC_MAX 511
static PrintFuncEntry PrintFunc[PRINT_FUNC_MAX + 1];

static PrintFuncEntry *pPrintFuncTop;

/* The anchor that was current when each entry of PrintFunc was queued (x1_frame_anchor), so the
 * widget draws at its place across a wide picture whatever the anchor is when the queue runs. */
static unsigned char PrintFuncAnchor[PRINT_FUNC_MAX + 1];

/* The texture of the textured draws since the last endPrintInfoSet: an image of the window
 * texture read through the palette that the draw named, with the place of its first texel in
 * the window. Null when the twin of the set has no such picture: the textured draws are then
 * left out. */
static struct {
    int textured;
    ZrImage *image;
    int left, top, width, height;
} sTexture;

/* The buffer whose set FontTexChange put into the window texture area, or null for the
 * window texture of WindowTexAddrGet(0) that the font reloads. */
static const void *sWindowBuffer;

/* The clip rectangle that ScissorSet left, in pixels. The original set the hardware's clip,
 * which stayed until ScissorReset or the next frame. */
static struct {
    int enabled;
    short x, y, width, height;
} sScissor;

/* The back buffer was last drawn into by DrawBackSet (the auxiliary target holds it), not
 * copied by endPrintDirectFrameCopy (the capture slot holds it). */
static int sBackInAux;

/* The state of a print draw. The blend of every print primitive is (Cs - Cd) * As + Cd. Depth
 * is written where the tests pass. */
static void print_state(ZrState *state, PrintTest test) {
    zr_state_default(state);
    state->blend = ZR_BLEND_NORMAL;
    state->alpha_test = ZR_ATEST_GREATER;
    state->alpha_ref = 0;
    state->alpha_fail = ZR_AFAIL_KEEP;
    state->depth_test = ZR_DEPTH_GEQUAL;
    state->depth_write = 1;
    switch (test) {
    case PRINT_TEST_ALPHA_DEPTH: break;
    case PRINT_TEST_ALPHA_DEPTH_KEEP_Z: state->alpha_fail = ZR_AFAIL_DEPTH_ONLY; break;
    case PRINT_TEST_ALPHA: state->depth_test = ZR_DEPTH_ALWAYS; break;
    case PRINT_TEST_NONE:
        state->alpha_test = ZR_ATEST_ALWAYS;
        state->depth_test = ZR_DEPTH_ALWAYS;
        break;
    case PRINT_TEST_COLOR_ONLY:
        state->alpha_test = ZR_ATEST_NEVER;
        state->alpha_fail = ZR_AFAIL_COLOR_ONLY;
        state->depth_test = ZR_DEPTH_ALWAYS;
        break;
    case PRINT_TEST_DEPTH_ONLY:
        state->alpha_test = ZR_ATEST_NEVER;
        state->alpha_fail = ZR_AFAIL_DEPTH_ONLY;
        state->depth_test = ZR_DEPTH_ALWAYS;
        break;
    case PRINT_TEST_DEPTH: state->alpha_test = ZR_ATEST_ALWAYS; break;
    }
    /* The mask follows the written alpha. The render services map that only for draws without
     * an alpha test, and the print draws write alpha 128 or more where they draw, so the
     * others set it. */
    state->mask_write = state->alpha_test == ZR_ATEST_ALWAYS ? ZR_MASK_FROM_ALPHA : ZR_MASK_SET;
    state->texture_function = ZR_TFX_MODULATE;
    state->texture_alpha = 1;
    state->filter_linear = 0;
    /* The texture coordinates repeat. */
    state->clamp_u = state->clamp_v = 0;
    if (sScissor.enabled) {
        state->scissor_enable = 1;
        state->scissor[0] = sScissor.x;
        state->scissor[1] = sScissor.y;
        state->scissor[2] = sScissor.width;
        state->scissor[3] = sScissor.height;
    }
}

/* The test of the last print_state_set, for a sprite drawn from another image (print_sprite). */
static PrintTest sStateTest;

/* Sets the state of test on frame, with image as its texture when not 0. */
static void print_state_image(ZrFrame *frame, PrintTest test, ZrImage *image) {
    ZrState state;

    print_state(&state, test);
    if (image != 0) {
        state.texture.kind = ZR_TEXTURE_IMAGE;
        state.texture.image = image;
    }
    zr_2d_set_state(frame, &state);
}

/* Sets the state on frame, with the texture of the last endPrintInfoSet when textured. */
static void print_state_set(ZrFrame *frame, PrintTest test, int textured) {
    sStateTest = test;
    print_state_image(frame, test, textured ? sTexture.image : 0);
}

/* A vertex of the drawing space. u and v are texels of the window texture with 4 fraction
 * bits. */
static void print_vertex(Zr2dVertex *vertex, int x, int y, unsigned int z, uint32_t rgba, int u, int v) {
    float s = 0.0f;
    float t = 0.0f;

    if (sTexture.image != 0) {
        s = (float)(u - sTexture.left * 16) / (float)(sTexture.width * 16);
        t = (float)(v - sTexture.top * 16) / (float)(sTexture.height * 16);
    }
    x1_screen_vertex(vertex, x, y, z, rgba, s, t);
}

/* A textured sprite of the window texture between two corners of the drawing space. */
static void print_sprite(ZrFrame *frame, int x0, int y0, int u0, int v0, int x1, int y1, int u1, int v1,
                         unsigned int z, uint32_t rgba) {
    Zr2dVertex corners[2];
    ZrImage *image;

    if (sTexture.image == 0) {
        return;
    }
    print_vertex(&corners[0], x0, y0, z, rgba, u0, v0);
    print_vertex(&corners[1], x1, y1, z, rgba, u1, v1);
    /* PORT: a button of the window texture is drawn from the picture with the buttons of the set
     * the player chose (x1_battle_ui_buttons), the state put back after it. */
    image = x1_battle_ui_buttons(sTexture.image, u0 / 16, v0 / 16, u1 / 16, v1 / 16);
    if (image != sTexture.image) {
        print_state_image(frame, sStateTest, image);
        zr_2d_sprite(frame, corners);
        print_state_image(frame, sStateTest, sTexture.image);
        return;
    }
    zr_2d_sprite(frame, corners);
}

/* An untextured rectangle between two corners of the drawing space. */
static void print_rect(ZrFrame *frame, int x0, int y0, int x1, int y1, unsigned int z, uint32_t rgba) {
    Zr2dVertex corners[2];

    x1_screen_vertex(&corners[0], x0, y0, z, rgba, 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], x1, y1, z, rgba, 0.0f, 0.0f);
    zr_2d_sprite(frame, corners);
}

/* The window texture of the current buffer, read through the palette at word address clut, or
 * as 32-bit pixels for clut 0. */
static void print_texture_select(int clut) {
    const void *buffer = sWindowBuffer != NULL ? sWindowBuffer : x1_WindowTexAddrGet(0);

    sTexture.left = sTexture.top = 0;
    if (clut != 0) {
        sTexture.image = x1_battle_ui_texture_at(buffer, 0, WINDOW_TEXTURE_BUFFER_WIDTH, X1_TEXTURE_FORMAT_INDEX_8,
                                                 ((unsigned int)clut >> 6) - X1_BATTLE_UI_WINDOW_AREA, &sTexture.left,
                                                 &sTexture.top, &sTexture.width, &sTexture.height);
    } else {
        sTexture.image =
            x1_battle_ui_texture_at(buffer, 0, THUMBNAIL_TEXTURE_BUFFER_WIDTH, X1_TEXTURE_FORMAT_32,
                                    X1_BATTLE_UI_NO_PALETTE, &sTexture.left, &sTexture.top, &sTexture.width,
                                    &sTexture.height);
    }
}

int x1_ePrintWHGet(void) {
    return 0;
}

void x1_endPrintInit(void) {
    pPrintFuncTop = PrintFunc;
    PrintFunc[0].func = NULL;
    x1_eMessageSpriteReset();
}

/*
 * The original uploaded each rectangle of the window texture set in WindowTexAddrGet(0) into
 * the window texture area. The port draws from the twin of the set, which WindowTexLoad opened
 * for the buffer, so there is nothing to send.
 */
void x1_endPrintWinTexLoad(XglPacket *packet) {
    (void)packet;
}

/* Runs every queued print callback, then resets the queue and the message sprites. The
 * original's frame set-up opened the clip again at the start of every frame. */
static void PrintFlush(FontDrawCursor *context, void *argument) {
    PrintFuncEntry *x1_cursor;
    void (*func)(FontDrawCursor *context, void *param);
    void *param;

    (void)argument;
    sScissor.enabled = 0;
    sWindowBuffer = NULL;
    x1_xglFontReloadTexture(context, 2);
    x1_cursor = PrintFunc;
    if (context->frame != NULL) {
        do {
            func = x1_cursor->func;
            if (func == NULL)
                break;
            param = x1_cursor->param;
            x1_frame_anchor_apply(PrintFuncAnchor[x1_cursor - PrintFunc]);
            x1_cursor++;
            func(context, param);
        } while (1);
        x1_frame_anchor_apply(x1_frame_anchor());
    }
    x1_endPrintInit();
    x1_xglFontReloadTexture(context, 1);
    x1_eMessageSpriteReset();
}

/* Appends a deferred print callback and its parameter to the queue; resets the queue when it overflows. */
void x1_endPrintExtFuncPack(void (*func)(FontDrawCursor *context, void *param), void *param) {
    PrintFuncEntry *entry;

    /* Held back with the texts (x1_xglFontQueueMute): the list is drawn by the next flush that is
     * not, and a frame or a ribbon put here twice in a frame is drawn twice. */
    if (x1_xglFontQueueMuted()) {
        return;
    }
    entry = pPrintFuncTop;
    entry->func = func;
    entry->param = param;
    PrintFuncAnchor[entry - PrintFunc] = (unsigned char)x1_frame_anchor();
    entry++;
    pPrintFuncTop = entry;
    if ((PrintFunc + PRINT_FUNC_MAX) < entry) {
        x1_endPrintInit();
        entry = pPrintFuncTop;
    }
    entry->func = NULL;
}

/*
 * The state of a print: blend (Cs - Cd) * As + Cd, repeating texture coordinates and the test
 * "alpha greater than 0, depth greater or equal". Bit 0 of flag selects the window texture
 * read through the palette at word address clut (32-bit pixels for clut 0); without it the
 * primitives that follow are untextured.
 */
static void endPrintInfoSet(FontDrawCursor *context, int clut, int flag) {
    sTexture.textured = flag & 1;
    if (sTexture.textured) {
        print_texture_select(clut);
    }
    print_state_set(context->frame, PRINT_TEST_ALPHA_DEPTH, sTexture.textured);
}

/* Fills the size, color and/or cell fields of a sprite, as selected by flags. */
void x1_endSpriteSet(PrintSpriteInfo *sprite, int flags) {
    unsigned int entry;
    const SpriteUv *table;

    entry = sprite->uv & 0xFF;
    table = uv_clut[(sprite->uv >> 8) & 0xFF].uv;
    if (flags & END_SPRITE_SET_SIZE) {
        sprite->width = table[entry].width;
        sprite->height = table[entry].height;
    }
    if (flags & END_SPRITE_SET_COLOR) {
        sprite->color[0] = sprite->color[1] = sprite->color[2] = sprite->color[3] = END_PRINT_COLOR_NEUTRAL;
    }
    if (flags & END_SPRITE_SET_CELL) {
        sprite->row = sprite->column = 0;
    }
}

/* One textured sprite from its uv cell, position, size and depth. The texture rectangle is
 * the cell's size, the sprite's own size can differ. */
static void subPrintSprite(FontDrawCursor *context, PrintSpriteInfo *sprite) {
    const SpriteUv *table;
    int uvLeft;
    int uvTop;
    int width;
    int height;
    int left;
    int top;
    int u;
    int v;

    table = uv_clut[(sprite->uv >> 8) & 0xFF].uv;
    uvLeft = table[sprite->uv & 0xFF].u;
    uvTop = table[sprite->uv & 0xFF].v;
    width = table[sprite->uv & 0xFF].width;
    height = table[sprite->uv & 0xFF].height;
    left = sprite->x * 16 + END_PRINT_SPACE_OFFSET_X;
    top = sprite->y * 16 + END_PRINT_SPACE_OFFSET_Y;
    u = (uvLeft + width * sprite->column) * 16;
    v = (uvTop + height * sprite->row) * 16;
    print_sprite(context->frame, left, top, u, v, left + sprite->width * 16, top + sprite->height * 16, u + width * 16,
                 v + height * 16, sprite->depth & END_PRINT_DEPTH_MASK, PRINT_COLOR(sprite->color));
}

/* A sprite of its uv cell, with the palette of the cell's table. */
static void PrintSprite00(FontDrawCursor *context, void *param) {
    PrintSpriteInfo *sprite = param;

    endPrintInfoSet(context, uv_clut[(sprite->uv >> 8) & 0xFF].clut, 1);
    subPrintSprite(context, sprite);
}

/*
 * A textured quad from four vertices, drawn as a strip. In origin-and-size mode the far
 * corners are derived first. Both modes then convert the positions to the drawing space in
 * the record itself, as the original did.
 */
static void PrintSprite01(FontDrawCursor *context, void *param) {
    PrintSpriteQuad *sprite = param;
    int cornerU[4];
    int cornerV[4];
    const SpriteUv *table;
    unsigned int entry;
    Zr2dVertex strip[4];
    int i;
    unsigned char useDefaultColor;

    entry = sprite->uv & 255;
    table = uv_clut[sprite->uv >> 8].uv;
    endPrintInfoSet(context, uv_clut[sprite->uv >> 8].clut, 1);
    switch (sprite->coordinateMode) {
    case QUAD_MODE_ORIGIN_SIZE: {
        const int left = sprite->vertices[0].position[QUAD_X];
        const int top = sprite->vertices[0].position[QUAD_Y];
        const int quadDepth = sprite->vertices[0].position[QUAD_DEPTH];
        sprite->vertices[1].position[QUAD_X] = left;
        sprite->vertices[3].position[QUAD_X] = left + table[entry].width;
        sprite->vertices[2].position[QUAD_Y] = top;
        sprite->vertices[3].position[QUAD_Y] = top + table[entry].height;
        sprite->vertices[3].position[QUAD_DEPTH] = quadDepth;
        sprite->vertices[2].position[QUAD_DEPTH] = quadDepth;
        sprite->vertices[1].position[QUAD_Y] = top + table[entry].height;
        sprite->vertices[2].position[QUAD_X] = left + table[entry].width;
        sprite->vertices[1].position[QUAD_DEPTH] = quadDepth;
    }
    /* fall through */
    case QUAD_MODE_CORNERS:
        useDefaultColor = sprite->flags & QUAD_FLAG_DEFAULT_COLOR;
        if (useDefaultColor) {
            for (i = 0; i < 4; i++) {
                sprite->colors[i].red = sprite->colors[i].green = sprite->colors[i].blue = sprite->colors[i].alpha =
                    END_PRINT_COLOR_NEUTRAL;
            }
        }
        for (i = 0; i < 4; i++) {
            sprite->vertices[i].position[QUAD_X] = sprite->vertices[i].position[QUAD_X] * 16 + END_PRINT_SPACE_OFFSET_X;
            sprite->vertices[i].position[QUAD_Y] = sprite->vertices[i].position[QUAD_Y] * 16 + END_PRINT_SPACE_OFFSET_Y;
        }
        break;
    }
    /* Texture corners in strip order: (u, v), (u, v + h), (u + w, v), (u + w, v + h). */
    cornerU[0] = table[entry].u * 16;
    cornerU[1] = cornerU[0];
    cornerU[3] = (table[entry].u + table[entry].width) * 16;
    cornerU[2] = cornerU[3];
    cornerV[0] = table[entry].v * 16;
    cornerV[2] = cornerV[0];
    cornerV[3] = (table[entry].v + table[entry].height) * 16;
    cornerV[1] = cornerV[3];
    if (sTexture.image == 0) {
        return;
    }
    for (i = 0; i < 4; i++) {
        print_vertex(&strip[i], sprite->vertices[i].position[QUAD_X], sprite->vertices[i].position[QUAD_Y],
                     (unsigned int)sprite->vertices[i].position[QUAD_DEPTH],
                     x1_screen_rgba(sprite->colors[i].red, sprite->colors[i].green, sprite->colors[i].blue,
                                    sprite->colors[i].alpha),
                     cornerU[i], cornerV[i]);
    }
    zr_2d_strip(context->frame, strip, 4);
}

/* One point at the point's position, with its color and depth: the pixel it covers. */
static void PrintPoint(FontDrawCursor *context, void *param) {
    PrintPointInfo *point = param;
    int x;
    int y;

    endPrintInfoSet(context, 0, 0);
    x = point->x * 16 + END_PRINT_SPACE_OFFSET_X;
    y = point->y * 16 + END_PRINT_SPACE_OFFSET_Y;
    print_rect(context->frame, x, y, x + 16, y + 16, point->depth & END_PRINT_DEPTH_MASK, PRINT_COLOR(point->color));
}

/*
 * The end of an antialiased line: a position of the drawing space, its depth and its color.
 */
typedef struct PrintAaLineEnd {
    int x;
    int y;
    unsigned int z;
    const unsigned char *color;
} PrintAaLineEnd;

/* The color of the line at fraction t of its length, as the original's Gouraud shading gives it
 * (PRIM IIP), alpha included, and the alpha the blend uses with the antialiasing (PRIM AA1). A
 * pixel whose alpha is 0x80 (1.0) takes the pixel coverage (0 to 1) in its place. Any other
 * alpha stays as it is and the coverage does not weight it. The points' alphas carry the fades
 * the game gives its lines (the formation grid of the character menu fades each line toward its
 * ends and in over 50 frames), and the shots of the original show those fades. */
static uint32_t print_aa_color(const PrintAaLineEnd *a, const PrintAaLineEnd *b, float t, float coverage) {
    int channel[4];
    int i;

    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    if (coverage < 0.0f) {
        coverage = 0.0f;
    } else if (coverage > 1.0f) {
        coverage = 1.0f;
    }
    for (i = 0; i < 4; i++) {
        channel[i] = (int)((float)a->color[i] + ((float)b->color[i] - (float)a->color[i]) * t + 0.5f);
    }
    if (channel[3] == 0x80) {
        channel[3] = (int)(0x80 * coverage + 0.5f);
    }
    return x1_screen_rgba(channel[0], channel[1], channel[2], channel[3]);
}

/* The depth of the line at fraction t of its length. */
static unsigned int print_aa_depth(const PrintAaLineEnd *a, const PrintAaLineEnd *b, float t) {
    double depth = (double)a->z + ((double)b->z - (double)a->z) * (double)t;

    return depth <= 0.0 ? 0u : (unsigned int)(depth + 0.5);
}

/*
 * One line with the original's antialiasing. Every line primitive of the print commands sets
 * the antialiasing bit (PRIM AA1) and alpha blending (ABE): along the major axis each pixel whose
 * sampling point lies in [start, end) is drawn, and across it the line covers the two pixels
 * around its exact position, the nearer one with the larger coverage. The blend is
 * (Cs - Cd) * As + Cd, and As is the coverage only where the line's alpha is 0x80 (see
 * print_aa_color). The shots of the original show both cases: the panel lines of the main menu
 * (alpha 0x80) lie on a pixel boundary, as the print lines with their half-pixel offset do, and
 * are two rows or columns at half intensity. The Items separator (alpha 120) lies on a boundary
 * too and is two rows at the full alpha 120, the formation grid lines (faded alphas) are two
 * rows of equal value wherever they fall, and the steep sides of the separator's notch are two
 * columns of equal value at every row.
 *
 * Pixel p of the drawing space is sampled at p * 16 and covers [p * 16 - 8, p * 16 + 8), as the
 * point command draws it. The line is drawn as runs of pixels that share their pair of rows
 * (or columns): one quad per row of the pair, with the coverage and the color interpolated
 * along the run, which gives the coverage of each pixel at its sampling point.
 */
static void print_aa_line(ZrFrame *frame, const PrintAaLineEnd *a, const PrintAaLineEnd *b) {
    /* major = 0: x is the major axis. The minor position is computed at each major pixel. */
    int major = abs(b->y - a->y) > abs(b->x - a->x) ? 1 : 0;
    int start = major ? a->y : a->x;
    int end = major ? b->y : b->x;
    int minorStart = major ? a->x : a->y;
    int minorEnd = major ? b->x : b->y;
    int low;
    int high;
    int first;
    int last;
    int p;

    if (start == end) {
        return;
    }
    low = start < end ? start : end;
    high = start < end ? end : start;
    /* The pixels whose sampling point p * 16 lies in [low, high). */
    first = (low + 15) >> 4;
    last = ((high + 15) >> 4) - 1;
    p = first;
    while (p <= last) {
        double minorAt = minorStart + (double)(p * 16 - start) * (minorEnd - minorStart) / (double)(end - start);
        int row = (int)floor(minorAt / 16.0);
        int runEnd = p;
        int k;

        /* The run: the next pixels whose position falls in the same pair of rows. */
        while (runEnd + 1 <= last) {
            double next = minorStart + (double)((runEnd + 1) * 16 - start) * (minorEnd - minorStart) / (double)(end - start);

            if ((int)floor(next / 16.0) != row) {
                break;
            }
            runEnd++;
        }
        for (k = 0; k < 2; k++) {
            Zr2dVertex quad[4];
            int edge[2];
            int side;

            edge[0] = p * 16 - 8;
            edge[1] = runEnd * 16 + 8;
            for (side = 0; side < 2; side++) {
                double minor = minorStart + (double)(edge[side] - start) * (minorEnd - minorStart) / (double)(end - start);
                float fraction = (float)(minor / 16.0 - row);
                float coverage = k == 0 ? 1.0f - fraction : fraction;
                float t = (float)(edge[side] - start) / (float)(end - start);
                uint32_t rgba = print_aa_color(a, b, t, coverage);
                unsigned int z = print_aa_depth(a, b, t);
                int across0 = (row + k) * 16 - 8;
                int across1 = across0 + 16;

                if (major) {
                    x1_screen_vertex(&quad[side * 2], across0, edge[side], z, rgba, 0.0f, 0.0f);
                    x1_screen_vertex(&quad[side * 2 + 1], across1, edge[side], z, rgba, 0.0f, 0.0f);
                } else {
                    x1_screen_vertex(&quad[side * 2], edge[side], across0, z, rgba, 0.0f, 0.0f);
                    x1_screen_vertex(&quad[side * 2 + 1], edge[side], across1, z, rgba, 0.0f, 0.0f);
                }
            }
            zr_2d_strip(frame, quad, 4);
        }
        p = runEnd + 1;
    }
}

/* The points of a strip of PrintPointInfo points: up to the first whose depth is 0. */
static int point_count(const PrintPointInfo *points) {
    int count = 0;

    while (points[count].depth != 0) {
        count++;
    }
    return count;
}

/* A line strip from line through the last point before the first whose depth is 0. Every
 * point takes the first point's depth. */
static void subPrintLine(FontDrawCursor *context, PrintPointInfo *line) {
    PrintAaLineEnd ends[2];
    int count = point_count(line);
    int i;

    for (i = 0; i < count; i++) {
        ends[0] = ends[1];
        ends[1].x = line[i].x * 16 + END_PRINT_SPACE_OFFSET_X;
        ends[1].y = line[i].y * 16 + END_PRINT_SPACE_OFFSET_Y;
        ends[1].z = line->depth & END_PRINT_DEPTH_MASK;
        ends[1].color = line[i].color;
        if (i > 0) {
            print_aa_line(context->frame, &ends[0], &ends[1]);
        }
    }
}

/* A line strip of PrintPointInfo points (see subPrintLine). */
static void PrintLine(FontDrawCursor *context, void *param) {
    endPrintInfoSet(context, 0, 0);
    subPrintLine(context, param);
}

/* The points of a strip of PrintLinePoint points: up to the first whose terminator (or z, for
 * the direct strip) is 0. */
static int line2_count(const PrintLinePoint *line, int by_z) {
    int count = 0;

    while ((by_z ? line[count].z : line[count].terminator) != 0) {
        count++;
    }
    return count;
}

/* A line strip of points given in the drawing space. */
static void line2_draw(ZrFrame *frame, const PrintLinePoint *line, int count) {
    PrintAaLineEnd ends[2];
    int i;

    for (i = 0; i + 1 < count; i++) {
        ends[0].x = line[i].x;
        ends[0].y = line[i].y;
        ends[0].z = (unsigned int)line[i].z;
        ends[0].color = line[i].color;
        ends[1].x = line[i + 1].x;
        ends[1].y = line[i + 1].y;
        ends[1].z = (unsigned int)line[i + 1].z;
        ends[1].color = line[i + 1].color;
        print_aa_line(frame, &ends[0], &ends[1]);
    }
}

/* A line strip through the points from line while their terminator is nonzero. */
static void PrintLine2(FontDrawCursor *context, void *param) {
    PrintLinePoint *line = param;

    endPrintInfoSet(context, 0, 0);
    line2_draw(context->frame, line, line2_count(line, 0));
}

/* A ribbon of PrintPointInfo points as a triangle strip, drawn at once into the frame being
 * built. Pixels are written without tests. */
void x1_endPrintDirectRibbon(PrintPointInfo *ribbon) {
    ZrFrame *frame = x1_screen_frame();

    if (frame == NULL) {
        return;
    }
    print_state_set(frame, PRINT_TEST_COLOR_ONLY, 0);
    subPrintRibbon(NULL, ribbon);
}

/* A triangle strip from ribbon through the last point before the first whose depth is 0, at
 * the first point's depth. A null context draws into the frame being built. */
static void subPrintRibbon(FontDrawCursor *context, PrintPointInfo *ribbon) {
    Zr2dVertex strip[64];
    ZrFrame *frame = context != NULL ? context->frame : x1_screen_frame();
    PrintPointInfo *point;
    int count;
    int i;

    count = point_count(ribbon);
    if (count > 64) {
        count = 64;
    }
    point = ribbon;
    for (i = 0; i < count; i++, point++) {
        x1_screen_vertex(&strip[i], point->x * 16 + END_PRINT_SPACE_OFFSET_X, point->y * 16 + END_PRINT_SPACE_OFFSET_Y,
                         ribbon->depth & END_PRINT_DEPTH_MASK, PRINT_COLOR(point->color), 0.0f, 0.0f);
    }
    if (frame != NULL && count >= 3) {
        zr_2d_strip(frame, strip, count);
    }
}

static void PrintRibbon(FontDrawCursor *context, void *param) {
    endPrintInfoSet(context, 0, 0);
    subPrintRibbon(context, param);
}
/* The width of a tag's text in pixels, every digit counted as wide as the first digit's column. */
static int tagFontMeasure(const unsigned char *measure, PrintSpriteInfo *sprite) {
    unsigned int character;
    unsigned int symbol;
    int shift = 0;

    while ((character = *measure) != 0) {
        if ((unsigned char)(character - 'A') < 26) {
            sprite->uv = *measure - 'A' + TAG_UV_UPPER_A;
        } else if ((unsigned char)(character - 'a') < 26) {
            sprite->uv = *measure - 'a' + TAG_UV_LOWER_A;
        } else {
            symbol = (unsigned char)character;
            if ((unsigned char)(character - '0') < 10) {
                sprite->uv = NUM_UV_DIGIT_0;
            } else if (symbol == ':') {
                sprite->uv = NUM_UV_COLON;
            } else if (symbol == '/') {
                sprite->uv = NUM_UV_SLASH;
            } else if (symbol == '.') {
                sprite->uv = NUM_UV_PERIOD;
            } else if (symbol == '-') {
                sprite->uv = NUM_UV_MINUS;
            } else if (symbol == ' ') {
                shift += TAG_TEXT_SPACE_WIDTH;
                measure++;
                continue;
            } else if (symbol == TAG_TEXT_ADVANCE_CODE) {
                measure++;
                shift += *measure;
                measure++;
                continue;
            }
        }
        x1_endSpriteSet(sprite, 1);
        measure++;
        shift += sprite->width;
    }
    return shift;
}

/* PORT: the width of a tag's text (the save screen lays out the autosave's age with it). */
int x1_endPrintTagFontWidth(const char *text) {
    PrintSpriteInfo sprite;

    memset(&sprite, 0, sizeof(sprite));
    return tagFontMeasure((const unsigned char *)text, &sprite);
}

/*
 * Draws a text tag one character sprite at a time. A leading TAG_TEXT_RIGHT_ALIGN
 * byte right-aligns the string.
 */
static void PrintTagFont(FontDrawCursor *context, void *param) {
    PrintTagFontInfo *tag = param;
    PrintSpriteInfo sprite;
    unsigned char *text;
    unsigned char *x1_start;
    int x;
    int shift;
    int baseHeight;
    unsigned int character;
    unsigned int symbol;

    shift = 0;
    text = tag->text;
    x = tag->x;
    endPrintInfoSet(context, CLUT_TAG_NUM, 1);
    /* Measure a right-aligned tag first; the draw pass starts shift pixels to the left. */
    if (*text == TAG_TEXT_RIGHT_ALIGN) {
        x1_start = text + 1;
        shift = tagFontMeasure(x1_start, &sprite);
        text = x1_start;
    }
    sprite.uv = TAG_UV_UPPER_A;
    x1_endSpriteSet(&sprite, END_SPRITE_SET_ALL);
    sprite.color[0] = tag->color[0];
    sprite.color[1] = tag->color[1];
    sprite.color[2] = tag->color[2];
    sprite.color[3] = tag->color[3];
    baseHeight = sprite.height;
    /* Draws the characters up to the first digit; a digit is drawn as its column and ends the call. */
    while ((character = *text) != 0) {
        if ((unsigned char)(character - 'A') < 26) {
            sprite.uv = *text - 'A' + TAG_UV_UPPER_A;
        } else if ((unsigned char)(character - 'a') < 26) {
            sprite.uv = *text - 'a' + TAG_UV_LOWER_A;
        } else {
            symbol = (unsigned char)character;
            if ((unsigned char)(character - '0') < 10) {
                sprite.uv = NUM_UV_DIGIT_0;
                x1_endSpriteSet(&sprite, 1);
                sprite.column = *text - '0';
                sprite.x = x - shift;
                sprite.y = tag->y + (baseHeight - sprite.height);
                sprite.depth = tag->depth - 1;
                subPrintSprite(context, &sprite);
                return;
            } else if (symbol == ':') {
                sprite.uv = NUM_UV_COLON;
            } else if (symbol == '/') {
                sprite.uv = NUM_UV_SLASH;
            } else if (symbol == '.') {
                sprite.uv = NUM_UV_PERIOD;
            } else if (symbol == '-') {
                sprite.uv = NUM_UV_MINUS;
            } else if (symbol == ' ') {
                x += TAG_TEXT_SPACE_WIDTH;
                text++;
                continue;
            } else if (symbol == TAG_TEXT_ADVANCE_CODE) {
                text++;
                x += *text;
                text++;
                continue;
            }
        }
        x1_endSpriteSet(&sprite, 1);
        sprite.x = x - shift;
        sprite.y = tag->y + (baseHeight - sprite.height);
        sprite.depth = tag->depth - 1;
        subPrintSprite(context, &sprite);
        text++;
        x += sprite.width;
    }
}
/*
 * Draws a number with the digit sprites, or a leading minus sign for negative
 * values. flags pick the digit style (low nibble) and right alignment (bit 4).
 */
static void PrintNumber(FontDrawCursor *context, void *param) {
    PrintNumberInfo *number = param;
    PrintSpriteInfo sprite;
    int offset;
    int x;
    int i;
    int value;
    int leadingDigit;

    offset = 0;
    endPrintInfoSet(context, CLUT_TAG_NUM, 1);
    if (number->value < 0) {
        sprite.uv = NUM_UV_MINUS;
        x1_endSpriteSet(&sprite, END_SPRITE_SET_ALL);
        sprite.color[0] = number->color[0];
        sprite.color[1] = number->color[1];
        sprite.color[2] = number->color[2];
        sprite.color[3] = number->color[3];
        sprite.y = number->y;
        sprite.depth = number->depth;
        x = number->x;
        if (number->flags & PRINT_NUMBER_RIGHT_ALIGN) {
            offset = -(sprite.width * number->x1_digits);
        }
        for (i = 0; i < number->x1_digits; i++) {
            sprite.x = x + offset;
            subPrintSprite(context, &sprite);
            x += sprite.width;
        }
    } else {
        sprite.uv = (number->flags & PRINT_NUMBER_STYLE_MASK) + NUM_UV_DIGIT_0;
        x1_endSpriteSet(&sprite, END_SPRITE_SET_ALL);
        value = number->value;
        if (value < 0) {
            value = 0;
        }
        sprite.y = number->y;
        sprite.depth = number->depth;
        x = number->x + sprite.width * (number->x1_digits - 1);
        if (number->flags & PRINT_NUMBER_RIGHT_ALIGN) {
            offset = -(sprite.width * number->x1_digits);
        }
        /* The original routine reduces a copy to its leading decimal digit. */
        leadingDigit = value;
        while (leadingDigit / 10 != 0) {
            leadingDigit = leadingDigit / 10;
        }
        for (i = 0; i < number->x1_digits; i++) {
            sprite.x = x + offset;
            x -= sprite.width;
            sprite.column = value % 10;
            value = value / 10;
            sprite.color[0] = number->color[0];
            sprite.color[1] = number->color[1];
            sprite.color[2] = number->color[2];
            sprite.color[3] = number->color[3];
            subPrintSprite(context, &sprite);
        }
    }
}

/* Limits the print primitives, and the text drawn behind them, to rect clipped to the screen.
 * Nothing changes when rect starts past the right or bottom edge. */
static void ScissorSet(FontDrawCursor *context, void *param) {
    PrintRect *rect = param;
    int x;
    int y;
    int width;
    int height;

    x = rect->x;
    y = rect->y;
    width = rect->width;
    height = rect->height;
    if (x < 0) {
        width += x;
        if (width <= 0) {
            width = 1;
        }
        x = 0;
    } else if (x + width >= END_PRINT_SCREEN_WIDTH) {
        if (x >= END_PRINT_SCREEN_WIDTH) {
            return;
        }
        width -= x + width - END_PRINT_SCREEN_WIDTH;
    }
    if (y < 0) {
        height += y;
        if (height <= 0) {
            height = 1;
        }
        y = 0;
    } else if (y + height >= END_PRINT_SCREEN_HEIGHT) {
        if (y >= END_PRINT_SCREEN_HEIGHT) {
            return;
        }
        height -= y + height - END_PRINT_SCREEN_HEIGHT;
    }
    sScissor.enabled = 1;
    sScissor.x = x;
    sScissor.y = y;
    sScissor.width = width;
    sScissor.height = height;
    x1_font_clip(context, x, y, width, height);
}

/* Opens the clip to the whole screen again. */
static void ScissorReset(FontDrawCursor *context, void *param) {
    (void)param;
    sScissor.enabled = 0;
    x1_font_clip(context, 0, 0, END_PRINT_SCREEN_WIDTH, END_PRINT_SCREEN_HEIGHT);
}

/* The places of the eight border pieces of a window (win_uv[0..7]) around its inside. */
static void window_border_pieces(short left[8], short top[8], short width[8], short height[8], int frameX, int frameY,
                                 int frameWidth, int frameHeight) {
    int innerX;
    int innerY;
    int right;
    int bottom;
    int innerWidth;
    int innerHeight;

    left[5] = left[3] = left[0] = frameX;
    innerX = frameX + WINDOW_BORDER;
    left[6] = left[1] = innerX;
    right = innerX + frameWidth - WINDOW_BORDER_BOTH_SIDES;
    left[2] = right;
    left[4] = right;
    left[7] = right;
    innerWidth = frameWidth - WINDOW_BORDER_BOTH_SIDES;
    top[2] = top[1] = top[0] = frameY;
    innerY = frameY + WINDOW_BORDER;
    top[3] = innerY;
    top[4] = innerY;
    bottom = innerY + frameHeight - WINDOW_BORDER_BOTH_SIDES;
    top[5] = bottom;
    top[6] = bottom;
    top[7] = bottom;
    innerHeight = frameHeight - WINDOW_BORDER_BOTH_SIDES;
    width[0] = WINDOW_BORDER;
    width[2] = WINDOW_BORDER;
    width[7] = width[5] = width[4] = width[3] = WINDOW_BORDER;
    width[6] = width[1] = innerWidth;
    height[6] = height[5] = height[2] = height[1] = height[0] = WINDOW_BORDER;
    height[7] = WINDOW_BORDER;
    height[4] = height[3] = innerHeight;
}

/* Draws the eight border pieces, each its win_uv rectangle stretched over its place. */
static void window_border_draw(ZrFrame *frame, const short left[8], const short top[8], const short width[8],
                               const short height[8], int depth, uint32_t rgba) {
    int i;
    int x;
    int y;
    int u;
    int v;

    for (i = 0; i < WINDOW_BORDER_PIECES; i++) {
        u = win_uv[i].u * 16;
        v = win_uv[i].v * 16;
        x = left[i] * 16 + END_PRINT_SPACE_OFFSET_X;
        y = top[i] * 16 + END_PRINT_SPACE_OFFSET_Y;
        print_sprite(frame, x, y, u, v, x + width[i] * 16, y + height[i] * 16, u + win_uv[i].width * 16,
                     v + win_uv[i].height * 16, depth & END_PRINT_DEPTH_MASK, rgba);
    }
}

/*
 * Draws a window: the inside in strips of up to 128 rows of win_uv[8] when the window is
 * taller than its two borders, then the eight border pieces. The record's color bytes are
 * red, blue, green and alpha.
 */
static void PrintWindow(FontDrawCursor *context, void *param) {
    PrintFrameInfo *frame = param;
    short left[8];
    short top[8];
    short width[8];
    short height[8];
    short windowHeight;
    unsigned short frameHeight;
    uint32_t rgba;
    int strip;

    endPrintInfoSet(context, CLUT_WINDOW, 1);
    windowHeight = frame->height;
    frameHeight = frame->height;
    rgba = x1_screen_rgba(frame->color[0], frame->color[2], frame->color[1], frame->color[3]);
    if (windowHeight >= WINDOW_BORDER_BOTH_SIDES + 1) {
        int remaining = windowHeight - WINDOW_BORDER_BOTH_SIDES;
        int strips = remaining / WINDOW_TILE_SIZE + 1;
        const SpriteUv *interiorUv = &win_uv[WINDOW_INTERIOR_UV];

        for (strip = 0; strip < strips; strip++) {
            int u0 = interiorUv->u * 16;
            int v0 = interiorUv->v * 16;
            int x0 = (frame->x + WINDOW_BORDER) * 16 + END_PRINT_SPACE_OFFSET_X;
            int y0 = (frame->y + WINDOW_BORDER + strip * WINDOW_TILE_SIZE) * 16 + END_PRINT_SPACE_OFFSET_Y;
            int y1;
            int v1;

            if (remaining > WINDOW_TILE_SIZE) {
                y1 = y0 + WINDOW_TILE_SIZE * 16;
                v1 = v0 + interiorUv->height * 16;
            } else {
                v1 = v0 + remaining * 16;
                y1 = y0 + remaining * 16;
            }
            remaining -= WINDOW_TILE_SIZE;
            print_sprite(context->frame, x0, y0, u0, v0, x0 + (frame->width - WINDOW_BORDER_BOTH_SIDES) * 16, y1,
                         u0 + interiorUv->width * 16, v1, frame->depth & END_PRINT_DEPTH_MASK, rgba);
        }
    }
    window_border_pieces(left, top, width, height, (unsigned short)frame->x, (unsigned short)frame->y,
                         (unsigned short)frame->width, frameHeight);
    window_border_draw(context->frame, left, top, width, height, frame->depth, rgba);
}

/* Draws the eight border pieces of a PrintUnsignedFrameInfo window frame. */
static void PrintFrame(FontDrawCursor *context, void *param) {
    const PrintUnsignedFrameInfo *frame = param;
    short left[8];
    short top[8];
    short width[8];
    short height[8];

    endPrintInfoSet(context, CLUT_WINDOW, 1);
    window_border_pieces(left, top, width, height, frame->x, frame->y, frame->width, frame->height);
    window_border_draw(context->frame, left, top, width, height, frame->depth,
                       x1_screen_rgba(frame->color[0], frame->color[2], frame->color[1], frame->color[3]));
}

/*
 * A save thumbnail: its 128 by 112 pixels as one sprite, texels (0, 0) to (128, 102) on 128
 * by 94 pixels. The original uploaded the picture to the texture area and drew it without
 * blending, with every alpha and the depth test "greater or equal".
 */
static void PrintThumbnail(FontDrawCursor *context, void *param) {
    PrintThumbnailInfo *thumbnail = param;
    ZrImage *image;
    ZrImage *large;
    ZrState state;
    float u = (float)THUMBNAIL_SPRITE_U / THUMBNAIL_WIDTH;
    float v = (float)THUMBNAIL_SPRITE_V / THUMBNAIL_HEIGHT;
    Zr2dVertex corners[2];
    uint32_t gray = x1_screen_rgba(END_PRINT_COLOR_NEUTRAL, END_PRINT_COLOR_NEUTRAL, END_PRINT_COLOR_NEUTRAL,
                                   END_PRINT_COLOR_NEUTRAL);
    int x;
    int y;

    if (thumbnail->x1_image == NULL) {
        return;
    }
    print_state(&state, PRINT_TEST_DEPTH);
    state.blend = ZR_BLEND_NONE;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    /* PORT: above the original resolution, the save's sharper picture where it has one: the part of the
     * picture these texels show, at about the size it is drawn at, filtered (x1_save_picture.h). */
    large = zgs_save_picture_image(x1_save_picture_game(), thumbnail->x1_image, 0, 0);
    if (large != NULL) {
        state.texture.image = large;
        state.filter_linear = 1;
        state.clamp_u = 1;
        state.clamp_v = 1;
        u = 1.0f;
        v = 1.0f;
    } else {
        image = x1_picture_image(thumbnail->x1_image, THUMBNAIL_WIDTH, THUMBNAIL_HEIGHT);
        if (image == NULL) {
            return;
        }
        zr_image_update(image, thumbnail->x1_image);
        state.texture.image = image;
    }
    zr_2d_set_state(context->frame, &state);
    x = thumbnail->x * 16 + END_PRINT_SPACE_OFFSET_X;
    y = thumbnail->y * 16 + END_PRINT_SPACE_OFFSET_Y;
    x1_screen_vertex(&corners[0], x, y, (unsigned int)thumbnail->depth, gray, 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], x + THUMBNAIL_SPRITE_WIDTH * 16, y + THUMBNAIL_SPRITE_HEIGHT * 16,
                     (unsigned int)thumbnail->depth, gray, u, v);
    zr_2d_sprite(context->frame, corners);
}

/*
 * A circle: a fan from the centre in color through pointCount rim points in pointColor, the
 * last on the first. A pixel that fails the alpha test still writes its depth.
 */
static void PrintCircleCore(ZrFrame *frame, PrintCircleInfo *circle) {
    Zr2dVertex fan[130];
    int count;
    int i;
    float angle;

    if (frame == NULL) {
        return;
    }
    print_state_set(frame, PRINT_TEST_ALPHA_DEPTH_KEEP_Z, 0);
    x1_screen_vertex(&fan[0], circle->x * 16 + END_PRINT_SPACE_OFFSET_X, circle->y * 16 + END_PRINT_SPACE_OFFSET_Y,
                     (unsigned int)circle->depth, PRINT_COLOR(circle->color), 0.0f, 0.0f);
    count = 1;
    for (i = 0; i < circle->pointCount && count < (int)(sizeof(fan) / sizeof(fan[0])); i++) {
        angle = zgs_console_div(6.2831855f, (float)circle->pointCount - 1.0f) * (float)i;
        x1_screen_vertex(
            &fan[count],
            (int)(((float)(circle->x + END_PRINT_SPACE_ORIGIN_X) + x1_xglSin(angle) * (float)circle->radius) * 16.0f -
                  8.0f),
            (int)(((float)(circle->y + END_PRINT_SPACE_ORIGIN_Y) + x1_xglCos(angle) * (float)circle->radius) * 16.0f -
                  8.0f),
            (unsigned int)circle->depth, PRINT_COLOR(circle->pointColor), 0.0f, 0.0f);
        count++;
    }
    if (count >= 3) {
        zr_2d_fan(frame, fan, count);
    }
}

/* A circle drawn at once into the frame being built. */
void x1_endPrintDirectCircle(PrintCircleInfo *circle) {
    PrintCircleCore(x1_screen_frame(), circle);
}

static void PrintCircle(FontDrawCursor *context, void *param) {
    PrintCircleCore(context->frame, param);
}

/* The window texture of the font again (WindowTexAddrGet(0)) for the draws that follow. */
static void FontTexReload(FontDrawCursor *context, void *param) {
    (void)param;
    sWindowBuffer = NULL;
    x1_xglFontReloadTexture(context, 2);
}

/* The set read to *window becomes the window texture of the draws that follow. The original
 * uploaded its rectangles into the window texture area. */
static void FontTexChange(FontDrawCursor *context, void *param) {
    const void *const *window = param;

    (void)context;
    sWindowBuffer = *window;
}

/* The draws that follow go to the back buffer, without writing depth. In the port the back
 * buffer is the auxiliary target, which starts with the picture the back buffer held. */
static void DrawBackSet(FontDrawCursor *context, void *param) {
    (void)param;
    zr_target_aux_begin(context->frame, END_PRINT_SCREEN_WIDTH, END_PRINT_SCREEN_HEIGHT);
    if (!sBackInAux) {
        zr_fx_draw_capture(context->frame, END_PRINT_CAPTURE_BACK, NULL, NULL, 0x80808080u);
    }
    sBackInAux = 1;
}

/* The draws that follow go to the screen again. */
static void DrawBackReset(FontDrawCursor *context, void *param) {
    (void)param;
    zr_target_aux_end(context->frame);
}

/* A sprite over the whole screen with color 0 that writes color and alpha only: the blend
 * keeps the color and the alpha, and so the mask, is cleared. */
static void ScreenClear(FontDrawCursor *context, void *param) {
    (void)param;
    /* A plain fill of the whole picture has no shape to distort: it covers the wide picture. */
    x1_frame_anchor_apply(ZR_ANCHOR_FILL);
    print_state_set(context->frame, PRINT_TEST_COLOR_ONLY, 0);
    print_rect(context->frame, END_PRINT_SPACE_OFFSET_X, END_PRINT_SPACE_OFFSET_Y,
               END_PRINT_SPACE_OFFSET_X + END_PRINT_SCREEN_WIDTH * 16,
               END_PRINT_SPACE_OFFSET_Y + END_PRINT_SCREEN_HEIGHT * 16, 0, 0);
    x1_frame_anchor_apply(x1_frame_anchor());
}

/* Writes the depth over rect without touching color. */
static void ZScissor(FontDrawCursor *context, void *param) {
    PrintRect *rect = param;

    print_state_set(context->frame, PRINT_TEST_DEPTH_ONLY, 0);
    print_rect(context->frame, rect->x * 16 + END_PRINT_SPACE_OFFSET_X, rect->y * 16 + END_PRINT_SPACE_OFFSET_Y,
               (rect->x + rect->width) * 16 + END_PRINT_SPACE_OFFSET_X,
               (rect->y + rect->height) * 16 + END_PRINT_SPACE_OFFSET_Y, (unsigned int)rect->depth, 0);
}

/* The state of a draw from the back buffer: smoothed texels, the given test. */
static void back_state_set(ZrFrame *frame, PrintTest test) {
    ZrState state;

    print_state(&state, test);
    state.filter_linear = 1;
    if (sBackInAux) {
        state.texture.kind = ZR_TEXTURE_AUX;
    } else {
        state.texture.kind = ZR_TEXTURE_CAPTURE;
        state.texture.slot = END_PRINT_CAPTURE_BACK;
    }
    zr_2d_set_state(frame, &state);
}

/* A quad of the back buffer as a strip; each vertex takes its texture coordinates from
 * quad->uv in a fixed order. The positions are in the drawing space. */
static void PrintBackSprite(FontDrawCursor *context, void *param) {
    static const short order[8] = {0, 1, 0, 3, 2, 1, 2, 3};
    PrintBackQuad *quad = param;
    Zr2dVertex strip[4];
    uint32_t gray = x1_screen_rgba(END_PRINT_COLOR_NEUTRAL, END_PRINT_COLOR_NEUTRAL, END_PRINT_COLOR_NEUTRAL,
                                   END_PRINT_COLOR_NEUTRAL);
    int i;

    back_state_set(context->frame, PRINT_TEST_NONE);
    for (i = 0; i < 4; i++) {
        x1_screen_vertex(&strip[i], quad->vertex[i].x, quad->vertex[i].y, (unsigned int)quad->vertex[i].z, gray,
                         quad->uv[order[i * 2]], quad->uv[order[i * 2 + 1]]);
    }
    zr_2d_strip(context->frame, strip, 4);
}

/* A sprite of the back buffer: texels (0, 0) to (u, v) on the sprite's rectangle. */
static void PrintBackSprite2(FontDrawCursor *context, void *param) {
    PrintBackSpriteInfo *sprite = param;
    Zr2dVertex corners[2];
    int x = sprite->x * 16 + END_PRINT_SPACE_OFFSET_X;
    int y = sprite->y * 16 + END_PRINT_SPACE_OFFSET_Y;

    back_state_set(context->frame, PRINT_TEST_ALPHA);
    x1_screen_vertex(&corners[0], x, y, (unsigned int)sprite->depth, PRINT_COLOR(sprite->color), 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], (sprite->x + sprite->width) * 16 + END_PRINT_SPACE_OFFSET_X,
                     (sprite->y + sprite->height) * 16 + END_PRINT_SPACE_OFFSET_Y, (unsigned int)sprite->depth,
                     PRINT_COLOR(sprite->color), (float)sprite->u / END_PRINT_SCREEN_WIDTH,
                     (float)sprite->v / END_PRINT_SCREEN_HEIGHT);
    zr_2d_sprite(context->frame, corners);
}

/* Glow ribbons drawn around an ether line, each half as opaque as the last. */
#define ETHER_LINE_GLOW_STEPS 8

/*
 * Draws an ether line from two endpoints: a line strip, then the glow ribbons
 * around it.
 */
static void PrintEtherLine(FontDrawCursor *context, void *param) {
    const EtherLineEndpoint *endpoints = param;
    PrintPointInfo line[3];
    PrintPointInfo ribbon[5];
    float opacity;
    int i;

    print_state_set(context->frame, PRINT_TEST_ALPHA_DEPTH, 0);
    line[0].color[0] = endpoints[0].color[0];
    line[0].color[1] = endpoints[0].color[1];
    line[0].color[2] = endpoints[0].color[2];
    line[0].color[3] = endpoints[0].color[3];
    line[1].color[0] = endpoints[1].color[0];
    line[1].color[1] = endpoints[1].color[1];
    line[1].color[2] = endpoints[1].color[2];
    line[1].color[3] = endpoints[1].color[3];
    line[0].x = (int)(endpoints[0].x);
    line[0].y = (int)(endpoints[0].y);
    line[2].depth = 0;
    line[0].depth = (unsigned int)zgs_console_to_uint(endpoints[0].depth);
    line[1].x = (int)(endpoints[1].x);
    line[1].y = (int)(endpoints[1].y);
    line[1].depth = (unsigned int)zgs_console_to_uint(endpoints[1].depth);
    subPrintLine(context, line);
    opacity = 1.0f;
    ribbon[4].depth = 0;
    ribbon[0].depth = ribbon[1].depth = (unsigned int)zgs_console_to_uint(endpoints[0].depth);
    ribbon[2].depth = ribbon[3].depth = (unsigned int)zgs_console_to_uint(endpoints[1].depth);
    ribbon[0].color[0] = ribbon[1].color[0] = endpoints[0].color[0];
    ribbon[0].color[1] = ribbon[1].color[1] = endpoints[0].color[1];
    ribbon[0].color[2] = ribbon[1].color[2] = endpoints[0].color[2];
    ribbon[0].color[3] = ribbon[1].color[3] = endpoints[0].color[3];
    ribbon[2].color[0] = ribbon[3].color[0] = endpoints[1].color[0];
    ribbon[2].color[1] = ribbon[3].color[1] = endpoints[1].color[1];
    ribbon[2].color[2] = ribbon[3].color[2] = endpoints[1].color[2];
    ribbon[2].color[3] = ribbon[3].color[3] = endpoints[1].color[3];
    /* Level endpoints grow the glow up and down; sloped ones grow it on both axes. */
    if (endpoints[0].y == endpoints[1].y) {
        for (i = 0; i < ETHER_LINE_GLOW_STEPS; i++) {
            unsigned int startAlpha;
            unsigned int endAlpha;

            ribbon[0].x = (int)(endpoints[0].x - i);
            ribbon[1].x = ribbon[0].x;
            ribbon[2].x = (int)(endpoints[1].x + i);
            ribbon[3].x = ribbon[2].x;
            ribbon[0].y = (int)(endpoints[0].y - i);
            ribbon[1].y = (int)(endpoints[0].y + i);
            ribbon[2].y = (int)(endpoints[1].y - i);
            ribbon[3].y = (int)(endpoints[1].y + i);
            startAlpha = (unsigned int)zgs_console_to_uint(endpoints[0].color[3] * opacity);
            ribbon[0].color[3] = ribbon[1].color[3] = startAlpha;
            endAlpha = (unsigned int)zgs_console_to_uint(endpoints[1].color[3] * opacity);
            ribbon[2].color[3] = ribbon[3].color[3] = endAlpha;
            opacity *= 0.5f;
            subPrintRibbon(context, ribbon);
        }
    } else {
        for (i = 0; i < ETHER_LINE_GLOW_STEPS; i++) {
            unsigned int startAlpha;
            unsigned int endAlpha;

            ribbon[0].x = (int)(endpoints[0].x - i);
            ribbon[0].y = (int)(endpoints[0].y - i);
            ribbon[1].x = (int)(endpoints[0].x + i);
            ribbon[1].y = ribbon[0].y;
            ribbon[2].x = (int)(endpoints[1].x - i);
            ribbon[2].y = (int)(endpoints[1].y + i);
            ribbon[3].x = (int)(endpoints[1].x + i);
            ribbon[3].y = ribbon[2].y;
            startAlpha = (unsigned int)zgs_console_to_uint(endpoints[0].color[3] * opacity);
            ribbon[0].color[3] = ribbon[1].color[3] = startAlpha;
            endAlpha = (unsigned int)zgs_console_to_uint(endpoints[1].color[3] * opacity);
            ribbon[2].color[3] = ribbon[3].color[3] = endAlpha;
            opacity *= 0.5f;
            subPrintRibbon(context, ribbon);
        }
    }
}

/* The standard print commands, by EndPrintCommand. The last five are reached only from inside
 * this file. */
static void (*const func_tbl_4[])(FontDrawCursor *context, void *param) = {
    PrintLine,      PrintWindow,   PrintSprite00, PrintRibbon,    PrintPoint,     ScissorSet,
    ScissorReset,   PrintTagFont,  PrintSprite01, PrintFrame,     PrintNumber,    PrintLine2,
    ZScissor,       PrintThumbnail, FontTexChange, FontTexReload, PrintEtherLine, PrintCircle,
    DrawBackSet,    DrawBackReset, ScreenClear,   PrintBackSprite, PrintBackSprite2};

/* The commands run at once through the font queue, by EndPrintExtCommand. */
static const FontExtFunc func_tbl2_5[] = {PrintFlush, ScissorSet, ScissorReset, FontTexChange, FontTexReload, ZScissor};

/*
 * Dispatches a print command: standard commands are queued through func_tbl_4,
 * extended commands run through xglFontPrintExtFunc.
 */
void x1_endPrintExtFunc(int order, int command, void *param) {
    if (command < END_PRINT_CMD_EXT_BASE) {
        if (command < END_PRINT_CMD_STANDARD_COUNT)
            x1_endPrintExtFuncPack(func_tbl_4[command], param);
    } else {
        command -= END_PRINT_CMD_EXT_BASE;
        if (command < (int)(sizeof(func_tbl2_5) / sizeof(func_tbl2_5[0])))
            x1_xglFontPrintExtFunc(order, func_tbl2_5[command], param);
    }
}

/*
 * The original copied one picture buffer to another (tagLow and tagHigh held their bases) with
 * a packet that its callers took from xglPacketGetCurrent. The port has no packet: the callers
 * pass a null one and the copy is made all the same.
 *
 * A copy into the draw buffer (tagHigh the base of sRender.height) has nothing to do here: every
 * frame starts from the picture of the frame before. A copy into the flip buffer (tagHigh the
 * base of sRender.flip_base) keeps the picture drawn so far for later: the back sprites of this
 * module and endBackTexDraw (file.c) read it from the capture slot of the back buffer, the
 * cross-fades of the title, the umn and the map change from the flip slot. Both slots stand for
 * that one buffer of the original, so the copy fills both. Without it endBackTexDraw drew a
 * stale picture (the title, when the umn was opened from the main menu after a load).
 */
void x1_endPrintDirectFrameCopy(XglPacket *packet, int tagLow, int tagHigh) {
    ZrFrame *frame;

    (void)packet;
    (void)tagLow;
    if (tagHigh != x1_sRender.flip_base << 5)
        return;
    frame = x1_screen_frame();
    if (frame == NULL)
        return;
    zr_target_capture(frame, END_PRINT_CAPTURE_BACK);
    zr_target_capture(frame, X1_FRAME_CAPTURE_FLIP);
    sBackInAux = 0;
}

/* A line strip of points given in the drawing space, drawn at once into the frame being
 * built, up to the first point whose z is 0. Pixels are written without tests. */
void x1_endPrintDirectLine(PrintLinePoint *line) {
    ZrFrame *frame = x1_screen_frame();

    if (frame == NULL) {
        return;
    }
    print_state_set(frame, PRINT_TEST_COLOR_ONLY, 0);
    line2_draw(frame, line, line2_count(line, 1));
}

/* Decodes a JPEG picture of the whole screen (512 by 448) from context->source into
 * context->destination, 32-bit pixels. */
void x1_endDecodeJpeg(EndDecodeJpegContext *context) {
    context->width = END_PRINT_SCREEN_WIDTH;
    context->height = END_PRINT_SCREEN_HEIGHT;
    memset(&context->decode, 0, sizeof(context->decode));
    context->decode.source = context->source;
    context->decode.destination = context->destination;
    context->decode.originX = 0;
    context->decode.originY = 0;
    context->decode.imageLimits.width = 0;
    context->decode.imageLimits.height = 0;
    x1_xglJpegDecode(&context->decode);
}

/*
 * Shows a picture decoded by endDecodeJpeg on the rectangle (x, y, width, height), moved by
 * the offsets. The original sent it in two halves of 224 rows into the texture area and drew
 * each on half of the rectangle, without blending. The port draws the whole picture as one
 * sprite. The decoder's alpha is 0, which the plain transfer state writes as it is.
 */
void x1_endPrintJpeg(PrintJpegInfo *jpeg) {
    ZrImage *image;

    if (jpeg->x1_image == NULL || x1_screen_frame() == NULL) {
        return;
    }
    image = x1_picture_image(jpeg->x1_image, JPEG_PICTURE_WIDTH, JPEG_PICTURE_HEIGHT);
    if (image == NULL) {
        return;
    }
    zr_image_update(image, jpeg->x1_image);
    /* A still picture keeps its shape in the middle of a wide picture whatever anchor is current. */
    x1_frame_anchor_apply(ZR_ANCHOR_CENTRE);
    x1_picture_draw(image, jpeg->x + jpeg->offsetX, jpeg->y + jpeg->offsetY, jpeg->width, jpeg->height,
                    x1_screen_depth((unsigned int)jpeg->depth), NULL);
    x1_frame_anchor_apply(x1_frame_anchor());
}
