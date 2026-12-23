#include "common.h"

#include "shared.h"
#include "vu0_macro.h"
#include "main/xgl_2.h"
#include "main/xgl_camera.h"
#include "main/xgl_render.h"
#include "main/cur_matrix_asm.h"
#include "main/cameraActor.h"
#include "main/fontQueue.h"
#include "main/menuStatusWindows.h"
#include "main/equipSkill.h"
#include "main/skillBoardDraw.h"
#include "main/xgl_thread.h"
#include "x3_ui2d.h"

#include "main/xglFontEscape.h"
/* Port: the board is drawn on the 2D interface (x3_ui2d.h). The original wrote the drawing registers of each step
 * into the direct queue: the texture of the glyph atlas, the picture of the cells, the blend, the tests, the clamp
 * and the vertices. The same values are set on the 2D state here and each primitive is drawn at once. The skill board
 * view is the CameraActor of the menu (cameraActor.h): the earlier partial views of it are gone. */

void x3_xglFontSetAlphaScale(s32 alphaScale);
s32 x3_xglFontScaleColorAlpha(u32 color);

/* The pixel format number of the atlas texture of the glyphs (8 bit with a palette) and of the cell page (32 bit). */
#define SKILL_BOARD_PSMT8 0x13
#define SKILL_BOARD_PSMCT32 0
/* The blocks of the glyph atlas in texture memory: its page, as the font code binds it. */
#define SKILL_BOARD_ATLAS_BASE ((unsigned int)x3_gRenderStateBlock.texture_base << 5)

/* Pass drawPass (0: pages 0 and 1, 1: pages 2 and 3) of the skill board: renders the skill cells of two pages into the
 * offscreen page (the work page of the render state), one cell per slot cell of the two slot modes. The picture is
 * drawn into that page and then back into the page of the frame. */
void x3_skillBoardCellsRender(CameraActor *board, s32 drawPass) {
    ScreenPoint cursor;
    s32 slotMode;
    s32 passIndex;
    s32 cellIndex;
    s32 cellsDrawn;
    s32 slotCellCount;
    s32 isPassCell;
    s32 slotSource;
    s32 slotCellIndex;

    slotMode = drawPass != 0 ? 2 : 0;
    x3_fontQueueFrameBuffer(x3_gRenderStateBlock.work_buffer_base, 0);
    x3_fontQueueSpriteReset();
    x3_xglFontSetAlphaScale(128);
    x3_fontQueueColorState(0x80808080);
    /* The glyph atlas, with the palette at the same place. */
    x3_ui2d_texture(SKILL_BOARD_ATLAS_BASE, 16, SKILL_BOARD_PSMT8, SKILL_BOARD_ATLAS_BASE, 1, 0);
    cursor.x = 0x73F8;
    cursor.y = 0x7478;
    cellsDrawn = 0;
    for (passIndex = 0; passIndex < 2; passIndex++, slotMode++) {
        slotCellCount = x3_slotKindFromMode(board->character, slotMode);
        for (cellIndex = 0; cellIndex < slotCellCount; cellIndex++) {
            if (drawPass == 0 || cellIndex != 0) {
                slotSource = board->character;
                slotCellIndex = slotMode * 8 + cellIndex;
                isPassCell = 0;
                if (board->page == slotMode) {
                    isPassCell = board->row == cellIndex;
                }
                x3_skillBoardCellDraw(&cursor, slotSource, slotCellIndex, isPassCell | (board->cursorLit * 2));
            }
            cellsDrawn++;
            cursor.x += 0x800;
            if ((cellsDrawn & 3) == 0) {
                cursor.x = 0x73F8;
                cursor.y += 0x500;
            }
        }
    }
    x3_fontQueueDisplayFrameBuffer();
}

/* The cell quad is cut into this many columns and rows. The console interpolated the texture with the perspective of
 * each pixel. The 2D interface interpolates it in the plane of the picture, so the quad is projected from a grid of
 * points whose texture positions are exact in the quad's own plane. */
#define SKILL_CELL_COLUMNS 8
#define SKILL_CELL_ROWS 4
/* Size of the cell picture in the offscreen page, in texels. */
#define SKILL_CELL_TEXELS_WIDE 128
#define SKILL_CELL_TEXELS_HIGH 80

/* Draws one skill cell as a perspective quad: the 128x80 texels at (texelU, texelV) of the offscreen cell page, grey
 * level as its colour; the whole quad is dropped when any corner is clipped. */
void x3_skillBoardCellQuadDraw(const Vector4 *position, s32 texelU, s32 texelV, s32 grayLevel) {
    Vector4 corner[4];
    ScreenVector4 screen[4];
    ScreenVector4 grid[SKILL_CELL_ROWS + 1][SKILL_CELL_COLUMNS + 1];
    Vector4 point;
    X3DrawVertex vertices[4];
    X3DrawVertex triangles[SKILL_CELL_ROWS * SKILL_CELL_COLUMNS * 6];
    s32 triangleVerts = 0;
    s32 column;
    s32 row;
    u32 rgba;

    corner[0].x = position->x - 1.6f;
    corner[0].y = position->y + 1.0f;
    corner[0].z = position->z;
    corner[0].w = position->w;
    corner[1].x = position->x + 1.6f;
    corner[1].y = position->y + 1.0f;
    corner[1].z = position->z;
    corner[1].w = position->w;
    corner[2].x = position->x + 1.6f;
    corner[2].y = position->y - 1.0f;
    corner[2].z = position->z;
    corner[2].w = position->w;
    corner[3].x = position->x - 1.6f;
    corner[3].y = position->y - 1.0f;
    corner[3].z = position->z;
    corner[3].w = position->w;
    if (x3__CurRotTransPersClipScreen(&screen[0], &corner[0]) != 0) {
        return;
    }
    if (x3__CurRotTransPersClipScreen(&screen[1], &corner[1]) != 0) {
        return;
    }
    if (x3__CurRotTransPersClipScreen(&screen[2], &corner[2]) != 0) {
        return;
    }
    if (x3__CurRotTransPersClipScreen(&screen[3], &corner[3]) != 0) {
        return;
    }
    rgba = (u32)x3_xglFontScaleColorAlpha((u32)grayLevel | ((u32)grayLevel << 16) | ((u32)grayLevel << 8) | 0x80000000u);
    /* The clamp to the cell's rectangle of the page. */
    x3_ui2d_clamp(2, 2, texelU, texelU + SKILL_CELL_TEXELS_WIDE - 1, texelV, texelV + SKILL_CELL_TEXELS_HIGH - 1);
    for (row = 0; row <= SKILL_CELL_ROWS; row++) {
        for (column = 0; column <= SKILL_CELL_COLUMNS; column++) {
            if ((row == 0 || row == SKILL_CELL_ROWS) && (column == 0 || column == SKILL_CELL_COLUMNS)) {
                grid[row][column] = screen[row == 0 ? (column == 0 ? 0 : 1) : (column == 0 ? 3 : 2)];
                continue;
            }
            point.x = corner[0].x + (corner[1].x - corner[0].x) * column / SKILL_CELL_COLUMNS;
            point.y = corner[0].y + (corner[3].y - corner[0].y) * row / SKILL_CELL_ROWS;
            point.z = corner[0].z;
            point.w = corner[0].w;
            if (x3__CurRotTransPersClipScreen(&grid[row][column], &point) != 0) {
                grid[row][column].w = 0.0f;
            }
        }
    }
    for (row = 0; row < SKILL_CELL_ROWS; row++) {
        for (column = 0; column < SKILL_CELL_COLUMNS; column++) {
            /* The four corners of the piece in the order of the original's fan: top left, top right, bottom right,
               bottom left. */
            const ScreenVector4 *pieceCorner[4] = {&grid[row][column], &grid[row][column + 1],
                                                  &grid[row + 1][column + 1], &grid[row + 1][column]};
            s32 cornerIndex;
            s32 valid = 1;

            for (cornerIndex = 0; cornerIndex < 4; cornerIndex++) {
                static const s32 offsetColumn[4] = {0, 1, 1, 0};
                static const s32 offsetRow[4] = {0, 0, 1, 1};
                s32 u = texelU * 16 + SKILL_CELL_TEXELS_WIDE * 16 * (column + offsetColumn[cornerIndex]) / SKILL_CELL_COLUMNS;
                s32 v = texelV * 16 + SKILL_CELL_TEXELS_HIGH * 16 * (row + offsetRow[cornerIndex]) / SKILL_CELL_ROWS;

                if (pieceCorner[cornerIndex]->w == 0.0f) {
                    valid = 0;
                }
                vertices[cornerIndex].x = pieceCorner[cornerIndex]->x;
                vertices[cornerIndex].y = pieceCorner[cornerIndex]->y;
                vertices[cornerIndex].z = (u32)pieceCorner[cornerIndex]->z;
                vertices[cornerIndex].rgba = rgba;
                vertices[cornerIndex].u = u;
                vertices[cornerIndex].v = v;
            }
            if (valid) {
                triangles[triangleVerts++] = vertices[0];
                triangles[triangleVerts++] = vertices[1];
                triangles[triangleVerts++] = vertices[2];
                triangles[triangleVerts++] = vertices[0];
                triangles[triangleVerts++] = vertices[2];
                triangles[triangleVerts++] = vertices[3];
            }
        }
    }
    if (triangleVerts > 0) {
        x3_ui2d_draw(X3_DRAW_TRIANGLES, X3_UI2D_GOURAUD | X3_UI2D_TEXTURED | X3_UI2D_BLEND, triangles, triangleVerts);
    }
}

/* One line of two projected ends: the colour, then the two points (the offsets move both on the picture). */
#define DRAW_LINE(points, offsetX, offsetY, lineColour)                                                                      \
    {                                                                                                                  \
        X3DrawVertex lineVertices[2];                                                                                  \
        int lineEnd;                                                                                                   \
                                                                                                                       \
        for (lineEnd = 0; lineEnd < 2; lineEnd++) {                                                                    \
            lineVertices[lineEnd].x = ((points)[lineEnd].x offsetX) & 0xFFFF;                                          \
            lineVertices[lineEnd].y = ((points)[lineEnd].y offsetY) & 0xFFFF;                                          \
            lineVertices[lineEnd].z = (u32)(points)[lineEnd].z;                                                        \
            lineVertices[lineEnd].rgba = (u32)(lineColour);                                                                  \
            lineVertices[lineEnd].u = 0;                                                                               \
            lineVertices[lineEnd].v = 0;                                                                               \
        }                                                                                                              \
        x3_ui2d_draw(X3_DRAW_LINES, X3_UI2D_BLEND, lineVertices, 2);                                                   \
    }

typedef union LineStep {
    int value;
    float unknownFloat;
} LineStep;

/* Draws a line between two projected ends, with fading copies every 8 units on horizontal and vertical lines (the glow
 * of the board lines); slanted lines get none. */
void x3_skillBoardLineSegmentDraw(Vector4 *ends, u32 rgba, int stepDirMask) {
    ScreenVector4 screen[2];
    LineStep stepX[2];
    LineStep stepY[2];
    int i;
    int distance;
    int alpha;

    stepX[0].value = stepX[1].value = stepY[0].value = stepY[1].value = 0;
    if (ends[0].x > ends[1].x) {
        if (stepDirMask & 2) {
            stepX[0].value = -1;
        }
        if (stepDirMask & 1) {
            stepX[1].value = 1;
        }
    }
    if (ends[0].x < ends[1].x) {
        if (stepDirMask & 1) {
            stepX[0].value = 1;
        }
        if (stepDirMask & 2) {
            stepX[1].value = -1;
        }
    }
    if (ends[0].y > ends[1].y) {
        if (stepDirMask & 8) {
            stepY[0].value = -1;
        }
        if (stepDirMask & 4) {
            stepY[1].value = 1;
        }
    }
    if (ends[0].y < ends[1].y) {
        if (stepDirMask & 4) {
            stepY[0].value = 1;
        }
        if (stepDirMask & 8) {
            stepY[1].value = -1;
        }
    }
    for (i = 0; i < 2; i++) {
        ends[i].x += stepX[i].value * 0.8f;
        ends[i].y += stepY[i].value * 0.8f;
    }
    if (x3__CurRotTransPersClipScreen(&screen[0], &ends[0])) {
        return;
    }
    if (x3__CurRotTransPersClipScreen(&screen[1], &ends[1])) {
        return;
    }
    alpha = rgba >> 24;
    DRAW_LINE(screen, , , rgba);
    rgba &= 0xFFFFFF;
    distance = 8;
    for (i = 0; i < 7; i++) {
        alpha >>= 1;
        if (ends[0].y == ends[1].y) {
            DRAW_LINE(screen, , +distance, rgba | (alpha << 24));
            DRAW_LINE(screen, , -distance, rgba | (alpha << 24));
        }
        if (ends[0].x == ends[1].x) {
            DRAW_LINE(screen, +distance, , rgba | (alpha << 24));
            DRAW_LINE(screen, -distance, , rgba | (alpha << 24));
        }
        distance += 8;
    }
}

/* Draws one connecting line (or its mirrored pair) between two cells of the skill board, with the alpha of the row.
   fromPageRow and toPageRow are { page, row } pairs. */
void x3_skillBoardGridSegmentDraw(CameraActor *board, int *fromPageRow, int *toPageRow, int rowAlpha) {
    Vector4 corners[2];
    Vector4 mirror[2];
    int stepDirMask;
    int highlight;
    int modulateLevel;
    u32 rgbaAlpha;
    int rgbaq;
    float midY;
    Vector4 *secondCorner;
    int isLastRow;

    stepDirMask = 3;
    x3_skillBoardCellPosition(&corners[0], fromPageRow[0], toPageRow[0]);
    secondCorner = &corners[1];
    x3_skillBoardCellPosition(secondCorner, fromPageRow[1], toPageRow[1]);
    isLastRow = (toPageRow[1] == 7);
    highlight = x3_skillBoardRowAvailable(board->character, fromPageRow[1], toPageRow[1]);
    if (!isLastRow) {
        if (toPageRow[0] == 0) {
            stepDirMask = 1;
            corners[1].y = corners[0].y;
        }
    }
    modulateLevel = (highlight != 0) ? 160 : 32;
    rgbaAlpha = (u32)x3_xglFontScaleAlpha(x3_colorModulateByte(modulateLevel, rowAlpha));
    if (fromPageRow[0] != 0) {
        rgbaq = (int)(((u64)rgbaAlpha << 24) | 0x7F285D);
    } else {
        rgbaq = (int)(((u64)rgbaAlpha << 24) | 0x5D317F);
    }
    if (toPageRow[1] == 7) {
        rgbaq = (int)(((u64)rgbaAlpha << 24) | 0x73665C);
    }
    if (toPageRow[0] == toPageRow[1]) {
        mirror[0] = corners[0];
        mirror[1] = *secondCorner;
        midY = (mirror[0].y + mirror[1].y) * 0.5f;
        mirror[1].y = midY;
        if (midY < mirror[0].y) {
            stepDirMask |= 8;
        } else {
            stepDirMask |= 4;
        }
        x3_skillBoardLineSegmentDraw(mirror, rgbaq, stepDirMask);
    } else {
        x3_skillBoardLineSegmentDraw(corners, rgbaq, stepDirMask);
    }
}

/* Alpha of one grid cell: 0x80 unless the row is 7. On row 7 it is closedAlpha, except when the last-row node test
   passes: then the second stepped value of the board decides (below 0x400 closedAlpha, below 0xC00
   (0x1400 - value) >> 4, else 0x80) when the page matches the board's page, and 0x80 otherwise. */
static inline int gridCellAlpha(CameraActor *record, int page, int row, int closedAlpha) {
    int alpha = 0x80;

    if (row == 7) {
        if (x3_skillBoardLastRowNodeTest(record->character, page)) {
            alpha = record->steppedValues[1].level;
            if (page == record->page) {
                if (alpha < 0x400) {
                    alpha = closedAlpha;
                } else if (alpha < 0xC00) {
                    alpha = (0x1400 - alpha) >> 4;
                } else {
                    alpha = 0x80;
                }
            } else {
                alpha = 0x80;
            }
        } else {
            alpha = closedAlpha;
        }
    }
    return alpha;
}

/* Pass pass of the skill board on screen: sets up the camera and the 2D state, draws the connecting lines (pass 0 only)
 * and then the cell quads. */
void x3_skillBoardGridDraw(CameraActor *record, int pass) {
    XglCamera *camera;
    int fromPageRow[2];
    int toPageRow[2];
    Vector4 position;
    int slotPairRound;
    int slot;
    int row;
    int rowCount;
    int alpha;
    int cellIndex;
    int fontAlpha;

    camera = x3_xglStudioGetCamera2(1);
    x3__CurMatrixSet(&camera->volume[0].viewMatrix);
    x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
    /* The depth test always passes and depth is not written. */
    x3_ui2d_test(0, 0, 0, 0, 0, 0, 1, 1);
    x3_ui2d_depth_write(0);
    /* The cell page of the work page as the texture: 512 wide, 32 bit, linear sampling. */
    x3_ui2d_texture((unsigned int)x3_gRenderStateBlock.work_buffer_base << 5, 8, SKILL_BOARD_PSMCT32, 0, 1, 0);
    x3_ui2d_filter(1);
    fontAlpha = x3_xglFontGetAlphaScale() & 0xFF;
    /* Source alpha times the source plus the picture, with the font's alpha scale as the fixed value. */
    x3_ui2d_blend(0, 2, 0, 1, fontAlpha);
    if (!pass) {
        toPageRow[0] = toPageRow[1] = 1;
        fromPageRow[0] = 0;
        fromPageRow[1] = 1;
        slot = 0;
        x3_skillBoardGridSegmentDraw(record, fromPageRow, toPageRow, 0x80);
        fromPageRow[0] = 1;
        fromPageRow[1] = 0;
        x3_skillBoardGridSegmentDraw(record, fromPageRow, toPageRow, 0x80);
        for (slotPairRound = 0; slotPairRound < 2; slotPairRound++, slot++) {
            fromPageRow[0] = fromPageRow[1] = slot;
            for (row = 2, rowCount = x3_slotKindFromMode(record->character, slot); row < rowCount; row++) {
                toPageRow[0] = row - 1;
                toPageRow[1] = row;
                alpha = gridCellAlpha(record, slot, row, 0x20);
                x3_skillBoardGridSegmentDraw(record, fromPageRow, toPageRow, alpha);
            }
            if (!(slot & 1)) {
                toPageRow[0] = 0;
                toPageRow[1] = 1;
                x3_skillBoardGridSegmentDraw(record, fromPageRow, toPageRow, 0x80);
            }
        }
    }
    slot = pass ? 2 : 0;
    fontAlpha = x3_xglFontGetAlphaScale() & 0xFF;
    /* The cells blend with the fixed value as the alpha. */
    x3_ui2d_blend(0, 2, 2, 1, fontAlpha);
    cellIndex = 0;
    for (slotPairRound = 0; slotPairRound < 2; slotPairRound++, slot++) {
        for (row = 0, rowCount = x3_slotKindFromMode(record->character, slot); row < rowCount; row++, cellIndex++) {
            int isOuterSlot = slot < 2;

            if (row >= 7 && !isOuterSlot) {
                continue;
            }
            if (row == 0 && slot > 0) {
                continue;
            }
            x3_skillBoardCellPosition(&position, slot, row);
            alpha = gridCellAlpha(record, slot, row, 0x14);
            if (x3_skillBoardRowVisible(record->character, slot, row)) {
                x3_skillBoardCellQuadDraw(&position, (cellIndex & 3) * 128, (cellIndex >> 2) * 80, alpha);
            }
        }
    }
    x3_ui2d_blend(0, 1, 0, 1, 0);
}

void x3_xglVectorLength(float *destination, const Vector4 *vector);

/* One spring step of a point toward its anchor: the scaled offset to the anchor, then a 0.998 Verlet update from
 * previous. */
void x3_skillBoardSpringStep(Vector4 *point, Vector4 *previous, const Vector4 *anchor, float scale) {
    DoublewordAlignedVector4 toAnchor;
    float length;

    Vu0SubVectorXYZ(&toAnchor, anchor, point);
    x3_xglVectorLength(&length, &toAnchor);
    if (length > 0.002f) {
        toAnchor.x *= scale;
        toAnchor.y *= scale;
        toAnchor.z *= scale;
    } else {
        toAnchor = x3_gDefaultSpringOffset;
    }
    point->x += toAnchor.x;
    point->y += toAnchor.y;
    point->z += toAnchor.z;
    point->x += (point->x - previous->x) * 0.998f;
    point->y += (point->y - previous->y) * 0.998f;
    point->z += (point->z - previous->z) * 0.998f;
    *previous = *point;
}

/* Sets the anchor of the skill board camera (the fixed overview point, or the position of the selected cell) and steps
 * the studio camera travel position and rotation toward it. The camera actor keeps four vectors: the earlier position
 * the position steps from, the anchor (the target position), the earlier rotation and the rotation offset (the target
 * rotation). They are the first four vectors of CameraActor in that order. */
void x3_skillBoardAnchorUpdate(CameraActor *record) {
    XglCamera *camera;
    Vector4 *previousPosition = &record->position.vector;
    Vector4 *anchor = &record->previousPosition.vector;
    Vector4 *previousRotation = &record->rotation.vector;
    Vector4 *offset = &record->previousRotation.vector;
    Vector4 sample;
    float scale;

    camera = x3_xglStudioGetCamera2(1);
    if (record->nodeListHidden != 0) {
        anchor->x = 14.0f;
        anchor->y = -16.0f;
        anchor->z = 31.0f;
        offset->x = 0.5f;
    } else {
        x3_skillBoardCellPosition(&sample, record->page, record->row);
        anchor->x = sample.x;
        anchor->y = sample.y - 1.0f;
        anchor->z = 16.0f;
        offset->x = 0.0f;
    }
    offset->y = 0.0f;
    offset->z = 0.0f;
    scale = 0.03f;
    x3_skillBoardSpringStep(&camera->travel.position, previousPosition, anchor, scale);
    x3_skillBoardSpringStep(&camera->travel.rotation, previousRotation, offset, scale);
}

/* PORT: previous and current logic-frame camera 1 spring pose for smooth interpolation at 120+ fps. */
static Vector4 sSkillCamPrevPos;
static Vector4 sSkillCamPrevRot;
static Vector4 sSkillCamCurPos;
static Vector4 sSkillCamCurRot;
static uint64_t sSkillCamLogic = ~(uint64_t)0;

/* Draws the skill board of the main menu: both passes (cells into the offscreen page, then the lines and quads),
 * keeping the alpha scale saved around the cell renders. */
void x3_skillBoardDrawPasses(CameraActor *board) {
    s32 savedAlphaScale;
    XglCamera *camera;
    XglCamera savedCamera;
    int restoredCamera = 0;

    savedAlphaScale = x3_xglFontGetAlphaScale();
    camera = x3_xglStudioGetCamera2(1);
    /* PORT: advance the skill board camera spring once per logic frame and interpolate camera 1 smoothly across
     * rendered sub-frames without mutating studioMovedPose or the logical camera state. */
    if (!x3_StepDrawRun) {
        if (zstep_active() && camera != 0) {
            sSkillCamPrevPos = camera->travel.position;
            sSkillCamPrevRot = camera->travel.rotation;
        }
        x3_skillBoardAnchorUpdate(board);
        if (zstep_active() && camera != 0) {
            sSkillCamCurPos = camera->travel.position;
            sSkillCamCurRot = camera->travel.rotation;
            sSkillCamLogic = x3_xglStepPictureLogicFrame();
        }
    }
    if (zstep_active() && camera != 0 && sSkillCamLogic == x3_xglStepPictureLogicFrame()) {
        const float r = x3_StepShown >= 1.0f ? 1.0f : x3_StepShown;
        XglCamera tempCam;

        savedCamera = *camera;
        tempCam = savedCamera;
        tempCam.travel.position.x = sSkillCamPrevPos.x + (sSkillCamCurPos.x - sSkillCamPrevPos.x) * r;
        tempCam.travel.position.y = sSkillCamPrevPos.y + (sSkillCamCurPos.y - sSkillCamPrevPos.y) * r;
        tempCam.travel.position.z = sSkillCamPrevPos.z + (sSkillCamCurPos.z - sSkillCamPrevPos.z) * r;
        tempCam.travel.rotation.x = sSkillCamPrevRot.x + (sSkillCamCurRot.x - sSkillCamPrevRot.x) * r;
        tempCam.travel.rotation.y = sSkillCamPrevRot.y + (sSkillCamCurRot.y - sSkillCamPrevRot.y) * r;
        tempCam.travel.rotation.z = sSkillCamPrevRot.z + (sSkillCamCurRot.z - sSkillCamPrevRot.z) * r;
        x3_xglCameraMove(&tempCam);
        *camera = tempCam;
        restoredCamera = 1;
    }
    x3_skillBoardCellsRender(board, 0);
    x3_xglFontSetAlphaScale(savedAlphaScale);
    x3_skillBoardGridDraw(board, 0);
    x3_skillBoardCellsRender(board, 1);
    x3_xglFontSetAlphaScale(savedAlphaScale);
    x3_skillBoardGridDraw(board, 1);
    if (restoredCamera) {
        *camera = savedCamera;
    }
    x3_fontQueueSpriteBlack();
}
