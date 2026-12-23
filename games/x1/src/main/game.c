#include "x1_step_audit.h"
#include "common.h"
#include "zohar/zmem.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "x1_boot.h"
#include "x1_autosave.h"
#include "x1_quick_heal.h"
#include "x1_debug_actions.h"
#include "x1_frame.h"
#include "x1_run_report.h"
#include "shared.h"
#include "main/sdv.h"
#include "main/nml_model_set.h"
#include "main/xgl_thread.h"
#include "main/control_entry.h"
#include "main/xgl_sound.h"
#include "main/look_at_player.h"
#include "main/map_2.h"
#include "main/Undulate.h"
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/db_light_write.h"
#include "main/face_point.h"
#include "main/game_camera.h"
#include "main/game_movie.h"
#include "main/game_over.h"
#include "main/game_pause_disp.h"
#include "main/game_radar.h"
#include "main/enemy_1.h"
#include "main/get.h"
#include "main/init_drill.h"
#include "main/init_uwamono_sys.h"
#include "main/jthread.h"
#include "main/map_1.h"
#include "main/msg_init.h"
#include "main/near_dir.h"
#include "main/field_step.h"
#include "main/file.h"
#include "main/game_snap_shot.h"
#include "main/outer_product.h"
#include "main/party.h"
#include "main/menu_system.h"
#include "main/play.h"
#include "main/res_get_path.h"
#include "main/runtime.h"
#include "main/sef.h"
#include "main/tcamera.h"
#include "main/twsys_init.h"
#include "main/tya_display_setting.h"
#include "main/vibration.h"
#include "main/xgl_cd.h"
#include "main/xgl_light.h"
#include "main/xgl_pad.h"
#include "main/xgl_render.h"
#include "main/xgl_studio.h"
#include "quadword.h"
#include "main/game_loop_state.h"
#include "main/game_id_light_set.h"
#include "main/script.h"

#define game_mode_flags (x1_GameLoopState.flags)
#define game_mode_kind (x1_GameLoopState.kind)
#define game_mode_status (x1_GameLoopState.status)
#define game_mode_saved_kind (x1_GameLoopState.saved_kind)
#define game_mode_debug_storage (x1_GameLoopState.debug_menu.storage)
#define game_mode_camera_callback (x1_GameLoopState.camera_callback)

/*
 * The engine's actor array (`actor`). GameDrawShadow reads only the flags at
 * +0x00 (bits 0x8 and 0x20) and the in-use id at +0x86; the other offsets are
 * not modeled here.
 */
/* NmlModelBlock.flags: the block's part starts hidden. */
#define NML_BLOCK_FLAG_HIDDEN 8
#define GAME_SOUND_CHANNEL_COUNT 8
#define GAME_SOUND_BANK_COUNT 8
#define SOUND_SEQUENCE_NONE 0xFFFF
#define GAME_SOUND_VOLUME_MAX 0x7F
#define GAME_ENEMY_WORK_COUNT 16
#define GAME_PARAM_COUNT 8
#define GAME_ORG_COUNT 33
#define GAME_PLAYER_COUNT 16
#define GAME_BOX_COUNT 255
#define GAME_ID_LIGHT_COUNT 16
#define GAME_HIDDEN_PART_WORDS 32
#define GAME_HIDDEN_PART_BITS_PER_WORD 32

/* SaveData offsets: the game's user state, and the system options (menu_system). */
#define SAVE_OPTION_HDD 0x40
#define SAVE_GAME_USER 0x50

/* The debug pad combo: SELECT + L1 + R1 held. */
#define GAME_PAD_COMBO (PAD_SELECT | PAD_L1 | PAD_R1)

/* Battle results returned to GameModeCfMain. */
#define BATTLE_RESULT_WIN 1
#define BATTLE_RESULT_LOSE 2
#define BATTLE_RESULT_ESCAPE 3

/* MapUnit.flags. */
#define MAPUNIT_FLAG_SYMBOL 0x10000
#define MAPUNIT_FLAG_UWAMONO_EFFECT 0x20000
#define MAPUNIT_FLAG_ITEM_BOX 0x08000000
#define MAPUNIT_FLAG_SAVE_SYMBOL 0x20000000
#define MAPUNIT_FLAG_SHOP_SYMBOL 0x40000000
/* MapUnit.symbol_kind of event/return symbols. */
#define SYMBOL_KIND_EVENT 8
#define SYMBOL_KIND_RETURN 9
#define SYMBOL_TRIGGER_RADIUS 0.7f
#define SYMBOL_EFFECT_SAVE_EVENT 0x2d8
#define SYMBOL_EFFECT_SHOP_RETURN 0x2d9
#define GAME_SE_SYMBOL 12
#define GAME_SE_PAUSE 4
/* A thing that moves further than this in one logic frame was placed, not stepped (the player runs
 * at most a third of a unit and an actor's body is under two units tall): it shows at once. */
#define FIELD_STEP_JUMP 2.0f

/* Script flags of an actor (getScriptFlag). */
#define SCRIPT_FLAG_FACE_PLAYER 2
#define SCRIPT_FLAG_TALK 0x10000
#define SCRIPT_FLAG_TOUCH 0x20000
/* Actor.attribute_flags: bits 8-12 hold the attribute id, bits 13-15 block it. */
#define ACTOR_ATTR_ID_MASK 0x1f00
#define ACTOR_ATTR_BLOCK_MASK 0xe000
#define ACTOR_ATTR_ID_SHIFT 8
/* Actor.flags */
#define ACTOR_FLAG_NO_SHADOW 8
#define ACTOR_FLAG_SHADOW 0x20
/* Top nibble of an actor inUseId / MapUnit serial classifies the object. */
#define ID_CLASS_MASK 0xf000

#define GAME_SEARCH_DISTANCE_INIT 65535.0f
#define GAME_TALK_FACING_LIMIT 1.0471976f /* 60 degrees */

/* GS coordinates of the screen's top-left (12.4 fixed point >> 4) and the
 * range GameDispTag accepts: 512x448 pixels. */
#define GAME_GS_ORIGIN_X 0x700
#define GAME_GS_ORIGIN_Y 0x720
#define GAME_GS_X_MIN 0x7001u
#define GAME_GS_X_RANGE 0x1fffu
#define GAME_GS_Y_MIN 0x7201
#define GAME_GS_Y_MAX 0x8dff

/* Frames the controlled actor flashes after returning from a battle. */
#define GAME_BATTLE_RETURN_FLASH_FRAMES 0x4B

/* Alpha of the screen-clear sprite drawn when no clear callback is set. */
#define GAME_CLEAR_ALPHA 0x80
/* The corners of the clear sprite, with 4 fraction bits from the top-left of the screen
 * (the original's 0x6FF8, 0x71F7 and 0x8FF8, 0x8DF7), and its depth. */
#define GAME_CLEAR_X0 (0x6FF8 - (GAME_GS_ORIGIN_X << 4))
#define GAME_CLEAR_Y0 (0x71F7 - (GAME_GS_ORIGIN_Y << 4))
#define GAME_CLEAR_X1 (0x8FF8 - (GAME_GS_ORIGIN_X << 4))
#define GAME_CLEAR_Y1 (0x8DF7 - (GAME_GS_ORIGIN_Y << 4))
#define GAME_CLEAR_DEPTH 0xFFFFFFu

/* Radar position and colors given to GameRadarDraw. */
#define GAME_RADAR_X 0x160
#define GAME_RADAR_Y 0x120
#define GAME_RADAR_DEPTH 0xFFFF00
#define GAME_RADAR_RGB 0x80
#define GAME_RADAR_ALPHA 0x60

/* One organization record (0x180 bytes); the fields are not modeled. */
typedef struct GameOrgRecord {
    u8 unmodeled_00[0x180];
} GameOrgRecord;

typedef struct GameUserSave {
    u8 unmodeled_0000[0x101b0];
    int event_id;
    float params[8];
    u8 unmodeled_101d4[0x101e0 - 0x101d4];
    Vector4 actor_position;
    Vector4 actor_rotation;
    u8 unmodeled_10200[0x103b4 - 0x10200];
    GameOrgRecord org[33];
    GamePlayerRecord players[16];
    u8 unmodeled_13fb4[0x14634 - 0x13fb4];
    u16 item_box[256];
    u16 weapon_box[256];
    u16 bullet_box[256];
    u16 accessory_box[256];
    u16 event_box[256];
    u8 unmodeled_15034[4];
    u64 money;
    u8 unmodeled_15040[0x16340 - 0x15040];
    u32 user_word;
    u8 unmodeled_16344[0x16350 - 0x16344];
    u64 user_longs[2];
} GameUserSave;



typedef struct GameClearEnvironment {
    u8 unmodeled_00[0x20];
    u32 red;
    u32 green;
    u32 blue;
    u32 alpha;
} GameClearEnvironment;

/* The RTPS producer writes integer screen x, y and z and a float reciprocal w. */
typedef struct GameProjectedPoint {
    int x;
    int y;
    int z;
    float w;
} GameProjectedPoint;

extern GameOrgRecord x1_orgData[33];
extern GamePlayerRecord x1_plChaData[16];
extern u16 x1_itmBox[255];
extern u16 x1_wpnBox[255];
extern u16 x1_bltBox[255];
extern u16 x1_accBox[255];
extern u16 x1_evtBox[255];
extern GameClearEnvironment x1_ClearEnv;
extern MapUnitRecord x1_MapUnit[64];
extern EnemyWorkEntry x1_enepc[16];
extern Actor x1_actor[ACTOR_COUNT];
extern const char x1_eobMethodName[];
extern void *const x1_stageVM;
extern void x1_sefPopEffect(void);
extern void x1_ClearUwamonoEffect(MapUnitRecord *unit);
extern void x1_nmlModelSetPartsVisible(NmlModel *model, int part, int visible);
extern void x1_TWSYS_update(void);
extern void x1_TWSYS_piece(void);
extern void x1_ACT_pauseUpdate(void);
extern void x1_GameDebugMenu(void);
extern int x1_GameDebugEntry(void);
int x1_GameModeDebugMenu(void);
extern void x1_After_Talk(SceneObject object);
void x1_GameStateRestoreCameraLight(void);
extern void x1_GameStateRestoreKoware(void);

/* Defined in src/main/act_3.c. */
void x1_ACT_DrawShadowBegin(void);

void x1_ACT_DrawShadow(Actor *unit);
void x1_ACT_DrawShadowEnd(void);
extern void x1_sefPushEffect(void);
extern void x1_xglFontLoad(int font, int mode);
extern void x1_UwamonoBgmFadeOut(void);
extern void x1_ACT_init(void);
extern void x1_XTK_setWindowOwner(void *owner);
extern void x1_ResetShootSys(void);
extern void x1_KowareLoadedAt(const Vector4 *position);
extern void x1_Player_System_Init(Actor *player_actor);
extern void x1_SCRIPT_incCfTime(void);
extern int x1_SCRIPT_sceneChangeTimeGet(void);
extern int x1_SCRIPT_talkIgnoreGet(void);
extern void x1_nmlModelSendMenuStart(void);
extern void x1_nmlModelSendMenuEnd(void);
extern void x1_xglCullingIgnoreOff(void);
extern void x1_MainMenu(void);
extern void x1_nmlModelSendSignalStartBattle(void);
extern void x1_battleProc(void);
extern int x1_battleRetCodeGet(void);
extern int x1_WindowTexLoad(unsigned char *buffer, unsigned int request);
extern void x1_CallMethod_I(const char *name, int argument);
extern void x1_Enemy_After_Battle(int result);
extern void x1_Actor_LookAt_Init(Actor *actors);
extern void x1_Actor_LookAt(Actor *x1_actor);
extern void x1_ACT_updateSequence(Actor *x1_actor);
extern void x1_SCRIPT_execEntered(int attribute);
extern void x1_SCRIPT_execTouchto(void *x1_actor);
extern void x1_Enemy_SystemInit(void);
extern void x1_xglRenderClearDepth(void);
extern void x1_GameResourceInit(int first, int second);
extern void x1_SCRIPT_sceneChangeTimeInit(void);
extern void x1_SCRIPT_sceneChangeTimeDec(void);
extern void x1_SCRIPT_clrEventActiveFlag(void);
extern void x1_SCRIPT_talkIgnoreClr(void);
extern void x1_GameBgDrawType0(void);
extern void x1_entryFirstInit(void);
extern void *x1_xglTaskInitial(void *manager, int capacity, int flags);
extern u8 *x1_SCRIPT_init(u8 *work);
extern void x1_nmlModelSendPauseSignal(int paused);
extern void x1_Disp_Homing(void);
extern void x1_xglCullingMapInit(void);
extern void x1_sefDeleteEffectCf(SchedulerState *effect);
extern void x1_PartyTimePauseStart(void);
static Actor *checkTouch(Actor *player);
const char x1_cfRegistSoundName[9] = "REGISTCF";

const char x1_eobAlwaysMethodName[11] = "EOB_Always";

const char x1_eobEscapeMethodName[11] = "EOB_Escape";

/* Text: {color #000000}%4x\n%6x */
static char str_0[12] = "\014\000\000\000%4x\n%6x";

/* Text: {color #000000}%4x\n%6x */
static char str_1[12] = "\014\000\000\000%4x\n%6x";

static SchedulerState *saveEffe = 0;

static SchedulerState *shopEffe = 0;

static SchedulerState *evsEffe = 0;

static SchedulerState *retEffe = 0;

static short pause_check;

static int shopNo;

static unsigned char GameCFSoundMenuPurgeFlag;

static u64 attrPrev;

static Actor *prevTouch;

/* Declared here, not at the top: moving it up changes the original code. */
#include "game.h"
#include "main/game.h"
#include "main/game_defocus.h"
#include "x1_freecam.h"

const char x1_dispTagFormat[8] = "%4x\n%6x";

/* The record of the field game loop (main/game_loop_state.h). */
GameLoopState x1_GameLoopState;

/*
 * PadData is viewed through PadDataDebugLayout (xeno/core/types.h). The game
 * mode handlers read the halfwords at +0x28 (held), +0x2a (pressed) and +0x2e
 * (debug_buttons, GameModeDebugMenu). The canonical `extern PadPrefix PadData;`
 * of xeno/core/functions.h stops at +0x2c, so that header is not included and
 * the prototypes this file needs are declared below in their canonical form.
 */
extern PadDataDebugLayout x1_PadData;

extern StudioLight x1_GameIdLight[16];

static inline Vector4 *GameSymbolPosition(int index) {
    MapUnitRecord *unit = &x1_MapUnit[index];
    return &unit->position;
}

static inline s16 *GameSymbolKindAddress(int index) {
    return &x1_MapUnit[index].symbol_kind;
}

/*
 * WorkEnd rounded up to 64 bytes. The work area is a block of the game memory that starts
 * 64-aligned (main/control_entry.c), so the offset into it is rounded. Outside a block
 * WorkEnd is taken as it is.
 */
static u8 *GameAlignWorkEnd(void) {
    u8 *base = zmem_block_base(x1_WorkEnd);

    if (base == 0)
        return x1_WorkEnd;
    return base + (((size_t)(x1_WorkEnd - base) + 0x3F) & ~(size_t)0x3F);
}

static void GameCFSoundPurgeSub(void) {
    int index = 0;

    x1_xglSoundSendEffect(0, 0, 2);
    x1_xglSoundSendEffect(0, 0, 3);
    for (; index < GAME_SOUND_BANK_COUNT; index++) {
        x1_xglSoundSendEffect(0, 0, index + 4);
    }
}

/* Purges the sound banks and effects, then resets the sound segment allocation. */
static void GameCFSoundPurge(void) {
    int bank;

    for (bank = 0; bank < GAME_SOUND_BANK_COUNT; bank++) {
        x1_xglSoundSendSwd(0, -1 - bank);
        x1_xglSoundSendSmd2(0, bank);
    }
    x1_xglSoundSendEffect(0, 0, 1);
    GameCFSoundPurgeSub();
    x1_SsdResetSegmentAllocMode(0x70000);
    x1_SsdSetSegmentAllocMode(0xA8000, 0x10000);
}

/* Reloads the CF sound effect and restores the sound segment allocation. */
static void GameCFSoundReload(void) {
    int bank;
    u8 *segment;

    segment = GameAlignWorkEnd();
    for (bank = 0; bank < GAME_SOUND_BANK_COUNT; bank++) {
        x1_xglSoundSendSwd(0, -1 - bank);
        x1_xglSoundSendSmd2(0, bank);
    }
    x1_SsdResetSegmentAllocMode(0xA8000);
    x1_SsdSetSegmentAllocMode(0x70000, 0x10000);
    x1_xglSoundLoadEffect(x1_cfRegistSoundName, segment, 1);
    GameCFSoundPurgeSub();
}

/*
 * Purges the menu sound effect banks. With mode 1 it also stops the playing
 * sequences and remembers which channels it stopped.
 */
void x1_GameCFSoundMenuPurge(int mode) {
    int bank;
    int result[4];
    unsigned short sequence;

    if (mode == 1) {
        GameCFSoundMenuPurgeFlag = 0;
        x1_xglSoundSendEffect(0, 0, 3);
        for (bank = 0; bank < GAME_SOUND_CHANNEL_COUNT; bank++) {
            sequence = x1_SoundWork.channels[bank].sequence;
            if (sequence == SOUND_SEQUENCE_NONE) {
                continue;
            }
            x1_SsdGetSeqPlayStatus(sequence);
            do {
            } while (x1_SsdGetResultValue(result) < 0);
            if ((unsigned short)result[0] == 1) {
                GameCFSoundMenuPurgeFlag |= 1 << bank;
                x1_xglSoundSequenceStop2(bank);
            }
        }
    }
    x1_EnemySound_StopAll(1);
    for (bank = 4; bank < GAME_SOUND_BANK_COUNT; bank++) {
        x1_xglSoundSendEffect(0, 0, bank + 4);
    }
}

/* Reloads the map and enemy sound effects, and resumes the sequences that GameCFSoundMenuPurge stopped. */
void x1_GameCFSoundMenuReload(void) {
    char environment_name[64];
    const char *enemy_name;
    void *free_address;
    int channel;
    int enemy_index;

    free_address = x1_GameResourceGetFreeAddr();
    x1_xglSoundSendSwd(0, -5);
    x1_xglSoundSendSmd2(0, 4);
    x1_RES_GetMapEnvSeName(environment_name);
    x1_xglSoundLoadEffect(environment_name, free_address, 3);

    for (channel = 0; channel < GAME_SOUND_CHANNEL_COUNT; channel++) {
        if (((GameCFSoundMenuPurgeFlag >> channel) & 1) != 0 && x1_UmnSimulationNo == 0 && x1_MenuDrillCall == 0) {
            x1_xglSoundSequenceNormal2(channel, GAME_SOUND_VOLUME_MAX);
        }
    }

    for (enemy_index = 4;; enemy_index++) {
        enemy_name = x1_RES_GetEnemySeName(enemy_index);
        if (enemy_name == 0 || enemy_name[0] == 0) {
            break;
        }
        x1_xglSoundLoadEffect(enemy_name, free_address, enemy_index + 4);
    }
}

/*
 * Saves the actor array, the game state and the hidden model parts, and purges
 * the CF sound. Game_Data_Pop restores them.
 */
void x1_Game_Data_Push(void) {
    short actor_index;
    short index;
    NmlModel *model;
    NmlModelBlock *block;
    int *block_offsets;

    for (actor_index = 0; actor_index < ACTOR_COUNT; actor_index++) {
        x1_GameLoopState.saved_actors[actor_index] = x1_actor[actor_index];
    }
    GameCFSoundPurge();
    x1_GameStateSave();
    x1_sefPushEffect();
    for (index = 0; index < GAME_HIDDEN_PART_WORDS; index++) {
        x1_GameLoopState.hidden_parts[index] = 0;
    }
    /* A map without a model (a debug menu map change that found no file) hides no part. */
    model = x1_GameLoopState.map != 0 ? (NmlModel *)x1_GameLoopState.map->lex_file : 0;
    block_offsets = model != 0 ? model->blockOffsets : 0;
    for (index = 0; model != 0 && index < model->blockCount; index++) {
        block = (NmlModelBlock *)((u8 *)model + block_offsets[index]);
        if ((block->flags & NML_BLOCK_FLAG_HIDDEN) != 0) {
            int part_index = block->partId;
            int word_index = part_index / GAME_HIDDEN_PART_BITS_PER_WORD;
            x1_GameLoopState.hidden_parts[word_index] |= 1 << part_index;
        }
    }
}

/*
 * Restores the field state saved by Game_Data_Push: reloads the CF sound and
 * resources, restores the actors and their motion, and hides the saved parts.
 */
void x1_Game_Data_Pop(void) {
    unsigned short serials[64];
    short index;
    Actor *backup;
    NmlModel *model;
    int bit;

    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        serials[index] = x1_MapUnit[index].serial;
        x1_MapUnit[index].serial = -1;
    }
    while (x1_xglCdSync() != 0)
        x1_xglSleep();
    GameCFSoundReload();
    x1_sefInitEffectCf();
    x1_GameResourceLoad(x1_GameLoopState.current_event_id);
    for (index = 0; index < MAP_UNIT_COUNT; index++)
        x1_MapUnit[index].serial = serials[index];
    x1_GameStateRestore();
    x1_GameLoopState.event_sub_id = 0;
    backup = x1_GameLoopState.saved_actors;

    for (index = 0; index < ACTOR_COUNT; index++, backup++) {
        x1_actor[index] = *backup;
        if (x1_actor[index].inUseId == 0)
            continue;
        {
            Actor *unit = &x1_actor[index];
            {
                void *matrices;

                x1_ACT_setMotion2(unit, x1_actor[index].animation.slot.currentDataId, x1_actor[index].animation.slot.flags & ~3);
                x1_ACT_updateMotion(unit);
                matrices = unit->jointMatrices;
                unit->jointMatrices = unit->previousJointMatrices;
                unit->previousJointMatrices = matrices;
                matrices = unit->staticValueRecords;
                unit->staticValueRecords = unit->valueRecords;
                unit->valueRecords = matrices;
                unit->animation.slot.bufferIndex = (unit->animation.slot.bufferIndex + 1) & 1;
            }
            {
                void *matrices;

                x1_ACT_setMotion2(unit, x1_actor[index].animation.slot.currentDataId, x1_actor[index].animation.slot.flags & ~3);
                x1_ACT_updateMotion(unit);
                matrices = unit->jointMatrices;
                unit->jointMatrices = unit->previousJointMatrices;
                unit->previousJointMatrices = matrices;
                matrices = unit->staticValueRecords;
                unit->staticValueRecords = unit->valueRecords;
                unit->valueRecords = matrices;
                unit->animation.slot.bufferIndex = (unit->animation.slot.bufferIndex + 1) & 1;
            }
        }
    }
    x1_sefPopEffect();
    x1_GameLoopState.flags &= ~GAME_FLAG_ON_EVENT_SYMBOL;
    x1_GameLoopState.flags &= ~GAME_FLAG_ON_RETURN_SYMBOL;
    x1_GameLoopState.flags &= ~GAME_FLAG_ON_SAVE_SYMBOL;
    x1_GameLoopState.flags &= ~GAME_FLAG_ON_SHOP_SYMBOL;
    x1_UnlockMapUnit();
    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        if (x1_MapUnit[index].serial != -1 && (x1_MapUnit[index].flags & MAPUNIT_FLAG_UWAMONO_EFFECT)) {
            MapUnitRecord *map_unit = &x1_MapUnit[index];
            x1_MapUnit[index].serial = -1;
            x1_MapUnit[index].update = 0;
            x1_ClearUwamonoEffect(map_unit);
        }
    }
    model = x1_GameLoopState.map != 0 ? (NmlModel *)x1_GameLoopState.map->lex_file : 0;
    for (index = 0; model != 0 && index < GAME_HIDDEN_PART_WORDS; index++) {
        for (bit = 0; bit < GAME_HIDDEN_PART_BITS_PER_WORD; bit++) {
            /* Signed shift: the original uses SRAV before testing the bit. */
            if (((int)x1_GameLoopState.hidden_parts[index] >> bit) & 1)
                x1_nmlModelSetPartsVisible(model, index * GAME_HIDDEN_PART_BITS_PER_WORD + bit, 0);
        }
    }
    {
        u32 flags = x1_GameLoopState.flags;

        x1_GameLoopState.controlled_actor->status_flags |= 0x1000;
        flags &= ~0x4000;
        flags &= ~GAME_FLAG_NO_TALK_POINT;
        flags &= ~GAME_FLAG_BATTLE;
        x1_GameLoopState.flags = flags;
        x1_GameLoopState.camera_flags |= 0x20;
    }
}

void x1_MenuGameDataPush(void) {
    short i;

    for (i = 0; i < ACTOR_COUNT; i++) {
        x1_GameLoopState.saved_actors[i] = x1_actor[i];
    }
    x1_GameStateSave();
}

/*
 * Restores the actors and game state saved by MenuGameDataPush. An actor whose
 * battle id changed to the party leader's gets its model and motion reset.
 */
void x1_MenuGameDataPop(void) {
    short i;
    int id_changed;
    PartyDataPrefix *party;
    Actor *target;
    void *matrices;
    void *restored_buffer;

    x1_GameStateRestore();
    for (i = 0; i < ACTOR_COUNT; i++) {
        id_changed = 0;
        party = x1_PartyDataGet();
        if (&x1_actor[i] == x1_GameLoopState.controlled_actor) {
            if (x1_GameLoopState.saved_actors[i].inUseId != 0 &&
                x1_GameLoopState.saved_actors[i].inUseId != party->leader_battle_id) {
                x1_GameLoopState.saved_actors[i].inUseId = party->leader_battle_id;
                id_changed = 1;
            }
        }
        x1_actor[i] = x1_GameLoopState.saved_actors[i];
        if (x1_actor[i].inUseId != 0) {
            if (id_changed) {
                target = &x1_actor[i];
                x1_ACT_setModelWrapper(target, 0);
                x1_ACT_setHumanHand(target, 0);
                x1_ACT_setMotion2(target, 0, 8);
                x1_ACT_updateMotion(target);
                matrices = target->jointMatrices;
                target->jointMatrices = target->previousJointMatrices;
                target->previousJointMatrices = matrices;
                matrices = target->staticValueRecords;
                target->staticValueRecords = target->valueRecords;
                target->valueRecords = matrices;
                target->animation.slot.bufferIndex = (target->animation.slot.bufferIndex + 1) & 1;
                x1_ACT_setMotion2(target, 0, 8);
                x1_ACT_updateMotion(target);
                restored_buffer = target->jointMatrices;
                target->jointMatrices = target->previousJointMatrices;
                target->previousJointMatrices = restored_buffer;
                restored_buffer = target->staticValueRecords;
                target->staticValueRecords = target->valueRecords;
                target->valueRecords = restored_buffer;
                target->animation.slot.bufferIndex = (target->animation.slot.bufferIndex + 1) & 1;
            } else {
                x1_ACT_updateMotion(&x1_actor[i]);
            }
        }
    }
}

void x1_GameStateSaveCameraLight(void) {
    StudioLight *saved_light = &x1_GameLoopState.saved_light;

    x1_GameCameraStateSave();
    *saved_light = *x1_xglStudioGetLight2();
}

void x1_GameStateRestoreCameraLight(void) {
    StudioLight *light;
    StudioLight *saved_light;

    x1_GameCameraStateRestore();
    light = x1_xglStudioGetLight2();
    saved_light = &x1_GameLoopState.saved_light;
    *light = *saved_light;
}

/*
 * GameStateSave without a controlled actor. The developers' shop test (ShopTest) opens
 * the shop before any field ran, and the shop's MenuGameDataPush saves the controlled
 * actor, which is still null. The original read the actor's fields through the null
 * pointer, from the console's kernel memory at address 0, which holds fixed exception
 * code (the same bytes in every capture): flags (+0x00) 0x3C1A8001, update (+0x04)
 * 0xFF595938, position (+0x10) the words 0x3339007C 0x0359D021 0x8F5A5900 0x3C198001,
 * rotation (+0x50) zero, state84 and inUseId (+0x84, +0x86) zero. The port saves the
 * same values. The update word is no function of the game: the port saves null, and no
 * code calls the saved update. The saved position reaches the save data only when the
 * game state is written to a save, which the shop test does not do.
 */
static void GameStateSaveWithoutActor(void) {
    static const u32 kernel_position_words[4] = {0x3339007Cu, 0x0359D021u, 0x8F5A5900u, 0x3C198001u};
    static int reported;

    if (!reported) {
        reported = 1;
        X1_ORIGINAL_DEFECT(A3, "GameStateSave: no controlled actor, its fields are read through a null pointer");
    }
    x1_GameLoopState.saved_actor_flags = 0x3C1A8001u;
    x1_GameLoopState.saved_actor_state84 = 0;
    x1_GameLoopState.saved_actor_in_use_id = 0;
    x1_GameLoopState.saved_actor_update = 0;
    memcpy(&x1_GameLoopState.saved_actor_position, kernel_position_words, sizeof(kernel_position_words));
    memset(&x1_GameLoopState.saved_actor_rotation, 0, sizeof(x1_GameLoopState.saved_actor_rotation));
    x1_GameLoopState.saved_map_number = x1_GameLoopState.map_number;
    x1_GameStateSaveCameraLight();
}

/* Saves the kind, the controlled actor's state and the map number into GameLoopState. */
void x1_GameStateSave(void) {
    Actor *controlled_actor;

    x1_GameLoopState.restoreKind = x1_GameLoopState.kind;
    x1_GameLoopState.restoreKindDetail = x1_GameLoopState.kindDetail;
    controlled_actor = x1_GameLoopState.controlled_actor;
    if (controlled_actor == 0) {
        GameStateSaveWithoutActor();
        return;
    }
    x1_GameLoopState.saved_actor_flags = controlled_actor->flags;
    x1_GameLoopState.saved_actor_state84 = controlled_actor->state84;
    x1_GameLoopState.saved_actor_in_use_id = controlled_actor->inUseId;
    x1_GameLoopState.saved_actor_update = controlled_actor->update;
    QuadwordCopy(&x1_GameLoopState.saved_actor_position, &controlled_actor->position);
    QuadwordCopy(&x1_GameLoopState.saved_actor_rotation, &controlled_actor->rotation);
    x1_GameLoopState.saved_map_number = x1_GameLoopState.map_number;
    x1_GameStateSaveCameraLight();
}

void x1_GameStateRestore(void) {
    x1_GameLoopState.kind = x1_GameLoopState.restoreKind;
    x1_GameLoopState.kindDetail = x1_GameLoopState.restoreKindDetail;
    x1_GameStateRestoreCameraLight();
    x1_GameStateRestoreKoware();
}

/*
 * Copies the game state (event, parameters, actor position, organization and
 * player records, item boxes and money) into the user save area.
 */
void x1_GamePushSaveDataUser(void) {
    GameUserSave *save;
    GameOrgRecord *org;
    GamePlayerRecord *players;
    GameLoopState *state = &x1_GameLoopState;
    int i;

    save = (GameUserSave *)(x1_SaveData + SAVE_GAME_USER);
    save->event_id = state->current_event_id;
    for (i = 0; i < GAME_PARAM_COUNT; i++) {
        save->params[i] = state->params[i];
    }
    QuadwordCopy(&save->actor_position, &state->saved_actor_position);
    QuadwordCopy(&save->actor_rotation, &state->saved_actor_rotation);
    org = save->org;
    players = save->players;
    for (i = 0; i < GAME_ORG_COUNT; i++) {
        org[i] = x1_orgData[i];
    }
    for (i = 0; i < GAME_PLAYER_COUNT; i++) {
        players[i] = x1_plChaData[i];
    }
    for (i = 0; i < GAME_BOX_COUNT; i++) {
        save->item_box[i] = x1_itmBox[i];
        save->weapon_box[i] = x1_wpnBox[i];
        save->bullet_box[i] = x1_bltBox[i];
        save->accessory_box[i] = x1_accBox[i];
        save->event_box[i] = x1_evtBox[i];
    }
    save->money = x1_moneyBox;
    save->user_word = state->user_word;
    save->user_longs[0] = state->user_longs[0];
    save->user_longs[1] = state->user_longs[1];
}

/* Restores the game state from the user save area, then applies the saved sound, vibration and HDD options. */
void x1_GamePopSaveDataUser(void) {
    GameUserSave *save;
    GameOrgRecord *org;
    GamePlayerRecord *players;
    GameLoopState *state = &x1_GameLoopState;
    int i;

    save = (GameUserSave *)(x1_SaveData + SAVE_GAME_USER);
    state->current_event_id = save->event_id;
    for (i = 0; i < GAME_PARAM_COUNT; i++) {
        state->params[i] = save->params[i];
    }
    QuadwordCopy(&state->saved_actor_position, &save->actor_position);
    QuadwordCopy(&state->saved_actor_rotation, &save->actor_rotation);
    org = save->org;
    players = save->players;
    for (i = 0; i < GAME_ORG_COUNT; i++) {
        x1_orgData[i] = org[i];
    }
    for (i = 0; i < GAME_PLAYER_COUNT; i++) {
        x1_plChaData[i] = players[i];
    }
    for (i = 0; i < GAME_BOX_COUNT; i++) {
        x1_itmBox[i] = save->item_box[i];
        x1_wpnBox[i] = save->weapon_box[i];
        x1_bltBox[i] = save->bullet_box[i];
        x1_accBox[i] = save->accessory_box[i];
        x1_evtBox[i] = save->event_box[i];
    }
    x1_moneyBox = save->money;
    state->user_word = save->user_word;
    state->user_longs[0] = save->user_longs[0];
    state->user_longs[1] = save->user_longs[1];
    /* PORT: the original applied the options screen's values that the save brought: the sound
     * output, the vibration and the display position. They are settings of the program now,
     * which take the place of the save's. */
    x1_MenuSystemOptionsApply();
    x1_xglHddActivate(x1_SaveData[SAVE_OPTION_HDD] ^ 1);
}

/* Resets the per-scene state: font, sound, actors, map units, camera, flags, lights and hidden parts. */
void x1_InitCfSystem(void) {
    u32 flags;
    int *vm_flag;
    int i;
    float range;

    if (!(x1_GameLoopState.current_event_id & 0xf0000000)) {
        x1_xglFontLoad(1, 0);
    } else {
        x1_xglFontLoad(0, 0);
    }
    x1_Vibration_Stop();
    /* PORT: the options screen's settings, which a change of the settings page made since the
     * last scene (x1_options.h). */
    x1_MenuSystemOptionsApply();
    x1_xglPadRead();
    x1_SoundWork.packet_count = 0u;
    memset(x1_SoundWork.packets, 0, sizeof(x1_SoundWork.packets));
    x1_EnemySound_StopAll(1u);
    x1_UwamonoBgmFadeOut();
    x1_ACT_init();
    x1_MAP_initUnit();
    x1_GameCameraReset();
    range = 3.0f;
    x1_GameLoopState.shoot_control = x1_GameLoopState.shoot_control | 0xfu;
    flags = x1_GameLoopState.flags;
    flags &= ~GAME_FLAG_ACTOR_LOOK_AT;
    flags &= ~GAME_FLAG_ACTOR_HOLD;
    flags &= ~0x4000u;
    flags &= ~GAME_FLAG_NO_TALK_POINT;
    flags &= ~GAME_FLAG_ACTOR_PAUSE;
    flags &= ~GAME_FLAG_ON_EVENT_SYMBOL;
    flags &= ~GAME_FLAG_ON_RETURN_SYMBOL;
    flags &= ~GAME_FLAG_ON_SAVE_SYMBOL;
    flags &= ~GAME_FLAG_ON_SHOP_SYMBOL;
    flags &= ~GAME_FLAG_TALKING;
    flags &= ~0x2000u;
    flags &= ~GAME_FLAG_ENTERED_SCRIPT;
    flags &= ~GAME_FLAG_PAUSE;
    x1_GameLoopState.base_flags = flags;
    x1_GameLoopState.shoot_range = range;
    x1_GameLoopState.flags = flags | GAME_FLAG_RADAR;
    vm_flag = &x1_UseVMFlag;
    *vm_flag = 0;
    x1_XTK_setWindowOwner(0u);
    x1_ResetShootSys();
    x1_sefInitEffectCf();
    saveEffe = (void *)0;
    shopEffe = (void *)0;
    evsEffe = (void *)0;
    retEffe = (void *)0;
    x1_xglLightSetDefault(x1_xglStudioGetLight2());
    x1_Player_System_Init(x1_GameLoopState.controlled_actor);
    for (i = 0; i < GAME_ID_LIGHT_COUNT; i++) {
        x1_xglLightSetDefault(&x1_GameIdLight[i]);
    }
    for (i = 0; i < GAME_HIDDEN_PART_WORDS; i++) {
        x1_GameLoopState.hidden_parts[i] = 0;
    }
    x1_xglRenderCopyDisp2Draw();
}

/* Returns the attribute id of the actor, or 0 when its block bits are set. Also stores it in attrPrev. */
static int checkAttr(Actor *x1_actor) {
    u64 attributes;
    u64 selected_attributes;

    if (x1_actor == 0) {
        return 0;
    }
    attributes = x1_actor->attribute_flags;
    selected_attributes = attributes & ACTOR_ATTR_ID_MASK;
    if (attributes & ACTOR_ATTR_BLOCK_MASK) {
        return 0;
    }
    selected_attributes >>= ACTOR_ATTR_ID_SHIFT;
    attrPrev = selected_attributes;
    return selected_attributes;
}

int x1_getScriptFlag(SceneObject object) {
    return ((Actor *)object)->args.locator_flags;
}

/*
 * Returns the nearest actor the player can talk to: within reach, in front of
 * the player and with a talk message. Returns 0 while talking is blocked.
 */
static Actor *checkTalk(Actor *player) {
    int index;
    float best_distance;
    Actor *best_actor;
    Actor *target;
    Vector4 origin;
    float delta_x;
    float delta_z;
    float distance;
    float limit;
    float reach_margin;

    best_actor = 0;
    origin.x = player->position.x;
    origin.y = player->position.y;
    origin.z = player->position.z;
    best_distance = GAME_SEARCH_DISTANCE_INIT;
    origin.w = 0.25f;
    if (x1_GameLoopState.flags & GAME_FLAG_NO_TALK) {
        return 0;
    }
    if (x1_GameLoopState.flags & 0x2000) {
        return 0;
    }
    if (x1_GameLoopState.flags & GAME_FLAG_TALKING) {
        return 0;
    }
    if (x1_UseVMFlag != 0) {
        return 0;
    }
    if (x1_XTK_getWindowOwner() != 0) {
        return 0;
    }
    for (index = 0; index < ACTOR_COUNT; index++) {
        target = &x1_actor[index];
        reach_margin = 1.0f;
        if (!(__builtin_fabsf(target->position.y - player->position.y) > 2.0f) && target->talk_method_name != 0 &&
            (x1_getScriptFlag(target) & SCRIPT_FLAG_TALK) && target->inUseId != 0 && target->number != player->number) {
            delta_x = target->position.x - origin.x;
            delta_z = target->position.z - origin.z;
            distance = delta_x * delta_x + delta_z * delta_z;
            limit = __builtin_fabsf(origin.w + reach_margin);
            distance = __builtin_fabsf(distance);
            if (distance < limit &&
                __builtin_fabsf(x1_nearDir(atan2f(delta_x, delta_z), player->rotation.y)) < GAME_TALK_FACING_LIMIT &&
                distance < best_distance) {
                best_distance = distance;
                best_actor = target;
            }
        }
    }
    return best_actor;
}

/* Returns the nearest actor with a touch message that the player is in reach of, or 0 while touch is blocked. */
static Actor *checkTouch(Actor *player) {
    int index;
    float best_distance;
    float limit;
    Actor *best_actor;
    Actor *target;
    Vector4 origin;
    u32 flags;

    best_actor = 0;
    origin.x = player->position.x;
    origin.y = player->position.y;
    origin.z = player->position.z;
    origin.w = 0.25f;
    best_distance = GAME_SEARCH_DISTANCE_INIT;
    flags = x1_GameLoopState.flags;
    if (flags & GAME_FLAG_NO_TALK) {
        return 0;
    }
    if (flags & GAME_FLAG_TALKING) {
        return 0;
    }
    if (flags & 0x2000) {
        return 0;
    }
    for (index = 0; index < ACTOR_COUNT; index++) {
        target = x1_actor + index;
        if (!(__builtin_fabsf(target->position.y - player->position.y) > 2.0f) && target->touch_method_name != 0 &&
            (x1_getScriptFlag(target) & SCRIPT_FLAG_TOUCH) && target->inUseId != 0 && target->number != player->number) {
            float delta_x;
            float delta_z;
            float distance;
            float reach_margin;

            reach_margin = 0.48999998f;
            delta_x = target->position.x - origin.x;
            delta_z = target->position.z - origin.z;
            distance = delta_x * delta_x;
            distance += delta_z * delta_z;
            distance = __builtin_fabsf(distance);
            limit = __builtin_fabsf(origin.w + reach_margin);
            if (distance < limit && distance < best_distance) {
                best_distance = distance;
                best_actor = target;
            }
        }
    }
    return best_actor;
}

/* Returns nonzero when CheckPointLine returns 2 for the actor's position against the line built from the item box's
 * extent. */
int x1_checkItemBoxDir(Actor *x1_actor, MapUnitRecord *unit) {
    Vector4 x1_start;
    Vector4 end;
    Vector4 position;
    float extent_x;
    float extent_z;
    float (*orientation)[4];

    position = unit->position;
    extent_x = unit->radius;
    extent_z = unit->depth;
    orientation = unit->basis;
    x1_start.x = position.x - (extent_x * orientation[0][0] + extent_z * orientation[2][0]);
    x1_start.y = position.y;
    x1_start.z = position.z - (extent_x * orientation[0][2] + extent_z * orientation[2][2]);
    end.x = position.x + (extent_z * orientation[0][2] + extent_x * orientation[2][2]);
    end.y = position.y;
    end.z = position.z - (extent_z * orientation[0][0] + extent_x * orientation[2][0]);
    return x1_CheckPointLine(&x1_start, &end, &x1_actor->position) == 2;
}

/* Returns the nearest item box in reach of the actor, in front of it and facing it, or 0. */
static MapUnitRecord *checkItemBox(Actor *x1_actor) {
    int index;
    float best_distance;
    MapUnitRecord *best_unit;
    MapUnitRecord *unit;
    Vector4 origin;
    float delta_x;
    float delta_z;
    float extent_x;
    float extent_z;
    float distance;
    float reach_margin;

    best_distance = GAME_SEARCH_DISTANCE_INIT;
    best_unit = 0;
    origin.x = x1_actor->position.x;
    origin.y = x1_actor->position.y;
    origin.z = x1_actor->position.z;
    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        unit = &x1_MapUnit[index];
        if (!(__builtin_fabsf(x1_actor->position.y - unit->position.y) > 1.8f) && unit->serial != -1 &&
            (unit->flags & MAPUNIT_FLAG_ITEM_BOX) && unit->actionSub == 0) {
            reach_margin = 1.0f;
            delta_x = unit->position.x - origin.x;
            delta_z = unit->position.z - origin.z;
            extent_x = unit->radius;
            extent_z = unit->depth;
            distance = delta_x * delta_x + delta_z * delta_z;
            if (extent_z < extent_x) {
                origin.w = extent_x * extent_x;
            } else {
                origin.w = extent_z * extent_z;
            }
            distance = __builtin_fabsf(distance);
            if (distance < __builtin_fabsf(origin.w + reach_margin) &&
                __builtin_fabsf(x1_nearDir(atan2f(delta_x, delta_z), x1_actor->rotation.y)) < GAME_TALK_FACING_LIMIT &&
                distance < best_distance && x1_checkItemBoxDir(x1_actor, unit) != 0) {
                best_distance = distance;
                best_unit = unit;
            }
        }
    }
    return best_unit;
}

/*
 * Finds the save, shop, event and return symbols the player is within reach of.
 * Starts or stops each symbol's flag and effect.
 */
void x1_CheckGameSymbol(Actor *player) {
    int save_unit;
    int shop_unit;
    int event_unit;
    int return_unit;
    int index;
    s16 *symbol_kind;
    MapUnitRecord *unit;

    save_unit = -1;
    shop_unit = -1;
    event_unit = -1;
    return_unit = -1;
    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        unit = &x1_MapUnit[index];
        if (unit->serial == -1 || (unit->flags & MAPUNIT_FLAG_SYMBOL) == 0)
            continue;
        {
            symbol_kind = GameSymbolKindAddress(index);
            if ((unit->flags & MAPUNIT_FLAG_SAVE_SYMBOL) &&
                x1_CheckDist3D(&player->position, &x1_MapUnit[index].position) < SYMBOL_TRIGGER_RADIUS)
                save_unit = index;
            if ((x1_MapUnit[index].flags & MAPUNIT_FLAG_SHOP_SYMBOL) &&
                x1_CheckDist3D(&player->position, &x1_MapUnit[index].position) < SYMBOL_TRIGGER_RADIUS)
                shop_unit = index;
            if (*symbol_kind == SYMBOL_KIND_EVENT &&
                x1_CheckDist3D(&player->position, GameSymbolPosition(index)) < SYMBOL_TRIGGER_RADIUS)
                event_unit = index;
            if (*symbol_kind == SYMBOL_KIND_RETURN &&
                x1_CheckDist3D(&player->position, GameSymbolPosition(index)) < SYMBOL_TRIGGER_RADIUS)
                return_unit = index;
        }
    }

    if (save_unit != -1) {
        MapUnitRecord *save_symbol = &x1_MapUnit[save_unit];
        if ((x1_GameLoopState.flags & GAME_FLAG_ON_SAVE_SYMBOL) == 0) {
            if (saveEffe != 0)
                x1_sefDeleteEffectCf(saveEffe);
            saveEffe = x1_sefCreateEffectCf(SYMBOL_EFFECT_SAVE_EVENT, &save_symbol->position, 0);
            x1_xglSoundEffectNormalID(GAME_SE_SYMBOL, 0);
        }
        x1_GameLoopState.flags |= GAME_FLAG_ON_SAVE_SYMBOL;
    } else {
        x1_GameLoopState.flags &= ~GAME_FLAG_ON_SAVE_SYMBOL;
        if (saveEffe != 0) {
            x1_sefDeleteEffectCf(saveEffe);
            saveEffe = 0;
        }
    }
    if (shop_unit != -1) {
        MapUnitRecord *shop_symbol = &x1_MapUnit[shop_unit];
        shopNo = shop_symbol->shop_id;
        if ((x1_GameLoopState.flags & GAME_FLAG_ON_SHOP_SYMBOL) == 0) {
            if (shopEffe != 0)
                x1_sefDeleteEffectCf(shopEffe);
            shopEffe = x1_sefCreateEffectCf(SYMBOL_EFFECT_SHOP_RETURN, &shop_symbol->position, 0);
            x1_xglSoundEffectNormalID(GAME_SE_SYMBOL, 0);
        }
        x1_GameLoopState.flags |= GAME_FLAG_ON_SHOP_SYMBOL;
    } else {
        x1_GameLoopState.flags &= ~GAME_FLAG_ON_SHOP_SYMBOL;
        if (shopEffe != 0) {
            x1_sefDeleteEffectCf(shopEffe);
            shopEffe = 0;
        }
    }
    if (event_unit != -1) {
        MapUnitRecord *event_symbol = &x1_MapUnit[event_unit];
        if ((x1_GameLoopState.flags & GAME_FLAG_ON_EVENT_SYMBOL) == 0) {
            if (evsEffe != 0)
                x1_sefDeleteEffectCf(evsEffe);
            evsEffe = x1_sefCreateEffectCf(SYMBOL_EFFECT_SAVE_EVENT, &event_symbol->position, 0);
            x1_xglSoundEffectNormalID(GAME_SE_SYMBOL, 0);
        }
        x1_GameLoopState.flags |= GAME_FLAG_ON_EVENT_SYMBOL;
    } else {
        x1_GameLoopState.flags &= ~GAME_FLAG_ON_EVENT_SYMBOL;
        if (evsEffe != 0) {
            x1_sefDeleteEffectCf(evsEffe);
            evsEffe = 0;
        }
    }
    if (return_unit != -1) {
        MapUnitRecord *return_symbol = &x1_MapUnit[return_unit];
        if ((x1_GameLoopState.flags & GAME_FLAG_ON_RETURN_SYMBOL) == 0) {
            if (retEffe != 0)
                x1_sefDeleteEffectCf(retEffe);
            retEffe = x1_sefCreateEffectCf(SYMBOL_EFFECT_SHOP_RETURN, &return_symbol->position, 0);
            x1_xglSoundEffectNormalID(GAME_SE_SYMBOL, 0);
        }
        x1_GameLoopState.flags |= GAME_FLAG_ON_RETURN_SYMBOL;
    } else {
        x1_GameLoopState.flags &= ~GAME_FLAG_ON_RETURN_SYMBOL;
        if (retEffe != 0) {
            x1_sefDeleteEffectCf(retEffe);
            retEffe = 0;
        }
    }
}

/* Draws debug name tags over the on-screen actors and map units. */
static void GameDispTag(void) {
    Matrix4 matrix;
    GameProjectedPoint projected;
    Vector4 origin;
    int screen_x;
    int screen_y;
    int depth;
    int camera_id;
    int index;
    unsigned int color;
    char *format;
    char *map_format;

    origin.x = 0.0f;
    origin.y = 0.0f;
    origin.z = 0.0f;
    origin.w = 1.0f;
    for (camera_id = 0; camera_id < STUDIO_CAMERA_COUNT; camera_id++) {
        if (x1_xglStudioGetCamera2(camera_id)->active == 1)
            break;
    }
    format = str_0;
    for (index = 0; index < ACTOR_COUNT; index++) {
        Actor *unit = &x1_actor[index];
        Actor *parent;

        if (unit->inUseId == 0)
            continue;
        parent = unit->parent;
        if ((unit->inUseId & ID_CLASS_MASK) == 0 && parent == 0) {
            Matrix4 *model_matrices = unit->jointMatrices;
            x1_xglMatrixMul((Matrix *)matrix, (Matrix *)model_matrices[0], (Matrix *)model_matrices[45]);
            matrix[3][3] = 1.0f;
            x1_xglRotTransPers((Vector4 *)&projected, 0, (Vector4 *)matrix[3], camera_id);
        } else {
            if (parent != 0 && (parent->inUseId & ID_CLASS_MASK) == 0) {
                Matrix4 *parent_matrices = parent->jointMatrices;
                x1_xglMatrixMul((Matrix *)matrix, (Matrix *)parent_matrices[0], (Matrix *)parent_matrices[45]);
            } else {
                Matrix4 *root_matrix = unit->jointMatrices;
                /* The original copies these four matrix rows with the SDK quadword idiom. */
                QuadwordCopyMatrix(matrix, root_matrix);
            }
            matrix[3][3] = 1.0f;
            x1_xglRotTransPers((Vector4 *)&projected, 0, (Vector4 *)matrix[3], camera_id);
        }
        screen_x = projected.x;
        /* Unsigned subtraction keeps the original SLTIU range test without signed overflow. */
        if ((unsigned int)screen_x - GAME_GS_X_MIN >= GAME_GS_X_RANGE || projected.y < GAME_GS_Y_MIN ||
            projected.y > GAME_GS_Y_MAX || projected.z <= 0)
            continue;
        screen_y = projected.y;
        depth = projected.z;
        color = 0xffffff;
        if (unit->kind == 1) {
            color = 0xff9933;
        } else {
            switch (unit->inUseId & ID_CLASS_MASK) {
            case 0: color = 0x3399ff; break;
            case 0x4000: color = 0x33ff33; break;
            case 0x2000: color = 0xff3333; break;
            }
        }
        format[1] = color >> 16;
        format[2] = color >> 8;
        format[3] = color;
        x1_xglFontDebugPrintf(((screen_x >> 4) - GAME_GS_ORIGIN_X) >> 1, ((screen_y >> 4) - GAME_GS_ORIGIN_Y) >> 1, format,
                           index + 0x200, depth);
    }
    /* Map units: the same projection test, colored by the class bits of serial. */
    map_format = str_1;
    for (index = 0; index < MAP_UNIT_COUNT; index++) {
        MapUnitRecord *unit = &x1_MapUnit[index];
        if (unit->serial < 0)
            continue;
        x1_xglMatrixStackUnit();
        x1_xglMatrixStackScale(&unit->scale.x);
        x1_xglMatrixStackTrans(&unit->position.x);
        x1_xglMatrixStackRotX(unit->rotation.x);
        x1_xglMatrixStackRotY(unit->rotation.y);
        x1_xglMatrixStackRotZ(unit->rotation.z);
        x1_xglMatrixStackSave(matrix);
        x1_xglRotTransPers((Vector4 *)&projected, matrix, &origin, camera_id);
        screen_x = projected.x;
        if ((unsigned int)screen_x - GAME_GS_X_MIN >= GAME_GS_X_RANGE || projected.y < GAME_GS_Y_MIN ||
            projected.y > GAME_GS_Y_MAX || projected.z <= 0)
            continue;
        screen_y = projected.y;
        depth = projected.z;
        color = 0xffffff;
        switch (unit->serial & ID_CLASS_MASK) {
        case 0x5000: color = 0x7f7f7f; break;
        case 0x6000: color = 0xcc66ff; break;
        case 0x3000: color = 0xffff00; break;
        }
        map_format[1] = color >> 16;
        map_format[2] = color >> 8;
        map_format[3] = color;
        x1_xglFontDebugPrintf(((screen_x >> 4) - GAME_GS_ORIGIN_X) >> 1, ((screen_y >> 4) - GAME_GS_ORIGIN_Y) >> 1,
                           x1_dispTagFormat, index + 0x300, depth);
    }
}

void x1_GameDrawShadow(void) {
    Actor *unit;
    int i;

    unit = x1_actor;
    x1_ACT_DrawShadowBegin();
    for (i = ACTOR_COUNT - 1; i >= 0; i--, unit++) {
        if (unit->inUseId != 0) {
            if (!(unit->flags & ACTOR_FLAG_NO_SHADOW)) {
                if (unit->flags & ACTOR_FLAG_SHADOW) {
                    x1_ACT_DrawShadow(unit);
                }
            }
        }
    }
    x1_ACT_DrawShadowEnd();
}

/*
 * The clear pass without a clear callback: a sprite over the whole screen in the clear
 * colour with alpha GAME_CLEAR_ALPHA. The original sent it as a fixed packet with an alpha
 * test that always fails and keeps the colour only, and a depth test GREATER at a depth
 * beyond the buffer. The sprite goes to the 2D interface with the same tests, at the
 * largest depth the interface holds.
 */
static void GameDrawClear(u32 red, u32 green, u32 blue) {
    const ZGameRunArgs *session = x1_frame_session();
    ZrFrame *frame;
    ZrState state;
    Zr2dVertex corners[2];

    /* A program without a picture (a headless test) draws nothing. */
    if (session == 0 || session->render == 0)
        return;
    frame = x1_frame_current();
    zr_state_default(&state);
    state.alpha_test = ZR_ATEST_NEVER;
    state.alpha_fail = ZR_AFAIL_RGB_ONLY;
    state.depth_test = ZR_DEPTH_GREATER;
    zr_2d_set_state(frame, &state);
    memset(corners, 0, sizeof(corners));
    corners[0].x = GAME_CLEAR_X0;
    corners[0].y = GAME_CLEAR_Y0;
    corners[1].x = GAME_CLEAR_X1;
    corners[1].y = GAME_CLEAR_Y1;
    corners[0].z = corners[1].z = GAME_CLEAR_DEPTH;
    corners[0].rgba = corners[1].rgba = (red & 0xFF) | (green & 0xFF) << 8 | (blue & 0xFF) << 16 | (u32)GAME_CLEAR_ALPHA << 24;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
    /* The clear covers the whole picture, also the sides of a wider one: a frame that draws no
     * scene (the skip of an event, a frozen picture) is cleared from edge to edge. */
    x1_frame_anchor_apply(ZR_ANCHOR_FILL);
    zr_2d_sprite(frame, corners);
    x1_frame_anchor_apply(x1_frame_anchor());
}

/*
 * Draws one frame: camera and studio updates, the frame hooks, the scene draw
 * passes (each one replaceable by a callback) and the frame countdown.
 */
/* The field loop's own draw: its sleep ends a frame of the step service's pieces. */
static int sFieldFrameSleep;
int x1_MapPartsShow(void);
void x1_MapDoorPartsShow(void);
void x1_DrillPartsShow(void);
void x1_ElevatorShow(float reached);
void x1_UwamonoPartsShow(void);
extern float x1_MapPartsReached;
static void GameCfPiece(void);

/* The moving parts of the map, written for where the picture has reached. */
static void FieldMapPartsShow(void) {
    if (x1_MapPartsShow()) {
        x1_MapDoorPartsShow();
        x1_DrillPartsShow();
        x1_ElevatorShow(x1_MapPartsReached);
        x1_UwamonoPartsShow();
    }
}
static int sFieldFreeze = -1; /* X1_STEP_FREEZE */

void x1_GameDrawSync(void) {
    /* What these advance per logic frame runs when one began in the frame being drawn. */
    const int tick = x1_StepDrawTick;

    if (tick) {
        x1_VibrationEngine();
    }
    /* The cameras moved on every piece: their views are built on every frame, and the travel
     * cameras advance by the frame's length (x1_StepFrameDt). */
    x1_xglStudioMainCameraMove();
    x1_xglStudioMove();
    if (x1_GameLoopState.frame_hook != 0) {
        x1_GameLoopState.frame_hook(GAME_HOOK_DRAW_BEGIN);
    }
    /* The port's lighting panel: values a tester holds are written again before the draw. */
    x1_debug_light_frame();
    /* Scene passes in order: clear, map, actors, shadows, units, effects, movie and sound. */
    if (x1_GameLoopState.flags & GAME_FLAG_DRAW) {
        if (x1_GameLoopState.clear_callback != 0) {
            x1_GameLoopState.clear_callback();
        } else {
            GameDrawClear(x1_ClearEnv.red, x1_ClearEnv.green, x1_ClearEnv.blue);
        }
        x1_TWSYS_draw();
        /* The world's passes enter their models with the game camera, also while the port's free
         * camera is on: it draws them in the render step (x1_freecam.h). */
        if (x1_GameLoopState.map_draw_callback != 0) {
            x1_GameLoopState.map_draw_callback();
        } else {
            x1_MapDraw();
        }
        if (x1_GameLoopState.actor_draw_callback != 0) {
            x1_GameLoopState.actor_draw_callback();
        } else {
            x1_ACT_draw();
        }
        if (x1_GameLoopState.shadow_draw_callback != 0) {
            x1_GameLoopState.shadow_draw_callback();
        } else {
            x1_GameDrawShadow();
        }
        if (x1_GameLoopState.unit_draw_callback != 0) {
            x1_GameLoopState.unit_draw_callback();
        } else {
            x1_MAP_drawUnit();
        }
        /* The effects run their logic when a logic frame began in the frame being drawn and
         * show every frame where it reaches along that logic frame's step. */
        if (!(x1_GameLoopState.flags_wide & (GAME_FLAG_UMN | GAME_FLAG_PAUSE))) {
            x1_sefExecEffect();
        }
        x1_GameMovieMain();
        if (tick) {
            x1_xglSoundStreamMain();
        }
        if (x1_GameLoopState.flags & GAME_FLAG_DISP_TAG) {
            GameDispTag();
        }
    }
    if (x1_GameLoopState.frame_hook != 0) {
        x1_GameLoopState.frame_hook(GAME_HOOK_DRAW_END);
    }
    x1_GameSnapShotCheck();
    x1_StudioEntrySkip = 1;
    if (sFieldFrameSleep) {
        x1_xglSleepFrame();
    } else {
        x1_xglSleep();
    }
    /* The fog is set again by the logic of each logic frame: a frame without one keeps it. */
    if (x1_xglStepRoundTick()) {
        x1_nmlModelSetGlobalFogReset();
    }
    x1_StudioEntrySkip = 0;
    if (tick && x1_GameLoopState.frame_countdown > 0) {
        x1_GameLoopState.frame_countdown--;
    }
    if (tick && x1_GameLoopState.frame_hook != 0) {
        x1_GameLoopState.frame_hook(GAME_HOOK_FRAME_END);
    }
}

/*
 * Per-frame update for the event tools mode. START with the debug combo quits
 * (returns 1); plain START leaves the paused state.
 */
static int GameModeEvtTools(void) {
    if (game_mode_status == 0) {
        if ((x1_PadData.pressed & PAD_START) != 0) {
            u16 buttons = x1_PadData.held;
            game_mode_status = GAME_STATUS_LOCK_SHORT;

            if ((buttons & GAME_PAD_COMBO) == GAME_PAD_COMBO) {
                u32 flag_next = game_mode_flags | GAME_FLAG_QUIT;
                game_mode_flags = flag_next;
                return 1;
            } else {
                x1_xglSoundEffectNormalDirect(GAME_SE_PAUSE);
                game_mode_flags &= ~GAME_FLAG_PAUSE;
                game_mode_debug_storage = 0;
                game_mode_kind = game_mode_saved_kind;
            }
        }
    }

    x1_TWSYS_update();
    x1_EvtTools();
    {
        StudioCamera *camera = x1_xglStudioGetCamera2(0);
        if (camera->state == STUDIO_CAMERA_STATE_GAME && game_mode_camera_callback != 0) {
            game_mode_camera_callback();
        }
    }
    return 0;
}

/*
 * Per-frame update while paused. START resumes, or quits with the debug combo
 * (returns 1). Otherwise the pause menu runs.
 */
static int GameModePause(void) {
    if (game_mode_status == 0) {
        if ((x1_PadData.pressed & PAD_START) != 0) {
            u16 buttons = x1_PadData.held;
            game_mode_status = GAME_STATUS_LOCK_SHORT;

            if ((buttons & GAME_PAD_COMBO) == GAME_PAD_COMBO) {
                u32 flag_next = game_mode_flags | GAME_FLAG_QUIT;
                game_mode_flags = flag_next;
                return 1;
            } else {
                x1_xglSoundEffectNormalDirect(GAME_SE_PAUSE);
                game_mode_flags &= ~GAME_FLAG_PAUSE;
                game_mode_debug_storage = 0;
                game_mode_kind = game_mode_saved_kind;
                x1_PartyTimePauseEnd();
            }
        }
    }

    x1_TWSYS_update();
    x1_PauseMenu();
    if (game_mode_saved_kind == GAME_MODE_CF_MAIN || game_mode_saved_kind == GAME_MODE_CF_EVENT) {
        x1_ACT_pauseUpdate();
    }
    {
        StudioCamera *camera = x1_xglStudioGetCamera2(0);
        if (camera->state == STUDIO_CAMERA_STATE_GAME && game_mode_camera_callback != 0) {
            game_mode_camera_callback();
        }
    }
    return 0;
}

/* Per-frame update for the event debug mode, with the same START handling as GameModeEvtTools. */
static int GameModeEvtDebug(void) {
    if (game_mode_status == 0) {
        if ((x1_PadData.pressed & PAD_START) != 0) {
            u16 buttons = x1_PadData.held;
            game_mode_status = GAME_STATUS_LOCK_SHORT;

            if ((buttons & GAME_PAD_COMBO) == GAME_PAD_COMBO) {
                u32 flag_next = game_mode_flags | GAME_FLAG_QUIT;
                game_mode_flags = flag_next;
                return 1;
            } else {
                x1_xglSoundEffectNormalDirect(GAME_SE_PAUSE);
                game_mode_flags &= ~GAME_FLAG_PAUSE;
                game_mode_debug_storage = 0;
                game_mode_kind = game_mode_saved_kind;
            }
        }
    }

    x1_TWSYS_update();
    {
        StudioCamera *camera = x1_xglStudioGetCamera2(0);
        if (camera->state == STUDIO_CAMERA_STATE_GAME && game_mode_camera_callback != 0) {
            game_mode_camera_callback();
        }
    }
    return 0;
}

/*
 * PORT: the automatic save (port/x1_autosave.c). 0 when a save made now would be one the game itself
 * could make and load back as the field left it: the field's frame with the player in control (the
 * debug gate's conditions, which the port checks first) and the conditions under which GameModeCfMain
 * lets START and TRIANGLE open the pause screen and the menu: no talk, window or held actor, no scene
 * change, no enemy locking the player into a battle, no disc read and no screen in progress. Otherwise
 * what holds the save (enum X1AutosaveWait).
 */
int x1_GameAutosaveWait(void) {
    if ((x1_GameLoopState.flags_wide &
         (GAME_FLAG_NO_TALK_POINT | GAME_FLAG_ACTOR_LOOK_AT | GAME_FLAG_ACTOR_HOLD | GAME_FLAG_SCRIPT_END)) ||
        x1_WIN_checkActiveWindow() != 0 || x1_SCRIPT_sceneChangeTimeGet() != 0 || x1_SCRIPT_talkIgnoreGet() != 0)
        return X1_AUTOSAVE_WAIT_SCRIPT;
    if (x1_enepc[x1_GameLoopState.controlled_actor->number].encount_lock != 0)
        return X1_AUTOSAVE_WAIT_BATTLE;
    if (x1_xglCdSync() != 0)
        return X1_AUTOSAVE_WAIT_DISC;
    if (x1_GameLoopState.status != 0 || (x1_GameLoopState.flags & (GAME_FLAG_PAUSE | GAME_FLAG_UMN)))
        return X1_AUTOSAVE_WAIT_MENU;
    return X1_AUTOSAVE_WAIT_NONE;
}

/*
 * Per-frame update of the field mode: pause and menu buttons, battle starts,
 * then the player, actor and map updates. Returns 1 to quit, 0 otherwise.
 */
int x1_GameModeCfMain(void) {
    VMSlot umn_arguments[2];
    VMSlot drill_arguments[2];
    Actor *player;
    Actor *window_owner;
    EnemyWorkEntry *encounter_enemy;
    int battle_result;
    int attribute;
    Actor *touch;
    short i;
    short index;
    int countdown;
    u32 flags;
    u16 previous_kind;

    x1_GameLoopState.flags &= ~GAME_FLAG_PAUSE;
    x1_SCRIPT_incCfTime();
    /* The port's debug option opens the debug menus here (main/game_debug_menu.c). */
    if (x1_GameDebugEntry()) {
        return 0;
    }
    /* START pauses, TRIANGLE opens the main menu, and R3 runs optional quick heal, when no talk, window or script
     * blocks it. */
    if ((x1_PadData.pressed & (PAD_START | PAD_TRIANGLE)) || x1_boot_terminal_pending() || x1_boot_battle_pending() ||
        x1_run_report_end_asked() || x1_debug_gate_pending() ||
        (x1_quick_heal_on() && (x1_PadData.pressed & PAD_R3))) {
        const u64 *button_words;
        u64 held_buttons;

        button_words = (const u64 *)&x1_PadData.held;
        __builtin_memcpy(&held_buttons, button_words, sizeof(held_buttons));
        /* The 64-bit read spans held (+0x28) and pressed (+0x2a): the combo
         * held while START is pressed. */
        if ((held_buttons & ((PAD_START << 16) | GAME_PAD_COMBO)) == ((PAD_START << 16) | GAME_PAD_COMBO)) {
            x1_GameLoopState.flags |= GAME_FLAG_QUIT;
            return 1;
        }
        if (!(x1_GameLoopState.flags_wide &
              (GAME_FLAG_NO_TALK_POINT | GAME_FLAG_ACTOR_LOOK_AT | GAME_FLAG_ACTOR_HOLD | GAME_FLAG_SCRIPT_END)) &&
            x1_WIN_checkActiveWindow() == 0 && x1_SCRIPT_sceneChangeTimeGet() == 0 &&
            !(x1_GameLoopState.flags & GAME_FLAG_ENTERED_SCRIPT) && x1_GameLoopState.controlled_actor != 0 &&
            (encounter_enemy = &x1_enepc[x1_GameLoopState.controlled_actor->number])->encount_lock == 0 && x1_xglCdSync() == 0 &&
            x1_SCRIPT_talkIgnoreGet() == 0 && x1_GameLoopState.status == 0) {
            if (x1_run_report_field_control()) {
                /* The port's end of the scene's event (end=1, x1_run_report.h): the run ends here. */
                return 0;
            }
            if (x1_ControlBattleRun()) {
                /* The port's battle entry (x1_boot.h) starts its battle once, here. */
                return 0;
            }
            if (x1_debug_gate()) {
                /* The debug overlay's queued actions (x1_debug_actions.h) run here: a travel, a
                 * battle, a new leader or the save screen takes the frame. */
                return 0;
            }
            if (x1_PadData.pressed & PAD_START) {
                x1_GameLoopState.status = GAME_STATUS_LOCK_SHORT;
                x1_xglSoundEffectNormalDirect(GAME_SE_PAUSE);
                previous_kind = x1_GameLoopState.kind;
                x1_GameLoopState.flags |= GAME_FLAG_PAUSE;
                x1_GameLoopState.kind = GAME_MODE_PAUSE;
                x1_GameLoopState.saved_kind = previous_kind;
                x1_GameLoopState.debug_menu.storage = 0;
                x1_PartyTimePauseStart();
                return 0;
            } else if ((x1_PadData.pressed & PAD_TRIANGLE) || x1_boot_terminal_menu_due()) {
                /* The port's terminal entry (x1_boot.h) opens the menu once without the button. */
                x1_GameLoopState.status = GAME_STATUS_LOCK_LONG;
                x1_GameStateSaveCameraLight();
                x1_nmlModelSendMenuStart();
                x1_xglCullingIgnore();
                x1_MainMenu();
                x1_xglCullingIgnoreOff();
                x1_nmlModelSendMenuEnd();
                x1_GameStateRestoreCameraLight();
                if (x1_GameLoopState.flags & GAME_FLAG_EXIT) {
                    x1_FileDiscardPreCapture();
                    return 1;
                }
                /* PORT: the menu's Save row (saves.save_anywhere) opens the save screen directly from the menu,
                 * reusing the field snapshot pre-captured before the menu opened so the field does not flash. */
                if (x1_MenuTopSaveChosen) {
                    x1_MenuTopSaveChosen = 0;
                    x1_FileSetFromMenu(1);
                    x1_GameSaveScreenOpen();
                    return 0;
                }
                if (x1_UmnSimulationNo) {
                    const u64 *position_tail;
                    const u64 *position_words;
                    u32 event_id;

                    event_id = x1_GameLoopState.current_event_id;
                    x1_GameLoopState.user_word = event_id;
                    position_words = (const u64 *)&x1_GameLoopState.controlled_actor->position;
                    x1_GameLoopState.user_longs[0] = *position_words;
                    position_tail = (const u64 *)((const unsigned char *)position_words + sizeof(u64));
                    x1_GameLoopState.user_longs[1] = *position_tail;
                    umn_arguments[0].i = x1_UmnSimulationNo & 0xFFFF;
                    umn_arguments[1].i = (u32)x1_UmnSimulationNo >> 16;
                    x1_Java_xeno_util_Runtime_jumpCF__II(x1_stageVM, umn_arguments, 0);
                    return 0;
                }
                if (x1_MenuDrillCall != 0) {
                    const u64 *position_tail;
                    const u64 *position_words;
                    u32 event_id;

                    event_id = x1_GameLoopState.current_event_id;
                    x1_GameLoopState.user_word = event_id;
                    position_words = (const u64 *)&x1_GameLoopState.controlled_actor->position;
                    x1_GameLoopState.user_longs[0] = *position_words;
                    position_tail = (const u64 *)((const unsigned char *)position_words + sizeof(u64));
                    x1_GameLoopState.user_longs[1] = *position_tail;
                    drill_arguments[0].i = 0xA0;
                    drill_arguments[1].i = 1;
                    x1_Java_xeno_util_Runtime_jumpCF__II(x1_stageVM, drill_arguments, 0);
                    return 0;
                }
            } else if (x1_quick_heal_on() && (x1_PadData.pressed & PAD_R3)) {
                /* PORT: field.quick_heal: heals the party to full HP using items and healing ethers per
                 * field.quick_heal_priority. */
                x1_quick_heal_trigger();
            }
        }
    }
    x1_GameLoopState.flags = x1_GameLoopState.flags & ~GAME_FLAG_SCRIPT_END;
    /* A pending event_sub_id starts a battle; the field state is pushed before it and popped after. */
    if (x1_GameLoopState.event_sub_id != 0) {
        const char *always_method;
        EnemyWorkEntry *battle_enemies;

        x1_Game_Data_Push();
        x1_GameLoopState.kind = GAME_MODE_BATTLE;
        x1_nmlModelSendSignalStartBattle();
        x1_xglSoundStreamStop(0);
        x1_Vibration_Stop();
        x1_PadData.second_actuator[0] = 0;
        x1_PadData.actuator[0] = 0;
        X1_OVERLAY_CALL(1, x1_battleProc)();
        x1_GameLoopState.frame_countdown = 0;
        x1_GameLoopState.flags |= GAME_FLAG_BATTLE;
        x1_MSG_init();
        x1_TWSYS_init();
        x1_Vibration_Stop();
        x1_GameLoopState.map = 0;
        if (x1_GameLoopState.flags & GAME_FLAG_EXIT) {
            return 1;
        }
        battle_result = X1_OVERLAY_CALL(1, x1_battleRetCodeGet)();
        if (battle_result == BATTLE_RESULT_LOSE && !(x1_GameLoopState.encount.event_flags & 0x40)) {
            x1_xglFontLoad(1, 0);
            x1_WindowTexLoad(0, 0);
            x1_GameLoopState.flags |= GAME_FLAG_QUIT | GAME_FLAG_GAME_OVER;
            return 1;
        }
        x1_Game_Data_Pop();
        x1_xglFontLoad(1, 0);
        x1_WindowTexLoad(0, 0);
        always_method = x1_eobAlwaysMethodName;
        battle_enemies = x1_enepc;
        x1_CallMethod_I(always_method, battle_enemies[x1_GameLoopState.encount.enemy->number].event_type);
        switch (battle_result) {
        case BATTLE_RESULT_WIN:
            x1_Enemy_After_Battle(BATTLE_RESULT_WIN);
            x1_CallMethod_I(x1_eobMethodName, battle_enemies[x1_GameLoopState.encount.enemy->number].event_type);
            break;
        case BATTLE_RESULT_ESCAPE:
            x1_Enemy_After_Battle(BATTLE_RESULT_ESCAPE);
            x1_CallMethod_I(x1_eobEscapeMethodName, battle_enemies[x1_GameLoopState.encount.enemy->number].event_type);
            break;
        default: x1_Enemy_After_Battle(BATTLE_RESULT_WIN); break;
        }
        if (x1_GameLoopState.kind == GAME_MODE_CF_EVENT) {
            return 0;
        }
        x1_GameLoopState.controlled_actor->flash_timer = GAME_BATTLE_RETURN_FLASH_FRAMES;
        x1_Actor_LookAt_Init(x1_actor);
        x1_MAP_updateUnit();
        return 0;
    }
    /* The transforms as the logic frame finds them: what the scripts, the observers and the hooks
     * change in it is shown along the frame. A move longer than the jump limit is a placement. */
    x1_ActStepBeginAll(FIELD_STEP_JUMP);
    /* Debug: L2 held with L1 pressed cycles the controlled actor through the actor array. */
    if (x1_FLAG_FRAME_60 != 0) {
        if ((x1_PadData.held & PAD_L2) && (x1_PadData.pressed & PAD_L1)) {
            for (i = 1; i < ACTOR_COUNT; i++) {
                index = (x1_NowTester + i) % ACTOR_COUNT;
                if (x1_actor[index].inUseId > 0) {
                    x1_NowTester = index;
                    x1_GameLoopState.controlled_actor = &x1_actor[x1_NowTester];
                    break;
                }
            }
        }
    }
    /* base_flags (the high word) still has LOOK_AT but flags no longer does. */
    if ((x1_GameLoopState.flags_wide & (((u64)GAME_FLAG_ACTOR_LOOK_AT << 32) | GAME_FLAG_ACTOR_LOOK_AT)) ==
        ((u64)GAME_FLAG_ACTOR_LOOK_AT << 32)) {
        u32 previous_flags;
        u16 previous_status;
        float restored_facing;

        player = x1_GameLoopState.controlled_actor;
        x1_actSequenceClear(player);
        previous_flags = x1_GameLoopState.flags;
        previous_status = player->status_flags;
        restored_facing = player->rotation.y;
        x1_GameLoopState.flags = previous_flags & ~0x4000;
        player->status_flags = previous_status | 0x1000;
        player->target_angle = restored_facing;
    }
    if ((x1_GameLoopState.flags_wide & (((u64)GAME_FLAG_ACTOR_LOOK_AT << 32) | GAME_FLAG_ACTOR_LOOK_AT)) ==
        GAME_FLAG_ACTOR_LOOK_AT) {
        Actor *motion_player;

        motion_player = x1_GameLoopState.controlled_actor;
        motion_player->status_flags |= 0x1000;
        x1_ACT_setMotion2(motion_player, 0, 9);
    }
    /* Player control: movement, or the look-at sequence while it is active. */
    flags = x1_GameLoopState.flags;
    player = x1_GameLoopState.controlled_actor;
    x1_GameLoopState.base_flags = flags;
    if (!(flags & GAME_FLAG_ACTOR_HOLD)) {
        if (!(flags & GAME_FLAG_ACTOR_LOOK_AT)) {
            x1_GameCfPlayerMove();
            if (!(x1_GameLoopState.flags & GAME_FLAG_NO_TALK_POINT)) {
                x1_checkTalkPoint();
            }
        } else {
            if (player->look_at_timer == 2) {
                x1_Actor_LookAt(player);
            } else {
                x1_Actor_LookAt_Release(player, 0);
            }
            x1_ACT_updateSequence(player);
            x1_GameIdLightSet(player, 0);
        }
    } else {
        x1_GameIdLightSet(player, 0);
    }
    attribute = checkAttr(x1_GameLoopState.controlled_actor);
    if (attribute != 0) {
        x1_SCRIPT_execEntered(attribute - 1);
    }
    window_owner = x1_XTK_getWindowOwner();
    if (window_owner != 0) {
        if (x1_getScriptFlag(window_owner) & SCRIPT_FLAG_FACE_PLAYER) {
            window_owner->target_angle = x1_Get_Angle(&window_owner->position, &x1_GameLoopState.controlled_actor->position);
            window_owner->rotation.y =
                x1_Get_Cursol_by_Reduce_Speed_Angle_Loop(window_owner->rotation.y, window_owner->target_angle, 6.0f);
        }
    }
    touch = checkTouch(x1_GameLoopState.controlled_actor);
    if (touch != 0) {
        if (touch != prevTouch) {
            prevTouch = touch;
            x1_SCRIPT_execTouchto(touch);
        }
    } else {
        prevTouch = 0;
    }
    x1_CheckGameSymbol(x1_GameLoopState.controlled_actor);
    x1_TWSYS_update();
    x1_SCRIPT_update();
    x1_TCAMERA_update();
    if (x1_xglStudioGetCamera2(0)->state == STUDIO_CAMERA_STATE_GAME && x1_GameLoopState.camera_callback != 0) {
        x1_GameLoopState.camera_callback();
    }
    /* Actors update normally; while held or paused, only the enemy stiff and effect timers count down. */
    if ((x1_GameLoopState.flags_wide & (GAME_FLAG_ACTOR_HOLD | GAME_FLAG_ACTOR_PAUSE)) == 0) {
        x1_ACT_update();
    } else {
        for (countdown = GAME_ENEMY_WORK_COUNT - 1; countdown > -1; countdown--) {
            int first_countdown = x1_enepc[GAME_ENEMY_WORK_COUNT - 1 - countdown].stiff_timer;
            int second_countdown = (u16)x1_enepc[GAME_ENEMY_WORK_COUNT - 1 - countdown].elec_timer - 1;
            first_countdown -= 1;
            x1_enepc[GAME_ENEMY_WORK_COUNT - 1 - countdown].elec_timer = second_countdown;
            x1_enepc[GAME_ENEMY_WORK_COUNT - 1 - countdown].stiff_timer = first_countdown;
            if ((short)first_countdown < 0) {
                x1_enepc[GAME_ENEMY_WORK_COUNT - 1 - countdown].stiff_timer = 0;
            }
            if (x1_enepc[GAME_ENEMY_WORK_COUNT - 1 - countdown].elec_timer < 0) {
                x1_enepc[GAME_ENEMY_WORK_COUNT - 1 - countdown].elec_timer = 0;
            }
        }
        x1_ACT_pauseUpdate();
    }
    x1_MAP_updateUnit();
    {
        struct RadarOrigin radar;
        radar.x = GAME_RADAR_X;
        radar.depth = GAME_RADAR_DEPTH;
        radar.y = GAME_RADAR_Y;
        radar.red = radar.green = radar.blue = GAME_RADAR_RGB;
        radar.alpha = GAME_RADAR_ALPHA;
        x1_GameRadarDraw(&radar);
    }
    return 0;
}

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const char x1_eobMethodName[4] = "EOB";

/* Opens the save screen where the player stands: the controlled actor's state is kept in the game loop state,
 * which the save block takes, so a save made away from a save symbol loads where the player stood. */
void x1_GameSaveScreenOpen(void) {
    x1_GameStateSave();
    x1_MenuFileMain(0);
    x1_GameLoopState.status = GAME_STATUS_LOCK_LONG;
}

/*
 * Handles CIRCLE at the player's position: opens the save, event, return or shop
 * symbol under the player, or else starts a talk or an item box action.
 */
void x1_checkTalkPoint(void) {
    Actor *talker;
    MapUnitRecord *unit;

    if (x1_PadData.pressed & PAD_CIRCLE) {
        if (x1_GameLoopState.status == 0 && x1_xglCdSync() == 0) {
            if (x1_GameLoopState.flags_wide & (GAME_FLAG_ON_SAVE_SYMBOL | GAME_FLAG_ON_EVENT_SYMBOL)) {
                x1_GameSaveScreenOpen();
                return;
            }
            if (x1_GameLoopState.flags & GAME_FLAG_ON_RETURN_SYMBOL) {
                x1_CallMethod("evsExit");
                x1_GameLoopState.status = GAME_STATUS_LOCK_LONG;
                return;
            }
            if (x1_GameLoopState.flags & GAME_FLAG_ON_SHOP_SYMBOL) {
                if (shopNo == -1) {
                    shopNo = 1;
                }
                x1_GameStateSaveCameraLight();
                x1_MenuShopMain(shopNo);
                x1_GameStateRestoreCameraLight();
                x1_GameLoopState.status = GAME_STATUS_LOCK_LONG;
                return;
            }
        }
        talker = checkTalk(x1_GameLoopState.controlled_actor);
        if (talker != 0) {
            EnemyWorkEntry *enemy = &x1_enepc[talker->number];
            enemy->post_talk_flags = 0;
            x1_SCRIPT_execTalkto(talker);
        } else {
            unit = checkItemBox(x1_GameLoopState.controlled_actor);
            if (unit != 0) {
                unit->uwamono.signal = 1;
            }
        }
    }
}

/* Clears the actor's action sequence state and resets its animation speed and flags. */
void x1_actSequenceClear(Actor *x1_actor) {
    ActSequenceEntry *sequence = &x1_actSequence[x1_actor->number];

    x1_actor->flags &= ~2;
    x1_actor->animation.slot.speed = 0.033333335f;
    sequence->state.flags = 0;
    sequence->state.state_flags = 0;
    sequence->state.cleared_on_init = 0;
    sequence->state.cleared_on_init_run[0] = 0;
    sequence->state.cleared_on_init_run[1] = 0;
    sequence->state.cleared_on_init_run[2] = 0;
    sequence->state.cleared_on_init_run[3] = 0;
    sequence->state.handler[0] = 0;
    sequence->state.handler[1] = 0;
    sequence->state.handler[2] = 0;
    sequence->state.handler[3] = 0;
    x1_actor->animation.slot.flags = 8;
}

void x1_actTalkAfter(SceneObject object) {
    EnemyWorkEntry *enemy = &x1_enepc[((Actor *)object)->number];

    x1_After_Talk(object);
    enemy->post_talk_flags = x1_GameLoopState.flags & GAME_FLAG_NO_TALK;
}

/* Per-frame update for the event mode. START with the debug combo quits (returns 1); otherwise the scene updates. */
static int GameModeCfEvent(void) {
    int cleared = x1_GameLoopState.flags & -2;
    u8 event_active = x1_GameLoopState.status;

    x1_GameLoopState.flags = cleared;
    if (event_active == 0 && (x1_PadData.pressed & PAD_START) != 0 && (x1_PadData.held & GAME_PAD_COMBO) == GAME_PAD_COMBO) {
        x1_GameLoopState.flags = cleared | GAME_FLAG_QUIT;
        return 1;
    }

    /* The transforms as the logic frame finds them, before the scripts and the observers move them. */
    x1_ActStepBeginAll(FIELD_STEP_JUMP);
    x1_TWSYS_update();
    x1_SCRIPT_update();
    x1_PLAY_ctrl();
    x1_TCAMERA_update();
    x1_ACT_update();
    x1_MAP_updateUnit();
    return 0;
}

/* Per-frame update for the debug menu mode. SELECT clears the menu storage and returns to the saved mode. */
int x1_GameModeDebugMenu(void) {
    if ((x1_PadData.debug_buttons & PAD_SELECT) != 0) {
        x1_GameLoopState.debug_menu.storage = 0;
        x1_GameLoopState.flags &= ~GAME_FLAG_PAUSE;
        x1_GameLoopState.kind = x1_GameLoopState.saved_kind;
    }

    x1_TWSYS_update();
    x1_ACT_pauseUpdate();
    x1_GameDebugMenu();
    {
        StudioCamera *camera = x1_xglStudioGetCamera2(0);
        if (camera->state == STUDIO_CAMERA_STATE_GAME && x1_GameLoopState.camera_callback != 0) {
            x1_GameLoopState.camera_callback();
        }
    }
    return 0;
}

/*
 * Runs the field game: sets up the scene and actors, runs the mode handlers and
 * draws each frame until the loop is left, then tears the scene down.
 */
void x1_Game(void) {
    int i;
    Actor *player;
    float zero = 0.0f;
    float one = 1.0f;
    void *work_end = x1_WorkEnd;
    short *pause_flag = &pause_check;

    x1_FieldStepMovieAlpha(&x1_GameMovieAlpha);
    x1_GameLoopState.map_number = (s16)-1;
    x1_GameLoopState.saved_work_end = work_end;
    x1_GameLoopState.frame_hook = (void *)0;
    x1_GameLoopState.map = 0;
    x1_GameLoopState.render_level = 0;
    x1_GameLoopState.map_color.w = one;
    x1_GameLoopState.map_color.z = one;
    x1_GameLoopState.map_color.y = one;
    x1_GameLoopState.fade_out.color[2] = zero;
    x1_GameLoopState.fade_out.color[1] = zero;
    x1_GameLoopState.fade_out.color[0] = zero;
    x1_GameLoopState.fade_out.frames = 30.0f;
    x1_GameLoopState.fade_in.color[2] = zero;
    x1_GameLoopState.fade_in.color[1] = zero;
    x1_GameLoopState.previous_fade_mode = 0;
    x1_GameLoopState.fade_mode = 0;
    x1_GameLoopState.frame_countdown = 0;
    x1_GameLoopState.camera_callback = 0;
    x1_GameLoopState.clear_callback = 0;
    x1_GameLoopState.map_draw_callback = 0;
    *pause_flag = 0;
    x1_GameLoopState.kind = GAME_MODE_INIT;
    x1_GameLoopState.active_camera = 0;
    x1_GameLoopState.actor_draw_callback = 0;
    x1_GameLoopState.map_color.x = one;
    x1_GameLoopState.fade_in.color[0] = zero;
    x1_GameLoopState.fade_in.frames = 30.0f;
    x1_GameLoopState.snapshot_slot = -2;
    x1_GameLoopState.flags = GAME_FLAG_DRAW | 0x300;
    x1_nmlModelSetFadeInCancel(30u);
    x1_nmlModelSetEffectWrite(1);
    x1_Enemy_SystemInit();
    x1_InitUwamonoSys();
    x1_xglRenderClearDepth();
    x1_xglRenderGlobalFadeInit();
    x1_xglRenderClearOff();
    x1_xglStudioChange(0);
    x1_xglLightSetDefault(x1_xglStudioGetLight2());
    x1_GameCameraReset();
    GameCFSoundReload();
    x1_GameResourceInit(0x1000000, 0x1000000);
    x1_MSG_init();
    x1_TWSYS_init();
    x1_MapInit();
    x1_MAP_initUnit();
    x1_SCRIPT_sceneChangeTimeInit();
    x1_SCRIPT_clrEventActiveFlag();
    x1_SCRIPT_talkIgnoreClr();
    x1_ACT_init();
    for (i = 0; i < ACTOR_COUNT; i++) {
        x1_actor[i].update = 0;
    }
    x1_GameDefocusSet(-1, 0, 0);
    x1_GameBgDrawType0();
    X1_OVERLAY_CALL(1, x1_entryFirstInit)();
    x1_sefInitEffectCf();
    x1_GameLoopState.scheduler = (XglTaskScheduler *)x1_WorkEnd;
    x1_WorkEnd = x1_xglTaskInitial(x1_WorkEnd, 64, 0);
    x1_WorkEnd = x1_SCRIPT_init(x1_WorkEnd);
    x1_GameRadarInit();
    x1_GameCfPlayerMoveInit();
    x1_GameLoopState.controlled_actor = x1_ACT_create(0, 1);
    x1_Player_System_Init(x1_GameLoopState.controlled_actor);
    x1_GameLoopState.status = GAME_STATUS_LOCK_SHORT;
    /* Resume a saved state (kindDetail), or start the event script from its beginning. */
    if (x1_GameLoopState.kindDetail != 0) {
        Quadword *position_dst;

        player = x1_GameLoopState.controlled_actor;
        x1_GamePopSaveDataUser();
        position_dst = (Quadword *)&player->position;
        x1_Java_xeno_util_Runtime_jump_sub(x1_GameLoopState.current_event_id, -1);
        QuadwordCopy(position_dst, &x1_GameLoopState.saved_actor_position);
        x1_KowareLoadedAt(&player->position);
        x1_GameLoopState.camera_flags |= 0xa0;
    } else {
        x1_Java_xeno_util_Runtime_jump_sub(x1_GameLoopState.current_event_id, -1);
    }
    /* Each frame runs the current mode, then the scheduler and the draw. A frame shorter than
     * a logic frame advances in pieces (zstep.h): what has not learnt to advance by a part of a
     * logic frame runs on the piece that starts one, and the draw comes once, after the pieces. */
    while (1) {
        ZstepPiece pieces[2];
        int piece_count = x1_xglStepPieces(pieces);
        const uint64_t frame_start = zstep_frames();
        int piece;
        int leave = 0;

        for (piece = 0; piece < piece_count && !leave; piece++) {
            x1_Step = pieces[piece];
            x1_StepUndrawn = (piece < piece_count - 1);
            x1_StepSince = x1_Step.dt;
            /* A developer's check (the environment variable X1_STEP_FREEZE): no time goes by on a
             * piece that starts no logic frame, so a frame made of such pieces must show the
             * picture before it. A picture that differs points at something that advances once
             * per piece or per drawn frame instead of by the time gone by. */
            sFieldFreeze = x1_step_freeze();
            if (sFieldFreeze && !x1_Step.tick) {
                x1_Step.dt = 0.0f;
                x1_StepSince = 0.0f;
                x1_StepFrameDt = 0.0f;
            } else if (sFieldFreeze) {
                /* The piece that starts a logic frame then takes the whole of it, as at the
                 * original rate. */
                x1_Step.dt = 1.0f;
                x1_StepSince = 1.0f;
                x1_StepFrameDt = 1.0f;
            }
            if (!x1_Step.tick) {
                GameCfPiece();
                x1_StepPhase += x1_Step.dt;
                continue;
            }
            x1_FieldStepTick();
            x1_GameCfPlayerPieceStop();
            x1_StepPhase = 0.0f;
            x1_ACT_stepLogicFrame();
            x1_GameRadarLogicFrame();
            if (x1_GameLoopState.frame_hook != 0) {
                x1_GameLoopState.frame_hook(GAME_HOOK_FRAME_START);
            }
            x1_nmlModelSendPauseSignal(x1_GameLoopState.flags & GAME_FLAG_PAUSE);
            x1_SCRIPT_sceneChangeTimeDec();
            const uint32_t camera_cuts_before = x1_frame_camera_cuts();

            x1_Disp_Homing();
            if (x1_GameLoopState.status != 0) {
                x1_GameLoopState.status--;
            }
            switch (x1_GameLoopState.kind) {
            case GAME_MODE_INIT: x1_GameLoopState.kind = GAME_MODE_CF_MAIN; break;
            case GAME_MODE_PAUSE: GameModePause(); break;
            case GAME_MODE_CF_MAIN: x1_GameModeCfMain(); break;
            case GAME_MODE_CF_EVENT: GameModeCfEvent(); break;
            case GAME_MODE_EVT_DEBUG: GameModeEvtDebug(); break;
            case GAME_MODE_EVT_TOOLS: GameModeEvtTools(); break;
            case GAME_MODE_DEBUG_MENU: x1_GameModeDebugMenu(); break;
            }
            if (x1_GameLoopState.flags & GAME_FLAG_LEAVE_LOOP) {
                leave = 1;
                break;
            }
            x1_xglTaskExecute(x1_GameLoopState.scheduler);
            if (x1_frame_camera_cuts() == camera_cuts_before) {
                x1_FieldStepShow();
            }
            x1_xglStudioFlushActiveCamera();
            if (x1_frame_camera_cuts() == camera_cuts_before) {
                x1_ACT_stepMotionMoved();
            }
            FieldMapPartsShow();
            /* What the logic frame printed shows on the frames up to the next one too. */
            x1_xglFontTickEnd();
            x1_StepPhase += x1_Step.dt;
        }
        x1_StepUndrawn = 0;
        if (leave) {
            break;
        }
        if (zstep_frames() != frame_start) {
            /* A loop that ran inside the mode slept whole frames: this frame is a whole one. */
            x1_StepDrawTick = 1;
            x1_StepFrameDt = 1.0f;
        } else {
            x1_StepDrawTick = pieces[piece_count - 1].tick;
            if (x1_step_freeze()) {
                x1_StepFrameDt = x1_StepDrawTick ? 1.0f : 0.0f;
            } else {
                x1_StepFrameDt = piece_count == 1 ? pieces[0].dt : pieces[0].dt + pieces[1].dt;
            }
        }
        /* The field and its events advance by pieces. The pause screen, which darkens the
         * picture before it at every draw, and the developer modes keep whole logic frames. */
        sFieldFrameSleep = (x1_GameLoopState.kind == GAME_MODE_CF_MAIN || x1_GameLoopState.kind == GAME_MODE_CF_EVENT) &&
                           !(x1_GameLoopState.flags & GAME_FLAG_PAUSE);
        x1_GameDrawSync();
        sFieldFrameSleep = 0;
    }
    x1_xglSoundStreamStop(0);
    x1_GameMovieStop();
    x1_GameDefocusSet(-1, 0, 0);
    x1_sefInitEffectCf();
    x1_xglCdReset();
    x1_xglCullingMapInit();
    GameCFSoundPurge();
    x1_nmlModelSendPauseSignal(0);
    x1_SCRIPT_sceneChangeTimeInit();
    x1_SCRIPT_clrEventActiveFlag();
    x1_SCRIPT_talkIgnoreClr();
    x1_xglRenderGlobalFadeInit();
    x1_xglStudioMainCameraInit();
    x1_nmlModelConstruct();
    x1_xglRenderClearOff();
    x1_WorkEnd = x1_GameLoopState.saved_work_end;
    if (x1_GameLoopState.flags & GAME_FLAG_GAME_OVER) {
        x1_GameOver();
    }
    x1_GameLoopState.kind = GAME_MODE_INIT;
    x1_xglSleep();
    x1_xglSleep();
}

/*
 * A piece of a frame that does not start a logic frame: only what advances by a part of a logic
 * frame runs, by x1_Step.dt. The same systems advance by the dt of the piece that starts a logic
 * frame from their places in the mode functions.
 */
static void GameCfPiece(void) {
    if (x1_GameLoopState.kind != GAME_MODE_CF_MAIN && x1_GameLoopState.kind != GAME_MODE_CF_EVENT) {
        return;
    }
    if (x1_GameLoopState.flags & GAME_FLAG_PAUSE) {
        /* The map's moving parts settle at their logical places. */
        FieldMapPartsShow();
        return;
    }
    /* The movers first: the cameras and the poses follow where they put the actors. */
    if (x1_GameLoopState.kind == GAME_MODE_CF_MAIN) {
        x1_GameCfPlayerPiece();
    }
    x1_FieldStepPiece();
    /* The map parts that units move are written for where the units are shown. */
    FieldMapPartsShow();
    /* The cameras follow what moved before them in the piece, as in the mode functions. */
    if (x1_GameLoopState.kind == GAME_MODE_CF_EVENT) {
        x1_PLAY_cameraPiece();
    }
    x1_TCAMERA_piece();
    if (x1_GameLoopState.kind == GAME_MODE_CF_MAIN && x1_xglStudioGetCamera2(0)->state == STUDIO_CAMERA_STATE_GAME &&
        x1_GameLoopState.camera_callback != 0) {
        x1_GameLoopState.camera_callback();
    }
    x1_xglStudioFlushActiveCamera();
    x1_ACT_stepMotion(x1_StepPhase + x1_Step.dt);
    /* The text windows: their fades and scroll, and the presses of a frame without a logic
     * frame that end a wait or work a menu. */
    x1_TWSYS_piece();
    /* What the logic frame's own code draws is drawn again on a frame that has no logic frame. */
    if (!x1_StepDrawTick && x1_GameLoopState.kind == GAME_MODE_CF_MAIN) {
        x1_GameRadarDrawAgain();
    }
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
/* Small initialized flags follow the existing evsExit literal above. */
unsigned char x1_SnapDrawCreditFlag = 0;

unsigned char x1_UseTestPath = 0;

const char x1_GameEmptyName[1] = "";

const char x1_GameMcTestName[8] = "MC_TEST";
