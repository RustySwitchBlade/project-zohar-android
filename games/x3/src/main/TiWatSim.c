#include "common.h"
#include "shared.h"
/* Row-major 4x4 float matrix. */
#include "main/TiWatSim.h"
#include "main/xgl_2.h"

unsigned short x3_xglSRand(void);
void x3_xglVectorMulMat(Vector4 *destination, Matrix4 matrix, const Vector4 *vector);
void x3_tiWatSimStepRain(TiWatSimItem *waterGrid);
void x3_tiWatSimRandomizeItem(TiWatSimItem *waterGrid, int heightRange);
void x3_tiWatSimDisturbAll(TiWaterSub *waterSub, Vector4 *pPos);
void x3_tiWatSimStoreSourcePos(const Vector4 *position);

#include "quadword.h"

#include "main/xgl_pad.h"
extern int x3_tiWatSimRainCountdown;

/* Rain countdown: a new drop lands 10 to 29 updates after the previous one. */
#define TIWATSIM_RAIN_MIN_WAIT 10
#define TIWATSIM_RAIN_WAIT_SPREAD 20

void x3_assertFailed(const char *message, const char *file, int line);

#define NULL ((void *)0)

extern Vector4 x3_tiWatSimSourcePos;
extern Vector4 x3_tiWatSimSecondSourcePos;
extern PadRecord x3_PadData[];
static u32 tiWatSimCursorRow;
static u32 tiWatSimCursorCol;

/* Water cursor: the held L2 button moves the cursor cell (random cell on press, otherwise one cell per d-pad step
 * within the interior) and lowers that cell of height buffer A by drop_amount. */
void x3_tiWatSimDropAtCursor(TiWatSimItem *waterGrid) {
    u32 cell_index;

    if (!(x3_PadData[0].held & 0x100)) {
        return;
    }
    if (x3_PadData[0].pressed & 0x100) {
        do {
            tiWatSimCursorRow = x3_xglSRand() % (waterGrid->rows - 1);
        } while (tiWatSimCursorRow == 0);
        do {
            tiWatSimCursorCol = x3_xglSRand() % (waterGrid->cols - 1);
        } while (tiWatSimCursorCol == 0);
    } else {
        /* kept: the pointer locals decide the emitted store order (STRICT). */
        if (x3_PadData[0].held & 0x2000) {
            u32 *colCursor = &tiWatSimCursorCol;

            if (tiWatSimCursorCol < waterGrid->cols - 2) {
                *colCursor = ++tiWatSimCursorCol;
            }
        }
        if (x3_PadData[0].held & 0x8000) {
            u32 *colCursor = &tiWatSimCursorCol;

            if (tiWatSimCursorCol >= 2) {
                *colCursor = --tiWatSimCursorCol;
            }
        }
        if (x3_PadData[0].held & 0x4000) {
            u32 *rowCursor = &tiWatSimCursorRow;

            if (tiWatSimCursorRow < waterGrid->rows - 2) {
                *rowCursor = ++tiWatSimCursorRow;
            }
        }
        if (x3_PadData[0].held & 0x1000) {
            u32 *rowCursor = &tiWatSimCursorRow;

            if (tiWatSimCursorRow >= 2) {
                *rowCursor = --tiWatSimCursorRow;
            }
        }
    }
    cell_index = tiWatSimCursorRow * waterGrid->cols + tiWatSimCursorCol;
    TI_WAT_HEIGHT_A(waterGrid)[cell_index] = TI_WAT_HEIGHT_A(waterGrid)[cell_index] - waterGrid->drop_amount;
}

/* Normal of each interior cell from the height differences of buffer B, scaled by the cell spacing. */
void x3_tiWatSimComputeNormals(TiWatSimItem *waterGrid) {
    Vector4 *normals = (Vector4 *)(TI_WAT_BLOCK(waterGrid) + waterGrid->normals_offset);
    const float *heightB = TI_WAT_HEIGHT_B(waterGrid);
    u32 cols = waterGrid->cols;
    u32 rows = waterGrid->rows;
    float dy = waterGrid->cell_spacing + waterGrid->cell_spacing;
    float dy2 = dy * dy;
    u32 x;
    u32 y;

    for (y = 1; y < rows - 1; y++) {
        u32 row = y * cols;

        for (x = 1; x < cols - 1; x++) {
            u32 cellIndex = row + x;
            float dx = heightB[cellIndex - 1] - heightB[cellIndex + 1];
            float dz = heightB[cellIndex - cols] - heightB[cellIndex + cols];
            float length_squared = dx * dx + dy2 + dz * dz;
            float inverse = zgs_console_div(1.0f, length_squared);

            normals[cellIndex].x = dx * inverse;
            normals[cellIndex].y = dy * inverse;
            normals[cellIndex].z = dz * inverse;
        }
    }
}

/* Rain: when the countdown is zero, one interior cell of the waterGrid loses drop_amount * 4.0f and
 * the countdown is set again. */
void x3_tiWatSimStepRain(TiWatSimItem *waterGrid) {
    int col;
    int row;

    if (x3_tiWatSimRainCountdown == 0) {
        col = x3_xglSRand() % waterGrid->cols;
        row = x3_xglSRand() % waterGrid->rows;
        if (col != 0 && row != 0 && col != waterGrid->cols - 1 && row != waterGrid->rows - 1) {
            TI_WAT_HEIGHT_A(waterGrid)[row * waterGrid->cols + col] -= waterGrid->drop_amount * 4.0f;
        }
        x3_tiWatSimRainCountdown = x3_xglSRand() % TIWATSIM_RAIN_WAIT_SPREAD + TIWATSIM_RAIN_MIN_WAIT;
    }
    x3_tiWatSimRainCountdown--;
}

/* Pushes the height buffer down at the grid cell under pPos: the cell loses drop_amount, its four neighbours half of
 * it. */
void x3_tiWatSimDisturbAt(TiWatSimItem *waterGrid, Vector4 *pPos) {
    Vector4 pos;
    float neighbourDrop;
    float *mask;
    int col;
    int row;
    int cellIndex;

    neighbourDrop = waterGrid->drop_amount * 0.5f;
    mask = (float *)(TI_WAT_BLOCK(waterGrid) + waterGrid->mask_offset);
    if (waterGrid == NULL) {
        x3_assertFailed("pWater", "TiWatSim.euc.c", 218);
    }
    if (pPos == NULL) {
        x3_assertFailed("pPos", "TiWatSim.euc.c", 219);
    }
    x3_xglVectorMulMat(&pos, waterGrid->matrix.rows, pPos);
    pos.x = pos.x - waterGrid->grid_origin_x;
    pos.z = pos.z - waterGrid->grid_origin_z;
    col = (int)(zgs_console_div(pos.x, waterGrid->cell_spacing));
    row = (int)(zgs_console_div(pos.z, -waterGrid->cell_spacing));
    if (col > 0 && col < waterGrid->cols - 1 && row > 0 && row < waterGrid->rows - 1) {
        cellIndex = row * waterGrid->cols + col;
        if (mask[cellIndex] != 0.0f) {
            TI_WAT_HEIGHT_A(waterGrid)[cellIndex] = TI_WAT_HEIGHT_A(waterGrid)[cellIndex] - waterGrid->drop_amount;
            if (col - 1 >= 0) {
                TI_WAT_HEIGHT_A(waterGrid)[cellIndex - 1] = TI_WAT_HEIGHT_A(waterGrid)[cellIndex - 1] - neighbourDrop;
            }
            if (row - 1 >= 0) {
                TI_WAT_HEIGHT_A(waterGrid)
                [(row - 1) * waterGrid->cols + col] =
                    TI_WAT_HEIGHT_A(waterGrid)[(row - 1) * waterGrid->cols + col] - neighbourDrop;
            }
            if (col + 1 < waterGrid->cols) {
                TI_WAT_HEIGHT_A(waterGrid)[cellIndex + 1] = TI_WAT_HEIGHT_A(waterGrid)[cellIndex + 1] - neighbourDrop;
            }
            if (row + 1 < waterGrid->rows) {
                TI_WAT_HEIGHT_A(waterGrid)
                [(row + 1) * waterGrid->cols + col] =
                    TI_WAT_HEIGHT_A(waterGrid)[(row + 1) * waterGrid->cols + col] - neighbourDrop;
            }
        }
    }
}

/* Disturbs every waterGrid of the table at the position pointed to by pPos. */
void x3_tiWatSimDisturbAll(TiWaterSub *waterSub, Vector4 *pPos) {
    TiWatSimItem *cursorItem;
    u32 i;

    cursorItem = waterSub->items;
    for (i = 0; i < waterSub->active; i++) {
        x3_tiWatSimDisturbAt(cursorItem, pPos);
        cursorItem++;
    }
}

/* Gives each masked cell of the waterGrid a random height in a band scaled by range and clears buffer B. */
void x3_tiWatSimRandomizeItem(TiWatSimItem *waterGrid, int heightRange) {
    float *mask;
    u32 i;

    mask = (float *)(TI_WAT_BLOCK(waterGrid) + waterGrid->mask_offset);
    for (i = 0; i < waterGrid->cell_count; i++) {
        if (mask[i] != 0.0f) {
            TI_WAT_HEIGHT_A(waterGrid)[i] = (x3_xglSRand() % heightRange) * 0.01f - heightRange * 0.005f;
            TI_WAT_HEIGHT_B(waterGrid)[i] = 0.0f;
        }
    }
}

/* Randomizes every waterGrid of the table with the same range. */
void x3_tiWatSimRandomizeAll(TiWaterSub *waterSub, int heightRange) {
    TiWatSimItem *cursorItem;
    u32 i;

    cursorItem = waterSub->items;
    for (i = 0; i < waterSub->active; i++) {
        x3_tiWatSimRandomizeItem(cursorItem, heightRange);
        cursorItem++;
    }
}

/* Copies position into tiWatSimSourcePos, the first water source position. */
void x3_tiWatSimStoreSourcePos(const Vector4 *position) {
    QuadwordCopy(&x3_tiWatSimSourcePos, position);
}

/* Copies position into tiWatSimSecondSourcePos, the second water source position. */
void x3_tiWatSimStoreSecondSourcePos(const Vector4 *position) {
    QuadwordCopy(&x3_tiWatSimSecondSourcePos, position);
}

Vector4 x3_tiWatSimSourcePos = {0.0f, 0.0f, 0.0f, 1.0f};
/* The first source position in the space of the grid being sent (tiWaterSendGrid writes it). */
Vector4 x3_tiWatSimSourcePosTransformed = {5.0f, 0.0f, 5.0f, 1.0f};
Vector4 x3_tiWatSimSecondSourcePos = {0.0f, 0.0f, 0.0f, 0.0f};

int x3_tiWatSimRainCountdown = 0;
int x3_tiWatSimRainInitialCountdown = 17;
