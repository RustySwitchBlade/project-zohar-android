#include "common.h"
#include "x2_sound.h"
#include "main/gr_screen.h"
#include "main/get_ladder.h"
#include "main/enemy_1.h"
#include "main/set_motion.h"
#include "main/game_camera.h"
#include "main/battle_result.h"
#include "main/save_screen.h"
#include "main/xgl_render.h"
#include "shared.h"
#include "debug_break.h"
#include "main/pad.h"
#include "main/xgl_camera.h"
#include "main/game_data.h"
#include "main/game_map_object.h"
#include "main/pt_member.h"
#include "main/talk_natives.h"
#include "main/msg_state.h"
#include "main/ysegf.h"
#include "main/sef.h"
#include "main/m_se_obj.h"
#include "main/xenoActor.h"
#include "main/ytachi_test.h"
#include "main/undulate.h"
#include "ov01/sb_vm.h"
#include "ov01/scene.h"
#include "main/vibration.h"
#include "main/xgl_thread.h"
#include "main/xgl_studio.h"
#include "x2_step_audit.h"
#include "x2_frame.h"
#include "x2_minimap.h"
#include "main/cfePlugIn.h"
#include "main/control_entry.h"
#include "main/xgl_font.h"
#include "main/font_obj.h"
#include "main/gifState.h"
#include "main/fade_ctrl.h"
#include "main/game_disk_change.h"
#include "main/game_over.h"
#include "ov01/tgt_select.h"
#include "ov01/choice_menu.h"
#include "main/game_pause_disp.h"
#include "main/uwamono_record_init.h"
#include "main/menu_scene.h"
#include "main/pad_buttons.h"
#include "x2_quick_heal.h"
#include "main/TiGlobalColl.h"
#include "main/uwamono_record.h"
#include "main/uwamono_objx.h"
#include "main/pxy_profile.h"
#include "main/pxy_packet_state.h"
#include "main/nml_model_set.h"
#include "main/xgl_studio.h"
#include "main/get.h"
#include "main/face_point.h"
#include "main/enemy_system_init.h"
#include "main/uwamono_event_check.h"
#include "main/se_bank_load.h"
#include "main/xgl_cd_arena.h"
#include "main/sound_driver.h"
#include "main/xgl_cd.h"
#include "main/res_get_path.h"
#include "x2_autosave.h"
#include "x2_boot.h"
#include "x2_debug_actions.h"

extern unsigned char x2_mapSceneScriptBuffer[];
extern unsigned char x2_elvActiveMask;

/* Game_Data_Pop restores the two fog blocks of an actor with stores of alias set 0, which keep the loads of the saved
 * record fields behind them. struct XenoActor declares them as plain members, so this one site reaches them through a
 * view of the actor with one-member unions. */
typedef struct ActorColorView {
    unsigned char unmodeled_000[0x490];
    union {
        DoublewordAlignedVector4 fogDist; /* +0x490 */
    };
    union {
        DoublewordAlignedVector4 fogColor; /* +0x4A0 */
    };
} ActorColorView;

/* The field loop writes the player's actor vectors and draw flags with stores of alias set 0. struct XenoActor keeps
 * the vectors as plain members, which would schedule these sites differently, so they reach the actor through this
 * view. */
typedef struct FieldActorView {
    unsigned char unmodeled_000[0x10];
    union {
        AlignedVector4 position; /* +0x010 */
    };
    unsigned char unmodeled_020[0x30];
    union {
        AlignedVector4 rotation; /* +0x050: y is the facing angle */
    };
    union {
        AlignedVector4 direction; /* +0x060: y is the moving angle */
    };
    unsigned char unmodeled_070[0x4C];
    int drawFlags; /* +0x0BC: 0x4 hides the actor */
} FieldActorView;

#define CURRENT_ACTOR ((FieldActorView *)x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor)

/* Saves the scene before the actor pool is rebuilt: the camera, the map flags, the light sets, the elevator
 * masks and each record's actor state; then rebuilds the pool and reloads the current record. */
void x2_Game_Data_Push(void) {
    int i;
    int set;
    int column;
    int row;
    int bit;
    int mask;
    UwamonoRecord *record;
    XenoActor *actor;
    MapBits *savedBits;

    x2_GameCameraStateSave();
    savedBits = x2_gameWork.savedMapBits;
    savedBits[0] = x2_mapMaskBlock.main;
    savedBits[1] = x2_mapMaskBlock.second;
    for (set = 0; set < 16; set++) {
        for (column = 0; column < 4; column++) {
            for (row = 0; row < 3; row++) {
                x2_gameWork.savedLights.direction[set][row][column] = x2_gameWork.lights.direction[set][row][column];
                x2_gameWork.savedLights.color[set][row][column] = x2_gameWork.lights.color[set][row][column];
            }
            x2_gameWork.savedLights.ambient[set][column] = x2_gameWork.lights.ambient[set][column];
            x2_gameWork.savedLights.type4Direction[set][column] = x2_gameWork.lights.type4Direction[set][column];
        }
        x2_gameWork.savedLights.type4Value[set] = x2_gameWork.lights.type4Value[set];
    }
    x2_gameWork.elevatorMask = x2_elvActiveMask;
    mask = 0;
    for (bit = 0; bit < 32; bit++) {
        if (x2_elvKeepOffFlags[bit]) {
            mask |= 1 << bit;
        }
    }
    x2_gameWork.keepOffMask = mask;
    for (i = 0; i < 256; i++) {
        record = &x2_uwamonoRecords[i];
        actor = record->body.actor;
        if (actor) {
            record->savedProbe = actor->collision;
            record->savedLight = actor->light;
            record->savedFogDist = actor->fogDist;
            record->savedFogColor = actor->fogColor;
            record->savedShadowHeight[0] = actor->shadowHeightA;
            record->savedShadowHeight[1] = actor->shadowHeightB;
            record->savedShadowHeight[2] = actor->shadowHeightC;
            record->savedShadowHeight[3] = actor->shadowHeightD;
            record->savedShadowType = actor->shadowType;
            record->savedDrawFlags = actor->drawFlags;
            record->savedDrawParam = actor->drawParam;
            record->savedModeValue4 = actor->modeValue4;
            record->savedFlags = actor->flags;
            record->savedFrame = actor->frame;
            record->savedMode = actor->mode;
            record->savedSlot = actor->slot;
            record->savedRequestedMode = actor->requested_mode;
            record->savedMotionSpeed = actor->motion[0].speed;
            record->savedMotionRange[0] = actor->motion[0].range[0];
            record->savedMotionRange[1] = actor->motion[0].range[1];
        }
    }
    x2_XenoActorPoolInitDefault();
    x2_uwamonoLoadCurrent();
    x2_sbThreadsSuspend((struct SbImageHeader *)x2_mapSceneScriptBuffer);
    x2_sefPushEffect();
    x2_sefDestroyEffectCf();
    x2_fontObjClearSlots();
}

void x2_uwamonoLoadCurrent(void) {
    x2_gameWork.gravitySaved = x2_gameWork.gravity;
    x2_gameWork.bounceDivisorSaved = x2_gameWork.bounceDivisor;
    x2_gameWork.frameScaleSaved = x2_gameWork.frameScale;
    x2_gameWork.playerParams[0][1] = x2_gameWork.playerParams[0][0];
    x2_gameWork.playerParams[1][1] = x2_gameWork.playerParams[1][0];
    x2_gameWork.playerParams[2][1] = x2_gameWork.playerParams[2][0];
    x2_gameWork.playerParams[3][1] = x2_gameWork.playerParams[3][0];
    x2_gameWork.playerParams[4][1] = x2_gameWork.playerParams[4][0];
    x2_gameWork.climbFramesSaved = x2_gameWork.climbFrames;
    x2_gameWork.formScale = x2_uwamonoRecords[x2_uwamonoCurrentIndex].scale.x;
    x2_gameWork.formSize = x2_uwamonoRecords[x2_uwamonoCurrentIndex].extent.x;
}

/* Puts back what Game_Data_Push saved after a battle: the map flags, the light sets, the elevator masks and the
 * player rates; then gives every record that had an actor a new one, reloaded from its resources and restored
 * from the record's saved state, and places the save-point models again. */
void x2_Game_Data_Pop(void) {
    void *data;
    CdFileSetHeader *resource;
    UwamonoState *motions;
    UwamonoRecord *record;
    XenoActor *actor;
    UwamonoPose *entry;
    MapCollisionObject *collision;
    int i;
    int set;
    int j;
    int k;
    int bit;
    int flag;

    data = 0;
    x2_WorkEnd = x2_gameLinks.workEnd;
    x2_mapObjectResourcesLoad();
    x2_mapResourceSwitch(x2_gameWork.resourceId, 0);
    x2_mapMaskBlock.main = x2_gameWork.savedMapBits[0];
    x2_mapMaskBlock.second = x2_gameWork.savedMapBits[1];
    for (set = 0; set < 16; set++) {
        for (j = 0; j < 4; j++) {
            for (k = 0; k < 3; k++) {
                x2_gameWork.lights.direction[set][k][j] = x2_gameWork.savedLights.direction[set][k][j];
                x2_gameWork.lights.color[set][k][j] = x2_gameWork.savedLights.color[set][k][j];
            }
            x2_gameWork.lights.ambient[set][j] = x2_gameWork.savedLights.ambient[set][j];
            x2_gameWork.lights.type4Direction[set][j] = x2_gameWork.savedLights.type4Direction[set][j];
        }
        x2_gameWork.lights.type4Value[set] = x2_gameWork.savedLights.type4Value[set];
    }
    x2_elvActiveMask = x2_gameWork.elevatorMask;
    for (bit = 0; bit < 32; bit++) {
        flag = 1 << bit;
        if (!(x2_gameWork.keepOffMask & flag)) {
            x2_elvKeepOffFlags[bit] = 0;
        }
    }
    x2_gameWork.gravity = x2_gameWork.gravitySaved;
    x2_gameWork.bounceDivisor = x2_gameWork.bounceDivisorSaved;
    x2_sefInitEffectCf();
    x2_sefPopEffect();
    x2_XenoActorPoolInitDefault();
    for (i = 0; i < 256; i++) {
        record = &x2_uwamonoRecords[i];
        if (record->body.actor) {
            do {
            } while (x2_GameResLoadID(record->key, &data, 0, 0) == -1);
            resource = data;
            actor = x2_XenoActorAlloc();
            motions = record->body.motions;
            record->body.actor = actor;
            do {
            } while (x2_GameResLoadID(0x30041, &data, 0, 0) == -1);
            actor->rsrc[XAct_Rsrc_MDL] = resource->pxy;
            actor->rsrc[XAct_Rsrc_TEX] = resource->txy;
            actor->rsrc[XAct_Rsrc_XHR] = resource->xhr;
            actor->rsrc[XAct_Rsrc_XAP] = resource->xap;
            actor->rsrc[XAct_Rsrc_EntryTableC] = resource->epf;
            actor->rsrc[XAct_Rsrc_SlotTableB] = data;
            if (motions && motions->resourceId != -1) {
                x2_GameResLoadID(motions->resourceId, &data, 0, 0);
                actor->rsrc[XAct_Rsrc_5] = data;
            }
            x2_XenoActorAllocMatrices(actor);
            x2_XenoActorSetBlendFrames(actor, 0.0f);
            x2_XenoActorSetMode(actor, 0);
            actor->position = record->position;
            if (x2_uwamonoCurrentIndex == i) {
                actor->direction.y = actor->rotation.y = record->rotation.y;
            } else {
                actor->rotation.y = actor->direction.y = record->rotation.y;
            }
            actor->kind = record->key;
            actor->moved = i;
            actor->collision.radius = actor->radius = record->extent.x;
            actor->height = record->extent.y;
            collision = &actor->collision;
            *collision = record->savedProbe;
            if (motions) {
                actor->collision.block = x2_UnduDataGetHeader(256, motions->groundId);
            }
            for (j = 0; j < 3; j++) {
                actor->light.directions[j][0] = record->followA[j].component[0];
                actor->light.directions[j][1] = record->followA[j].component[1];
                actor->light.directions[j][2] = record->followA[j].component[2];
                actor->light.directions[j][3] = record->followA[j].component[3];
                actor->light.colors[j][0] = record->followB[j].component[0];
                actor->light.colors[j][1] = record->followB[j].component[1];
                actor->light.colors[j][2] = record->followB[j].component[2];
                actor->light.colors[j][3] = record->followB[j].component[3];
            }
            actor->light.ambient[0] = record->followC.component[0];
            actor->light.ambient[1] = record->followC.component[1];
            actor->light.ambient[2] = record->followC.component[2];
            actor->light.ambient[3] = record->followC.component[3];
            actor->light.fourthDirection[0] = record->followD.component[0];
            actor->light.fourthDirection[1] = record->followD.component[1];
            actor->light.fourthDirection[2] = record->followD.component[2];
            actor->light.fourthDirection[3] = record->followD.component[3];
            actor->drawParam = record->blendEnd;
            actor->light = record->savedLight;
            ((ActorColorView *)actor)->fogDist = record->savedFogDist;
            ((ActorColorView *)actor)->fogColor = record->savedFogColor;
            actor->shadowHeightA = record->savedShadowHeight[0];
            actor->shadowHeightB = record->savedShadowHeight[1];
            actor->shadowHeightC = record->savedShadowHeight[2];
            actor->shadowHeightD = record->savedShadowHeight[3];
            actor->shadowType = record->savedShadowType;
            actor->drawFlags = record->savedDrawFlags;
            actor->drawParam = record->savedDrawParam;
            actor->modeValue4 = record->savedModeValue4;
            if (record->releaseNextIndex >= 0) {
                x2_sefSetRecordOwner(x2_uwamonoRecords[record->releaseNextIndex].handles[0], record->body.actor);
            }
            x2_XenoActorSetModeInSlot(actor, record->savedSlot, record->savedMode);
            actor->flags = record->savedFlags;
            actor->frame = record->savedFrame;
            actor->slot = record->savedSlot;
            actor->requested_mode = record->savedRequestedMode;
            actor->motion[0].speed = record->savedMotionSpeed;
            actor->motion[0].range[0] = record->savedMotionRange[0];
            actor->motion[0].range[1] = record->savedMotionRange[1];
            actor->flags |= 0x200;
        }
        if (record->kind == 2) {
            if (record->type == -1) {
                if (record->key != -1) {
                    entry = (UwamonoPose *)((unsigned char *)x2_mapObjectTable + x2_mapObjectTable->entryMatrixOffset) +
                            record->key;
                    record->savedMatrix.copy = entry->copy;
                    record->transform = entry;
                    record->pose.copy = entry->copy;
                } else {
                    record->transform = &record->savedMatrix;
                }
            } else {
                record->transform = &record->savedMatrix;
            }
            if (record->releaseNextIndex >= 0) {
                x2_sefSetRecordOwnerMarked(x2_uwamonoRecords[record->releaseNextIndex].handles[0], record);
            }
        }
    }
    x2_XenoActorSetHoldFlag();
    x2_XenoActorClearHoldFlag();
    x2_uwamonoAttachPlayerParts();
    x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->collision.flags |= 0x1000;
    x2_uwamonoStoreCurrent();
    x2_GameCameraStateRestore();
    x2_gameWork.camera.flags |= 0x20;
    x2_sbThreadsResume((struct SbImageHeader *)x2_mapSceneScriptBuffer);
    x2_sbResetNativeCounts();
    x2_scriptRegisterModules();
}

/* Copies the form's saved player parameters back (the reverse of uwamonoLoadCurrent) and gives the
 * current record and its actor the form's scale and size. */
void x2_uwamonoStoreCurrent(void) {
    x2_uwamonoRecords[x2_uwamonoCurrentIndex].scaleCoords[0] = x2_uwamonoRecords[x2_uwamonoCurrentIndex].scaleCoords[1] =
        x2_uwamonoRecords[x2_uwamonoCurrentIndex].scaleCoords[2] = x2_gameWork.formScale;
    x2_gameWork.frameScale = x2_gameWork.frameScaleSaved;
    x2_gameWork.playerParams[0][0] = x2_gameWork.playerParams[0][1];
    x2_gameWork.playerParams[1][0] = x2_gameWork.playerParams[1][1];
    x2_gameWork.playerParams[2][0] = x2_gameWork.playerParams[2][1];
    x2_gameWork.playerParams[3][0] = x2_gameWork.playerParams[3][1];
    x2_gameWork.playerParams[4][0] = x2_gameWork.playerParams[4][1];
    x2_gameWork.climbFrames = x2_gameWork.climbFramesSaved;
    x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->collision.radius =
        x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->radius = x2_uwamonoRecords[x2_uwamonoCurrentIndex].extent.x =
            x2_gameWork.formSize;
}

#define NULL ((void *)0)

Vector4Elements x2_restartPositionVector = {0};

/* Game calls soundSlotsRestart as a void function: with its int result the code around the call changes. */
typedef void VoidFunction(void);

/* Callees of Game (declared where their owners do not declare them for this TU). */

/* PORT: the part at which the draws of the frame show what moves between two logic frames. While
 * an encounter plays out the field ends its frames as whole logic frames and the battle takes its
 * first picture from the field's last: the draws show the logic frame's state, as the cameras do. */
static void GameFieldStepShown(void) {
    x2_StepShown = x2_gameWork.encounterReaction == -1 ? x2_StepReached : 1.0f;
}

/* PORT: takes the pieces of the frame that begins (x2_xglStepPieces), for the field's loop and the
 * battle's. Returns 1 when the frame holds the start of a logic frame: the loop's code then runs
 * that logic frame whole. */
int x2_GameStepFrameBegin(void) {
    ZstepPiece pieces[2];
    int count = x2_xglStepPieces(pieces);

    if (!pieces[count - 1].tick) {
        x2_Step = pieces[count - 1];
        /* The developer's check X2_STEP_FREEZE: no time goes by on a frame without a logic frame. */
        if (x2_step_freeze()) {
            x2_Step.dt = 0.0f;
            x2_StepFrameDt = 0.0f;
        } else {
            x2_StepPhase += pieces[0].dt;
        }
        x2_StepReached += x2_Step.dt;
        return 0;
    }
    x2_Step.dt = 1.0f;
    x2_Step.tick = 1;
    x2_StepPhase = 0.0f;
    /* The pose check: the part reached at the boundary of the logic frame before is all of it. */
    if (!x2_step_freeze() && x2_step_pose()) {
        x2_xglStudioStepAudit(x2_xglStepLogicFrame(), x2_StepReached + (count == 2 ? pieces[0].dt : 0.0f));
        x2_XenoActorStepAudit(x2_xglStepLogicFrame(), x2_StepReached + (count == 2 ? pieces[0].dt : 0.0f));
        x2_uwamonoPlayerStepAudit(x2_xglStepLogicFrame(), x2_StepReached + (count == 2 ? pieces[0].dt : 0.0f));
        x2_mapObjectStepAudit(x2_xglStepLogicFrame(), x2_StepReached + (count == 2 ? pieces[0].dt : 0.0f));
        x2_sefStepAudit(x2_xglStepLogicFrame(), x2_StepReached + (count == 2 ? pieces[0].dt : 0.0f));
        x2_cfeStepAudit(x2_xglStepLogicFrame(), x2_StepReached + (count == 2 ? pieces[0].dt : 0.0f));
        x2_MSeObjStepAudit(x2_xglStepLogicFrame(), x2_StepReached + (count == 2 ? pieces[0].dt : 0.0f));
    }
    /* The picture of this frame shows the part of the logic frame that its piece reaches; with the
     * developer's check X2_STEP_FREEZE the piece takes the whole logic frame. */
    x2_StepReached = x2_step_freeze() ? 1.0f : pieces[count - 1].dt;
    return 1;
}

static int GameFieldFrameBegin(void) {
    const int tick = x2_GameStepFrameBegin();

    GameFieldStepShown();
    return tick;
}

/*
 * PORT: a frame that holds no start of a logic frame draws the field again as the logic frame
 * before it left it, with no time gone by (x2_StepDrawRun): the settings of the model library's
 * frame that the logic frame gave, the event scene's frame, the map objects and the map, the
 * effects, the actors, and in the render step what the logic frame's hooks and text drew. The
 * conditions are those of the loop below.
 */
/*
 * PORT: what the field's logic frame has drawn when a loop of whole frames takes over in the middle of it
 * (the menu, x2_xglSleepFinish), drawn again for the pictures of the rest of the logic frame: the frame's
 * model library settings, the event scene's frame, the map objects and the map, the effects' hooks and
 * the actors. The cameras and the player stay as the logic frame left them, as on the frame that ran it.
 */
void x2_GameFieldDrawAgain(void) {
    x2_pxyFrameSettingsAgain();
    x2_XenoActorDrawAgainBegin();
    if (!(x2_gameWork.control & 1)) {
        x2_cfeDrawAgain();
    }
    if (!(x2_gameWork.control & 0x200)) {
        x2_DispMapObjectDraw();
        x2_mapObjectsDraw();
        if (!(x2_gameWork.control & 1)) {
            x2_sefExecEffect();
        }
    }
    x2_XenoActorDisp();
}

static void GameFieldDrawRun(void) {
    const float shown = x2_cfeStepIsCut() ? 1.0f : x2_StepReached;

    x2_StepDrawRun = 1;
    if (x2_cfeStepIsCut()) {
        x2_StepShown = 1.0f;
    }
    /* The cameras at the part of the logic frame that this picture shows. */
    x2_xglStudioStepShow(shown);
    x2_pxyFrameSettingsAgain();
    x2_XenoActorDrawAgainBegin();
    /* The scripts run an event scene's frame, which draws. */
    if (!(x2_gameWork.control & 1)) {
        x2_cfeDrawAgain();
    }
    if (!(x2_gameWork.control & 0x200)) {
        x2_DispMapObjectDraw();
        x2_mapObjectsDraw();
    }
    if (!(x2_gameWork.control & 1)) {
        if (!(x2_gameWork.control & 0x200)) {
            x2_sefExecEffect();
        }
    } else {
        x2_sefSetRenderHooks();
    }
    if (!(x2_gameWork.control & 0x200) && x2_gameWork.encounterReaction == -1) {
        /* The player's own step for the part of the logic frame that this picture shows. */
        if (!(x2_gameWork.control & 1)) {
            x2_uwamonoPlayerStepShow(x2_StepShown);
        }
        x2_XenoActorDisp();
        x2_minimap_queue();
    }
    x2_xglSleepFrame();
    x2_StepDrawRun = 0;
}


void x2_Game(void) {
    int i;
    int studio;
    int choice;
    int result;
    int found;
    int pressed;
    float pose;
    float zero;
    XglCamera *camera;
    UwamonoRecord *rec;
    XenoActor *actor;
    UwamonoEntry *entry;

    x2_padApplySaveSettings();
    x2_GameSynopsis();
    x2_XenoActorPoolInitDefault();
    x2_uwamonoResetRecords(-1, 0);
    x2_gameWork.control &= ~0x100000;
    x2_gameWork.encounterReaction = x2_gameWork.entryKey = -1;
    x2_gameWork.panelMode = 1;
    x2_gameWork.fadeTimer = 0;
    x2_gameRowFlagsClear();
    x2_gameEventFlagsClear();
    zero = 0.0f;
    x2_restartPositionVector.component[2] = zero;
    x2_restartPositionVector.component[1] = zero;
    x2_restartPositionVector.component[0] = zero;
    x2_GameResourceInit(x2_GameResourceArea(), GAME_RES_AREA_SIZE);
    x2_seBankLoad(2, "CFS_SE", 0x7D000);
    x2_sefInitEffect();
    x2_sefInitEffectCf();
    x2_sefStartEffectKeyDefault(0, 0x10000033);
    x2_sefStartEffectKeyDefault(0, 0x10000035);
    x2_sefStartEffectKeyDefault(0, 0x10000037);
    x2_sefStartEffectKeyDefault(0, 0x10000021);
    x2_sefStartEffectKeyDefault(0, 0x1000003F);
    x2_sefStartEffectKeyDefault(0, 0x10000040);
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    x2_xglRenderClearSkipOff();
    x2_xglCullingMapInit();
    x2_yg2PathResetAll();
    x2_gifStateDisableEffect();
    x2_ov01InitAll();
    if (x2_gameWork.loadStage != 0) {
        x2_saveReadImage();
        x2_saveReadGameWork();
        x2_gameWork.loadStage = 1;
    }
    x2_gameWork.resourceId = -1;
    x2_gameLinks.workEnd = x2_WorkEnd;
    x2_uwamonoCurrentIndex = -1;
    x2_gameWork.mapLoaded = 0;
    x2_mapObjectResourcesLoad();
    x2_tiGlobalCollClearHandle();
    x2_msgResetAll();
    x2_gameLinks.resBuffer = x2_GameResBufferAlloc(0x12000);
    x2_resPlayerSlotsInit();
    x2_resResetDescriptorTables();
    if (x2_gameWork.loadStage == 0) {
        x2_ptSwapSlots(7, x2_ptFindSlot(13));
        x2_ptEnterSplit();
    }
    x2_ptLoadPartyModels();
    x2_ptApplyCurrentModel();
    x2_resSelectSlot(1);
    if (x2_GameSynopsisCrossfadeWait() != 0) {
        return;
    }
    x2_fadeReset();
    /* PORT: the game argument scene= replaces the first place and its entry key. */
    x2_boot_apply_start_scene();

    for (;;) {
        x2_xglRenderClearDepth();
        x2_ClearEnv.value.color_r = 0;
        x2_ClearEnv.value.color_g = 0;
        x2_ClearEnv.value.color_b = 0;
        x2_ClearEnv.value.color_a = 128;
        x2_xglRenderDispOn();
        x2_xglStudioInit();
        for (studio = 0; studio < 4; studio++) {
            x2_xglStudioChange(studio);
            x2_xglStudioMainCameraInit();
            camera = x2_xglStudioGetCamera2(0);
            camera->state = 2;
            x2_xglCameraSetPadPort(camera, 0);
            for (i = 1; i < 8; i++) {
                camera = x2_xglStudioGetCamera2(i);
                x2_xglCameraInit(camera);
                x2_xglCameraMove(camera);
                x2_xglCameraSetPadPort(camera, 0);
                camera->state = 2;
            }
        }
        x2_studioSceneFlagSet();
        x2_xglRenderCpUDispOn();
        x2_xglFontPrint(0, 0, 0, "$init;");
        x2_gameWork.control &= ~0x401;
        x2_gameWork.sceneFlag = 0;
        x2_gameWork.fadeTimer = 0;
        x2_mapSceneScriptLoad(x2_gameWork.nextMap, 1);
        x2_XenoActorPoolInitDefault();
        x2_uwamonoResetRecords(-1, 0);
        if (x2_uwamonoCurrentIndex == -1) {
            printf("player lost\n");
            DEBUG_BREAK();
        } else {
            x2_ptLoadPartyModels();
            x2_ptApplyCurrentModel();
        }
        x2_GameCameraReset();
        x2_UnlockMapUnit();
        x2_Vibration_Stop();
        x2_seSetMuted(1, 0);
        CURRENT_ACTOR->position.x = x2_restartPositionVector.component[0];
        CURRENT_ACTOR->position.y = x2_restartPositionVector.component[1];
        CURRENT_ACTOR->position.z = x2_restartPositionVector.component[2];
        x2_gameWork.encounterReaction = -1;
        CURRENT_ACTOR->drawFlags |= 4;
        x2_gameWork.shadowCasterMode = 1;
        x2_gameWork.mapColor.z = x2_gameWork.mapColor.y = x2_gameWork.mapColor.x = 1.0f;
        x2_gameWork.control &= ~0x80000;
        x2_gameWork.control &= ~0x800000;
        x2_gameWork.control &= ~0x10000;
        x2_gameWork.control &= ~0x20000000;
        x2_gameWork.control &= ~0x200000;
        if (x2_gameWork.loadStage != 0) {
            x2_ptLoadPartyModels();
            x2_ptApplyCurrentModel();
            x2_gameWork.loadStage = 2;
        }
        x2_menuSceneSetupHook();
        x2_fadeStartIn(30);
        if (x2_gameWork.control & 0x100000) {
            x2_fadeClear();
        }
        while (1) {
            /* PORT: a frame shorter than a logic frame advances in pieces (zstep.h). The field
             * runs its logic frame on the piece that starts one; a frame that holds no start of a
             * logic frame runs the field's draw code again (GameFieldDrawRun). */
            if (!GameFieldFrameBegin()) {
                GameFieldDrawRun();
                /* An encounter that the program's turn began (the game argument battle=) begins
                 * before the frame of the next logic frame, which goes to it as at the original
                 * rate. */
                if (x2_gameWork.encounterReaction == -1) {
                    continue;
                }
                goto fieldEncounter;
            }
            if ((x2_PadData[0].heldAndPressed & 0x0800010F) == 0x0800010F) {
                x2_gameWork.control |= 0x10000000;
                break;
            }
            x2_pxySetMode3Flag(1);
            if (!(x2_gameWork.control & 0x800000)) {
                x2_pxySetShadowUploadFlag();
            }
            if (x2_gameWork.control & 0x80000) {
                x2_pxySetTexMapDropAll();
            }
            if (x2_gameWork.control & 0x200000) {
                x2_xglRenderClearSkipOn();
            } else {
                x2_xglRenderClearSkipOff();
            }
            x2_pxyRequestOverlayPass();
            x2_pxySetShadowCasterMode(x2_gameWork.shadowCasterMode);
            if (x2_gameWork.control & 1) {
                x2_pxySetFreezeAnimation();
            }
            if ((x2_gameWork.control & 0x20) && x2_gameWork.entryKey != -1) {
                if (x2_gameWork.entryKey == -2) {
                    x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[0] = CURRENT_ACTOR->position.x =
                        x2_ptState.progress->position[0].coords[0];
                    x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[1] = CURRENT_ACTOR->position.y =
                        x2_ptState.progress->position[0].coords[1];
                    x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[2] = CURRENT_ACTOR->position.z =
                        x2_ptState.progress->position[1].coords[0];
                    CURRENT_ACTOR->position.w = 1.0f;
                    x2_uwamonoRecords[x2_uwamonoCurrentIndex].rotationCoords[1] = CURRENT_ACTOR->rotation.y =
                        CURRENT_ACTOR->direction.y = 0.0f;
                } else {
                    found = x2_uwamonoFindEntry(x2_gameWork.entryKey);
                    /* PORT: a map that x2.map loaded into the place has its own entries: without the key, the first. */
                    if (found == -1)
                        found = x2_debug_map_entry_fallback();
                    if (found != -1) {
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[0] = CURRENT_ACTOR->position.x =
                            x2_uwamonoEntries[found].x;
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[1] = CURRENT_ACTOR->position.y =
                            x2_uwamonoEntries[found].y;
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[2] = CURRENT_ACTOR->position.z =
                            x2_uwamonoEntries[found].z;
                        CURRENT_ACTOR->position.w = 1.0f;
                        pose = x2_uwamonoGetEntryPose(x2_gameWork.entryKey, NULL);
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].rotationCoords[1] = CURRENT_ACTOR->rotation.y =
                            CURRENT_ACTOR->direction.y = pose;
                        CURRENT_ACTOR->drawFlags &= ~4;
                    } else {
                        CURRENT_ACTOR->position.x = CURRENT_ACTOR->position.y = CURRENT_ACTOR->position.z = 0.0f;
                        CURRENT_ACTOR->position.w = 1.0f;
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].rotationCoords[1] = CURRENT_ACTOR->rotation.y =
                            CURRENT_ACTOR->direction.y = 0.0f;
                    }
                }
                x2_gameWork.control &= ~0x400;
                x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->collision.flags |= 0x1000;
                x2_gameWork.camera.flags |= 0x80;
            }
            /* PORT: a save that keeps where the party stood (the automatic save, x2_autosave.h, enters with the
             * stored position, entry key -2) loads there: the load ends as at a save point, the party where it
             * was put. The game's own saves load at the place's save point. */
            if (x2_gameWork.loadStage != 0 && x2_gameWork.entryKey == -2) {
                x2_gameWork.loadStage--;
                x2_gameWork.control &= ~0x400;
                x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->collision.flags |= 0x1000;
                CURRENT_ACTOR->drawFlags &= ~4;
                x2_gameWork.camera.flags |= 0x80;
            } else if (x2_gameWork.loadStage != 0) {
                int slot;

                for (slot = 0; slot < 256; slot++) {
                    if (x2_uwamonoRecords[slot].kind == 2 && (unsigned int)(x2_uwamonoRecords[slot].type - 7) < 2) {
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[0] = CURRENT_ACTOR->position.x =
                            x2_uwamonoRecords[slot].positionCoords[0];
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[1] = CURRENT_ACTOR->position.y =
                            x2_uwamonoRecords[slot].positionCoords[1];
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].positionCoords[2] = CURRENT_ACTOR->position.z =
                            x2_uwamonoRecords[slot].positionCoords[2];
                        CURRENT_ACTOR->position.w = 1.0f;
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].rotationCoords[1] = CURRENT_ACTOR->rotation.y =
                            CURRENT_ACTOR->direction.y = 0.0f;
                        x2_gameWork.loadStage--;
                        x2_gameWork.control &= ~0x400;
                        x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->collision.flags |= 0x1000;
                        CURRENT_ACTOR->drawFlags &= ~4;
                        x2_gameWork.camera.flags |= 0x80;
                        break;
                    }
                }
            }

            if (!(x2_gameWork.control & 1)) {
                x2_sbRunAll();
                if (x2_gameWork.control & 0x10000000) {
                    break;
                }
                if (x2_gameWork.control & 0x08000000) {
                    break;
                }
            }
            if (!(x2_gameWork.control & 0x200)) {
                x2_pxyProfileBegin("DispMapObject");
                x2_DispMapObject();
                x2_pxyProfileEnd("DispMapObject");
                x2_uwamonoPlayerUpdate();
                x2_cameraUpdateFrame();
                /* PORT: keep and apply the picture camera before x2_mapObjectsDraw so field map
                 * and animated sub-object culling matches the camera pxyFlush draws with, then
                 * restore the logic camera for effects, menus, and actor updates below. */
                x2_xglStudioStepKeep(x2_xglStepLogicFrame());
                x2_xglStudioStepShow(x2_StepShown);
                x2_mapObjectsDraw();
                x2_xglStudioStepRestore();
            }
            if (!(x2_gameWork.control & 1)) {
                if (!(x2_gameWork.control & 0x200)) {
                    x2_pxyProfileBegin("sefExecEffect");
                    x2_sefExecEffect();
                    x2_pxyProfileEnd("sefExecEffect");
                }
                x2_VibrationEngine();
                if (!(x2_gameWork.control & 0x200) && !(x2_uwamonoSquareWaitCount > 0 || (x2_gameWork.control & 0x20000000))) {
                    if (!(x2_gameWork.control & 0x40008400) && x2_uwamonoLadderState.state == 0 &&
                        x2_gameWork.encounterReaction == -1) {
                        pressed = x2_PadData[0].pressed;
                        if (x2_menuSaveChosen && x2_sRender.fade_update_callback == 0) {
                            x2_menuSaveChosen = 0;
                            x2_GameSaveScreenOpen(1);
                            pressed = 0;
                        }
                        if (pressed & 0x10) {
                            x2_resResetScriptState();
                            x2_GameCameraStateSave();
                            x2_soundSetMuted(1);
                            x2_menuSceneRunLoop();
                            x2_soundSetMuted(0);
                            x2_GameCameraStateRestore();
                            /* PORT: the menu's Save card (saves.save_anywhere): open the save screen immediately while
                             * the screen is still black from the menu's fade-out, before the field draws another frame. */
                            if (x2_menuSaveChosen) {
                                x2_menuSaveChosen = 0;
                                x2_saveSetFromMenu(1);
                                x2_GameSaveScreenOpen(1);
                                pressed = 0;
                            }
                        } else if (pressed & 0x20) {
                            choice = x2_uwamonoGetNearbyUnitType();
                            if ((unsigned int)(choice - 7) < 2) {
                                x2_GameSaveScreenOpen(0);
                            }
                            if (choice == 9) {
                                x2_menuSceneRunKeyCheck();
                                if (x2_menuSaveChosen) {
                                    x2_menuSaveChosen = 0;
                                    x2_saveSetFromMenu(1);
                                    x2_GameSaveScreenOpen(1);
                                    pressed = 0;
                                }
                            }
                        } else if ((pressed & PAD_R3) && x2_gameWork.nextMap == -1 && x2_uwamonoCurrentIndex >= 0 &&
                                   !(x2_gameWork.control & (0x10 | 0x20 | 0x04000000)) && x2_gameWork.fadeTimer == 0 &&
                                   x2_sRender.fade_update_callback == 0 && !x2_msgWindowInUse() && x2_quick_heal_on()) {
                            /* PORT: field.quick_heal: heals the party to full HP using items and healing ethers per
                             * field.quick_heal_priority. */
                            x2_ptState.nearbySearchType = x2_uwamonoGetNearbyUnitType();
                            x2_quick_heal_trigger();
                        }
                    }
                    x2_msgUpdateTimed();
                    x2_quick_heal_dialog_update();
                }
                if (x2_gameWork.control & 0x10000000) {
                    break;
                }
                if (x2_gameWork.panelMode == 0) {
                    x2_gameWork.panelValue--;
                    if (x2_gameWork.panelValue < 0) {
                        x2_gameWork.panelValue = 0;
                        x2_gameWork.panelMode = 1;
                        x2_uwamonoSendEvent(7, 0, 0);
                    }
                } else {
                    x2_msgPanelClear();
                }
                x2_padRightStickRotate(12);
            } else {
                x2_sefSetRenderHooks();
                x2_pauseStart();
                x2_xglClockAccumulate();
            }
            if (x2_gameWork.panelMode == 0) {
                x2_msgPanelSetTimecode(0, 0, x2_gameWork.panelValue / 30, x2_gameWork.panelValue % 30);
            } else {
                x2_msgPanelClear();
            }
            x2_msgQueueClose();
            x2_resJumpPointsUpdate();
            if (x2_sRender.fade_update_callback != 0 || x2_gameWork.encounterReaction != -1 || (x2_gameWork.control & 0x230) ||
                x2_gameWork.nextMap != -1 || x2_uwamonoLadderState.state == 2 || x2_uwamonoLadderState.state == 3 ||
                x2_uwamonoLadderState.state == 7 || x2_gameWork.inputDelay != 0 || x2_xglRenderGlobalFadeGet() < 0 ||
                x2_quick_heal_dialog_active()) {
                if (x2_gameWork.inputDelay != 0) {
                    x2_gameWork.inputDelay--;
                }
            } else if (x2_PadData[0].pressed & 0x800) {
                x2_gameWork.inputDelay = 16;
                if (x2_gameWork.control & 1) {
                    x2_gameWork.control &= ~1;
                    x2_seSetMuted(1, 0);
                    x2_soundSlotSetPauseIfNotHeld(0, 0);
                    x2_seVoiceStartDefault(0x2000011);
                } else {
                    x2_xglClockSampleDayTime();
                    x2_gameWork.control |= 1;
                    x2_seVoiceStartDefault(0x2000011);
                    x2_seSetMuted(1, 1);
                    x2_soundSlotSetPauseIfNotHeld(0, 1);
                }
            }
            if (x2_gameWork.nextMap != -1) {
                break;
            }
            if (!(x2_gameWork.control & 0x200)) {
                if (x2_gameWork.encounterReaction == -1) {
                    if (!(x2_gameWork.control & 1)) {
                        x2_pxyProfileBegin("XenoActorDoit");
                        x2_XenoActorDoit();
                        x2_pxyProfileEnd("XenoActorDoit");
                    }
                    /* PORT: the player's own step for the part of the logic frame that the picture
                     * shows. */
                    if (!(x2_gameWork.control & 1)) {
                        x2_uwamonoPlayerStepShow(x2_StepShown);
                    }
                    /* PORT: keep and apply the picture camera before XenoActorDisp so model/map
                     * culling matches the camera pxyFlush draws with, and notify on camera cuts. */
                    x2_xglStudioStepKeep(x2_xglStepLogicFrame());
                    if (x2_xglStudioStepCut(0)) {
                        x2_frame_camera_cut();
                    }
                    x2_xglStudioStepShow(x2_StepShown);
                    x2_pxyProfileBegin("XenoActorDisp");
                    x2_XenoActorDisp();
                    x2_pxyProfileEnd("XenoActorDisp");
                    x2_minimap_queue();
                }
            }
            if (x2_gameWork.encounterReaction == -1) {
                /* PORT: what the logic frame set in the model library, for the draw runs after it. */
                x2_pxyFrameSettingsKeep();
                /* PORT: the cameras that the logic frame left, and those of the picture. */
                x2_xglStudioStepKeep(x2_xglStepLogicFrame());
                x2_xglStudioStepShow(x2_StepShown);
                x2_xglSleepFrame();
                if (x2_gameWork.encounterReaction == -1) {
                    continue;
                }
            }

        fieldEncounter:
            x2_xglRenderClearDepth();
            x2_xglSleep();
            x2_resResetScriptState();
            x2_soundRestart();
            x2_snd_set_effect_volume(1, 0);
            x2_Game_Data_Push();
            x2_Vibration_Stop();
            x2_gifStateClearScreenAndMessages();
            x2_XenoActorPoolInitDefault();
            x2_fadeClear();
            x2_xglFontFlush();
            x2_xglRenderCopyDisp2Draw();
            x2_ov01SceneEnter();
            x2_ov01SceneLoop();
            x2_ov01SceneEnd();
            x2_gifStateDisableEffect();
            if (x2_gameWork.control & 0x10000000) {
                ((VoidFunction *)x2_soundSlotsRestart)();
                break;
            }
            result = x2_battleRetCodeGet();
            if (result == 2) {
                ((VoidFunction *)x2_soundSlotsRestart)();
                x2_gameWork.control |= 0x88000000;
                break;
            }
            if (result != 5) {
                x2_battleResultScene(0);
                x2_fontObjClearSlots();
            }
            if (x2_gameWork.control & 0x10000000) {
                break;
            }
            x2_msgPanelShowDefault();
            ((VoidFunction *)x2_soundSlotsRestart)();
            if (x2_gameWork.mapId < 6300) {
                x2_seStateRestoreField();
            } else {
                x2_seStateClear();
            }
            x2_uwamonoResetPoints();
            x2_Game_Data_Pop();
            x2_UnlockMapUnit();
            x2_msgResetAll();
            x2_gameWork.encounterReaction = -1;
            x2_gameWork.fadeTimer = 90;
            x2_gameWork.encounterFlags = 0;
            switch (x2_battleRetCodeGet()) {
            case 1:
                x2_uwamonoSendEvent(6, 0, x2_uwamonoRecords[x2_gameWork.encounterRecord].id);
                x2_uwamonoReleaseChildren(x2_gameWork.encounterRecord);
                break;
            case 2: x2_uwamonoSendEvent(6, 1, x2_uwamonoRecords[x2_gameWork.encounterRecord].id); break;
            case 3: x2_uwamonoSendEvent(6, 2, x2_uwamonoRecords[x2_gameWork.encounterRecord].id); break;
            case 4:
                x2_uwamonoSendEvent(6, 3, x2_uwamonoRecords[x2_gameWork.encounterRecord].id);
                x2_uwamonoReleaseChildren(x2_gameWork.encounterRecord);
                break;
            case 5: x2_uwamonoSendEvent(7, -1, -1); break;
            }
            x2_gameWork.entryKey = -1;
            x2_gameLinks.releaseHandle = NULL;
            x2_Enemy_After_Battle(-1);
            if (x2_gameWork.panelMode == 0) {
                x2_msgPanelOpen();
            }
            actor = x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor;
            if (actor != NULL) {
                actor->drawFlags |= 4;
            }
            if (x2_gameLinks.releaseHandle != NULL) {
                x2_sefDeleteEffectCf(x2_gameLinks.releaseHandle);
                x2_gameLinks.releaseHandle = NULL;
            }
        }
        x2_gameWork.loadStage = 0;
        ((VoidFunction *)x2_soundSlotsRestart)();
        x2_resResetScriptState();
        if (x2_gameWork.control & 0x18000000) {
            break;
        }
        x2_sefDestroyEffectCf();
        x2_msgStateReset();
        x2_xglSleep();
        x2_xglSleep();
        x2_fadeClear();
        if (x2_gameWork.nextMap == -1) {
            break;
        }
    }
    x2_fadeReset();
    x2_xglRenderGlobalFadeInit();
    x2_tiGlobalCollClearHandle();
    x2_soundReset();
    x2_soundSlotSetPause(0, 0);
    x2_soundSetDefaults();
    x2_resSelectSlot(0);
    x2_xglRenderCpUDispOff();
    x2_XenoActorPoolInitDefault();
    x2_sefInitEffectCf();
    x2_uwamonoResetRecords(-1, 0);
    x2_xglCullingMapInit();
    x2_xglRenderClearSkipOff();
    x2_xglSleep();
    x2_xglSleep();
    if (x2_gameWork.control & 0x08000000) {
        x2_GameOver();
    }
}

/* The last three words of the jump table jtbl_006851D0 (the switch in Game emits its five entries). */
const int x2_gameJumpTablePadding[3] = {0, 0, 0};

/* Path strings of the map resource table (16-byte rows in the original are 24/32-byte slots). */
const char x2_mapItem010TxyName[24] = "matumoto\\Item010.txy";
const char x2_mapItem010PxyName[24] = "matumoto\\Item010.pxy";
const char x2_mapItem009TxyName[24] = "matumoto\\Item009.txy";
const char x2_mapItem009PxyName[24] = "matumoto\\Item009.pxy";
const char x2_mapItem008TxyName[24] = "matumoto\\Item008.txy";
const char x2_mapItem008PxyName[24] = "matumoto\\Item008.pxy";
const char x2_mapItem007TxyName[24] = "matumoto\\Item007.txy";
const char x2_mapItem007PxyName[24] = "matumoto\\Item007.pxy";
const char x2_mapItem006TxyName[24] = "matumoto\\Item006.txy";
const char x2_mapItem006PxyName[24] = "matumoto\\Item006.pxy";
const char x2_mapItem005TxyName[24] = "matumoto\\Item005.txy";
const char x2_mapItem005PxyName[24] = "matumoto\\Item005.pxy";
const char x2_mapItem004TxyName[24] = "matumoto\\Item004.txy";
const char x2_mapItem004PxyName[24] = "matumoto\\Item004.pxy";
const char x2_mapItem003TxyName[24] = "matumoto\\Item003.txy";
const char x2_mapItem003PxyName[24] = "matumoto\\Item003.pxy";
const char x2_mapItem103TxyName[24] = "matumoto\\Item103.txy";
const char x2_mapItem103PxyName[24] = "matumoto\\Item103.pxy";
const char x2_mapItem102TxyName[24] = "matumoto\\Item102.txy";
const char x2_mapItem102PxyName[24] = "matumoto\\Item102.pxy";
const char x2_mapItem101TxyName[24] = "matumoto\\Item101.txy";
const char x2_mapItem101PxyName[24] = "matumoto\\Item101.pxy";
const char x2_mapItem002TxyName[24] = "matumoto\\Item002.txy";
const char x2_mapItem002PxyName[24] = "matumoto\\Item002.pxy";
const char x2_mapItem001TxyName[24] = "matumoto\\Item001.txy";
const char x2_mapItem001PxyName[24] = "matumoto\\Item001.pxy";
const char x2_mapRetP2TxyName[24] = "matumoto\\Ret_P2.txy";
const char x2_mapRetP2PxyName[24] = "matumoto\\Ret_P2.pxy";
const char x2_mapRetPTxyName[24] = "matumoto\\Ret_P.txy";
const char x2_mapRetPPxyName[24] = "matumoto\\Ret_P.pxy";
const char x2_mapEvsPTxyName[24] = "matumoto\\Evs_P.txy";
const char x2_mapEvsPPxyName[24] = "matumoto\\Evs_P.pxy";
const char x2_mapSaveP2TxyName[24] = "matumoto\\Save_P2.txy";
const char x2_mapSaveP2PxyName[24] = "matumoto\\Save_P2.pxy";
const char x2_mapSavePTxyName[24] = "matumoto\\Save_P.txy";
const char x2_mapSavePPxyName[24] = "matumoto\\Save_P.pxy";
const char x2_mapTre101TxyName[24] = "matumoto\\Tre101.txy";
const char x2_mapTre101PxyName[24] = "matumoto\\Tre101.pxy";
const char x2_mapTre002TxyName[24] = "matumoto\\Tre002.txy";
const char x2_mapTre002PxyName[24] = "matumoto\\Tre002.pxy";
const char x2_mapTre001TxyName[24] = "matumoto\\Tre001.txy";
const char x2_mapTre001PxyName[24] = "matumoto\\Tre001.pxy";
const char x2_mapTra004TxyName[24] = "matumoto\\Tra004.txy";
const char x2_mapTra004PxyName[24] = "matumoto\\Tra004.pxy";
const char x2_mapTra003TxyName[24] = "matumoto\\Tra003.txy";
const char x2_mapTra003PxyName[24] = "matumoto\\Tra003.pxy";
const char x2_mapTra002TxyName[24] = "matumoto\\Tra002.txy";
const char x2_mapTra002PxyName[24] = "matumoto\\Tra002.pxy";
const char x2_mapTra001TxyName[24] = "matumoto\\Tra001.txy";
const char x2_mapTra001PxyName[24] = "matumoto\\Tra001.pxy";
const char x2_mapSplineDataName[24] = "matumoto\\spline.dat";
const char x2_mapEnemyOrderDataName[24] = "matumoto\\enemyorder.dat";
const char x2_mapTreasureBoxDataName[32] = "matumoto\\treasurebox.dat";
const char x2_mapKowaremonoDataName[32] = "matumoto\\kowaremono.dat";

/* .sdata cells 0x0069B960..0x0069B974, in address order: other TUs use them; this TU reads none of them. */
PxyHeader *x2_mainObject = 0;
void *x2_mapTextureData = 0;
PxyHeader *x2_mapObjectTable = 0;
struct MapFixupEntry *x2_uwamonoEntryCountPtr = 0;
UwamonoEntry *x2_uwamonoEntries = 0;
/* The game work block (0x1B30 bytes): the scene, player, camera and module state the field loop and the
 * other modules share. */
GameWork x2_gameWork = {0};
GameLinks x2_gameLinks = {0};

/* PORT: opens the save screen where the player stands, as a save point does. anywhere: opened away from a save point
 * (the menu's Save card, the debug tools), so that the save loads where the party stood (x2_saveKeepPosition). */
void x2_GameSaveScreenOpen(int anywhere) {
    x2_resResetScriptState();
    x2_GameCameraStateSave();
    x2_soundSetMuted(1);
    x2_saveKeepPosition = anywhere;
    x2_MenuFileMain(0);
    x2_saveKeepPosition = 0;
    x2_soundSetMuted(0);
    x2_GameCameraStateRestore();
}
