/*
 * OV10 original TU 0: 0x00a00000..0x00a00410 (4 functions)
 */
#include "common.h"
#include "shared.h"
#include "ov10/cgp.h"
#include "ov10/card_play_sound1.h"
#include "ov10/card_fread.h"
#include "main/xgl_studio.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "main/xgl_light.h"
#include "main/xgl_cd.h"
#include "zohar/zmem.h"
#include "ov10/card_show.h"

#define CARD_SOUND_EFFECT_BANK 2            /* effect bank the card game loads its sounds into */
#define CARD_SOUND_EFFECT_BANK_COMMON 1     /* the other effect bank, unloaded together with the card game's own */
#define CARD_SOUND_SECTOR_BYTES 2048        /* reads fill whole CD sectors */
#define CARD_CLEAR_COLOR_ALPHA 0x80         /* alpha word of the clear colour yNewRenderInit sets */
#define CARD_MODEL_RECORD_COUNT 10          /* entries of the model table s_aModel */

typedef struct EdgeVertex {
    Vector4 position;
    Vector4 outVec;
} EdgeVertex;

/*
 * The clear-environment block: yNewRenderInit writes the four colour words
 * at +0x20..+0x2c, the rest of the 0x60-byte block is untouched here.
 */
typedef struct CardClearEnv {
    u8 unmodeled_00[0x20];
    u32 color_r;
    u32 color_g;
    u32 color_b;
    u32 color_a;
    u8 unmodeled_30[0x30];
} CardClearEnv;

/* One entry of the model table: two words, the transform at +0x10. */
typedef struct ModelRecord {
    u32 state;
    u32 mode;
    u8 unmodeled_08[0x08];
    Matrix4 matrix;
} ModelRecord;

extern CardClearEnv x1_ClearEnv;
extern void x1_xglSoundLoadEffect(const char *bank_name, void *buffer, int bank);

void x1_CalcVertOutVecEdge(EdgeVertex *vertices, int vertexCount, const unsigned short *edgeList);
void x1_yNewRenderInit(void);
void x1_CardGameRoot(void);
void x1_YmineTest(void);

static int s_nDebMode = 0;
static int s_nMode = 0;
static CardGameWork proc_0;
const char x1_cardMinicardEffectGroup[] = "Minicard";
const char x1_cardInitErrorFormat[32] = "Card Inisialize ERROR!!!\n";
/* Declared here: the zero-initialized state of the render setup, defined after YmineTest. */
static int s_nPause_00A42038;
static float s_inMulCol[4];
static float s_inMulColAdd[4];
static float s_fvInt[4];
static float s_fvPos[4];
static ModelRecord s_aModel[CARD_MODEL_RECORD_COUNT];

/*
 * Each vertex record in edgeList is a neighbour count followed by that many
 * vertex indices. The outward vector of a vertex is the sum of the unit
 * vectors from each neighbour towards it, normalised at the end.
 */
void x1_CalcVertOutVecEdge(EdgeVertex *vertices, int vertexCount, const unsigned short *edgeList) {
    int i;
    int j;
    int edgeCount;
    EdgeVertex *vertex;
    int index;
    Vector4 diff;
    float length;

    vertex = vertices;
    for (i = 0; i < vertexCount; i++) {
        /* The chained store keeps 0.0f in a callee-saved FP register across the sqrt calls. */
        vertex->outVec.x = vertex->outVec.y = vertex->outVec.z = 0.0f;
        edgeCount = *edgeList++;
        for (j = 0; j < edgeCount; j++) {
            index = *edgeList++;
            diff.x = vertex->position.x - vertices[index].position.x;
            diff.y = vertex->position.y - vertices[index].position.y;
            diff.z = vertex->position.z - vertices[index].position.z;
            length = __builtin_sqrtf(diff.x * diff.x + diff.y * diff.y + diff.z * diff.z);
            vertex->outVec.x += zgs_console_div(diff.x, length);
            vertex->outVec.y += zgs_console_div(diff.y, length);
            vertex->outVec.z += zgs_console_div(diff.z, length);
        }
        length = __builtin_sqrtf(vertex->outVec.x * vertex->outVec.x + vertex->outVec.y * vertex->outVec.y +
                                 vertex->outVec.z * vertex->outVec.z);
        vertex->outVec.x = zgs_console_div(vertex->outVec.x, length);
        vertex->outVec.y = zgs_console_div(vertex->outVec.y, length);
        vertex->outVec.z = zgs_console_div(vertex->outVec.z, length);
        vertex++;
    }
}

/* Resets the clear colour, the render state, the lighting, the camera and the model table. */
void x1_yNewRenderInit(void) {
    StudioLight *light;
    int i;

    x1_ClearEnv.color_r = 0;
    x1_ClearEnv.color_g = 0;
    x1_ClearEnv.color_b = 0;
    x1_ClearEnv.color_a = CARD_CLEAR_COLOR_ALPHA;
    x1_xglStudioInit();
    x1_xglStudioChange(0);
    x1_xglStudioGetLight(&light);
    x1_xglLightSetDefault(light);
    s_nPause_00A42038 = 0;
    s_nDebMode = 0;
    s_inMulCol[0] = 1.0f;
    s_inMulCol[1] = 1.0f;
    s_inMulCol[2] = 1.0f;
    s_inMulCol[3] = 1.0f;
    s_inMulColAdd[0] = 0.01f;
    s_inMulColAdd[1] = 0.015f;
    s_inMulColAdd[2] = 0.02f;
    s_inMulColAdd[3] = 0.0f;
    s_fvPos[0] = 0.0f;
    s_fvPos[1] = 0.0f;
    s_fvPos[2] = 5.8f;
    s_fvPos[3] = 1.0f;
    s_fvInt[0] = 0.0f;
    s_fvInt[1] = 0.0f;
    s_fvInt[2] = 0.0f;
    s_fvInt[3] = 1.0f;
    x1_xglStudioMainCameraInit();
    for (i = 0; i < CARD_MODEL_RECORD_COUNT; i++) {
        /* The pointer for the word stores and the index for the matrix call keep one induction register. */
        ModelRecord *model = &s_aModel[i];

        model->state = 0;
        model->mode = 0;
        x1_xglMatrixUnit(s_aModel[i].matrix);
    }
}

/*
 * Loads the card game's effect bank. The original read the wave and effect files through a
 * buffer at 0x01B00000. The sound driver copies what it is sent, so here they go through a
 * block as large as the larger file, freed afterwards.
 */
static void CardLoadEffectBank(void) {
    char path[64];
    int swdSize;
    int sedSize;
    int size;
    ZmemScope *scope;
    void *buffer;

    snprintf(path, sizeof(path), "data\\sound\\sed\\%s.SWD", x1_cardMinicardEffectGroup);
    swdSize = x1_xglCdGetFileSize(path);
    snprintf(path, sizeof(path), "data\\sound\\sed\\%s.SED", x1_cardMinicardEffectGroup);
    sedSize = x1_xglCdGetFileSize(path);
    size = swdSize > sedSize ? swdSize : sedSize;
    if (size <= 0)
        return;
    scope = zmem_scope_open(ZMEM_SCREEN, "x1 card effect bank");
    buffer = scope != 0 ? zmem_alloc(scope,
                                     (size_t)(size + CARD_SOUND_SECTOR_BYTES - 1) / CARD_SOUND_SECTOR_BYTES *
                                         CARD_SOUND_SECTOR_BYTES,
                                     64, "card effect bank")
                        : 0;
    if (buffer != 0)
        x1_xglSoundLoadEffect(x1_cardMinicardEffectGroup, buffer, CARD_SOUND_EFFECT_BANK);
    if (scope != 0)
        zmem_scope_close(scope);
}

/* Runs the card game: loads its effect bank, runs the main loop until it returns, then unloads the banks. */
void x1_CardGameRoot(void) {
    x1_xglRenderClearFrame();
    s_nMode = 1;
    x1_yNewRenderInit();
    s_nMode = 1;
    s_nDebMode = 0;
    x1_xglRenderGlobalFadeInit();
    CardLoadEffectBank();
    if (x1_CardMainInit(&proc_0) < 0)
        printf(x1_cardInitErrorFormat);

    /*
     * One pass per logic frame, run at once for a press (main/step_loop.h). The pass mixes the
     * state machine with the drawing of the screen, so what it draws is recorded
     * (ov10/card_show.h) and a frame without a pass draws that record again, with what moved
     * placed the part of the way that the picture has reached.
     */
    {
        X1StepPass pass = X1_STEP_PASS_INIT;

        x1_cardShowDiscard();
        for (;;) {
            int run = x1_StepPassBegin(&pass);

            x1_StepPassDrawable(&pass, x1_cardShowReady());
            if (run) {
                int alive;

                x1_cardShowPassBegin();
                alive = x1_CardMainProc(&proc_0);
                x1_cardShowPassEnd();
                if (!alive)
                    break;
            } else if (x1_StepDrawRun) {
                x1_cardShowReplay();
            }
            x1_StepPassEnd(&pass);
        }
        x1_StepPassLeave(&pass);
        x1_cardShowDiscard();
    }

    x1_xglSoundLoadEffect(0, 0, CARD_SOUND_EFFECT_BANK_COMMON);
    x1_xglSoundLoadEffect(0, 0, CARD_SOUND_EFFECT_BANK);
    x1_xglRenderGlobalFadeInit();
    /* The card files lived in upper memory, which the field reloads afterwards. Here they are freed. */
    x1_card_files_release();
}

void x1_YmineTest(void) {
    x1_CardGameRoot();
}

/* Defined here: s_nPause_00A42038 (declared above). */
static int s_nPause_00A42038 = 0;

/* For the achievements (port/x1_achievements.c): how many of each card the player owns. The pointers
 * before it in the work area move it from the original's place. */
const void *x1_achOwnedCards(unsigned int *size) {
    *size = sizeof(proc_0.ownedCount);
    return proc_0.ownedCount;
}
