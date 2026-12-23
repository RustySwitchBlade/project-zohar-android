/*
 * OV04 original TU 20: 0x00aa0c00..0x00aa3d40 (17 functions)
 */
#include "common.h"
#include "ov04/board.h"
#include "ov04/minigame_main.h"
#include "ov04/best_records.h"
#include "ov04/cd_read.h"
#include "ov04/main_calls.h"
#include "main/xgl_2.h"
#include "main/xgl_cd.h"
#include "main/xgl_render.h"
#include "main/xenoActor.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "ov04/effect_record.h"
#include "ov04/get.h"
#include "ov04/libc.h"
#include "ov04/option_state.h"
#include "ov04/pad.h"
#include "ov04/placed_record.h"
#include "ov04/actor.h"
#include "ov04/board_setup.h"
#include "ov04/board_play.h"
#include "ov04/screen_modes.h"
#include "ov04/menus.h"
#include "ov04/transform_pool.h"
#include "ov04/hud.h"
#include "ov04/lights.h"
#include "ov04/helpers.h"
#include "ov04/options.h"
#include "ov04/work_area.h"
#include "ov04/voice.h"
#include "main/sound_driver.h"
#include "main/gameLoop.h"
#include "main/xglDebugFile.h"
#include "main/xgl_font.h"
#include "ov04/backgroundModel.h"
#include "ov04/board_script.h"
#include "x3_release.h"
#include "x3_frame.h"
#include "x3_text.h"
#include "x3_freecam.h"
#include "x3_nml.h"
#include "engine/zgs_console_float.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"
#include "zohar/zstep.h"

#include <string.h>

/* The values the messages show: "PHOTO MODE!" sets the photo bit of the options, "DEBUG MODE!" is master code 1. */
#define OPTION_PHOTO_MODE 0x100
#define MASTER_CODE_RETAIL 0
#define MASTER_CODE_DEBUG 1

/* Initialized data of OV04, in address order: first the buffers in the fixed work area. */
MinigameWorkArea x3_gMinigameWorkArea;
TransformPool *x3_gTransformPool = &MINIGAME_WORK_AREA->transformPool;
PlacedRecord *x3_gPlacedRecordTable = MINIGAME_WORK_AREA->placedRecords;
BoardImage *x3_gBoardTable = MINIGAME_WORK_AREA->boardTable.boards;
unsigned char *x3_gPasswordData = MINIGAME_WORK_AREA->passwordData;
char *x3_gPasswordTextBuffer = MINIGAME_WORK_AREA->passwordTextBuffers[0];
char *x3_gPasswordTextBuffer1 = MINIGAME_WORK_AREA->passwordTextBuffers[1]; /* no reader */
unsigned char *x3_gPasswordText = (unsigned char *)MINIGAME_WORK_AREA->passwordText;
char *x3_gPasswordTextCopy = MINIGAME_WORK_AREA->passwordTextCopy;
char *x3_gWrappedPasswordText = MINIGAME_WORK_AREA->wrappedPasswordText;
s8 x3_gCheatCodesEnabled = 1;
s8 x3_gMasterCodeActive = 0;
/* The two paths of the language: the load writes the language's two letters over "xx". */
static char sMessagePath[] = "mg1\\xx\\Message.Dat";
static char sPicturePath[] = "mg1\\xx\\Picture.xtx";
const char *x3_gResourcePaths[RESOURCE_COUNT] = {sMessagePath,
                                                 sPicturePath,
                                                 "mg1\\com\\Stage\\World.Dat",
                                                 "mg1\\com\\ModelExt\\nulblock.pxy",
                                                 "mg1\\com\\ModelExt\\nulblock.txy",
                                                 "mg1\\com\\ModelExt\\brok_Ts01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Ts01.txy",
                                                 "mg1\\com\\ModelExt\\brok_As01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_As01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Bs01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Bs01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Cs01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Cs01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Ds01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Ds01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Es01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Es01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Fs01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Fs01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Ts02.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Ts02.txy",
                                                 "mg1\\com\\ModelExt\\brok_As02.pxy",
                                                 "mg1\\com\\ModelExt\\brok_As02.txy",
                                                 "mg1\\com\\ModelExt\\brok_Bs02.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Bs02.txy",
                                                 "mg1\\com\\ModelExt\\brok_Cs02.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Cs02.txy",
                                                 "mg1\\com\\ModelExt\\brok_Ds02.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Ds02.txy",
                                                 "mg1\\com\\ModelExt\\brok_Es02.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Es02.txy",
                                                 "mg1\\com\\ModelExt\\brok_Fs02.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Fs02.txy",
                                                 "mg1\\com\\ModelExt\\brok_Tt01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Tt01.txy",
                                                 "mg1\\com\\ModelExt\\brok_At01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_At01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Bt01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Bt01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Ct01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Ct01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Dt01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Dt01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Et01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Et01.txy",
                                                 "mg1\\com\\ModelExt\\brok_Ft01.pxy",
                                                 "mg1\\com\\ModelExt\\brok_Ft01.txy",
                                                 "mg1\\com\\ModelExt\\gimic02.pxy",
                                                 "mg1\\com\\ModelExt\\gimic02.txy",
                                                 "mg1\\com\\ModelExt\\gimic03.pxy",
                                                 "mg1\\com\\ModelExt\\gimic03.txy",
                                                 "mg1\\com\\ModelExt\\gimic01.pxy",
                                                 "mg1\\com\\ModelExt\\gimic01.txy",
                                                 "mg1\\com\\ModelExt\\gimic04.pxy",
                                                 "mg1\\com\\ModelExt\\gimic04.txy",
                                                 "mg1\\com\\ModelExt\\start01.pxy",
                                                 "mg1\\com\\ModelExt\\start01.txy",
                                                 "mg1\\com\\ModelExt\\start02.pxy",
                                                 "mg1\\com\\ModelExt\\start02.txy",
                                                 "mg1\\com\\ModelExt\\start03.pxy",
                                                 "mg1\\com\\ModelExt\\start03.txy",
                                                 "mg1\\com\\ModelExt\\start04.pxy",
                                                 "mg1\\com\\ModelExt\\start04.txy",
                                                 "mg1\\com\\ModelExt\\start05.pxy",
                                                 "mg1\\com\\ModelExt\\start05.txy",
                                                 "mg1\\com\\ModelExt\\goal01.pxy",
                                                 "mg1\\com\\ModelExt\\goal01.txy",
                                                 "mg1\\com\\ModelExt\\goal02.pxy",
                                                 "mg1\\com\\ModelExt\\goal02.txy",
                                                 "mg1\\com\\ModelExt\\goal03.pxy",
                                                 "mg1\\com\\ModelExt\\goal03.txy",
                                                 "mg1\\com\\ModelExt\\goal04.pxy",
                                                 "mg1\\com\\ModelExt\\goal04.txy",
                                                 "mg1\\com\\ModelExt\\goal05.pxy",
                                                 "mg1\\com\\ModelExt\\goal05.txy",
                                                 "mg1\\com\\ModelExt\\cursor.pxy",
                                                 "mg1\\com\\ModelExt\\cursor.txy",
                                                 "mg1\\com\\ModelExt\\cursor01.pxy",
                                                 "mg1\\com\\ModelExt\\cursor01.txy",
                                                 "mg1\\com\\ModelExt\\cursor02.pxy",
                                                 "mg1\\com\\ModelExt\\cursor02.txy",
                                                 "mg1\\com\\ModelExt\\sym01.pxy",
                                                 "mg1\\com\\ModelExt\\sym01.txy",
                                                 "mg1\\com\\ModelExt\\sym02.pxy",
                                                 "mg1\\com\\ModelExt\\sym02.txy",
                                                 "mg1\\com\\ModelExt\\sym03.pxy",
                                                 "mg1\\com\\ModelExt\\sym03.txy",
                                                 "mg1\\com\\ModelExt\\sym04.pxy",
                                                 "mg1\\com\\ModelExt\\sym04.txy",
                                                 "mg1\\com\\ModelExt\\sym05.pxy",
                                                 "mg1\\com\\ModelExt\\sym05.txy",
                                                 "mg1\\com\\ModelExt\\yajirusi.pxy",
                                                 "mg1\\com\\ModelExt\\yajirusi.txy",
                                                 "mg1\\com\\ModelExt\\bgTt.pxy",
                                                 "mg1\\com\\ModelExt\\bgTt.txy",
                                                 "mg1\\com\\ModelExt\\bg01.pxy",
                                                 "mg1\\com\\ModelExt\\bg01.txy",
                                                 "mg1\\com\\ModelExt\\bg02.pxy",
                                                 "mg1\\com\\ModelExt\\bg02.txy",
                                                 "mg1\\com\\ModelExt\\bg03.pxy",
                                                 "mg1\\com\\ModelExt\\bg03.txy",
                                                 "mg1\\com\\ModelExt\\bg04.pxy",
                                                 "mg1\\com\\ModelExt\\bg04.txy",
                                                 "mg1\\com\\ModelExt\\bg05.pxy",
                                                 "mg1\\com\\ModelExt\\bg05.txy",
                                                 "mg1\\com\\ModelExt\\bg06.pxy",
                                                 "mg1\\com\\ModelExt\\bg06.txy"};
const char *x3_gSoundFilePaths[] = {"mg1\\com\\Sound\\system\\MINI_SYS.dap", "mg1\\com\\Sound\\voice\\MINI_shi.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_jr.dat",   "mg1\\com\\Sound\\voice\\MINI_mom.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_zig.dat",  "mg1\\com\\Sound\\voice\\MINI_jin.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_cha.dat",  "mg1\\com\\Sound\\voice\\MINI_kos.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_kos.dat",  "mg1\\com\\Sound\\voice\\MINI_all.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_mat.dat",  "mg1\\com\\Sound\\voice\\MINI_ton.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_ham.dat",  "mg1\\com\\Sound\\voice\\MINI_hak.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_sco.dat",  "mg1\\com\\Sound\\voice\\MINI_miy.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_alb.dat",  "mg1\\com\\Sound\\voice\\MINI_hya.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_gai.dat",  "mg1\\com\\Sound\\voice\\MINI_can.dat",
                                    "mg1\\com\\Sound\\voice\\MINI_mar.dat",  "mg1\\com\\Sound\\voice\\MINI_she.dat"};
s16 x3_gSpawnRateLevels[SPAWN_RATE_LEVEL_COUNT] = {0, 1, 2, 3, 5, 6, 7, 9, 2, 3, 4, 5, 6, 7, 8, 9,
                                                   5, 5, 6, 6, 7, 7, 8, 9, 0, 1, 2, 4, 6, 7, 8, 9};
s16 x3_gSpawnDelayMinimums[SPAWN_DELAY_TABLE_COUNT] = {250, 230, 215, 200, 190, 150, 100, 75, 50, 25, 0, 0};
s16 x3_gSpawnDelayMaximums[SPAWN_DELAY_TABLE_COUNT] = {300, 290, 280, 250, 200, 200, 120, 100, 60, 30, 0, 0};

/* Entry of the overlay: the memory pool at 0x00E00000 (0x01200000 bytes), the CD read queue and the load
 * tables are cleared, then minigameMainLoop runs. */
void x3_minigameStart(void) {
    x3_poolInit(x3_memUpperAt(MINIGAME_POOL_BASE), MINIGAME_POOL_SIZE);
    x3_xglCdReadQueueClear();
    x3_xcLoadTablesReset();
    x3_minigameMainLoop();
}

/* The final packet callback of the render state takes the packet the render run hands over. The placed records draw
   into the 2D interface and need none. Exported so xgl_render.c re-runs it with interpolation on draw runs. */
void x3_placedRecordsDrawCallback(XglPacket *packet) {
    (void)packet;
    x3_placedRecordsDraw();
}

/* PORT: double-buffered logic-frame snapshots of x3_gTransformPool so moving board lifts, blocks and
 * falling particles interpolate smoothly at 120+ fps without mutating pool state on draw runs. */
#define TRANSFORM_STEP_PLACE 4.0f

typedef struct TransformStepEntry {
    s16 kind;
    s16 phase;
    f32 opacity;
    Vector4 position;
    Matrix4 matrix;
    f32 move;
    unsigned char paired;
} TransformStepEntry;

static TransformStepEntry sTransformStep[2][TRANSFORM_POOL_COUNT];
static int sTransformStepBank;
static uint64_t sTransformStepLogic = ~(uint64_t)0;

static void minigameTransformStepReset(void) {
    s32 i;

    sTransformStepBank = 0;
    sTransformStepLogic = ~(uint64_t)0;
    for (i = 0; i < TRANSFORM_POOL_COUNT; i++) {
        sTransformStep[0][i].kind = -1;
        sTransformStep[0][i].move = 0.0f;
        sTransformStep[0][i].paired = 0;
        sTransformStep[1][i].kind = -1;
        sTransformStep[1][i].move = 0.0f;
        sTransformStep[1][i].paired = 0;
    }
}

static f32 transformMatrixDistance(const Matrix4 a, const Matrix4 b) {
    const f32 dx = a[3][0] - b[3][0];
    const f32 dy = a[3][1] - b[3][1];
    const f32 dz = a[3][2] - b[3][2];

    return zgs_console_sqrt(dx * dx + dy * dy + dz * dz);
}

/* PORT: submits every live transform pool slot at interpolation fraction r (0..1) using the
 * snapshotted previous and current logic frames, interpolated fade colour and interpolated light set. */
static void minigameTransformPoolDrawShown(f32 r) {
    const uint64_t logic = x3_xglStepLogicFrame();
    const int hasSnap = zstep_active() && sTransformStepLogic == logic;
    const int curBank = sTransformStepBank;
    const int prevBank = curBank ^ 1;
    const XglCamera *activeCamera = x3_xglStudioSelectGetActiveCamera(0);
    const Vector4 *cameraPos =
        activeCamera != 0 ? &activeCamera->travel.position : &x3_gScreenModeControlStorage.cameraPosition;
    Vector4 fadeColor;
    XglLightSet lightSet;
    XglLightSet *shownLight;
    s32 transformSlotIndex;
    TransformSlot *transform;
    f32 distance;

    x3_backgroundFadeColorShown(&fadeColor, r);
    x3_lightSetShown(&lightSet, r);
    /* PORT: x3_nmlModelSetLight stores the raw pointer until x3_pxyFlush runs, so copy the
     * interpolated light set into NML frame memory rather than pointing at the local stack. */
    shownLight = (XglLightSet *)x3_nml_frame_copy(&lightSet, sizeof(lightSet));
    if (shownLight == 0) {
        shownLight = &x3_gScreenModeControlStorage.lightSets[0].light;
    }
    x3_pxySetColorScale(&fadeColor);
    for (transformSlotIndex = 0; transformSlotIndex < TRANSFORM_POOL_COUNT; transformSlotIndex++) {
        Matrix4 shownMatrix;
        Vector4 shownPosition;
        f32 shownOpacity;
        f32 shownPhase;
        s16 kind;

        transform = &x3_gTransformPool->slots[transformSlotIndex];
        if (hasSnap) {
            const TransformStepEntry *cur = &sTransformStep[curBank][transformSlotIndex];
            const TransformStepEntry *prev = &sTransformStep[prevBank][transformSlotIndex];

            if (cur->kind < 0) {
                continue;
            }
            kind = cur->kind;
            if (r < 1.0f && cur->paired && prev->kind == cur->kind) {
                f32 deltaPhase = (f32)(cur->phase - prev->phase);

                if (deltaPhase < -0x4000) {
                    deltaPhase += (f32)0x8000;
                } else if (deltaPhase > 0x4000) {
                    deltaPhase -= (f32)0x8000;
                }
                x3_XenoActorStepMatrixAt(shownMatrix, prev->matrix, cur->matrix, r);
                shownPosition.x = prev->position.x + (cur->position.x - prev->position.x) * r;
                shownPosition.y = prev->position.y + (cur->position.y - prev->position.y) * r;
                shownPosition.z = prev->position.z + (cur->position.z - prev->position.z) * r;
                shownPosition.w = cur->position.w;
                shownOpacity = prev->opacity + (cur->opacity - prev->opacity) * r;
                shownPhase = (f32)prev->phase + deltaPhase * r;
                if (shownPhase >= (f32)0x8000) {
                    shownPhase -= (f32)0x8000;
                } else if (shownPhase < 0.0f) {
                    shownPhase += (f32)0x8000;
                }
            } else {
                memcpy(shownMatrix, cur->matrix, sizeof(shownMatrix));
                shownPosition = cur->position;
                shownOpacity = cur->opacity;
                shownPhase = (f32)cur->phase;
            }
        } else {
            if (transform->kind < 0) {
                continue;
            }
            kind = transform->kind;
            memcpy(shownMatrix, transform->matrix, sizeof(shownMatrix));
            shownPosition = transform->position.vector;
            shownOpacity = transform->opacity;
            shownPhase = (f32)transform->phase;
        }
        x3_nmlModelSetLight(shownLight);
        distance = x3_Get_Distance3D(&shownPosition, cameraPos);
        if (shownOpacity < 1.0f) {
            if (distance < 1.0f) {
                continue;
            }
            x3_nmlModelSetStencil(1);
            if (distance < 3.0f) {
                x3_nmlModelSetTransparency(shownOpacity * (distance - 1.0f) * 0.5f);
            } else {
                x3_nmlModelSetTransparency(shownOpacity);
            }
            x3_nmlModelSetZwrite(1);
        } else if (transformSlotIndex != 5) {
            if (distance < 1.0f) {
                continue;
            }
            if (distance < 3.0f) {
                x3_nmlModelSetStencil(1);
                x3_nmlModelSetTransparency((distance - 1.0f) * 0.5f);
                x3_nmlModelSetZwrite(1);
            }
        }
        x3_nmlModelSetDrawMatrix(shownMatrix);
        x3_nmlModelSetTexture(x3_gLoadedResources[RESOURCE_TEXTURE(kind)]);
        x3_pxySetAnimTime(shownPhase);
        x3_pxySubmitModel(x3_gLoadedResources[RESOURCE_MODEL(kind)]);
    }
}

/* PORT: runs the logic-frame transform pool physics/matrix/phase update (matching x3_transformPoolUpdateDraw),
 * snapshots previous/current entries with cut detection, and submits the interpolated frame at x3_StepShown. */
static void minigameTransformPoolStepAndDraw(void) {
    const uint64_t logic = x3_xglStepLogicFrame();
    const int follows = sTransformStepLogic != ~(uint64_t)0 && sTransformStepLogic + 1 == logic;
    const int prevBank = sTransformStepBank;
    const int curBank = prevBank ^ 1;
    s32 transformSlotIndex;

    if (!zstep_active()) {
        x3_transformPoolUpdateDraw();
        return;
    }
    for (transformSlotIndex = 0; transformSlotIndex < TRANSFORM_POOL_COUNT; transformSlotIndex++) {
        TransformSlot *transform = &x3_gTransformPool->slots[transformSlotIndex];
        TransformStepEntry *cur = &sTransformStep[curBank][transformSlotIndex];
        const TransformStepEntry *prev = &sTransformStep[prevBank][transformSlotIndex];
        f32 distance;

        if (transform->kind < 0) {
            cur->kind = -1;
            cur->move = 0.0f;
            cur->paired = 0;
            continue;
        }
        if (!(x3_gScreenModeControlStorage.modeBits & SCREEN_MODE_PAUSED) &&
            x3_gScreenModeControlStorage.inputDelayTicks <= 0) {
            if (transform->flags & TRANSFORM_FLAG_FALLING) {
                transform->velocity.y -= 0.02f;
                transform->velocity.x *= 0.95f;
                transform->velocity.z *= 0.95f;
            }
            transform->position.vector.x += transform->velocity.x;
            transform->position.vector.y += transform->velocity.y;
            transform->position.vector.z += transform->velocity.z;
            if (transform->flags & TRANSFORM_FLAG_SPINNING) {
                transform->rotation.vector.y += 0.2f;
            }
            if (transform->flags & TRANSFORM_FLAG_SHRINKING) {
                transform->scale.vector.x = transform->scale.vector.y = transform->scale.vector.z =
                    x3_floatApproach(transform->scale.vector.x, 0.0f, 8.0f);
                if (--transform->lifetime <= 0) {
                    transform->kind = -1;
                }
            }
        }
        if (transform->kind < 0) {
            cur->kind = -1;
            cur->move = 0.0f;
            cur->paired = 0;
            continue;
        }
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackTrans(&transform->position.vector);
        x3_xglMatrixStackRotZ(transform->rotation.vector.z);
        x3_xglMatrixStackRotY(transform->rotation.vector.y);
        x3_xglMatrixStackRotX(transform->rotation.vector.x);
        x3_xglMatrixStackScale(&transform->scale.vector);
        x3_xglMatrixStackSave(transform->matrix);
        distance = x3_Get_Distance3D(&transform->position.vector, &x3_gScreenModeControlStorage.cameraPosition);
        if (!(distance < 1.0f && (transform->opacity < 1.0f || transformSlotIndex != 5))) {
            transform->phase = (transform->phase + 1) % 0x8000;
        }
        cur->kind = transform->kind;
        cur->phase = transform->phase;
        cur->opacity = transform->opacity;
        cur->position = transform->position.vector;
        memcpy(cur->matrix, transform->matrix, sizeof(cur->matrix));
        if (follows && prev->kind == cur->kind) {
            const f32 move = transformMatrixDistance(prev->matrix, cur->matrix);
            const int paired = move <= 2.0f * prev->move + TRANSFORM_STEP_PLACE;

            cur->paired = (unsigned char)paired;
            cur->move = paired ? move : 0.0f;
        } else {
            cur->paired = 0;
            cur->move = 0.0f;
        }
    }
    sTransformStepBank = curBank;
    sTransformStepLogic = logic;
    minigameTransformPoolDrawShown(x3_StepShown);
}

/*
 * PORT: a frame that holds no start of a logic frame draws the HaKox scene again as the logic
 * frame before it left it, with no time gone by (x3_StepDrawRun): the studio cameras and actors
 * at the part of the logic frame that the picture shows, the background grid and board transform
 * pool, and in the render step what the logic frame's placed records and text drew.
 */
static void minigameDrawRun(void) {
    x3_StepDrawRun = 1;
    x3_StepShown = x3_StepReached;
    x3_xglStudioStepShow(x3_StepReached);
    x3_pxyFrameSettingsAgain();
    x3_backgroundNetDraw();
    minigameTransformPoolDrawShown(x3_StepShown);
    x3_XenoActorDrawAgainBegin();
    x3_XenoActorDisp();
    x3_xglSleepFrame();
    x3_StepDrawRun = 0;
}

/* The game: loads everything, then runs the title and one screen function per frame until screen mode 38. */
void x3_minigameMainLoop(void) {
    XglCamera *camera;
    s32 i;
    s32 studioIndex;
    s32 resourceIndex;

    x3_gCheatCodesEnabled = 0;
    x3_xglPadSetRepeat(-1, 0xF00F, 5, 1);
    /* The console's packet double buffer (0x01B00000, 0x200000 bytes, reserve 50 percent) has no host counterpart:
       the frame services of the port build the frame. */
    x3_XenoActorPoolInitDefault();
    x3_tiGlobalCollClearHandle();
    x3_xglRenderLockClear();
    x3_xglCullingMapClear();
    x3_xglRenderIoBegin();
    x3_xglCdReadFileTableClear();
    x3_boardClear(-1);
    for (i = 0; i < STAGE_COUNT; i++) {
        x3_gScreenModeControlStorage.stageCacheLoaded[i] = 0;
    }
    x3_optionStateLoad();
    x3_messageSystemBegin();
    x3_gsLetterboxFadeClear();
    x3_gsMenuDimFadeClear();
    x3_soundLayoutModeSelect(3);
    x3_soundEffectReturnSet(0x8000);
    x3_messageLogInit();
    x3_initPlacedRecordTable();
    x3_soundBankLoad(4, 0, 0);
    x3_soundPlay(-1, 4, 0);
    x3_loadingScreenRun();
    for (i = 0; i < PAD_AXIS_COUNT; i++) {
        x3_PadData[0].axisDeadZone[i] = PAD_AXIS_DEAD_ZONE;
        x3_PadData[1].axisDeadZone[i] = PAD_AXIS_DEAD_ZONE;
    }

    do {
        x3_xglRenderClearDepth();
        x3_gEnvFlags.color.red = 0;
        x3_gEnvFlags.color.green = 0;
        x3_gEnvFlags.color.blue = 0;
        x3_gEnvFlags.color.alpha = 0x80;
        x3_xglRenderDispEnvFlagSet();
        x3_xglStudioReset();
        for (studioIndex = 0; studioIndex < 4; studioIndex++) {
            x3_setCurrentStudio(studioIndex);
            x3_xglStudioMainCameraInit();
            camera = x3_xglStudioGetCamera2(0);
            camera->cameraState = 2;
            x3_xglCameraSetPadPort(camera, 0);
            camera = x3_xglStudioGetCamera2(1);
            x3_xglCameraInit(camera);
            x3_xglCameraMove(camera);
            x3_xglCameraSetPadPort(camera, 0);
            camera->cameraState = 2;
        }

        x3_xglRenderIoBegin();
        x3_stateExchangeOn();
        x3_xglStudioGetCamera2(0)->cameraState = 4;
        x3_gScreenModeControlStorage.elapsedFrames = 0;
        x3_gScreenModeControlStorage.modeBits = 0;
        x3_gScreenModeControlStorage.unk_2246[0] = 0;
        x3_gScreenModeControlStorage.unk_2246[1] = 0;
        x3_gScreenModeControlStorage.unk_2246[2] = 0;
        x3_gScreenModeControlStorage.unk_2246[3] = 0;
        x3_gScreenModeControlStorage.unk_2246[4] = 0;
        x3_gScreenModeControlStorage.boardOrigin.vector.x = 0.0f;
        x3_gScreenModeControlStorage.boardOrigin.vector.y = 0.0f;
        x3_gScreenModeControlStorage.boardOrigin.vector.z = 0.0f;
        x3_gScreenModeControlStorage.boardOrigin.vector.w = 1.0f;
        x3_gScreenModeControlStorage.cameraFocus.vector.x = 9.5f;
        x3_gScreenModeControlStorage.cameraFocus.vector.y = x3_gScreenModeControlStorage.boardOrigin.vector.y;
        x3_gScreenModeControlStorage.cameraFocus.vector.z = 9.5f;
        x3_gScreenModeControlStorage.cameraFocus.vector.w = 1.0f;
        x3_gScreenModeControlStorage.cameraSmoothedFocus = x3_gScreenModeControlStorage.cameraFocus;
        x3_gScreenModeControlStorage.liftStrokeFrames = 7;
        x3_gScreenModeControlStorage.cameraFocusTarget.vector.x = 9.5f;
        x3_gScreenModeControlStorage.cameraFocusTarget.vector.y = 3.5f;
        x3_gScreenModeControlStorage.cameraFocusTarget.vector.z = 9.5f;
        x3_gScreenModeControlStorage.cameraFocusTarget.vector.w = 1.0f;
        x3_gScreenModeControlStorage.cameraDistanceTarget = 30.0f;
        x3_gScreenModeControlStorage.cameraPitchTarget = -0.5f;
        x3_gScreenModeControlStorage.cameraYawTarget = 0.28f;
        x3_gScreenModeControlStorage.cameraDistance = 30.0f;
        x3_gScreenModeControlStorage.cameraDistanceHome = -1.0f;
        x3_gScreenModeControlStorage.cameraPitch = -0.7853982f;
        x3_gScreenModeControlStorage.cameraYaw = 0.0f;
        x3_gScreenModeControlStorage.cachedCellEntry = 0;
        x3_gScreenModeControlStorage.boardLoadState = 0;
        x3_gScreenModeControlStorage.boardLoadTimer = 0;
        x3_gScreenModeControlStorage.music = x3_gScreenModeControlStorage.soundHandle =
            x3_gScreenModeControlStorage.nextKind = x3_gScreenModeControlStorage.fadeFrame = -1;
        x3_gScreenModeControlStorage.unk_0128 = 0;
        x3_gScreenModeControlStorage.speedLevel = 0;
        x3_gScreenModeControlStorage.spawnDelayTicks = 0;
        x3_messageLogInit();
        x3_messageTableClear();
        x3_actorTableReset();
        x3_transformPoolInit();
        minigameTransformStepReset();
        x3_initPlacedRecordTable();
        x3_Vibration_Stop();
        x3_backgroundNetColorReset();
        x3_boardLoadStageFile(0, 99);
        x3_boardModelsCreate(0);
        x3_backgroundNetReset();
        x3_savedMenuCursorsClear();
        x3_edgeBuffersReset();
        x3_screenFadeFromBlack(60);
        /* The console's sound work source (a buffer at 0xA2E392 of soundWorkBufferSize(2) bytes) belongs to the sound
           driver and has no host counterpart. */
        x3_poolBlockWalkReport();
        x3_screenModeClear();

        for (;;) {
            if (!x3_xglStepFrameBegin()) {
                minigameDrawRun();
                continue;
            }
            x3_StepShown = x3_StepReached;
            if ((x3_PadData[0].heldAndPressed & (PAD_SELECT | PAD_PRESSED(PAD_START))) ==
                (PAD_SELECT | PAD_PRESSED(PAD_START))) {
                if ((x3_PadData[0].held & PAD_L2) && (x3_PadData[0].held & PAD_R2) &&
                    x3_gMasterCodeActive == MASTER_CODE_DEBUG) {
                    x3_PadData[0].pressed = 0;
                    x3_messageSlotsReset(-1);
                    x3_placedRecordFadeOutRange(0, PLACED_RECORD_FADE_LAST);
                    x3_screenCountdownStart(10);
                    x3_gScreenModeControlStorage.boardLoadState = 0;
                }
            }
            if ((x3_PadData[0].heldAndPressed & PAD_SOFT_RESET) == PAD_SOFT_RESET) {
                x3_PadData[0].pressed = 0;
                x3_messageSlotsReset(-1);
                x3_placedRecordFadeOutRange(0, PLACED_RECORD_FADE_LAST);
                x3_gScreenModeControlStorage.screenMode = SCREEN_END;
                x3_gScreenModeControlStorage.modeBits |= SCREEN_MODE_SOFT_RESET;
            }
            if (x3_gMasterCodeActive == MASTER_CODE_DEBUG && (x3_PadData[1].pressed & PAD_SELECT)) {
                if (x3_gOptionWords.flags & OPTION_PHOTO_MODE) {
                    x3_gOptionWords.flags &= ~OPTION_PHOTO_MODE;
                    x3_recordTextShow(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_NORMAL_MODE), 91, 86, 256, 31, 1.0f, 0, 120);
                } else {
                    x3_gOptionWords.flags |= OPTION_PHOTO_MODE;
                    x3_recordTextShow(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_PHOTO_MODE), 91, 96, 256, 31, 1.0f, 0, 120);
                }
            }
            if ((x3_PadData[0].held & PAD_L2) && (x3_PadData[0].held & PAD_R2)) {
                if ((x3_PadData[0].pressed & PAD_CROSS) && x3_gCheatCodesEnabled == 1) {
                    switch (x3_gMasterCodeActive) {
                    case MASTER_CODE_DEBUG:
                        x3_gMasterCodeActive = MASTER_CODE_RETAIL;
                        x3_gOptionWords.flags |= OPTION_MASTER_CODE;
                        x3_recordTextShow(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_RETAIL_MODE), 91, 86, 256, 31, 1.0f, 0,
                                          120);
                        break;
                    case MASTER_CODE_RETAIL:
                        x3_gMasterCodeActive = MASTER_CODE_DEBUG;
                        x3_gOptionWords.flags |= OPTION_MASTER_CODE;
                        x3_optionUnlocksUpdate(1);
                        x3_recordTextShow(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_DEBUG_MODE), 91, 96, 256, 31, 1.0f, 0,
                                          120);
                        break;
                    }
                }
            }
            switch (x3_gMasterCodeActive) {
            case MASTER_CODE_DEBUG:
                x3_xglFontSetFlags(x3_xglFontGetFlags() & 0xFFFD);
                x3_stateExchangeOn();
                break;
            case MASTER_CODE_RETAIL:
                x3_xglFontSetFlags(x3_xglFontGetFlags() & 0xFFFD);
                x3_stateExchangeOn();
                break;
            }
            x3_xglRenderLockClear();
            x3_pxyEnableFlag8();
            /* PORT: keep the model library's pre-draw frame settings before any model submission so
             * drawFlags match between logic frames and draw runs. */
            if (zstep_active()) {
                x3_pxyFrameSettingsKeep();
            }
            x3_voiceStartCountsReset();
            switch (x3_gScreenModeControlStorage.screenMode) {
            case SCREEN_TITLE_DELAY: x3_screenTitleDelayTick(); break;
            case SCREEN_EXITING: x3_screenExitUpdate(); break;
            case SCREEN_COUNTDOWN: x3_screenCountdownTick(); break;
            case SCREEN_TITLE: x3_titleScreenUpdate(); break;
            case SCREEN_MAIN_MENU: x3_mainMenuUpdate(); break;
            case SCREEN_HELP_MENU: x3_helpMenuUpdate(); break;
            case 6:
            case 11:
            case 15:
            case 19:
            case 28:
            case 30: x3_stageGroupMenuUpdate(); break;
            case 7:
            case 12:
            case 16:
            case 20:
            case 29:
            case 31: x3_stageMenuUpdate(); break;
            case SCREEN_PAUSE_MENU: x3_pauseMenuUpdate(); break;
            case SCREEN_STAGE_READY: x3_stageReadyUpdate(); break;
            case SCREEN_STAGE_START_MENU: x3_stageStartMenuUpdate(); break;
            case SCREEN_RESULT_MENU: x3_resultMenuUpdate(); break;
            case SCREEN_PLAY:
            case SCREEN_GAME_OVER:
            case SCREEN_STAGE_CLEAR: x3_boardPlayUpdate(); break;
            case SCREEN_CHARACTER_SELECT: x3_characterSelectUpdate(); break;
            case SCREEN_OPTIONS: x3_optionMenuUpdate(); break;
            case SCREEN_EDITOR: x3_boardEditorUpdate(); break;
            case SCREEN_EDITOR_MENU: x3_editorMenuUpdate(); break;
            case SCREEN_EDITOR_TOOLS_MENU: x3_editorToolsMenuUpdate(); break;
            case SCREEN_PASSWORD: x3_boardPasswordUpdate(); break;
            case SCREEN_EDITOR_NOTICE: x3_editorNoticeUpdate(); break;
            case SCREEN_BOARD_TITLE_INPUT: x3_boardTitleInputUpdate(); break;
            case SCREEN_EDITOR_HELP: x3_editorHelpUpdate(); break;
            case SCREEN_HELP_PAGES: x3_helpPagesUpdate(); break;
            case SCREEN_MILESTONE: x3_screenContinueOnButton(); break;
            }
            if ((x3_gScreenModeControlStorage.modeBits & 0x20) &&
                !(x3_gScreenModeControlStorage.previousModeBits & 0x20)) {
                x3_placedRecordSetup(106, 77, 470, 32, 1.0f, 0, -1);
                x3_placedRecordSetAlpha(106, 127.0f, 8.0f);
            }
            if (!(x3_gScreenModeControlStorage.modeBits & 0x20) &&
                (x3_gScreenModeControlStorage.previousModeBits & 0x20)) {
                x3_placedRecordFadeOutRange(106, 106);
            }
            if (x3_gScreenModeControlStorage.elapsedFrames == 60) {
                x3_placedRecordFadeOutRange(26, 41);
            }
            switch (x3_gScreenModeControlStorage.backgroundEnabled) {
            case -1:
                if (x3_gScreenModeControlStorage.backgroundFrame-- <= 0) {
                    x3_gScreenModeControlStorage.backgroundEnabled = 0;
                }
                break;
            case 1:
                if (x3_gScreenModeControlStorage.backgroundFrame++ >= 60) {
                    x3_gScreenModeControlStorage.backgroundEnabled = 0;
                }
                break;
            }
            x3_backgroundNetColorLatch();
            x3_gBackgroundNetColor[0] =
                x3_floatApproach(x3_gBackgroundNetColor[0], x3_gBackgroundNetColorTarget[0], 12.0f);
            x3_gBackgroundNetColor[1] =
                x3_floatApproach(x3_gBackgroundNetColor[1], x3_gBackgroundNetColorTarget[1], 12.0f);
            x3_gBackgroundNetColor[2] =
                x3_floatApproach(x3_gBackgroundNetColor[2], x3_gBackgroundNetColorTarget[2], 12.0f);
            x3_boardLoadUpdate();
            x3_lightSetApproachTarget();
            x3_backgroundFadeUpdate();
            /* PORT: the game's camera code reads its own pose, not the free camera's. */
            x3_freecam_restore();
            x3_boardCameraUpdate();
            x3_cameraSyncMove();
            /* PORT: keep the logic frame's cameras and apply the interpolated camera at x3_StepReached
             * before model submission, actor display and background grid projection so frustum culling,
             * near-camera fades and 2D projections match minigameDrawRun, and notify on camera cuts. */
            x3_xglStudioStepKeep(x3_xglStepLogicFrame());
            if (x3_xglStudioStepCut(0)) {
                x3_frame_camera_cut();
            }
            x3_xglStudioStepShow(x3_StepReached);
            if (x3_gMasterCodeActive == MASTER_CODE_DEBUG) {
                x3_debugDrawReset();
            }
            minigameTransformPoolStepAndDraw();
            x3_actorTableUpdate();
            x3_XenoActorDoit();
            x3_XenoActorDisp();
            x3_messageSystemStep();
            x3_gRenderStateBlock.finalPacketCallbacks[FINAL_PACKET_CALLBACK_PLACED_RECORDS] =
                x3_placedRecordsDrawCallback;
            x3_cdReadSlotsUpdate();
            x3_messageLogUpdate();
            x3_messageTableUpdate();
            x3_backgroundNetDraw();
            x3_xglSleepFrame();
            x3_gScreenModeControlStorage.previousModeBits = x3_gScreenModeControlStorage.modeBits;
            x3_gScreenModeControlStorage.frameParity = (x3_gScreenModeControlStorage.frameParity + 1) % 2;
            if (x3_gScreenModeControlStorage.screenMode == SCREEN_END) {
                break;
            }
        }
        x3_StepShown = 1.0f;

        x3_optionStateSave();
        x3_soundSlotsReset();
        x3_soundChannelsReset();
        x3_xglSleep();
    } while (x3_gScreenModeControlStorage.screenMode != SCREEN_END);

    for (resourceIndex = 0; resourceIndex < CHARACTER_BUFFER_COUNT; resourceIndex++) {
        x3_poolBlockFree(x3_gScreenModeControlStorage.modelBuffers[resourceIndex]);
        x3_poolBlockFree(x3_gScreenModeControlStorage.motionBuffers[resourceIndex]);
    }
    for (resourceIndex = 0; resourceIndex < RESOURCE_COUNT; resourceIndex++) {
        x3_poolBlockFree(x3_gLoadedResources[resourceIndex]);
    }
    x3_gRenderStateBlock.finalPacketCallbacks[FINAL_PACKET_CALLBACK_PLACED_RECORDS] = 0;
    x3_xglRenderGlobalFadeReset();
    x3_tiGlobalCollClearHandle();
    x3_stateExchangeOff();
    x3_XenoActorPoolInitDefault();
    x3_xglCullingMapClear();
    x3_xglRenderLockClear();
    /* The console's packet double buffer of the game (0xB00000, 0x180000 bytes) is not set again, see the start. */
    x3_xglSleep();
    x3_xglSleep();
    x3_messageSystemShutdown();
    if (x3_gScreenModeControlStorage.modeBits & SCREEN_MODE_SOFT_RESET) {
        x3_gameAbortRequest();
    }
}

/* Japanese mg1\jp\Message.Dat layout (OV04.OVL 0x00aa1dd4..0x00aa1df4): 1,024 16-bit offsets
   at 0x0000..0x07FF with text data directly at 0x0800 and no alignment/default-position tables.
   Entries from 0x1BA upward are shifted relative to the North American table (0x1BA..0x1BB by -1,
   0x1BC..0x366 by -3), and entries 0x1BD, 0x1BE and 0x376..0x3A4 lived in the Japanese overlay
   itself. Rebuilding the table in North American entry numbering keeps every OV04 caller intact. */
#define JP_TEXT_TABLE_ENTRIES 1024
#define JP_TEXT_DATA_OFFSET 0x800
#define JP_TEXT_DEFAULT_NONE -4096
#define JP_TEXT_PATCH_MAX 56

typedef struct JpTextPatch {
    s16 entryId;
    const char *text;
} JpTextPatch;

static int sJpTextOffsets[JP_TEXT_TABLE_ENTRIES];
static s16 sJpTextAlignments[JP_TEXT_TABLE_ENTRIES];
static s16 sJpTextDefaultX[JP_TEXT_TABLE_ENTRIES];
static s16 sJpTextDefaultY[JP_TEXT_TABLE_ENTRIES];

static const char *jp_text_literal(const char *text) {
    return text;
}

static void jp_patch_add(JpTextPatch *patches, s32 *count, s16 entryId, const char *text) {
    if (*count < JP_TEXT_PATCH_MAX) {
        patches[*count].entryId = entryId;
        patches[*count].text = text;
        (*count)++;
    }
}

static void x3_jpTextTableBuild(s32 fileSize) {
    const u16 *rawOffsets = (const u16 *)x3_gLoadedResources[0];
    const unsigned char *rawData = (const unsigned char *)x3_gLoadedResources[0] + JP_TEXT_DATA_OFFSET;
    s32 rawDataSize = fileSize > JP_TEXT_DATA_OFFSET ? fileSize - JP_TEXT_DATA_OFFSET : 0;
    JpTextPatch patches[JP_TEXT_PATCH_MAX];
    s32 patchCount = 0;
    const char *congrats = jp_text_literal(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_CONGRATULATIONS));
    const char *worldYours = jp_text_literal(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_WORLD_IS_YOURS));
    const char *worldClear = jp_text_literal(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_WORLD_CLEAR));
    const char *tryOtherWorld = jp_text_literal(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_TRY_OTHER_WORLD));
    const char *tryOtherStage = jp_text_literal(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_TRY_OTHER_STAGE));
    const char *seeYouAgain = jp_text_literal(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_SEE_YOU_AGAIN));
    const char *playMainGame = jp_text_literal(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_PLAY_NAME_III));
    s32 totalSize;
    unsigned char *blob;
    s32 writePos;
    s32 i;

    jp_patch_add(patches, &patchCount, 0x1BD, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_START));
    jp_patch_add(patches, &patchCount, 0x1BE, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_T863D082F));
    jp_patch_add(patches, &patchCount, 0x376, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_TIME_RANK_N1ST_H1_M1));
    jp_patch_add(patches, &patchCount, 0x377, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_NUMS_RANK_N1ST_NUM1_PTS));
    jp_patch_add(patches, &patchCount, 0x378, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_LF_L_NR_N_BLS));
    jp_patch_add(patches, &patchCount, 0x379, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_XX_YY_ZZ));
    jp_patch_add(patches, &patchCount, 0x37A, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_PRESS_START_BUTTON));
    jp_patch_add(patches, &patchCount, 0x37B, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_NOW_LOADING));
    jp_patch_add(patches, &patchCount, 0x37C, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_MODE_SELECT));
    jp_patch_add(patches, &patchCount, 0x37D, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_EDIT_MODE));
    jp_patch_add(patches, &patchCount, 0x37E, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_TUTORIAL));
    jp_patch_add(patches, &patchCount, 0x37F, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_GAME_OVER));
    jp_patch_add(patches, &patchCount, 0x380, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_SEE_YOU_AGAIN_2));
    jp_patch_add(patches, &patchCount, 0x381, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_FATAL_ERROR));
    jp_patch_add(patches, &patchCount, 0x382, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_YES));
    jp_patch_add(patches, &patchCount, 0x383, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_GOOD));
    jp_patch_add(patches, &patchCount, 0x384, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_NICE));
    jp_patch_add(patches, &patchCount, 0x385, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_GREAT));
    jp_patch_add(patches, &patchCount, 0x386, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_AMAZING));
    jp_patch_add(patches, &patchCount, 0x387, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_WONDERFUL));
    jp_patch_add(patches, &patchCount, 0x388, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_FANTASTICK));
    jp_patch_add(patches, &patchCount, 0x389, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_PRESS));
    jp_patch_add(patches, &patchCount, 0x38A, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_START_2));
    jp_patch_add(patches, &patchCount, 0x38B, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_BUTTON));
    jp_patch_add(patches, &patchCount, 0x38C, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_ABCDEFGHIJKLMN));
    jp_patch_add(patches, &patchCount, 0x38D, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_OPQRSTUVWXYZ));
    jp_patch_add(patches, &patchCount, 0x38E, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_N0123456789));
    jp_patch_add(patches, &patchCount, 0x38F, congrats);
    jp_patch_add(patches, &patchCount, 0x390, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_EDIT_WORLD_CLEAR));
    jp_patch_add(patches, &patchCount, 0x391, congrats);
    jp_patch_add(patches, &patchCount, 0x392, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_THIS_IS_YOUR_GAME));
    jp_patch_add(patches, &patchCount, 0x393, congrats);
    jp_patch_add(patches, &patchCount, 0x394, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_TRY_BONUS_WORLD));
    jp_patch_add(patches, &patchCount, 0x395, x3_text(X3_TEXT_OV04_MINIGAME_MAIN_WORLD_END));
    jp_patch_add(patches, &patchCount, 0x396, seeYouAgain);
    jp_patch_add(patches, &patchCount, 0x397, worldYours);
    jp_patch_add(patches, &patchCount, 0x398, tryOtherWorld);
    jp_patch_add(patches, &patchCount, 0x399, worldYours);
    jp_patch_add(patches, &patchCount, 0x39A, playMainGame);
    jp_patch_add(patches, &patchCount, 0x39B, worldYours);
    jp_patch_add(patches, &patchCount, 0x39C, tryOtherWorld);
    jp_patch_add(patches, &patchCount, 0x39D, worldClear);
    jp_patch_add(patches, &patchCount, 0x39E, tryOtherStage);
    jp_patch_add(patches, &patchCount, 0x39F, worldClear);
    jp_patch_add(patches, &patchCount, 0x3A0, tryOtherStage);
    jp_patch_add(patches, &patchCount, 0x3A1, worldClear);
    jp_patch_add(patches, &patchCount, 0x3A2, playMainGame);
    jp_patch_add(patches, &patchCount, 0x3A3, worldClear);
    jp_patch_add(patches, &patchCount, 0x3A4, seeYouAgain);

    totalSize = rawDataSize + 1;
    for (i = 0; i < patchCount; i++) {
        totalSize += (s32)strlen(patches[i].text) + 1;
    }

    blob = x3_poolBlockAlloc(totalSize);
    if (rawDataSize > 0) {
        memcpy(blob, rawData, (size_t)rawDataSize);
    }
    blob[rawDataSize] = 0;

    for (i = 0; i < JP_TEXT_TABLE_ENTRIES; i++) {
        sJpTextOffsets[i] = rawDataSize;
        sJpTextAlignments[i] = 0;
        sJpTextDefaultX[i] = JP_TEXT_DEFAULT_NONE;
        sJpTextDefaultY[i] = JP_TEXT_DEFAULT_NONE;
    }
    for (i = 0; i <= 0x1B9; i++) {
        if ((s32)rawOffsets[i] < rawDataSize) {
            sJpTextOffsets[i] = (int)rawOffsets[i];
        }
    }
    if ((s32)rawOffsets[0x1BA] < rawDataSize) {
        sJpTextOffsets[0x1BB] = (int)rawOffsets[0x1BA];
    }
    if ((s32)rawOffsets[0x1BB] < rawDataSize) {
        sJpTextOffsets[0x1BC] = (int)rawOffsets[0x1BB];
    }
    for (i = 0x1BF; i <= 0x369; i++) {
        u16 offset = rawOffsets[i - 3];
        if ((s32)offset < rawDataSize) {
            sJpTextOffsets[i] = (int)offset;
        }
    }

    writePos = rawDataSize + 1;
    for (i = 0; i < patchCount; i++) {
        s32 len = (s32)strlen(patches[i].text) + 1;
        memcpy(blob + writePos, patches[i].text, (size_t)len);
        sJpTextOffsets[patches[i].entryId] = writePos;
        writePos += len;
    }

    x3_poolBlockFree(x3_gLoadedResources[0]);
    x3_gLoadedResources[0] = blob;
    x3_gTextOffsets = sJpTextOffsets;
    x3_gTextAlignments = sJpTextAlignments;
    x3_gTextDefaultX = sJpTextDefaultX;
    x3_gTextDefaultY = sJpTextDefaultY;
    x3_gTextData = blob;
}

static void x3_jpRecordImagesPatch(void) {
    /* Japanese mg1\jp\Picture.xtx (OV04.OVL 0x00aa5098): the title logo is "GeMix!?" and the
       three HUD icons below it sit nine pixels higher than in the North American "HaKox" sheet. */
    static const struct {
        s16 index;
        RecordImage image;
    } jpImages[13] = {
        {0, {0, 0, 76, 42, 776}},    {1, {76, 0, 73, 42, 776}},    {2, {149, 0, 76, 42, 776}},
        {3, {0, 42, 34, 42, 792}},   {4, {34, 42, 34, 42, 792}},   {5, {68, 42, 73, 42, 792}},
        {6, {141, 42, 18, 42, 792}}, {7, {169, 42, 53, 42, 792}},  {8, {0, 184, 256, 10, 808}},
        {9, {0, 88, 95, 96, 796}},   {75, {96, 89, 37, 36, 812}},  {76, {167, 89, 32, 31, 812}},
        {77, {134, 89, 32, 31, 812}},
    };
    s32 i;

    for (i = 0; i < 13; i++) {
        x3_gRecordImages[jpImages[i].index] = jpImages[i].image;
    }
}

/* Loads the OV04 files, the four characters and, when stages stay in memory, the stages, showing the messages that are
   unlocked so far. */
void x3_loadingScreenRun(void) {
    struct CdFileRequest fileRequest;
    char stagePath[] = "mg1\\com\\Stage\\Stage_0000.BMP";
    s16 characterOrder[LOADING_VOICE_COUNT];
    s16 fileIndex = 2;
    s16 loadSection = 0;
    s16 readWait = 0;
    s16 boardEntry = -1;
    unsigned char *stageFileBoard = (unsigned char *)x3_gSpareBoard;
    BoardImage *stageBoard;
    s16 voicesPlayed;
    s32 keepLoading;
    s32 i;
    s32 unlockReady;

    x3_globalFadeStart(0);
    x3_gOptionWords.flags |= 0x200;
    x3_xglCdFileRequestClear(&fileRequest);
    voicesPlayed = 0;
    for (i = 0; i < RESOURCE_COUNT; i++) {
        x3_gLoadedResources[i] = 0;
    }
    stageFileBoard += STAGE_FILE_BOARD_OFFSET;
    stageBoard = x3_gSpareBoard;
    for (i = 0; i < CHARACTER_BUFFER_COUNT; i++) {
        x3_gScreenModeControlStorage.modelBuffers[i] = x3_poolBlockAlloc(CHARACTER_MODEL_BUFFER_SIZE);
        x3_gScreenModeControlStorage.motionBuffers[i] = x3_poolBlockAlloc(CHARACTER_MOTION_BUFFER_SIZE);
    }
    x3_gScreenModeControlStorage.elapsedFrames = 0;
    x3_gScreenModeControlStorage.unlockStep = 0;
    fileRequest.path = sMessagePath;
    x3_xglGetLanguageCode(sMessagePath + 4);
    x3_gLoadedResources[0] = x3_xglCdReadRecordAllocate(&fileRequest);
    x3_xglFontDebugPrintf(4, 4, "Load:%s", fileRequest.path);
    while (x3_xglCdReadQueuedCount(0) != 0) {
        x3_xglSleep();
    }
    if (x3_release_is_japanese()) {
        x3_jpTextTableBuild(x3_xglCdGetFileSize(sMessagePath));
        x3_jpRecordImagesPatch();
    } else {
        x3_gTextOffsets = x3_gLoadedResources[0];
        x3_gTextAlignments = (s16 *)(x3_gTextOffsets + TEXT_ALIGNMENTS_OFFSET);
        x3_gTextDefaultX = (s16 *)(x3_gTextOffsets + TEXT_DEFAULT_X_OFFSET);
        x3_gTextDefaultY = (s16 *)(x3_gTextOffsets + TEXT_DEFAULT_Y_OFFSET);
        x3_gTextData = (unsigned char *)(x3_gTextOffsets + TEXT_DATA_OFFSET);
    }
    x3_stageTextTemplatesInit();
    fileRequest.path = sPicturePath;
    x3_xglGetLanguageCode(sPicturePath + 4);
    x3_gLoadedResources[1] = x3_xglCdReadRecordAllocate(&fileRequest);
    x3_xglFontDebugPrintf(4, 4, "Load:%s", fileRequest.path);
    while (x3_xglCdReadQueuedCount(0) != 0) {
        x3_xglSleep();
    }
    for (i = 0; i < LOADING_VOICE_COUNT; i++) {
        characterOrder[i] = i;
    }
    for (i = 0; i < LOADING_VOICE_COUNT; i++) {
        s16 pickA = x3_Get_Rnd(0, 3);
        s16 pickB = x3_Get_Rnd(0, 3);
        s16 swapValue = characterOrder[pickA];

        characterOrder[pickA] = characterOrder[pickB];
        characterOrder[pickB] = swapValue;
    }
    keepLoading = 1;
    x3_messageLogAddEntry(0x1BB);
    x3_recordTextShowEntry(0x37B, 16, 64, 128, 32, 0.8f, 0, -1);
    do {
        int stepMode = zrt_clock_mode() == ZRT_CLOCK_STEP;
        uint64_t deadline = stepMode ? 0 : zp_time_ns() + 10000000ULL;

        while (keepLoading) {
            switch (readWait) {
            case 0:
                switch (loadSection) {
                case LOAD_SECTION_RESOURCES:
                    fileRequest.path = x3_gResourcePaths[fileIndex];
                    readWait = 1;
                    x3_gLoadedResources[fileIndex] = x3_xglCdReadRecordAllocate(&fileRequest);
                    break;
                case LOAD_SECTION_CHARACTERS:
                    readWait = 1;
                    x3_cdReadSlotStart(0, CHARACTER_FILES(x3_gOptionWords.characterIndex[fileIndex]).modelFile,
                                       x3_gScreenModeControlStorage.modelBuffers[fileIndex]);
                    x3_cdReadSlotStart(1, CHARACTER_FILES(x3_gOptionWords.characterIndex[fileIndex]).motionFile,
                                       x3_gScreenModeControlStorage.motionBuffers[fileIndex]);
                    x3_cdReadSlotStart(2, x3_gOptionWords.characterIndex[fileIndex] + 1, 0);
                    break;
                case LOAD_SECTION_STAGES:
                    if (x3_gScreenModeControlStorage.stageCacheLoaded[fileIndex] == 1) {
                        fileIndex++;
                    } else {
                        boardEntry = fileIndex + 2;
                        stagePath[20] = fileIndex / 100 + '0';
                        stagePath[21] = fileIndex / 10 % 10 + '0';
                        stagePath[23] = fileIndex % 10 + '0';
                        if (fileIndex % 45 == 0 && voicesPlayed < LOADING_VOICE_COUNT) {
                            x3_characterVoicePlay(characterOrder[voicesPlayed], x3_Get_Rnd(1, 10));
                            voicesPlayed++;
                        }
                        if (x3_xglCdGetFileSize(stagePath) <= 0) {
                            fileIndex++;
                        } else {
                            x3_xglCdReadFile(stagePath, x3_gSpareBoard, 2, (CdCompletionCallback *)1);
                            readWait = 1;
                        }
                    }
                    break;
                }
            case 1:
                switch (loadSection) {
                case LOAD_SECTION_RESOURCES:
                    if (x3_xglCdReadQueuedCount(0) == 0) {
                        fileIndex++;
                        readWait = 0;
                        if (fileIndex >= RESOURCE_COUNT) {
                            loadSection++;
                            fileIndex = 0;
                            keepLoading = loadSection < LOAD_SECTION_DONE;
                        }
                    }
                    break;
                case LOAD_SECTION_CHARACTERS:
                    x3_cdReadSlotsUpdate();
                    if (x3_xglCdReadFileTable[0].state == 3 && x3_xglCdReadFileTable[1].state == 3 &&
                        x3_xglCdReadFileTable[2].state == 3) {
                        x3_actorFilesLoad(fileIndex, -1, -1, 1);
                        switch (fileIndex) {
                        case 0:
                            x3_soundBankLoad(10, -1, 1);
                            x3_gScreenModeControlStorage.modeBits &= ~0x1000;
                            break;
                        case 1:
                            x3_soundBankLoad(11, -1, 1);
                            x3_gScreenModeControlStorage.modeBits &= ~0x2000;
                            break;
                        case 2:
                            x3_soundBankLoad(12, -1, 1);
                            x3_gScreenModeControlStorage.modeBits &= ~0x4000;
                            break;
                        case 3:
                            x3_soundBankLoad(13, -1, 1);
                            x3_gScreenModeControlStorage.modeBits &= ~0x8000;
                            break;
                        }
                        fileIndex++;
                        readWait = 0;
                        if (fileIndex >= SELECTED_CHARACTER_COUNT) {
                            loadSection++;
                            fileIndex = 0;
                            /* kept: the goto reaches the loadSection test after the last case, as in the original. */
                            if (x3_gOptionWords.flags & OPTION_STAGE_ONMEMORY) {
                                goto checkRunning;
                            }
                            loadSection = LOAD_SECTION_DONE;
                            keepLoading = 0;
                        }
                    }
                    break;
                case LOAD_SECTION_STAGES:
                    if (x3_xglCdServiceIfPending() == 0) {
                        memmove(x3_gSpareBoard, stageFileBoard, sizeof(BoardImage));
                        x3_gBoardTable[boardEntry] = *stageBoard;
                        x3_gScreenModeControlStorage.stageCacheLoaded[fileIndex] = 1;
                        fileIndex++;
                        readWait = 0;
                        if (fileIndex >= STAGE_COUNT) {
                            loadSection++;
                            fileIndex = 0;
                            keepLoading = loadSection < LOAD_SECTION_DONE;
                        }
                    }
                    break;
                checkRunning:
                    keepLoading = loadSection < LOAD_SECTION_DONE;
                    break;
                }
                break;
            }
            if (stepMode || !keepLoading) {
                break;
            }
            {
                uint64_t now = zp_time_ns();
                if (now >= deadline) {
                    break;
                }
                if (readWait == 1) {
                    x3_xglCdDrainControlThread((unsigned int)((deadline - now) / 1000ULL));
                }
            }
        }
        switch (loadSection) {
        case LOAD_SECTION_RESOURCES: x3_xglFontDebugPrintf(4, 4, "Load:%s", fileRequest.path); break;
        case LOAD_SECTION_CHARACTERS:
            x3_xglFontDebugPrintf(4, 4, "Load Char:%8d", x3_gOptionWords.characterIndex[fileIndex]);
            break;
        case LOAD_SECTION_STAGES: x3_xglFontDebugPrintf(4, 4, "Load Stage:%s", stagePath); break;
        default: break;
        }
        if (loadSection > 0 || (loadSection == 0 && fileIndex >= 16)) {
            if (x3_gScreenModeControlStorage.elapsedFrames % 30 == 0) {
                unlockReady = 0;
                for (; x3_gScreenModeControlStorage.unlockStep < 24; x3_gScreenModeControlStorage.unlockStep++) {
                    switch (x3_gScreenModeControlStorage.unlockStep) {
                    case 0:
                        if (!(x3_gOptionWords.flags & 0x80)) {
                            unlockReady = 1;
                        }
                        break;
                    case 1:
                    case 2:
                        if (x3_gOptionWords.flags & 0x80) {
                            unlockReady = 1;
                        }
                        break;
                    case 3:
                    case 4:
                        if (x3_gScreenModeControlStorage.unlockedStages == 1) {
                            unlockReady = 1;
                        }
                        break;
                    case 5:
                        if (x3_gScreenModeControlStorage.unlockedStages == 2) {
                            unlockReady = 1;
                        }
                        break;
                    case 6:
                        if (x3_gScreenModeControlStorage.unlockedStages == 3) {
                            unlockReady = 1;
                        }
                        break;
                    case 7:
                        if (x3_gScreenModeControlStorage.unlockedStages == 4) {
                            unlockReady = 1;
                        }
                        break;
                    case 8:
                        if (x3_gScreenModeControlStorage.unlockedStages == 5) {
                            unlockReady = 1;
                        }
                        break;
                    case 9:
                        if (x3_gScreenModeControlStorage.unlockedStages == 6) {
                            unlockReady = 1;
                        }
                        break;
                    case 10:
                        if (x3_gScreenModeControlStorage.unlockedStages == 1) {
                            unlockReady = 1;
                        }
                        break;
                    case 11:
                        if (x3_gScreenModeControlStorage.unlockedStages == 2) {
                            unlockReady = 1;
                        }
                        break;
                    case 12:
                        if (x3_gScreenModeControlStorage.unlockedStages == 3) {
                            unlockReady = 1;
                        }
                        break;
                    case 13:
                        if (x3_gScreenModeControlStorage.unlockedStages == 4) {
                            unlockReady = 1;
                        }
                        break;
                    case 14:
                        if (x3_gScreenModeControlStorage.unlockedStages == 5) {
                            unlockReady = 1;
                        }
                        break;
                    default: unlockReady = 1; break;
                    }
                    if (unlockReady == 1) {
                        x3_messageLogAddEntry(0x1BF + x3_gScreenModeControlStorage.unlockStep++);
                        x3_voicePlay(
                            -1, 1,
                            x3_intMaxCapped(
                                ZGS_DOUBLE(20.0 - __builtin_fabs(20 - x3_gScreenModeControlStorage.unlockStep)), 0,
                                20));
                        break;
                    }
                }
            }
            x3_gScreenModeControlStorage.elapsedFrames++;
        }
        /* Get_Rnd(0, 0) is always 0: the placed record is rescaled on every frame of the loading screen. */
        if (x3_Get_Rnd(0, 0) == 0) {
            x3_placedRecordSetScale(x3_Get_Rnd(0, 12) + 16, x3_Get_Rnd(70, 200) / 200.0f, 4.0f);
        }
        x3_messageLogUpdate();
        x3_placedRecordsDraw();
        x3_messageSystemStep();
        x3_xglSleep();
    } while (keepLoading);
    x3_gWorldTable = x3_gLoadedResources[2]; /* World.Dat, the stage group table */
}

/* Loads sound bank `bank` + 0x100 from OV04 file `fileNumber` (or, when `useLoadedBank` is set, from the data already
   at xglCdReadFileTable[2].result) and waits until the sound driver has taken it. */
void x3_soundBankLoad(int bank, s16 fileNumber, signed char useLoadedBank) {
    struct CdFileRequest fileRequest;
    void *bankData;

    if (!useLoadedBank) {
        x3_xglCdFileRequestClear(&fileRequest);
        fileRequest.path = x3_gSoundFilePaths[fileNumber];
        bankData = x3_xglCdReadRecordAllocate(&fileRequest);
        while (x3_xglCdReadQueuedCount(0) != 0) {
            x3_xglSleep();
        }
    } else {
        bankData = x3_xglCdReadFileTable[2].result;
    }
    x3_seBankInstall(bank + SE_BANK_ID_BASE, bankData);
    while (x3_seBankBusy(bank + SE_BANK_ID_BASE) > 0) {
        x3_xglSleep();
    }
    x3_poolBlockFree(bankData);
}

/* One frame of a board being played: the spawns, the lift speed, the cheats and the pause and result menus. */
void x3_boardPlayUpdate(void) {
    s32 port;

    x3_hudUpdateTimer();
    x3_boardScriptUpdate();
    if (x3_gScreenModeControlStorage.inputDelayTicks > 0) {
        x3_gScreenModeControlStorage.inputDelayTicks--;
    }
    if ((x3_gScreenModeControlStorage.modeBits & SCREEN_MODE_PAUSED) ||
        x3_gScreenModeControlStorage.inputDelayTicks > 0) {
        return;
    }
    if (x3_gMasterCodeActive == MASTER_CODE_DEBUG && (x3_PadData[1].pressed & PAD_UP)) {
        x3_actorTableSpawn(-1, 1);
    }
    if (x3_gScreenModeControlStorage.screenMode != SCREEN_GAME_OVER &&
        x3_gScreenModeControlStorage.screenMode != SCREEN_RESULT_MENU && !(x3_gScreenModeControlStorage.modeBits & 8)) {
        if (--x3_gScreenModeControlStorage.spawnDelayTicks <= 0 || x3_actorTableCountActive() <= 0) {
            x3_actorTableSpawn(-1, 1);
            x3_gScreenModeControlStorage.spawnRateIndex = x3_gScreenModeControlStorage.spawnedCount;
            if (x3_gScreenModeControlStorage.spawnRateIndex >= SPAWN_RATE_LEVEL_COUNT) {
                x3_gScreenModeControlStorage.spawnRateIndex = SPAWN_RATE_LEVEL_COUNT - 1;
            }
            x3_gScreenModeControlStorage.spawnDelayTicks =
                x3_Get_Rnd(x3_gSpawnDelayMinimums[x3_gSpawnRateLevels[x3_gScreenModeControlStorage.spawnRateIndex]],
                           x3_gSpawnDelayMaximums[x3_gSpawnRateLevels[x3_gScreenModeControlStorage.spawnRateIndex]]);
        }
    }
    if (x3_gScreenModeControlStorage.screenMode != SCREEN_STAGE_CLEAR) {
        x3_stageCheckGameOver();
    }
    x3_gScreenModeControlStorage.speedLevel = 0;
    if (!(x3_gScreenModeControlStorage.modeBits & SCREEN_MODE_DEMO_INPUT)) {
        for (port = 0; port < 2; port++) {
            if (x3_PadData[port].held & PAD_L1) {
                x3_gScreenModeControlStorage.speedLevel++;
            }
            if (x3_PadData[port].held & PAD_L2) {
                x3_gScreenModeControlStorage.speedLevel++;
            }
            if ((x3_PadData[port].pressed & PAD_R1) || (x3_PadData[port].pressed & PAD_R2) ||
                ((x3_gOptionWords.flags & 0x1000) &&
                 ((x3_PadData[port].pressed & PAD_UP) || (x3_PadData[port].pressed & PAD_DOWN) ||
                  (x3_PadData[port].pressed & PAD_LEFT) || (x3_PadData[port].pressed & PAD_RIGHT)))) {
                x3_actorTableHurryLongestSpawn();
            }
        }
    }
    if (x3_gScreenModeControlStorage.demoButtons & PAD_L2) {
        x3_gScreenModeControlStorage.speedLevel += 2;
    }
    if (x3_gScreenModeControlStorage.speedLevel > SPEED_LEVEL_MAX) {
        x3_gScreenModeControlStorage.speedLevel = SPEED_LEVEL_MAX;
    }
    if (x3_gScreenModeControlStorage.comboTimer != -1) {
        if (x3_gScreenModeControlStorage.comboTimer-- <= 0) {
            x3_hudShowComboMessage();
        }
    }
    if (x3_gMasterCodeActive == MASTER_CODE_DEBUG && (x3_PadData[0].held & PAD_L1) && (x3_PadData[0].held & PAD_L2) &&
        (x3_PadData[0].heldAndPressed & (PAD_R1 | PAD_R2 | PAD_PRESSED(PAD_TRIANGLE))) ==
            (PAD_R1 | PAD_R2 | PAD_PRESSED(PAD_TRIANGLE))) {
        x3_gScreenModeControlStorage.screenMode = SCREEN_STAGE_CLEAR;
        x3_gScreenModeControlStorage.countdownTicks = 0;
        x3_soundPlay(-1, 2, 2);
        x3_placedRecordFadeOutRange(42, 73);
        x3_recordTextShow(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_CHEAT_CLEAR), 42, 96, 320, 30, 1.0f, 0, -1);
        x3_recordTextShowEntry(0x389, 58, 408, 378, 16, 0.5f, 0, -1);
        x3_recordTextShowEntry(0x38A, 63, 408, 398, 16, 0.5f, 0, -1);
        x3_recordTextShowEntry(0x38B, 68, 400, 418, 16, 0.5f, 0, -1);
    }
    if (x3_gMasterCodeActive == MASTER_CODE_DEBUG && (x3_PadData[0].held & PAD_L1) && (x3_PadData[0].held & PAD_L2) &&
        (x3_PadData[0].heldAndPressed & (PAD_R1 | PAD_R2 | PAD_PRESSED(PAD_SQUARE))) ==
            (PAD_R1 | PAD_R2 | PAD_PRESSED(PAD_SQUARE))) {
        x3_gScreenModeControlStorage.countdownTicks = 0;
        x3_soundPlay(-1, 2, 3);
        x3_placedRecordFadeOutRange(42, 73);
        x3_recordTextShow(x3_text(X3_TEXT_OV04_MINIGAME_MAIN_CHEAT_OVER), 42, 111, 320, 30, 1.0f, 0, -1);
        x3_recordTextShowEntry(0x389, 58, 408, 378, 16, 0.5f, 0, -1);
        x3_recordTextShowEntry(0x38A, 63, 408, 398, 16, 0.5f, 0, -1);
        x3_recordTextShowEntry(0x38B, 68, 400, 418, 16, 0.5f, 0, -1);
        x3_hudChangeCharacterStock(-x3_gScreenModeControlStorage.characterStock);
        x3_actorTableRemoveRange(-1, -1);
        x3_stageCheckGameOver();
    }
    if (x3_gMasterCodeActive == MASTER_CODE_DEBUG && (x3_PadData[0].held & PAD_L1) && (x3_PadData[0].held & PAD_L2) &&
        (x3_PadData[0].heldAndPressed & (PAD_R1 | PAD_R2 | PAD_PRESSED(PAD_CIRCLE))) ==
            (PAD_R1 | PAD_R2 | PAD_PRESSED(PAD_CIRCLE))) {
        x3_hudAddProgress(1);
    }
    if (x3_gScreenModeControlStorage.screenMode != SCREEN_STAGE_CLEAR &&
        x3_gScreenModeControlStorage.screenMode != SCREEN_GAME_OVER) {
        if ((x3_PadData[0].pressed & PAD_START) || (x3_PadData[1].pressed & PAD_START)) {
            x3_messageLogAddEntry(0x1BD);
            x3_gScreenModeControlStorage.modeBits |= SCREEN_MODE_PAUSED;
            x3_stageReadyOpen();
        } else if (x3_PadData[0].pressed & PAD_SELECT) {
            x3_gScreenModeControlStorage.modeBits |= SCREEN_MODE_PAUSED;
            x3_pauseMenuOpen();
            x3_menuCursorInit(0);
        }
    }
    switch (x3_gScreenModeControlStorage.screenMode) {
    case SCREEN_GAME_OVER:
        if ((x3_PadData[0].pressed & PAD_START) || x3_gScreenModeControlStorage.countdownTicks++ >= 120) {
            if (x3_gScreenModeControlStorage.modeBits & 4) {
                x3_boardEditorOpen(1);
                x3_menuCursorInit(0);
                break;
            }
            x3_stageStartMenuOpen();
            x3_menuCursorInit(0);
        }
        x3_placedRecordSetScale(x3_Get_Rnd(0, 16) + 58, x3_Get_Rnd(25, 75) / 100.0f, 4.0f);
        x3_placedRecordSetScale(x3_Get_Rnd(0, 16) + 58, x3_Get_Rnd(25, 75) / 100.0f, 4.0f);
        break;
    case SCREEN_STAGE_CLEAR:
        x3_gScreenModeControlStorage.countdownTicks++;
        if (x3_PadData[0].pressed & PAD_START) {
            if (x3_gScreenModeControlStorage.modeBits & 4) {
                x3_boardEditorOpen(1);
                x3_menuCursorInit(0);
                break;
            }
            x3_gScreenModeControlStorage.resultRows[0] =
                x3_bestTimeInsert(x3_gScreenModeControlStorage.stageNumber, x3_gScreenModeControlStorage.elapsedFrames);
            x3_gScreenModeControlStorage.resultRows[1] = x3_bestScoreInsert(
                x3_gScreenModeControlStorage.stageNumber,
                x3_gScreenModeControlStorage.characterStock + x3_gScreenModeControlStorage.progressCount);
            x3_messageCloseKind(0x1D);
            x3_resultMenuOpen();
            x3_menuCursorInit(0);
        }
        x3_placedRecordSetScale(x3_Get_Rnd(0, 16) + 58, x3_Get_Rnd(25, 75) / 100.0f, 4.0f);
        x3_placedRecordSetScale(x3_Get_Rnd(0, 16) + 58, x3_Get_Rnd(25, 75) / 100.0f, 4.0f);
        break;
    default: x3_gScreenModeControlStorage.elapsedFrames++; break;
    }
}

/* Places the open messages at their actor, transform or position and draws them, except in photo mode. */
void x3_messageTableUpdate(void) {
    s32 messageSlot;

    if (!(x3_gOptionWords.flags & OPTION_PHOTO_MODE)) {
        for (messageSlot = 0; messageSlot < MESSAGE_COUNT; messageSlot++) {
            s16 actor = x3_gScreenModeControlStorage.messageTable.messageActor[messageSlot];

            if (actor != -1 && x3_gMovingActorSlots.slots[actor].id != -1) {
                TransformPosition position;

                position = x3_gMovingActorSlots.slots[actor].position;
                position.vector.y += x3_gMovingActorSlots.slots[actor].extent.vector.y;
                x3_textStepSetPosition(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step,
                                       &position.vector);
            } else {
                s16 transform = x3_gScreenModeControlStorage.messageTable.messageTransform[messageSlot];

                if (transform != -1) {
                    x3_textStepSetPosition(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step,
                                           &x3_gTransformPool->slots[transform].position.vector);
                } else if (x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector.w ==
                           MESSAGE_POSITION_WORLD) {
                    x3_textStepSetPosition(
                        &x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step,
                        &x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector);
                } else if (x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector.w ==
                           MESSAGE_POSITION_SCREEN) {
                    x3_textStepSetPosition(
                        &x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step,
                        &x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector);
                }
            }
            x3_stepStateSetRectFixed(
                &x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step,
                x3_gScreenModeControlStorage.textX[messageSlot], x3_gScreenModeControlStorage.textY[messageSlot],
                x3_gScreenModeControlStorage.textX[messageSlot] + x3_gScreenModeControlStorage.textWidth[messageSlot],
                x3_gScreenModeControlStorage.textY[messageSlot] + x3_gScreenModeControlStorage.textHeight[messageSlot]);
            x3_textStepUpdateFrame(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step);
        }
    }
}

/* Opens a message in a free slot and returns the slot, -1 when there is none. With an actor, a transform, a world or a
   screen position the message follows it. messageFlags: 1 and 2 not sure, 4 centred. */
int x3_messageShow(char *text, s16 messageKind, s16 x, s16 y, s16 actor, s16 transform, Vector4 *world, Vector4 *screen,
                   f32 scale, signed char messageFlags, int color) {
    s16 messageSlot;

    for (messageSlot = 0; messageSlot < MESSAGE_COUNT; messageSlot++) {
        if (x3_gScreenModeControlStorage.messageTable.messageActive[messageSlot] == 0) {
            break;
        }
    }
    if (messageSlot == MESSAGE_COUNT) {
        return -1;
    }
    if (color == -1) {
        color = 0x6C2F4F5F;
    }
    x3_textStepInitDefaults(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step);
    if (messageFlags & 2) {
        x3_blendStateSetModeFlag(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step, 1);
    } else {
        x3_blendStateSetModeFlag(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step, 0);
    }
    /* kept: the address of the step is taken explicitly; it decides the emitted address computation. */
    (&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step)->textFlags |= 1;
    if (messageFlags & 1) {
        (&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step)->textFlags |= 0x300;
    }
    x3_stepStateSetup(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step, text, 0);
    x3_textStepSetSortKey(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step, scale);
    if (color != -1) {
        x3_textStepSetColourText(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step, color);
    }
    if (actor == -1 && transform == -1 && world == 0 && screen == 0) {
        (&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step)->textFlags |= 2;
    }
    x3_gScreenModeControlStorage.messageTable.messageActor[messageSlot] = -1;
    x3_gScreenModeControlStorage.messageTable.messageTransform[messageSlot] = -1;
    x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].components[3] = 0.0f;
    if (actor != -1) {
        x3_gScreenModeControlStorage.messageTable.messageActor[messageSlot] = actor;
        x3_gScreenModeControlStorage.messageTable.messageTransform[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].components[3] = 0.0f;
    }
    if (transform != -1) {
        x3_gScreenModeControlStorage.messageTable.messageActor[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messageTransform[messageSlot] = transform;
        x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].components[3] = 0.0f;
    }
    if (world != 0) {
        x3_gScreenModeControlStorage.messageTable.messageActor[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector = *world;
        x3_gScreenModeControlStorage.messageTable.messageTransform[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].components[3] = MESSAGE_POSITION_WORLD;
    }
    if (screen != 0) {
        x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector = *screen;
        x3_gScreenModeControlStorage.messageTable.messageActor[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messageTransform[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].components[3] = MESSAGE_POSITION_SCREEN;
        (&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step)->textFlags |= 0x400;
    }
    x3_gScreenModeControlStorage.messageTable.messageActive[messageSlot] = 1;
    x3_gScreenModeControlStorage.messageTable.messageKind[messageSlot] = messageKind;
    x3_gScreenModeControlStorage.textX[messageSlot] = x;
    x3_gScreenModeControlStorage.textY[messageSlot] = y;
    x3_textStepGetScaledOffset(&x3_gScreenModeControlStorage.textWidth[messageSlot],
                               &x3_gScreenModeControlStorage.textHeight[messageSlot],
                               &x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step);
    if (messageFlags & MESSAGE_FLAG_CENTRED) {
        x3_gScreenModeControlStorage.textX[messageSlot] =
            (512.0f - x3_gScreenModeControlStorage.textWidth[messageSlot]) * 0.5f;
    }
    return messageSlot;
}

/* Shows the OV04 text entry (TEXT_ENTRY). A default position of the entry replaces x and y, and its alignment moves
   the message left, up or both by its size. */
int x3_messageShowEntry(s16 entryId, s16 messageKind, s16 x, s16 y, s16 actor, s16 transform, Vector4 *world,
                        Vector4 *screen, f32 scale, signed char messageFlags, int color) {
    s32 textOffset = x3_gTextOffsets[entryId];
    s32 messageSlot;

    if (x3_gTextDefaultX[entryId] >= TEXT_DEFAULT_LIMIT) {
        x = x3_gTextDefaultX[entryId];
    }
    if (x3_gTextDefaultY[entryId] >= TEXT_DEFAULT_LIMIT) {
        y = x3_gTextDefaultY[entryId];
    }
    messageSlot = x3_messageShow(x3_gTextData + textOffset, messageKind, x, y, actor, transform, world, screen, scale,
                                 messageFlags, color);
    if (x3_gTextDefaultX[entryId] == TEXT_DEFAULT_CENTRED) {
        x3_gScreenModeControlStorage.textX[messageSlot] =
            (512.0f - x3_gScreenModeControlStorage.textWidth[messageSlot]) * 0.5f;
        return messageSlot;
    }
    switch (x3_gTextAlignments[entryId]) {
    case TEXT_ALIGN_RIGHT:
        x3_gScreenModeControlStorage.textX[messageSlot] -= x3_gScreenModeControlStorage.textWidth[messageSlot];
        break;
    case TEXT_ALIGN_BOTTOM_RIGHT:
        x3_gScreenModeControlStorage.textX[messageSlot] -= x3_gScreenModeControlStorage.textWidth[messageSlot];
        x3_gScreenModeControlStorage.textY[messageSlot] -= x3_gScreenModeControlStorage.textHeight[messageSlot];
        break;
    case TEXT_ALIGN_BOTTOM:
        x3_gScreenModeControlStorage.textY[messageSlot] -= x3_gScreenModeControlStorage.textHeight[messageSlot];
        break;
    }
    return messageSlot;
}

/* Resets one message slot, or all 32 when selection is -1. */
void x3_messageSlotsReset(s16 selection) {
    s32 selectedFrom;
    s32 selectedTo;
    s32 messageSlot;

    if (selection == -1) {
        selectedFrom = 0;
        selectedTo = MESSAGE_COUNT - 1;
    } else {
        selectedFrom = selection;
        selectedTo = selection;
    }
    for (messageSlot = selectedFrom; messageSlot <= selectedTo; messageSlot++) {
        x3_textStepBeginClose(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step, 0);
        x3_gScreenModeControlStorage.messageTable.messageActive[messageSlot] = 0;
    }
}

/* Closes every open message of the kind. The original's scan ran one round past the table, where the kind is the actor
 * of message 0 and the flag a byte of the kind of message 0, and a match there closed a message made of the tables'
 * own bytes (B44: messageCloseKind and messageFindKind scan 33 messages of 32). */
void x3_messageCloseKind(s16 messageKind) {
    s32 messageSlot;

    for (messageSlot = 0; messageSlot < MESSAGE_COUNT; messageSlot++) {
        if (x3_gScreenModeControlStorage.messageTable.messageKind[messageSlot] == messageKind &&
            x3_gScreenModeControlStorage.messageTable.messageActive[messageSlot] == 1) {
            x3_textStepBeginClose(&x3_gScreenModeControlStorage.messageTable.messages[messageSlot].step, 0);
            x3_gScreenModeControlStorage.messageTable.messageActive[messageSlot] = 0;
        }
    }
}

/* Returns the first open message of the kind, -1 when there is none. The original's scan ran one round past the table
 * (see messageCloseKind). */
s16 x3_messageFindKind(s16 messageKind) {
    s32 messageSlot;

    for (messageSlot = 0; messageSlot < MESSAGE_COUNT; messageSlot++) {
        if (x3_gScreenModeControlStorage.messageTable.messageKind[messageSlot] == messageKind &&
            x3_gScreenModeControlStorage.messageTable.messageActive[messageSlot] == 1) {
            return messageSlot;
        }
    }
    return -1;
}

/* Clears every message slot: inactive, no actor or transform, position zero. */
void x3_messageTableClear(void) {
    s32 messageSlot;

    for (messageSlot = 0; messageSlot < MESSAGE_COUNT; messageSlot++) {
        x3_gScreenModeControlStorage.messageTable.messageActive[messageSlot] = 0;
        x3_gScreenModeControlStorage.messageTable.messageActor[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messageTransform[messageSlot] = -1;
        x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector.x =
            x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector.y =
                x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector.z =
                    x3_gScreenModeControlStorage.messageTable.messagePosition[messageSlot].vector.w = 0.0f;
    }
}

/* Moves and draws the lines of the message log, except in photo mode. */
void x3_messageLogUpdate(void) {
    s32 i;
    s16 newestLine;
    s32 rank;
    s32 lowerLine;
    MessageLogLine *line;
    f32 position[2];
    f32 width;
    f32 height;
    f32 fade;
    s16 rowFrame;

    if (x3_gOptionWords.flags & OPTION_PHOTO_MODE) {
        return;
    }
    x3_gScreenModeControlStorage.messageLogX = x3_floatApproach(x3_gScreenModeControlStorage.messageLogX,
                                                                x3_gScreenModeControlStorage.messageLogTargetX, 8.0f);
    x3_gScreenModeControlStorage.messageLogY = x3_floatApproach(x3_gScreenModeControlStorage.messageLogY,
                                                                x3_gScreenModeControlStorage.messageLogTargetY, 8.0f);
    x3_gScreenModeControlStorage.messageLogScale = x3_floatApproach(
        x3_gScreenModeControlStorage.messageLogScale, x3_gScreenModeControlStorage.messageLogTargetScale, 4.0f);
    x3_gScreenModeControlStorage.unk_170 =
        x3_floatApproach(x3_gScreenModeControlStorage.unk_170, x3_gScreenModeControlStorage.unk_174, 4.0f);
    if (x3_gScreenModeControlStorage.messageLogTimer-- <= 1) {
        x3_gScreenModeControlStorage.messageLogTimer = 0;
        x3_gScreenModeControlStorage.messageLogTargetY = 512.0f;
    }
    for (i = 0; i < MESSAGE_LOG_LINES; i++) {
        line = &x3_gScreenModeControlStorage.messageLog[i];
        if (line->state == -1) {
            continue;
        }
        if (line->rowStep != -1) {
            rowFrame = line->rowStep;
            line->rowStep++;
            line->extent.z =
                line->extent.w + zgs_console_div((line->rowTo - line->extent.w) * rowFrame, line->rowDuration);
            if (rowFrame >= line->rowDuration) {
                line->rowStep = line->rowDuration = -1;
            }
        }
        if (line->scaleStep != -1) {
            line->scaleX = x3_Get_ParaboraValue(1.0f, 1.0f, line->scaleStep, line->scaleDuration, 1.25f);
            line->scaleY = x3_Get_ParaboraValue(1.0f, 1.0f, line->scaleStep, line->scaleDuration, 1.25f);
            if (line->scaleStep++ >= line->scaleDuration) {
                line->scaleStep = line->scaleDuration = -1;
            }
        }
        if (line->extent.z + line->scaleY < 0.0f) {
            line->state = -1;
        }
    }
    newestLine = (x3_gScreenModeControlStorage.messageLogNext + MESSAGE_LOG_LINES - 1) % MESSAGE_LOG_LINES;
    x3_gScreenModeControlStorage.messageLog[newestLine].top =
        x3_gScreenModeControlStorage.messageLog[newestLine].extent.z -
        x3_gScreenModeControlStorage.messageLog[newestLine].scaleY;
    for (rank = 1; rank < MESSAGE_LOG_LINES; rank++) {
        i = (x3_gScreenModeControlStorage.messageLogNext - rank + MESSAGE_LOG_LINES - 1) % MESSAGE_LOG_LINES;
        lowerLine = (x3_gScreenModeControlStorage.messageLogNext - rank + MESSAGE_LOG_LINES) % MESSAGE_LOG_LINES;
        line = &x3_gScreenModeControlStorage.messageLog[i];
        line->top =
            x3_gScreenModeControlStorage.messageLog[lowerLine].top - x3_gScreenModeControlStorage.messageLog[i].scaleY;
    }
    for (i = 0; i < MESSAGE_LOG_LINES; i++) {
        line = &x3_gScreenModeControlStorage.messageLog[i];
        if (line->state == -1) {
            continue;
        }
        if (line->top + line->scaleY <= x3_gScreenModeControlStorage.messageLogScroll) {
            continue;
        }
        if (x3_gScreenModeControlStorage.messageLogScroll + x3_gScreenModeControlStorage.messageLogRows <= line->top) {
            continue;
        }
        position[0] = x3_gScreenModeControlStorage.messageLogX;
        position[1] =
            x3_gScreenModeControlStorage.messageLogY -
            x3_gScreenModeControlStorage.messageLogRows * x3_gScreenModeControlStorage.messageLogScale * 30.0f * 0.5f +
            line->top * 30.0f * x3_gScreenModeControlStorage.messageLogScale -
            x3_gScreenModeControlStorage.messageLogScroll;
        width = line->extent.x * line->scaleX * x3_gScreenModeControlStorage.messageLogScale * 0.75f;
        height = line->extent.y * line->scaleY * x3_gScreenModeControlStorage.messageLogScale - 8.0f;
        fade = 1.0f;
        if (line->top + line->scaleY < x3_gScreenModeControlStorage.messageLogScroll + 1.0f) {
            fade = 1.0f - (x3_gScreenModeControlStorage.messageLogScroll + 1.0f - (line->top + line->scaleY));
        }
        x3_textStepSetVisibility(&line->step, fade);
        x3_stepStateSetRectFixed(&line->step, position[0], position[1], position[0] + width, position[1] + height);
        if (x3_gOptionWords.flags & 0x200) {
            if (x3_gOptionWords.flags & 0x400) {
                x3_textStepSetColourText(&line->step, 0x363F3F5F);
            } else {
                x3_textStepSetColourText(&line->step, 0x6C3F3F5F);
            }
            x3_textStepUpdateFrame(&line->step);
        }
    }
}

/* Adds text (up to the first backslash) to the message log and moves the other lines up by one row. */
void x3_messageLogAdd(const char *text) {
    MessageLogLine *line = &x3_gScreenModeControlStorage.messageLog[x3_gScreenModeControlStorage.messageLogNext];
    s16 length = strlen(text) / 2;
    s32 i;
    f32 row;

    if (length <= 0) {
        return;
    }
    strcpy(line->text, text);
    x3_textStepInitDefaults(&line->step);
    line->state = 0;
    x3_blendStateSetModeFlag(&line->step, 0);
    for (i = 0; i < strlen(line->text); i++) {
        if (line->text[i] == '\\') {
            line->text[i] = 0;
            break;
        }
    }
    line->step.textFlags |= 1;
    x3_stepStateSetup(&line->step, line->text, 0);
    x3_textStepSetSortKey(&line->step, 4.0f);
    x3_textStepGetScaledOffset(&line->extent.x, &line->extent.y, &line->step);
    x3_textStepSetColourText(&line->step, 0x6C3F3F5F);
    line->extent.w = 4.0f;
    line->rowTo = 3.0f;
    line->rowStep = 0;
    line->rowDuration = MESSAGE_LOG_ROW_FRAMES;
    line->scaleStep = 0;
    line->scaleDuration = MESSAGE_LOG_SCALE_FRAMES;
    row = 3.0f;
    for (i = 1; i < MESSAGE_LOG_LINES; i++) {
        s32 olderIndex = (x3_gScreenModeControlStorage.messageLogNext - i + MESSAGE_LOG_LINES) % MESSAGE_LOG_LINES;

        if (x3_gScreenModeControlStorage.messageLog[olderIndex].state != -1) {
            row -= 1.0f;
            x3_gScreenModeControlStorage.messageLog[olderIndex].extent.w =
                x3_gScreenModeControlStorage.messageLog[olderIndex].extent.z;
            x3_gScreenModeControlStorage.messageLog[olderIndex].rowTo = row;
            x3_gScreenModeControlStorage.messageLog[olderIndex].rowStep = 0;
            x3_gScreenModeControlStorage.messageLog[olderIndex].rowDuration = MESSAGE_LOG_ROW_FRAMES;
        }
    }
    x3_messageLogDefaultsSet();
    x3_gScreenModeControlStorage.messageLogNext = (x3_gScreenModeControlStorage.messageLogNext + 1) % MESSAGE_LOG_LINES;
    x3_messageLogUpdate();
}

/* Adds the OV04 text entry entryId to the message log. */
void x3_messageLogAddEntry(s16 entryId) {
    x3_messageLogAdd(TEXT_ENTRY(entryId));
}

/* Gives the message log its resting timer and target position. */
void x3_messageLogDefaultsSet(void) {
    x3_gScreenModeControlStorage.messageLogTimer = MESSAGE_LOG_TIMER_FRAMES;
    x3_gScreenModeControlStorage.messageLogTargetX = 8.0f;
    x3_gScreenModeControlStorage.messageLogTargetY = 408.0f;
}

/* Empties the message log. */
void x3_messageLogInit(void) {
    MessageLogLine *line;
    s16 lineIndex;

    x3_gScreenModeControlStorage.unk_170 = 0.0f;
    line = x3_gScreenModeControlStorage.messageLog;
    x3_gScreenModeControlStorage.messageLogX = 512.0f;
    x3_gScreenModeControlStorage.messageLogY = 448.0f;
    x3_gScreenModeControlStorage.messageLogTargetX = 8.0f;
    x3_gScreenModeControlStorage.messageLogTargetY = 408.0f;
    x3_gScreenModeControlStorage.messageLogScale = 3.0f;
    x3_gScreenModeControlStorage.messageLogRows = 4.0f;
    x3_gScreenModeControlStorage.unk_130 = 0;
    x3_gScreenModeControlStorage.messageLogNext = 0;
    x3_gScreenModeControlStorage.messageLogTargetScale = 1.0f;
    x3_gScreenModeControlStorage.unk_174 = 0.0f;
    x3_gScreenModeControlStorage.messageLogScroll = 0.0f;
    for (lineIndex = 0; lineIndex < MESSAGE_LOG_LINES; lineIndex++, line++) {
        line->state = -1;
        line->extent.x = 0.0f;
        line->extent.y = 0.0f;
        line->extent.w = line->rowTo = 0.0f;
        line->rowStep = line->rowDuration = -1;
        line->scaleStep = line->scaleDuration = -1;
        line->scaleX = line->scaleY = 1.0f;
        line->text[0] = 0;
    }
}

/* Zero-initialized storage of OV04 (0xAA9320..0xABD110), in address order. */
ScreenModeControl x3_gScreenModeControlStorage = {0};
WorldTable *x3_gWorldTable = 0;
OptionState x3_gOptionWords = {0};
CdFileReadSlot x3_xglCdReadFileTable[4] = {0};
int *x3_gTextOffsets = 0;
s16 *x3_gTextAlignments = 0;
s16 *x3_gTextDefaultX = 0;
s16 *x3_gTextDefaultY = 0;
unsigned char *x3_gTextData = 0;
void *x3_gLoadedResources[RESOURCE_COUNT] = {0};
unsigned char x3_gMinigameSpareBuffer[188] = {0};
