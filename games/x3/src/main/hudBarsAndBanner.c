#include "common.h"

typedef signed char s8;

typedef int s32;

typedef float f32;

typedef unsigned char u8;

#include "main/njPlane.h"
#include "main/njPlaneRegistry.h"
#include "main/selectPanel.h"
#include "x3_nj_draw.h"
#include "main/xglFontDraw.h"
#include "main/battleHudWidgets.h"
#include "main/hudSequence.h"

/* Zeroes one bar entry: position, length, alpha, fill, inner length and palette. */
void x3_drawEntryReset(DrawEntry *drawEntry) {
    drawEntry->y = 0;
    drawEntry->x = 0;
    drawEntry->length = 0;
    drawEntry->alpha = 0;
    drawEntry->fill = 0;
    drawEntry->innerLength = 0;
    drawEntry->palette = 0;
}

/* Stores the screen position (x, y) of a bar. */
void x3_drawEntrySetPosition(DrawEntry *drawEntry, s32 x, s32 y) {
    drawEntry->x = x;
    drawEntry->y = y;
}

/* Stores the length of a bar and its inner length, which is the length minus 2. */
void x3_drawEntrySetLength(DrawEntry *drawEntry, s32 length) {
    drawEntry->length = length;
    drawEntry->innerLength = length - 2;
}

/* Stores the opacity of a bar. */
void x3_drawEntrySetAlpha(DrawEntry *drawEntry, s32 alpha) {
    drawEntry->alpha = alpha;
}

/* Stores the filled length of a bar. */
void x3_drawEntrySetScale(DrawEntry *drawEntry, s32 fill) {
    drawEntry->fill = fill;
}

/* Stores the palette of a bar. */
void x3_drawEntrySetFlag(DrawEntry *drawEntry, s8 palette) {
    drawEntry->palette = palette;
}

/* Draws one framed gauge bar entry: clamps its fill, picks the colours from the palette field, draws the background
 * frame and the inner fill and highlight primitives, and draws the filled portion when fill > 0. The original wrote
 * these as register lists into the direct queue. */
void x3_hudGaugeBarDraw(DrawEntry *drawEntry) {
    f32 fillColor[4];
    f32 topColor[4];
    f32 bottomColor[4];
    s32 frameAlpha;
    X3NjBuilder builder;
    s32 x;
    s32 y;
    s32 right;
    u32 fillRgb;
    u32 topRgb;
    u32 bottomRgb;
    u32 left;
    f32 fill;

    if (drawEntry->fill > drawEntry->innerLength) {
        drawEntry->fill = drawEntry->innerLength;
    }
    if (drawEntry->fill < 1.0f) {
        drawEntry->fill = 1.0f;
    }
    frameAlpha = (s32)drawEntry->alpha;
    switch (drawEntry->palette) {
    case 0: break;
    case 1:
        x3_njPlaneTintVectorSetRgba(fillColor, 69, 129, 117, frameAlpha);
        x3_njPlaneTintVectorSetRgba(topColor, 109, 167, 155, (s32)drawEntry->alpha);
        x3_njPlaneTintVectorSetRgba(bottomColor, 34, 64, 58, (s32)drawEntry->alpha);
        if (frameAlpha > 48) {
            frameAlpha = 48;
        }
        break;
    case 2:
        x3_njPlaneTintVectorSetRgba(fillColor, 80, 82, 150, frameAlpha);
        x3_njPlaneTintVectorSetRgba(topColor, 126, 128, 194, (s32)drawEntry->alpha);
        x3_njPlaneTintVectorSetRgba(bottomColor, 40, 41, 75, (s32)drawEntry->alpha);
        if (frameAlpha > 48) {
            frameAlpha = 48;
        }
        break;
    case 3:
        x3_njPlaneTintVectorSetRgba(fillColor, 115, 71, 80, frameAlpha);
        x3_njPlaneTintVectorSetRgba(topColor, 149, 88, 100, (s32)drawEntry->alpha);
        x3_njPlaneTintVectorSetRgba(bottomColor, 72, 50, 55, (s32)drawEntry->alpha);
        if (frameAlpha > 56) {
            frameAlpha = 56;
        }
        break;
    }
    x3_njb_init(&builder);
    x3_njb_scissor(&builder, 0, 0x1FF, 0, 0x1BF);
    x3_njb_test_word(&builder, 0x30003); /* GS_SET_TEST(1, 1, 0, 0, 0, 0, 1, 1) */
    x3_njb_depth_write(&builder, 1);
    x3_njb_blend_word(&builder, 0x8000000044ULL); /* GS_SET_ALPHA(0, 1, 0, 1, 0x80) */
    x3_njb_begin(&builder, X3_NJB_SPRITES, 0);
    x3_njb_color(&builder, zgs_console_to_uint(drawEntry->alpha) << 24);
    x = drawEntry->x;
    y = drawEntry->y << 4;
    right = x + drawEntry->length;
    x3_njb_vertex_held(&builder, (x << 4) + 0x7000, y + 0x7200, 0xFFFF00);
    x3_njb_vertex(&builder, (right << 4) + 0x7000, y + 0x7280, 0xFFFF00);
    left = (x << 4) + 0x7010;
    x3_njb_end(&builder);
    x3_njb_begin(&builder, X3_NJB_SPRITES, 0);
    fillRgb = zgs_console_to_uint(fillColor[0]) | (zgs_console_to_uint(fillColor[2]) << 16) |
              (zgs_console_to_uint(fillColor[1]) << 8);
    x3_njb_color(&builder, fillRgb | ((u32)frameAlpha << 24));
    x3_njb_vertex_held(&builder, left, y + 0x7210, 0xFFFF00);
    x3_njb_vertex(&builder, (right << 4) + 0x6FF0, y + 0x7270, 0xFFFF00);
    x3_njb_end(&builder);
    x3_njb_begin(&builder, X3_NJB_LINES, 0);
    topRgb = zgs_console_to_uint(topColor[0]) | (zgs_console_to_uint(topColor[2]) << 16) |
             (zgs_console_to_uint(topColor[1]) << 8);
    x3_njb_color(&builder, topRgb | ((u32)frameAlpha << 24));
    x3_njb_vertex_held(&builder, left, y + 0x7210, 0xFFFF00);
    x3_njb_vertex(&builder, (right << 4) + 0x6FF0, y + 0x7210, 0xFFFF00);
    x3_njb_end(&builder);
    x3_njb_begin(&builder, X3_NJB_LINES, 0);
    bottomRgb = zgs_console_to_uint(bottomColor[0]) | (zgs_console_to_uint(bottomColor[2]) << 16) |
                (zgs_console_to_uint(bottomColor[1]) << 8);
    x3_njb_color(&builder, bottomRgb | ((u32)frameAlpha << 24));
    x3_njb_vertex_held(&builder, left, y + 0x7270, 0xFFFF00);
    x3_njb_vertex(&builder, (right << 4) + 0x6FF0, y + 0x7270, 0xFFFF00);
    fill = drawEntry->fill;
    if (fill > 0.0f) {
        u32 edgeX = (u32)x3_njb_fixed(((f32)(x + 1) + fill + 1792.0f) * 16.0f);

        x3_njb_end(&builder);
        x3_njb_begin(&builder, X3_NJB_SPRITES, 0);
        x3_njb_color(&builder, fillRgb | (zgs_console_to_uint(fillColor[3]) << 24));
        x3_njb_vertex_held(&builder, left, y + 0x7210, 0xFFFF00);
        x3_njb_vertex(&builder, edgeX, y + 0x7270, 0xFFFF00);
        x3_njb_end(&builder);
        x3_njb_begin(&builder, X3_NJB_LINES, 0);
        x3_njb_color(&builder, topRgb | (zgs_console_to_uint(topColor[3]) << 24));
        x3_njb_vertex_held(&builder, left, y + 0x7220, 0xFFFF00);
        x3_njb_vertex(&builder, edgeX, y + 0x7220, 0xFFFF00);
        x3_njb_end(&builder);
        x3_njb_begin(&builder, X3_NJB_LINES, 0);
        x3_njb_color(&builder, bottomRgb | (zgs_console_to_uint(bottomColor[3]) << 24));
        x3_njb_vertex_held(&builder, left, y + 0x7260, 0xFFFF00);
        x3_njb_vertex(&builder, edgeX, y + 0x7260, 0xFFFF00);
    }
    x3_njb_end(&builder);
}

/* Initialises the action banner block gActionBannerPlanes: frame pieces 0-8 (tint 0x80808080, slots 5-8 in mode 4), the
 * tinted glow pieces 9-17 and the text string slot 18, then clears the clear vector and sets the 256x112 extent. */
void x3_actionBannerInit(void) {
    DrawPlaneBlock *planeBlock;
    f32 zeroConst;

    planeBlock = &x3_gActionBannerPlanes;
    zeroConst = 0.0f;
    planeBlock->posY = zeroConst;
    planeBlock->posX = zeroConst;
    x3_njPlaneInit(&planeBlock->framePieces[0].plane);
    x3_njPlaneInit(&planeBlock->framePieces[1].plane);
    x3_njPlaneInit(&planeBlock->framePieces[2].plane);
    x3_njPlaneInit(&planeBlock->framePieces[3].plane);
    x3_njPlaneInit(&planeBlock->framePieces[4].plane);
    x3_njPlaneInit(&planeBlock->framePieces[5].plane);
    x3_njPlaneSetMode(&planeBlock->framePieces[5].plane, 4);
    x3_njPlaneInit(&planeBlock->framePieces[6].plane);
    x3_njPlaneSetMode(&planeBlock->framePieces[6].plane, 4);
    x3_njPlaneInit(&planeBlock->framePieces[7].plane);
    x3_njPlaneSetMode(&planeBlock->framePieces[7].plane, 4);
    x3_njPlaneInit(&planeBlock->framePieces[8].plane);
    x3_njPlaneSetMode(&planeBlock->framePieces[8].plane, 4);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[0].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[1].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[2].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[3].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[4].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[5].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[6].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[7].plane, 0x80808080);
    x3_njPlaneSetTintWord(&planeBlock->framePieces[8].plane, 0x80808080);
    x3_njPlaneInit(&planeBlock->glowPieces[0].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[0].plane, 153.0f, 153.0f, 153.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[0].plane, 32);
    x3_njPlaneInit(&planeBlock->glowPieces[8].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[8].plane, 153.0f, 153.0f, 153.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[8].plane, 36);
    x3_njPlaneInit(&planeBlock->glowPieces[1].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[1].plane, 204.0f, 204.0f, 204.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[1].plane, 32);
    x3_njPlaneInit(&planeBlock->glowPieces[7].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[7].plane, 204.0f, 204.0f, 204.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[7].plane, 36);
    x3_njPlaneInit(&planeBlock->glowPieces[2].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[2].plane, 255.0f, 255.0f, 255.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[2].plane, 32);
    x3_njPlaneInit(&planeBlock->glowPieces[6].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[6].plane, 255.0f, 255.0f, 255.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[6].plane, 36);
    x3_njPlaneInit(&planeBlock->glowPieces[3].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[3].plane, 255.0f, 255.0f, 255.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[3].plane, 32);
    x3_njPlaneInit(&planeBlock->glowPieces[5].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[5].plane, 255.0f, 255.0f, 255.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[5].plane, 36);
    x3_njPlaneInit(&planeBlock->glowPieces[4].plane);
    x3_njPlaneSetTint(&planeBlock->glowPieces[4].plane, 255.0f, 255.0f, 255.0f);
    x3_njPlaneSetMode(&planeBlock->glowPieces[4].plane, 32);
    x3_njStringReset(&planeBlock->text);
    x3_njStringSetFlags(&planeBlock->text, 0x88C);
    planeBlock->fade[0] = zeroConst;
    planeBlock->fade[1] = zeroConst;
    planeBlock->fade[2] = zeroConst;
    planeBlock->fade[3] = zeroConst;
    planeBlock->stateWord = 0;
    planeBlock->posX = 256.0f;
    planeBlock->posY = 112.0f;
}

/* Sets the text of the action banner block gActionBannerPlanes (gActionBannerLayout): stores it in the line-API string,
 * measures it, sets frameWidth (even text width + 64) and pieceHeight (24 per line), places the frame pieces 0-8 and
 * the glow pieces 9-17 around posX/posY, sets their sizes and tints, and clears the fade values and frame. Does nothing
 * when text is 0. */
void x3_actionBannerSetText(const char *text) {
    if (text != 0) {
        x3_njStringSetLineText((&x3_gActionBannerPlanes.text), text);
        x3_gActionBannerPlanes.frameWidth = x3_njStringLayoutAll(&x3_gActionBannerPlanes.text);
        if (x3_gActionBannerPlanes.frameWidth & 1) {
            x3_gActionBannerPlanes.frameWidth = x3_gActionBannerPlanes.frameWidth - 1;
        }
        x3_gActionBannerPlanes.frameWidth += 0x40;
        x3_gActionBannerPlanes.pieceHeight = x3_gActionBannerPlanes.text.lineCount * 0x18;
        x3_njStringSetPosition((&x3_gActionBannerPlanes.text), x3_gActionBannerPlanes.posX,
                               x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.framePieces[0].plane),
            (((x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f) - 18.0f) + 1.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.framePieces[1].plane),
            (((x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f) - 12.0f) + 1.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.framePieces[2].plane),
            (((x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f) - 6.0f) + 1.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset((&x3_gActionBannerPlanes.framePieces[3].plane),
                            (x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f,
                            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset((&x3_gActionBannerPlanes.framePieces[5].plane),
                            (x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f,
                            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.framePieces[6].plane),
            (((x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f) + 6.0f) - 4.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.framePieces[7].plane),
            (((x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f) + 12.0f) - 4.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.framePieces[8].plane),
            (((x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f) + 18.0f) - 4.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset((&x3_gActionBannerPlanes.framePieces[4].plane),
                            (x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) + 3.0f,
                            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[0].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[1].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[2].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[3].plane), 13.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[5].plane), 13.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[6].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[7].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[8].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.framePieces[4].plane), (f32)(x3_gActionBannerPlanes.frameWidth - 7),
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.glowPieces[0].plane),
            (((x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f) - 18.0f) + 1.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.glowPieces[1].plane),
            (((x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f) - 12.0f) + 1.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.glowPieces[2].plane),
            (((x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f) - 6.0f) + 1.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset((&x3_gActionBannerPlanes.glowPieces[3].plane),
                            (x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 10.0f,
                            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset((&x3_gActionBannerPlanes.glowPieces[5].plane),
                            (x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f,
                            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.glowPieces[6].plane),
            (((x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f) + 6.0f) - 4.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.glowPieces[7].plane),
            (((x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f) + 12.0f) - 4.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset(
            (&x3_gActionBannerPlanes.glowPieces[8].plane),
            (((x3_gActionBannerPlanes.posX + (f32)(x3_gActionBannerPlanes.frameWidth / 2)) - 4.0f) + 18.0f) - 4.0f,
            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetOffset((&x3_gActionBannerPlanes.glowPieces[4].plane),
                            (x3_gActionBannerPlanes.posX - (f32)(x3_gActionBannerPlanes.frameWidth / 2)) + 3.0f,
                            x3_gActionBannerPlanes.posY - 12.0f);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[0].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[1].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[2].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[3].plane), 13.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[5].plane), 13.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[6].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[7].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[8].plane), 16.0f,
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetSize((&x3_gActionBannerPlanes.glowPieces[4].plane), (f32)(x3_gActionBannerPlanes.frameWidth - 7),
                          (f32)x3_gActionBannerPlanes.pieceHeight);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[0].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[1].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[2].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[3].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[4].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[5].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[6].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[7].plane), 0x80808080);
        x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[8].plane), 0x80808080);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[0].plane), 153.0f, 153.0f, 153.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[8].plane), 153.0f, 153.0f, 153.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[1].plane), 204.0f, 204.0f, 204.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[7].plane), 204.0f, 204.0f, 204.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[2].plane), 255.0f, 255.0f, 255.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[6].plane), 255.0f, 255.0f, 255.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[3].plane), 255.0f, 255.0f, 255.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[5].plane), 255.0f, 255.0f, 255.0f);
        x3_njPlaneSetTint((&x3_gActionBannerPlanes.glowPieces[4].plane), 255.0f, 255.0f, 255.0f);
        x3_gActionBannerPlanes.fade[0] = 0.0f;
        x3_gActionBannerPlanes.fade[1] = 0.0f;
        x3_gActionBannerPlanes.fade[2] = 0.0f;
        x3_gActionBannerPlanes.fade[3] = 0.0f;
        x3_gActionBannerPlanes.stateWord = 0;
    }
}

/* Stores the banner colour kind (1, 2 or other) as the first byte of gActionBannerColour. */
void x3_actionBannerSetColour(s32 bannerColour) {
    x3_gActionBannerPlanes.kind = bannerColour;
}

/* Stores the banner icon mode (1, 2 or 3 selects icon 7, 8 or 9) as the first byte of gActionBannerIconBytes. */
void x3_actionBannerSetIcon(s32 bannerIcon) {
    x3_gActionBannerPlanes.mode = bannerIcon;
}

/* Per-frame fade-in of the action banner (gActionBannerFade), run only while its text is set: while frame is
 * below 60, level0 rises to 128, level1-3 follow frame with a 2-frame offset each and clamp to 0..128; then
 * frame advances. Once frame reaches 60 the four levels are cleared and the banner vanishes. */
void x3_actionBannerFadeUpdate(void) {
    if (x3_njStringLayoutAll(&x3_gActionBannerPlanes.text) == 0) {
        return;
    }
    if ((f32)x3_gActionBannerPlanes.stateWord < 60.0f) {
        x3_gActionBannerPlanes.fade[0] = x3_gActionBannerPlanes.fade[0] + 42.666668f;
        if (x3_gActionBannerPlanes.fade[0] > 128.0f) {
            x3_gActionBannerPlanes.fade[0] = 128.0f;
        }
        x3_gActionBannerPlanes.fade[1] = ((((f32)x3_gActionBannerPlanes.stateWord - 3.0f) - 0.0f) + 1.0f) * 64.0f;
        if (x3_gActionBannerPlanes.fade[1] < 0.0f) {
            x3_gActionBannerPlanes.fade[1] = 0.0f;
        }
        if (x3_gActionBannerPlanes.fade[1] > 128.0f) {
            x3_gActionBannerPlanes.fade[1] = 128.0f;
        }
        x3_gActionBannerPlanes.fade[2] = ((((f32)x3_gActionBannerPlanes.stateWord - 3.0f) - 2.0f) + 1.0f) * 64.0f;
        if (x3_gActionBannerPlanes.fade[2] < 0.0f) {
            x3_gActionBannerPlanes.fade[2] = 0.0f;
        }
        if (x3_gActionBannerPlanes.fade[2] > 128.0f) {
            x3_gActionBannerPlanes.fade[2] = 128.0f;
        }
        x3_gActionBannerPlanes.fade[3] = ((((f32)x3_gActionBannerPlanes.stateWord - 3.0f) - 4.0f) + 1.0f) * 64.0f;
        if (x3_gActionBannerPlanes.fade[3] < 0.0f) {
            x3_gActionBannerPlanes.fade[3] = 0.0f;
        }
        if (x3_gActionBannerPlanes.fade[3] > 128.0f) {
            x3_gActionBannerPlanes.fade[3] = 128.0f;
        }
        x3_gActionBannerPlanes.stateWord = x3_gActionBannerPlanes.stateWord + 1;
    } else {
        x3_gActionBannerPlanes.fade[0] = 0.0f;
        x3_gActionBannerPlanes.fade[1] = 0.0f;
        x3_gActionBannerPlanes.fade[2] = 0.0f;
        x3_gActionBannerPlanes.fade[3] = 0.0f;
    }
}

void x3_fontQueueColorState(s32 value);
float x3_xglSin(float angle);

/* Action banner glow: while (&x3_gActionBannerPlanes.text) is set, four passes compute sin(step * pi/6) (step = stage
 * minus 9, 7, 5 or 3, clamped to 0..6) scaled to an alpha byte and write the banner colours of kind 1, 2 or 0/other
 * onto the glow piece pairs 0/8, 1/7, 2/6 and 3/4/5, then njPlaneDrawGlyph runs on glowPieces 0-8 with arguments
 * 0x84-0x86. */
void x3_actionBannerDrawGlow(void) {
    s32 sinStep;
    s32 alpha;

    if (x3_njStringLayoutAll(&x3_gActionBannerPlanes.text) != 0) {
        x3_fontQueueColorState(0x80808080);

        sinStep = (s32)(((f32)x3_gActionBannerPlanes.stateWord - 6.0f) - 3.0f);
        if (sinStep < 0) {
            sinStep = 0;
        }
        if (sinStep >= 7) {
            sinStep = 6;
        }
        alpha = (s32)(x3_xglSin((f32)sinStep * 0.5235987902f) * 128.0f * 0.6f);
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[0].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[8].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[0].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[8].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[0].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[8].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        sinStep = (s32)(((f32)x3_gActionBannerPlanes.stateWord - 4.0f) - 3.0f);
        if (sinStep < 0) {
            sinStep = 0;
        }
        if (sinStep >= 7) {
            sinStep = 6;
        }
        alpha = (s32)(x3_xglSin((f32)sinStep * 0.5235987902f) * 128.0f * 0.8f);
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[1].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[7].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[1].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[7].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[1].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[7].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        sinStep = (s32)(((f32)x3_gActionBannerPlanes.stateWord - 2.0f) - 3.0f);
        if (sinStep < 0) {
            sinStep = 0;
        }
        if (sinStep >= 7) {
            sinStep = 6;
        }
        alpha = (s32)(x3_xglSin((f32)sinStep * 0.5235987902f) * 128.0f);
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[2].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[6].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[2].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[6].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[2].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[6].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        sinStep = (s32)((f32)x3_gActionBannerPlanes.stateWord - 3.0f);
        if (sinStep < 0) {
            sinStep = 0;
        }
        if (sinStep >= 7) {
            sinStep = 6;
        }
        alpha = (s32)(x3_xglSin((f32)sinStep * 0.5235987902f) * 128.0f);
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[3].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[4].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[5].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[3].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[5].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[4].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[3].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[5].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.glowPieces[4].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[0].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[8].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[1].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[7].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[2].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[6].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[3].plane), 0x85, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[5].plane), 0x85, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.glowPieces[4].plane), 0x84, 0);
    }
}

/* Draws the action banner: while (&x3_gActionBannerPlanes.text) is set, colours the frame pieces 0-8 (alpha from
 * fade[3..0], banner colour from kind), sets the header alpha, runs actionBannerDrawGlow and draws the mode icon (mode
 * 1, 2 or 3 = icon 7, 8 or 9) at x = min(posX, posX - (5 - stage) * 30), y = posY - 24. */
void x3_actionBannerDraw(void) {
    s32 alpha;
    HudLabel iconParams;

    if (x3_njStringLayoutAll(&x3_gActionBannerPlanes.text) != 0) {
        x3_fontQueueColorState(0x80808080);

        alpha = (s32)x3_gActionBannerPlanes.fade[3];
        if (0.6f * 0.8f * 128.0f < (f32)alpha) {
            alpha = 61;
        }
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[0].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[8].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[0].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[8].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[0].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[8].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        alpha = (s32)x3_gActionBannerPlanes.fade[2];
        if (0.8f * 0.8f * 128.0f < (f32)alpha) {
            alpha = 81;
        }
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[1].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[7].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[1].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[7].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[1].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[7].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        alpha = (s32)x3_gActionBannerPlanes.fade[1];
        if (0.8f * 128.0f < (f32)alpha) {
            alpha = 102;
        }
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[2].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[6].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[2].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[6].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[2].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[6].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        alpha = (s32)x3_gActionBannerPlanes.fade[0];
        if (102.4f < (f32)alpha) {
            alpha = 102;
        }
        switch (x3_gActionBannerPlanes.kind) {
        case 1:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[3].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[5].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[4].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x453050);
            break;
        case 2:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[3].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[5].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[4].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x544C2C);
            break;
        case 0:
        default:
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[3].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[5].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            x3_njPlaneSetTintWord((&x3_gActionBannerPlanes.framePieces[4].plane),
                                  ((unsigned long long)alpha << 0x18) | 0x2B3A54);
            break;
        }

        x3_njStringSetAlpha(&x3_gActionBannerPlanes.text, (s32)x3_gActionBannerPlanes.fade[0]);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[0].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[8].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[1].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[7].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[2].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[6].plane), 0x86, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[3].plane), 0x85, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[5].plane), 0x85, 0);
        x3_njPlaneDrawGlyph((&x3_gActionBannerPlanes.framePieces[4].plane), 0x84, 0);
        x3_njStringDraw(&x3_gActionBannerPlanes.text);
        x3_actionBannerDrawGlow();

        alpha = (s32)(x3_gActionBannerPlanes.posX - ((5.0f - (f32)x3_gActionBannerPlanes.stateWord) * 30.0f));
        if (x3_gActionBannerPlanes.posX < (f32)alpha) {
            alpha = (s32)x3_gActionBannerPlanes.posX;
        }
        if (x3_gActionBannerPlanes.mode == 1) {
            iconParams.draw.x = alpha;
            iconParams.draw.y = (s32)(x3_gActionBannerPlanes.posY - 24.0f);
            iconParams.draw.planeMode = 0;
            iconParams.draw.fontSize = 18;
            iconParams.draw.level = x3_gActionBannerPlanes.fade[0];
            iconParams.kind = 7;
            x3_hudLabelDraw(&iconParams);
        }
        if (x3_gActionBannerPlanes.mode == 2) {
            iconParams.draw.x = alpha;
            iconParams.draw.y = (s32)(x3_gActionBannerPlanes.posY - 24.0f);
            iconParams.draw.planeMode = 0;
            iconParams.draw.fontSize = 18;
            iconParams.draw.level = x3_gActionBannerPlanes.fade[0];
            iconParams.kind = 8;
            x3_hudLabelDraw(&iconParams);
        }
        if (x3_gActionBannerPlanes.mode == 3) {
            iconParams.draw.x = alpha;
            iconParams.draw.y = (s32)(x3_gActionBannerPlanes.posY - 24.0f);
            iconParams.kind = 9;
            iconParams.draw.level = x3_gActionBannerPlanes.fade[0];
            iconParams.draw.planeMode = 0;
            iconParams.draw.fontSize = 18;
            x3_hudLabelDraw(&iconParams);
        }
    }
}

/* Resets a reserve panel line to zero: position and values, the header string (flags 2060, zoom 14x14) and the
 * three bars. */
void x3_drawObjectReset(DrawObject *drawObject) {
    drawObject->posX = drawObject->posY = 0.0f;
    drawObject->maxBreak = 0;
    drawObject->breakValue = 0;
    drawObject->maxEp = 0;
    drawObject->ep = 0;
    drawObject->maxHp = 0;
    drawObject->hp = 0;
    drawObject->unmodeled_180 = 0;
    x3_njStringReset(&drawObject->stringHeader);
    x3_njStringSetFlags(&drawObject->stringHeader, 2060);
    x3_njStringSetZoom(&drawObject->stringHeader, 14, 14);
    x3_drawEntryReset(&drawObject->leftEntry);
    x3_drawEntryReset(&drawObject->middleEntry);
    x3_drawEntryReset(&drawObject->rightEntry);
}

/* Sets the line position (x, y) and rebuilds its three bars: break (length 54, palette 3) at x + 139,
 * HP (length 65, palette 1) at x + 199 and EP (length 54, palette 2) at x + 270, all on the row y + 13. kept:
 * rowY is assigned inside the first call argument; splitting it out is NOTSTRICT. */
void x3_drawObjectSetPosition(DrawObject *drawObject, f32 x, f32 y) {
    s32 rowY;

    drawObject->posX = x;
    drawObject->posY = y;
    x3_njStringSetPosition(&drawObject->stringHeader, x + 9.0f, y);
    x3_drawEntrySetPosition(&drawObject->leftEntry, (s32)(x + 139.0f), rowY = (s32)(y + 13.0f));
    x3_drawEntrySetLength(&drawObject->leftEntry, 54);
    x3_drawEntrySetFlag(&drawObject->leftEntry, 3);
    x3_drawEntryReset(&drawObject->middleEntry);
    x3_drawEntrySetPosition(&drawObject->middleEntry, (s32)(x + 199.0f), rowY);
    x3_drawEntrySetLength(&drawObject->middleEntry, 65);
    x3_drawEntrySetFlag(&drawObject->middleEntry, 1);
    x3_drawEntryReset(&drawObject->rightEntry);
    x3_drawEntrySetPosition(&drawObject->rightEntry, (s32)(x + 270.0f), rowY);
    x3_drawEntrySetLength(&drawObject->rightEntry, 54);
    x3_drawEntrySetFlag(&drawObject->rightEntry, 2);
}

/* For each of the three bars whose maximum is positive, sets its fill to value / max times its
 * bar length (54, 65, 54), at least 1. */
void x3_drawObjectUpdateScales(DrawObject *drawObject) {
    f32 fill;
    f32 barValue;
    f32 barMax;

    if (drawObject->maxBreak > 0) {
        barValue = (f32)drawObject->breakValue;
        barMax = (f32)drawObject->maxBreak;
        fill = zgs_console_div(barValue, barMax) * 54.0f;
        if (fill < 1.0f) {
            fill = 1.0f;
        }
        if (fill <= 0.0f) {
            fill = 0.0f;
        }
        x3_drawEntrySetScale(&drawObject->leftEntry, (s32)fill);
    }
    if (drawObject->maxHp > 0) {
        barValue = (f32)drawObject->hp;
        barMax = (f32)drawObject->maxHp;
        fill = zgs_console_div(barValue, barMax) * 65.0f;
        if (fill < 1.0f) {
            fill = 1.0f;
        }
        if (fill <= 0.0f) {
            fill = 0.0f;
        }
        x3_drawEntrySetScale(&drawObject->middleEntry, (s32)fill);
    }
    if (drawObject->maxEp > 0) {
        barValue = (f32)drawObject->ep;
        barMax = (f32)drawObject->maxEp;
        fill = zgs_console_div(barValue, barMax) * 54.0f;
        if (fill < 1.0f) {
            fill = 1.0f;
        }
        if (fill <= 0.0f) {
            fill = 0.0f;
        }
        x3_drawEntrySetScale(&drawObject->rightEntry, (s32)fill);
    }
}

void x3_drawEntrySetAlpha(DrawEntry *drawEntry, s32 alpha);
void x3_hudGaugeBarDraw(DrawEntry *drawEntry);
const char *x3_hudTextLookup(s32 index);

/* Draws one reserve panel line: its three bars (break, HP, EP), the three bar labels (hudTextLookup 2, 0 and 1), the
 * digit readouts of hp and ep, and the name string. */
void x3_drawObjectRefresh(DrawObject *drawObject) {
    DrawEntry *leftEntry;
    DrawEntry *middleEntry;
    NjString *stringHeader;
    DrawEntry *rightEntry;
    const char *leftText;
    const char *middleText;
    const char *rightText;

    leftEntry = &drawObject->leftEntry;
    middleEntry = &drawObject->middleEntry;
    stringHeader = &drawObject->stringHeader;
    x3_drawEntrySetAlpha(leftEntry, 0x80);
    rightEntry = &drawObject->rightEntry;
    x3_drawEntrySetAlpha(middleEntry, 0x80);
    x3_drawEntrySetAlpha(rightEntry, 0x80);
    x3_hudGaugeBarDraw(leftEntry);
    x3_hudGaugeBarDraw(middleEntry);
    x3_hudGaugeBarDraw(rightEntry);
    x3_fontQueueColorState(0x80322955);
    leftText = x3_hudTextLookup(2);
    x3_xglFontDrawStringScaled((((s32)drawObject->posX * 0x10) + 0x78A8) & 0xFFF8,
                               (((s32)drawObject->posY * 0x10) + 0x7228) & 0xFFF8, (const s8 *)leftText, 0xD);
    x3_fontQueueColorState(0x80545934);
    middleText = x3_hudTextLookup(0);
    x3_xglFontDrawStringScaled((((s32)drawObject->posX * 0x10) + 0x7C68) & 0xFFF8,
                               (((s32)drawObject->posY * 0x10) + 0x7228) & 0xFFF8, (const s8 *)middleText, 0xD);
    x3_fontQueueColorState(0x80562E2D);
    rightText = x3_hudTextLookup(1);
    x3_xglFontDrawStringScaled((((s32)drawObject->posX * 0x10) + 0x80D8) & 0xFFF8,
                               (((s32)drawObject->posY * 0x10) + 0x7228) & 0xFFF8, (const s8 *)rightText, 0xD);
    x3_fontQueueColorState(0x80808080);
    x3_xglFontDrawDigits((((s32)drawObject->posX * 0x10) + 0x8058) & 0xFFF8,
                         (((s32)drawObject->posY * 0x10) + 0x7208) & 0xFFF8, drawObject->hp, 0xF);
    x3_xglFontDrawDigits((((s32)drawObject->posX * 0x10) + 0x8418) & 0xFFF8,
                         (((s32)drawObject->posY * 0x10) + 0x7208) & 0xFFF8, drawObject->ep, 0xF);
    x3_njStringSetLineText(stringHeader, drawObject->nameText);
    x3_njStringDraw(stringHeader);
}

#define gDrawObjectRegistry x3_gNjPlaneRegistryStorage

/* Sets the name text of reserve panel line drawObjectIndex and marks it active; a zero name marks it inactive. */
void x3_reservePanelSetName(s32 drawObjectIndex, const char *nameText) {
    if (nameText != 0) {
        gDrawObjectRegistry.drawObjects[drawObjectIndex].nameText = nameText;
        gDrawObjectRegistry.drawObjectActive[drawObjectIndex] = 1;
    } else {
        gDrawObjectRegistry.drawObjectActive[drawObjectIndex] = 0;
    }
}

/* Sets the HP and maximum HP of reserve panel line drawTableIndex. The original reached them through views that started
 * inside the line (offsets 0x168 to 0x17C), the port names the members. */
void x3_reservePanelSetHp(s32 drawTableIndex, s32 pairFirst, s32 pairSecond) {
    gDrawObjectRegistry.drawObjects[drawTableIndex].hp = pairFirst;
    gDrawObjectRegistry.drawObjects[drawTableIndex].maxHp = pairSecond;
}

/* Sets the EP and maximum EP of reserve panel line drawTableIndex. */
void x3_reservePanelSetEp(s32 drawTableIndex, s32 pairFirst, s32 pairSecond) {
    gDrawObjectRegistry.drawObjects[drawTableIndex].ep = pairFirst;
    gDrawObjectRegistry.drawObjects[drawTableIndex].maxEp = pairSecond;
}

/* Sets the break amount and maximum break of reserve panel line drawTableIndex. */
void x3_reservePanelSetBreak(s32 drawTableIndex, s32 pairFirst, s32 pairSecond) {
    gDrawObjectRegistry.drawObjects[drawTableIndex].breakValue = pairFirst;
    gDrawObjectRegistry.drawObjects[drawTableIndex].maxBreak = pairSecond;
}

/* Resets the four reserve panel lines and clears the panel offsets. */
void x3_reservePanelReset(void) {
    s32 drawObjectSlot;

    for (drawObjectSlot = 0; drawObjectSlot < 4; drawObjectSlot++) {
        x3_drawObjectReset(&gDrawObjectRegistry.drawObjects[drawObjectSlot]);
    }
    gDrawObjectRegistry.reserveOffsetX = gDrawObjectRegistry.reserveOffsetY = 0.0f;
}

void x3_commandListClearStatusLatch(void);
void x3_commandListModeBAppendEntry(PackCall *call);

/* Per frame: clears the status latch, then for every active reserve panel line packs (index, name text) into a call,
 * sends it through commandListModeBAppendEntry and updates its bar fills with drawObjectUpdateScales. */
void x3_reservePanelUpdate(void) {
    PackCall drawCall;
    s32 drawObjectSlot;

    x3_commandListClearStatusLatch();
    for (drawObjectSlot = 0; drawObjectSlot < 4; drawObjectSlot++) {
        if (gDrawObjectRegistry.drawObjectActive[drawObjectSlot] != 0) {
            drawCall.text = gDrawObjectRegistry.drawObjects[drawObjectSlot].nameText;
            drawCall.sheetText = 0;
            drawCall.w8 = 0;
            drawCall.w12 = 0;
            drawCall.w16 = 0;
            drawCall.index = drawObjectSlot;
            x3_commandListModeBAppendEntry(&drawCall);
            x3_drawObjectUpdateScales(&gDrawObjectRegistry.drawObjects[drawObjectSlot]);
        }
    }
}
