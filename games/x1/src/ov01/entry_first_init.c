/*
 * OV01 original TU 7: 0x00a22628..0x00a24a98 (50 functions)
 */
#include "main/xgl_font.h"
#include "common.h"
#include "entry_first_init.h"
#include "map_disp.h"
#include "main/act_1.h"
#include "main/game.h"
#include "main/game_defocus.h"
#include "main/game_loop_state.h"
#include "main/sef.h"
#include "main/Undulate.h"
#include "main/xgl_cd.h"
#include "main/xgl_packet.h"
#include "main/xgl_render.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "main/act_2.h"
#include "main/field_step.h"
#include "x1_step_audit.h"
#include "ov01/battle_init.h"
#include "ov01/calc.h"
#include "ov01/cmd.h"
#include "ov01/snd.h"
#include "x1_boot.h"
#include "x1_debug_actions.h"
#include "x1_detectors.h"
#include "x1_frame.h"
#include "x1_freecam.h"
#include "x1_battle_pilot.h"
#include "zohar/zr.h"
#include "x1_item_key.h"

/* The player side's party slots (unitTblGet(0, ...) and plUnitTblGet). */
#define BATTLE_PARTY_SLOT_COUNT 3
/* Encounter grid: POINTS lattice points per side, CELLS quads between them. */
#define ENC_GRID_POINTS 65
#define ENC_GRID_CELLS 64
/* Fade countdown life at full cover; fadeInObj ends once it passes this. */
#define FADE_LIFE_FULL 0x80
/* Screen in pixels (512x448), its centre, and the colour bounds of encEffObj. */
#define ENC_SCREEN_WIDTH 0x200
#define ENC_SCREEN_HEIGHT 0x1C0
#define ENC_SCREEN_CENTER_X (ENC_SCREEN_WIDTH / 2)
#define ENC_SCREEN_CENTER_Y (ENC_SCREEN_HEIGHT / 2)
#define ENC_COLOR_FADE_MAX 0xF8
#define ENC_COLOR_FADE_MIN 0x80
#define ENC_COLOR_FADE_STEP 4

/* The PlUnitEntry that plUnitTblGet returns (src/ov01/battle_init.c). This TU
 * reads only partyId (+0x00), the slot-occupied flag. */
typedef struct EntryPlUnit {
    short partyId; /* +0x00 */
    unsigned char unmodeled_02[6];
} EntryPlUnit;

/* data_unit_org_get.c reads the party table as halfwords and the monster set as its
 * EnemyMdlEnt records. */
struct EnemyMdlEnt;
extern void x1_dataLeaderChk(short *table);
extern void x1_dataEnemyMdlChk(struct EnemyMdlEnt *table);
extern EntryPlUnit *x1_plUnitTblGet(void);
extern ThinkMonsEntry *x1_thinkMonsTblGet(int monsSetNo);
extern void x1_calcPara2Org(void);
extern void x1_resultProcInit(void);
extern int x1_entryPhase80(void);
extern int x1_entryPhase100(void);

static int cameraFlag = 1;
static int frameCnt;
static EntryPhaseFunc battleSeq;
static int fadeFlag;

extern void x1_sefInitEffect(void);
extern void x1_MBattleInit(void);
extern void x1_dataBatDatLoad(void);
extern void x1_dataPlUnitInit(void);
extern void x1_thinkNoSet(int thinkNo);
extern void x1_mapNoSet(int mapNo);

void x1_entryFirstInit(void) {
    x1_sefInitEffect();
    x1_MBattleInit();
    x1_dataBatDatLoad();
    x1_dataPlUnitInit();
    x1_thinkNoSet(0);
    x1_mapNoSet(1);
}

/* Declared here by their types: the battle loop's data (pause flag, sequencer
 * work area, pad record and GameLoopState flag word) and its message strings. */
extern const char x1_entryFirstInitBattleStartText[];
extern const char x1_entryFirstInitPAUSEText[];
extern const char x1_entryFirstInitBattleEndText[];
static int pauseFlag;
static unsigned char battleSeqWk[32];
extern int x1_sndMuStop(void);
extern void x1_xglRenderClearOn(void);
extern void x1_xglClockRead(XglClock *clock);
extern void x1_objExec2(void);
extern void x1_objExec(void);
extern void x1_ACT_update(void);
extern void x1_xglFontDebugPrintf(int x, int y, const char *format, ...);
extern void x1_ACT_pauseUpdate(void);
extern void x1_nmlModelSendPauseSignal(int flag);
extern int x1_battleDisp(void);
extern void x1_GameSnapShotCheck(void);
extern void x1_xglSleep(void);
extern void x1_battleRetCodeSet(int code);
extern void x1_battleProcEnd(void);
extern int x1_entryPhase00(void);
extern int x1_pauseProc(void);
extern int x1_rnd(int max);

/* The final callbacks of the render step the battle uses: the defocus, which the entry
 * sequence switches off, and the draw pass of the battle's objects. */
#define ENTRY_DEFOCUS_CALLBACK_SLOT 4
#define ENTRY_OBJECT_DRAW_CALLBACK_SLOT 6

extern void x1_eBattleWinDrawing(int on);
extern void x1_menuShowBegin(void);
extern void x1_menuShowEnd(void);
extern void x1_objShowBegin(void);
extern void x1_menuBatFrame(void);
extern void x1_menuListFrame(void);
extern void x1_curSelFrame(void);

/* A fade out ended in the last logic frame: its pictures are black. */
static int fadeOutBlack;
extern void x1_fadeObjDraw(FadeObjTask *self);

/* The draw pass of the battle's objects, run as a final callback of the render step. */
static void battleObjectDrawHook(XglPacket *packet) {
    (void)packet;
    /* The objects' cursors and numbers stand in the world: they follow the free camera. */
    x1_freecam_scope_begin();
    /* The battle's menus, gauges, cursors and numbers are interface. */
    x1_frame_layer_begin(ZR_LAYER_INTERFACE);
    /* A picture inside a logic frame draws the interface part of the way along its steps. */
    x1_menuShowBegin();
    x1_eBattleWinDrawing(1);
    x1_objExec2();
    x1_eBattleWinDrawing(0);
    x1_menuShowEnd();
    x1_frame_layer_end();
    x1_freecam_scope_end();
    /* The last picture of a fade out, whose task has ended: the black that its step draws lies under
     * what the scene draws after it. */
    if (fadeOutBlack) {
        FadeObjTask black;

        memset(&black, 0, sizeof(black));
        x1_frame_anchor_apply(ZR_ANCHOR_FILL);
        x1_fadeObjDraw(&black);
        x1_frame_anchor_apply(x1_frame_anchor());
    }
}

/* PadPrefix (include/shared.h) fields this loop reads: half_2a holds the
 * buttons pressed this frame, half_30 the buttons held. */
extern PadPrefix x1_PadData;

/* Held buttons that, with START pressed, abandon the battle. */
#define BATTLE_ABORT_HOLD_MASK (PAD_SELECT | PAD_L1 | PAD_R1)

extern void x1_MBattleExec(void);
extern void x1_MBattleShow(float reached);
extern void x1_MCamShow(float reached);
extern void x1_xglStudioFlushActiveCamera(void);
/* The effects' logic of one logic frame, their placing at the part of it that a frame reaches,
 * and the values of the logic frame given back before the next logic frame (sef.c). */
extern void x1_sefExecEffectLogic(void);
extern void x1_sefShowFrame(void);
extern void x1_sefShowRestore(void);
extern int x1_MMv2IsPlaying(void);
static int battleFramePieces(void);
extern int x1_SeisanDrawable(void);
extern void x1_SeisanDispReached(float reached);
extern void x1_SeisanDrawAgain(float reached);
extern void x1_eBattleWinBetweenSet(int on);
extern void x1_eBattleWinDrawBetween(float reached);
static int battleDispMode;
/* The encounter effect is running: it feeds the picture back into itself. */
static int encEffLive;
extern int x1_menuWinOpenChk(void);
extern int x1_battleMsgOpenChk(void);
extern int x1_specWinOpenChk(void);
void x1_fadeObjDraw(FadeObjTask *self);

/* A unit that moves further than this in one logic frame was placed, not stepped: the picture
 * shows it at its new place at once. */
#define BATTLE_STEP_JUMP 2.0f

/* The part of the logic frame that the drawn picture shows. */
static float battleReached = 1.0f;
/* The effects stepped in the last logic frame: a frame shows them along it. A logic frame that
 * the pause holds does not step them. */
static int battleEffectsShow = 1;

/* A piece of a frame that starts no logic frame: the units go on along their steps and the poses
 * follow them. The logic and its counters wait for the next logic frame. */
static void battlePiece(void) {
    const float reached = x1_StepPhase + x1_Step.dt;

    x1_FieldStepPiece();
    if (battleDispMode == 1) {
        x1_MCamShow(reached);
        x1_xglStudioFlushActiveCamera();
    }
    x1_ACT_stepMotion(reached);
}

/*
 * Runs the battle main loop until the sequencer returns 0. Holding the abort
 * buttons with START leaves the loop early.
 *
 * A frame shorter than a logic frame advances in pieces (zstep.h). The battle's logic (the
 * sequencer, the think programs, the objects and their counters, the actors' updates, the
 * camera's moves) runs on the piece that starts a logic frame, in its original order. Every
 * piece moves the units along the step that their logic frame took and poses them for that
 * moment, and the battle is drawn once per frame. A loop that ran inside the logic slept whole
 * logic frames.
 */
void x1_battleProc(void) {
    XglClock clock;
    int mask;
    /* The step of the loop that started the battle, given back when the battle ends. */
    const ZstepPiece outerStep = x1_Step;
    const float outerPhase = x1_StepPhase;
    const float outerSince = x1_StepSince;
    const int outerDrawTick = x1_StepDrawTick;
    const int outerUndrawn = x1_StepUndrawn;
    const float outerFrameDt = x1_StepFrameDt;

    printf(x1_entryFirstInitBattleStartText);
    /* A new battle stage: its models get keys of their own, and the cameras show the battle. */
    x1_key_born(X1_KEY_BATTLE_MAP, 0);
    x1_frame_camera_cut();
    x1_xglClockRead(&clock);
    clock.second = clock.second * 100;
    while (--clock.second != 0xFF) {
        x1_rnd(0);
    }
    x1_xglRenderClearOn();
    x1_sRender.final_packet_callback[ENTRY_OBJECT_DRAW_CALLBACK_SLOT] = battleObjectDrawHook;
    pauseFlag = 0;
    battleSeq = x1_entryPhase00;
    memset(battleSeqWk, 0, 0x20);
    encEffLive = 0;
    fadeOutBlack = 0;
    battleEffectsShow = 1;
    x1_eBattleWinBetweenSet(1);
    for (;;) {
        ZstepPiece pieces[2];
        int piece_count = x1_xglStepPieces(pieces);
        const uint64_t frame_start = zstep_frames();
        int piece;
        int leave = 0;

        for (piece = 0; piece < piece_count; piece++) {
            x1_Step = pieces[piece];
            x1_StepUndrawn = (piece < piece_count - 1);
            x1_StepSince = x1_Step.dt;
            /* The developer's check of the step layer (x1_step_audit.h): no time goes by on a
             * piece that starts no logic frame, and the piece that starts one takes all of it. */
            if (x1_step_freeze() && !x1_Step.tick) {
                x1_Step.dt = 0.0f;
                x1_StepSince = 0.0f;
                x1_StepFrameDt = 0.0f;
            } else if (x1_step_freeze()) {
                x1_Step.dt = 1.0f;
                x1_StepSince = 1.0f;
                x1_StepFrameDt = 1.0f;
            }
            if (!x1_Step.tick) {
                battlePiece();
                x1_StepPhase += x1_Step.dt;
                continue;
            }
            x1_FieldStepTick();
            x1_StepPhase = 0.0f;
            fadeOutBlack = 0;
            /* What the frames before showed of the particles, the effects and their trails
             * and filters goes back to the logic's values before the logic reads them. */
            x1_sefShowRestore();
            x1_ACT_stepLogicFrame();
            mask = BATTLE_ABORT_HOLD_MASK;
            if ((x1_PadData.half_30 & mask) == mask && (x1_PadData.half_2a & PAD_START)) {
                x1_GameLoopState.flags |= GAME_FLAG_EXIT;
                x1_battleRetCodeSet(1);
                x1_battleProcEnd();
                x1_sndMuStop();
                leave = 1;
                break;
            }
            /* The units' transforms as the logic frame finds them. */
            x1_ActStepBeginAll(BATTLE_STEP_JUMP);
            x1_objShowBegin();
            /* The port's battle pilot chooses this frame's buttons (x1_battle_pilot.h). */
            x1_battle_pilot_frame();
            if (x1_pauseProc() != 0) {
                if (battleSeq() == 0) {
                    leave = 1;
                    break;
                }
                x1_thinkProcessExec();
                x1_objExec();
                x1_ACT_update();
                x1_sefExecEffectLogic();
                battleEffectsShow = 1;
                /* The port's effect probe (x1_boot.h), when the program asked for one. */
                x1_effect_probe_frame();
            } else {
                x1_xglFontDebugPrintf(0x6C, 0, x1_entryFirstInitPAUSEText);
                x1_ACT_pauseUpdate();
                battleEffectsShow = 0;
            }
            x1_nmlModelSendPauseSignal(pauseFlag);
            /* The camera's moves and the battle's movies advance once per logic frame after the
             * logic, where the draw of the logic frame began with them. */
            if (battleDispMode == 1) {
                x1_MBattleExec();
            }
            /* The units show the part of their step that this piece reaches and are posed
             * there. */
            x1_FieldStepShow();
            if (x1_Step.dt < 1.0f) {
                /* The update above produced the poses of this piece and took its time. They are
                 * built once more on the shown roots: no time has gone by since, and what a
                 * logic frame does once (the sway measure, the eye timers) is not done again. */
                const float since = x1_StepSince;
                const int tick = x1_Step.tick;

                if (battleDispMode == 1) {
                    x1_MCamShow(x1_Step.dt);
                    x1_xglStudioFlushActiveCamera();
                }
                x1_StepSince = 0.0f;
                x1_Step.tick = 0;
                x1_ACT_stepMotion(x1_Step.dt);
                x1_StepSince = since;
                x1_Step.tick = tick;
            }
            /* What the logic frame printed shows on the frames up to the next one too. */
            x1_xglFontTickEnd();
            x1_StepPhase += x1_Step.dt;
        }
        x1_StepUndrawn = 0;
        if (leave) {
            break;
        }
        if (zstep_frames() != frame_start) {
            /* A loop that ran inside the logic slept whole frames: this frame is a whole one. */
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
        battleReached = x1_StepPhase;
        /* The particles and the effects are placed where the frame reaches along the step of
         * their logic frame, as the units are (x1_StepPhase is the frame's reach here). */
        if (battleEffectsShow) {
            x1_sefShowFrame();
        }
        /* The command menu, the list windows and the target choice take the buttons of a frame
         * without a logic frame's start here, once per frame: the logic frame's code takes them
         * on the frame that has one. */
        if (!x1_StepDrawTick) {
            x1_menuBatFrame();
            x1_menuListFrame();
            x1_curSelFrame();
        }
        /* The battle's text windows draw on every frame, at the part reached. */
        x1_eBattleWinDrawBetween(battleReached);
        x1_battleDisp();
        x1_GameSnapShotCheck();
        if (x1_StepDrawTick) {
            frameCnt++;
        }
        /* The battle view advances by pieces. The screens before and after it, the encounter
         * effect, which feeds the picture back, and the full screen movies, which keep their own
         * pace, take whole logic frames. */
        if (battleFramePieces()) {
            x1_xglSleepFrame();
        } else {
            x1_xglSleep();
        }
    }
    x1_eBattleWinBetweenSet(0);
    battleSeq = x1_entryPhase00;
    /* The port's release of the battle's copy of the think data (see battleProcEnd). */
    x1_thinkRelease();
    /* The port's detectors no longer wait for the battle's last turn (x1_detectors.h). */
    x1_detect_battle_end();
    printf(x1_entryFirstInitBattleEndText);
    x1_Step = outerStep;
    x1_StepPhase = outerPhase;
    x1_StepSince = outerSince;
    x1_StepDrawTick = outerDrawTick;
    x1_StepUndrawn = outerUndrawn;
    x1_StepFrameDt = outerFrameDt;
}

extern int x1_cameraFlagGet(void);
extern void x1_xglRenderClearOff(void);
extern void x1_thinkSysInit(void);
extern void x1_sefDestroyEffect(void);
extern void x1_MBattleDestroy(void);
extern int x1_MCamReleaseControl(void);
extern void x1_JNT_offSmoothHair(void);
extern void x1_xglCullingIgnoreOff(void);
extern void x1_ACT_init(void);
extern void x1_ACT_initSequence(void);
extern void x1_xglSoundEffectStopBank(int bank);

/*
 * Tears the battle down: restores the render and camera state, releases the battle
 * objects, and stops sound effects 1 to 14 and bank 0.
 */
void x1_battleProcEnd(void) {
    int i;

    x1_xglRenderClearOff();
    x1_sRender.final_packet_callback[ENTRY_OBJECT_DRAW_CALLBACK_SLOT] = 0;
    pauseFlag = 0;
    /* The cameras leave the battle. */
    x1_frame_camera_cut();
    x1_thinkSysInit();
    x1_sefDestroyEffect();
    x1_MBattleDestroy();
    if (x1_cameraFlagGet() != 0) {
        x1_MCamReleaseControl();
    }
    x1_JNT_offSmoothHair();
    x1_xglCullingIgnoreOff();
    x1_ACT_init();
    x1_ACT_initSequence();
    for (i = 1; i < 15; i++) {
        x1_xglSoundSendEffect(0, 0, i);
    }
    x1_xglSoundEffectStopBank(0);
    /* The port's own release of what the battle allocated: the loaded sound files and banks.
     * The copy of the think data is released when the battle loop ends (battleProc), since a
     * message window a think program opened keeps drawing its text through the result
     * screen, where the original's think buffer still held it. */
    x1_sndRelease();
}

int x1_frameCntGet(void) {
    return frameCnt;
}

int x1_battleTimeGet(void) {
    return x1_frameCntGet();
}

void x1_cameraFlagSet(int flag) {
    cameraFlag = flag;
}

int x1_cameraFlagGet(void) {
    return cameraFlag;
}

int x1_pauseProc(void) {
    return 1;
}

extern int x1_calcBattleChk(BattleUnit *unit);
extern int x1_unitLiveNumGet2(int side);
extern int x1_unitTblGet(int side, BattleUnit ***table);

/*
 * selectPL's charaId cutoff. The comparison only proves
 * calcUPGet(unit)->charaId < 8.
 */
#define SELECT_PL_CHARA_ID_LIMIT 8

/*
 * unitTblGet(0, ...) returns the player side's three records (unit_cmd.c's
 * unitTbl), so `count` is bounded by
 * 3 and `picked` never needs more slots than that.
 */
/*
 * Returns excludeUnit when it is in battle and qualifies. Otherwise picks one of the
 * live player-side units that qualify at random, or returns 0 when none does.
 */
BattleUnit *x1_selectPL(BattleUnit *excludeUnit) {
    BattleUnit **table;
    BattleUnit *picked[BATTLE_PARTY_SLOT_COUNT];
    int count;
    int i;
    int pickedCount;
    int idx;

    if (excludeUnit != 0) {
        if (x1_calcBattleChk(excludeUnit) != 0) {
            if (x1_calcUPGet(excludeUnit)->charaId < SELECT_PL_CHARA_ID_LIMIT) {
                return excludeUnit;
            }
        }
    }

    if (x1_unitLiveNumGet2(0) == 0) {
        return 0;
    }

    i = 0;
    count = x1_unitTblGet(0, &table);
    pickedCount = 0;
    if (count > 0) {
        for (; i < count; i++) {
            if (x1_calcBattleChk(table[i]) != 0 && x1_calcUPGet(table[i])->charaId < SELECT_PL_CHARA_ID_LIMIT) {
                picked[pickedCount] = table[i];
                pickedCount++;
            }
        }
    }

    if (pickedCount == 0) {
        return 0;
    }

    idx = x1_rnd(pickedCount - 1);
    return picked[idx];
}

extern int x1_mapNoGet(void);

/* Map 0x34 is the final-boss battle map. */
#define MAP_NO_LAST_BOSS 0x34

int x1_lastBossBtlChk(void) {
    return x1_mapNoGet() == MAP_NO_LAST_BOSS;
}

int x1_bossBtlChk(void) {
    /* Boss battle requires cfEventGet bit 3 (0x8) set and bit 4 (0x10) clear. */
    if (x1_cfEventGet() & 8) {
        if (!(x1_cfEventGet() & 0x10)) {
            return 1;
        }
    }
    return 0;
}

extern void x1_ACT_DrawShadowInit(void);
extern void x1_objInit(void);
extern void x1_dataCdSyncClear(void);
extern void x1_battleInit(void);
extern void x1_sefInitEffectBattle(void);
extern void x1_JNT_onSmoothHair(void);
extern void x1_xglCullingIgnore(void);
extern void x1_xglStudioChange(int studio_index);
extern void x1_xglLightSetDefault(StudioLight *light);
extern void x1_xglLightIntensityParallel(StudioLight *light, int index, Vector4 *intensity);
extern void x1_xglLightIntensityAmbient(StudioLight *light, Vector4 *ambient);
void x1_cfSnap(void);
extern void x1_eBattleWinInit(void);
extern void x1_thinkInit(void);
extern int x1_MCamTakeControl(void);
extern int x1_monsSetNoGet(void);
extern int x1_thinkMonsTblNumGet(void);
extern int x1_thinkNoGet(void);
const char x1_entryFirstInitMapMonsSetThinkCfEncountCfEventText[64] =
    "** map=%d monsSet=%d/%d Think=%d cfEncount=%X cfEvent=%X**\n";
extern void x1_GameDefocusQuickSet(int first, int second, int third, int fourth);
extern int x1_sndSysSePlay(int soundId);
int x1_entryPhase10(void);
static int battleDispMode;
static Vector4 sIntPararel2_0 = {0.0f, 0.0f, 0.0f, 1.0f};
static Vector4 sIntAmbient_1 = {0.5f, 0.5f, 0.5f, 1.0f};

/*
 * First step of a battle: resets the battle systems, sets up the studio, lights and
 * camera, logs the map and encounter values, and advances to entryPhase10.
 */
int x1_entryPhase00(void) {
    StudioLight *light;
    int cfEncount;
    int thinkNo;
    int thinkMonsTblNum;
    int monsSetNo;
    int mapNo;

    x1_UnduInit(0);
    battleDispMode = 0;
    x1_ACT_init();
    x1_ACT_initSequence();
    x1_ACT_DrawShadowInit();
    x1_objInit();
    x1_dataCdSyncClear();
    x1_battleInit();
    x1_sefInitEffectBattle();
    x1_JNT_onSmoothHair();
    x1_xglCullingIgnore();
    x1_xglStudioChange(0);
    x1_xglStudioGetLight(&light);
    x1_xglLightSetDefault(light);
    x1_xglLightIntensityParallel(light, 2, &sIntPararel2_0);
    x1_xglLightIntensityAmbient(light, &sIntAmbient_1);
    x1_cfSnap();
    x1_eBattleWinInit();
    x1_thinkInit();
    if (x1_cameraFlagGet() != 0) {
        x1_MCamTakeControl();
    }
    mapNo = x1_mapNoGet();
    monsSetNo = x1_monsSetNoGet();
    thinkMonsTblNum = x1_thinkMonsTblNumGet();
    thinkNo = x1_thinkNoGet();
    cfEncount = x1_cfEncountGet();
    printf(x1_entryFirstInitMapMonsSetThinkCfEncountCfEventText, mapNo, monsSetNo, thinkMonsTblNum, thinkNo, cfEncount,
           x1_cfEventGet());
    x1_GameDefocusQuickSet(0, 1, 0xFFFFFF, 0);
    x1_sndSysSePlay(0x25);
    battleSeq = x1_entryPhase10;
    return 1;
}

extern int x1_dataSndMuLoad(int kind);
extern int x1_dataCdSync(void);
static int loadNum;
extern void x1_encEffObjInit(void);
extern int x1_lastBossBtlChk(void);
extern int x1_bossBtlChk(void);
extern int x1_entryPhase15(void);
extern FadeObjTask *x1_fadeIn(int speed, int delay);
static FadeObjTask *pFadeIn;

/*
 * The battle entry sequence's first phase: switches the defocus off, loads the leader, enemy model and sound data for the battle's
 * map, starts the fade-in and the encounter effect objects, then advances
 * to entryPhase15.
 */
int x1_entryPhase10(void) {
    int kind;

    x1_sRender.final_packet_callback[ENTRY_DEFOCUS_CALLBACK_SLOT] = 0;
    x1_dataLeaderChk((short *)x1_plUnitTblGet());
    x1_dataEnemyMdlChk((struct EnemyMdlEnt *)x1_thinkMonsTblGet(x1_monsSetNoGet()));
    loadNum = x1_dataCdSync();
    if (x1_lastBossBtlChk() != 0) {
        kind = 2;
    } else {
        kind = x1_bossBtlChk() != 0;
    }
    x1_dataSndMuLoad(kind);
    pFadeIn = x1_fadeIn(0x80, 3);
    x1_encEffObjInit();
    battleSeq = x1_entryPhase15;
    return 1;
}

extern void x1_sndMuTransPlay(int id);
extern void x1_dataXtxLoad(void);
static FadeObjTask *pFadeIn;
int x1_entryPhase16(void);

int x1_entryPhase15(void) {
    if (x1_dataCdSync() <= loadNum) {
        x1_sndMuTransPlay(0);
        loadNum = x1_dataCdSync();
        x1_dataXtxLoad();
        battleSeq = x1_entryPhase16;
    }
    pFadeIn->delay = 2;
    return 1;
}

extern void x1_dataMapLoad(int mapNo);
int x1_entryPhase20(void);
int x1_entryPhase25(void);

/*
 * Tentative static definitions of the phase state below. Their position is
 * part of the data order of this TU: keep them where they are.
 */
static BattleUnit *pCreateUnit;

/* The camera event request of the entry: the type and, for a unit's entrance, the unit
 * (CamEvent of ov01/battle_init.h). */
static CamEvent camEv;
static BattleUnit *pCvUnit;
static int unitIdx;

extern int x1_camEventExec(CamEvent *event);

extern void x1_camInit(void);
extern int x1_camInitExec(void);
static int encEffCmd;

/* The logic frames that the encounter effect has turned while the battle loads, and those that the
 * console's drive needs for what is read meanwhile (the music, the menu textures, the map): about
 * 2.4 MB at 4x DVD speed (176 KB in a logic frame) and an access of 0.1 s for each of 7 files. */
static int encLoadFrames;
#define ENC_LOAD_FRAMES 35

int x1_entryPhase16(void) {
    if (x1_dataCdSync() <= loadNum) {
        loadNum = x1_dataCdSync();
        x1_dataMapLoad(x1_mapNoGet());
        battleSeq = x1_entryPhase20;
    }
    pFadeIn->delay = 2;
    return 1;
}

/*
 * Ends the map load: initializes the map and camera, plays the entry camera event,
 * then moves to entryPhase25. While data is still loading, the fade is held.
 *
 * The turn of the encounter effect grows while the battle loads and runs back as long as it grew,
 * so its length is the drive's. The port's loads end in a few frames: the turn grows for as long
 * as the console's drive took for the same reads.
 */
int x1_entryPhase20(void) {
    if (x1_dataCdSync() <= loadNum && encLoadFrames >= ENC_LOAD_FRAMES) {
        /* The original also passed mapNoGet()'s result, which mapInit does not take. */
        x1_mapInit();
        x1_camInit();
        x1_camInitExec();
        camEv.type = 4;
        x1_camEventExec(&camEv);
        battleDispMode = 1;
        encEffCmd = 1;
        loadNum = x1_dataCdSync();
        unitIdx = 0;
        battleSeq = x1_entryPhase25;
    } else {
        pFadeIn->delay = 2;
    }
    return 1;
}

extern BattleUnit *x1_unitPlCreate(s16 *pl);
extern int x1_MCamMoveRunning(void);
extern void x1_menuStatDispCreate(void);
extern int x1_entryPhase30(void);
extern int x1_entryPhase26(void);

/*
 * Creates the next occupied party unit. Creating the last one also sets up the
 * status display. Moves to entryPhase30 when no party slots are left.
 */
int x1_entryPhase25(void) {
    EntryPlUnit *entries;
    BattleUnit *unit;
    int i;
    int lastOccupiedIdx;

    /* Advance unitIdx to the next occupied party slot, if any. */
    entries = x1_plUnitTblGet();
    if (unitIdx < BATTLE_PARTY_SLOT_COUNT && entries[unitIdx].partyId == 0) {
        do {
            unitIdx++;
            if (unitIdx >= BATTLE_PARTY_SLOT_COUNT) {
                break;
            }
        } while (entries[unitIdx].partyId == 0);
    }

    if (unitIdx >= BATTLE_PARTY_SLOT_COUNT) {
        battleSeq = x1_entryPhase30;
        return 1;
    }

    loadNum = x1_dataCdSync();
    unit = x1_unitPlCreate(&entries[unitIdx].partyId);
    pCreateUnit = unit;
    unitIdx++;

    lastOccupiedIdx = 0;
    for (i = 0; i < BATTLE_PARTY_SLOT_COUNT; i++) {
        if (entries[i].partyId != 0) {
            lastOccupiedIdx = i;
        }
    }
    if (lastOccupiedIdx == unitIdx - 1) {
        x1_menuStatDispCreate();
    }
    battleSeq = x1_entryPhase26;
    return 1;
}

extern int x1_sefCheckLoad(void);
extern void x1_dataUnitFileLoad2(BattleUnit *unit);
static BattleUnit *pCreateUnit;
static CamEvent camEv;

int x1_entryPhase26(void) {
    if (x1_dataCdSync() <= loadNum && x1_sefCheckLoad() == 0) {
        x1_dataUnitFileLoad2(pCreateUnit);
        camEv.unit = pCreateUnit;
        camEv.type = 0x17;
        x1_camEventExec(&camEv);
        battleSeq = x1_entryPhase25;
    }
    return 1;
}

extern int x1_dataSndSeLoad(BattleUnit *unit, int seId);
extern int x1_entryPhase31(void);

static BattleUnit *pCvUnit;

int x1_entryPhase30(void) {
    BattleUnit *unit;

    loadNum = x1_dataCdSync();
    unit = x1_selectPL(0);
    pCvUnit = unit;
    if (unit != 0) {
        x1_dataSndSeLoad(unit, 0x18);
    }
    battleSeq = &x1_entryPhase31;
    return 1;
}

static int unitIdx;
extern void x1_dataSndSeLoad2(BattleUnit *unit);
extern void x1_sndSeTransPlay(BattleUnit *unit, int seId, int volume);
extern int x1_entryPhase35(void);

int x1_entryPhase31(void) {
    if (x1_dataCdSync() <= loadNum) {
        if (pCvUnit != 0) {
            x1_dataSndSeLoad2(pCvUnit);
            x1_sndSeTransPlay(pCvUnit, 0x18, 1);
        }
        loadNum = x1_dataCdSync();
        unitIdx = 0;
        battleSeq = x1_entryPhase35;
    }
    return 1;
}

extern BattleUnit *x1_unitEnCreate(short *pl);
extern int x1_entryPhase40(void);
extern int x1_entryPhase36(void);

/*
 * Creates the next enemy unit of the monster set. Moves to entryPhase40 when the
 * list is done: five units, or an entry with no charaId.
 */
int x1_entryPhase35(void) {
    ThinkMonsEntry *entries;
    BattleUnit *unit;

    entries = x1_thinkMonsTblGet(x1_monsSetNoGet());
    if (unitIdx >= 5 || entries[unitIdx].charaId == 0) {
        battleSeq = x1_entryPhase40;
        return 1;
    }
    loadNum = x1_dataCdSync();
    unit = x1_unitEnCreate(&entries[unitIdx].charaId);
    pCreateUnit = unit;
    unitIdx++;
    battleSeq = x1_entryPhase36;
    return 1;
}

int x1_entryPhase36(void) {
    if (x1_dataCdSync() <= loadNum && x1_sefCheckLoad() == 0) {
        x1_dataUnitFileLoad2(pCreateUnit);
        battleSeq = x1_entryPhase35;
    }
    return 1;
}

extern void x1_calcCfEncount(int flags);
extern void x1_sdvSaveAmbient(void);
extern void x1_sefSetupEffect(void);
extern int x1_entryPhase45(void);

int x1_entryPhase40(void) {
    x1_calcCfEncount(x1_cfEncountGet());
    x1_thinkInitExec();
    x1_sdvSaveAmbient();
    x1_sefSetupEffect();
    battleSeq = &x1_entryPhase45;
    return 1;
}

extern void x1_encountEffDisp(void);
int x1_entryPhase50(void);

/*
 * Waits until loading is done and no enemy actor is hidden, then starts the
 * encounter effect and moves to entryPhase50.
 */
int x1_entryPhase45(void) {
    BattleUnit **table;
    BattleUnit **next;
    int count;
    int remaining;
    int dispOffCount;

    if (x1_sefCheckLoad() != 0) {
        goto done;
    }
    /* The camera of the entry (camEventExec 4 in entryPhase20) moves while the units load. On the
     * console their reads took longer than its move. The port reads at once: the battle waits until
     * the move is done, so that its first turn starts from the picture the entry ends on. */
    if (x1_MCamMoveRunning() != 0) {
        goto done;
    }

    count = x1_unitTblGet(2, &table);
    dispOffCount = 0;
    if (count > 0) {
        remaining = count;
        next = table;
        do {
            BattleUnit *unit = *next;

            next++;
            if (unit != 0 && (unit->x1_actor->flags & ACTOR_FLAG_HIDDEN) != 0) {
                dispOffCount++;
            }
            remaining--;
        } while (remaining != 0);
    }

    if (dispOffCount != 0) {
        goto done;
    }

    x1_encountEffDisp();
    frameCnt = 0;
    battleSeq = x1_entryPhase50;

done:
    return 1;
}

/*
 * This TU reads battleMain's return value, although src/ov01/battle_init.c declares
 * it void, so each TU declares the function as its own call site uses it.
 */
extern int x1_battleMain(void);
extern int x1_battleRetCodeGet(void);
extern BattleUnit *x1_lastUnitGet(void);
int x1_entryPhase51(void);

/*
 * Runs the battle until battleMain returns 0, then moves to entryPhase51. A return
 * code of 1 picks a unit for a sound and starts the music transition, unless this
 * is the last boss battle.
 */
int x1_entryPhase50(void) {
    BattleUnit *unit;

    if (x1_battleMain() == 0) {
        loadNum = x1_dataCdSync();
        if (x1_battleRetCodeGet() == 1) {
            unit = x1_selectPL(x1_lastUnitGet());
            pCvUnit = unit;
            if (unit != 0) {
                x1_dataSndSeLoad(unit, 0x19);
            }
            x1_sndMuStop();
            if (x1_lastBossBtlChk() == 0) {
                x1_sndMuTransPlay(1);
            }
        } else {
            pCvUnit = 0;
        }
        x1_GameDefocusSet(-1, 0, 0);
        battleSeq = x1_entryPhase51;
    }
    return 1;
}

int x1_entryPhase60(void);

int x1_entryPhase51(void) {
    if (x1_dataCdSync() <= loadNum) {
        if (pCvUnit != 0) {
            x1_dataSndSeLoad2(pCvUnit);
            x1_sndSeTransPlay(pCvUnit, 0x19, 1);
        }
        battleSeq = x1_entryPhase60;
    }
    return 1;
}

extern int x1_battleAfter(void);
extern FadeObjTask *x1_fadeOut(int speed, int delay);
extern int x1_entryPhase70(void);

int x1_entryPhase60(void) {
    if (x1_battleAfter() == 0) {
        x1_fadeOut(4, 2);
        battleSeq = x1_entryPhase70;
    }
    return 1;
}

/*
 * Once the fade-out ends, moves to the result screen (entryPhase80) for return codes
 * 1 or 3 when cfEvent bit 4 is clear, otherwise to entryPhase100. Then ends the battle.
 */
int x1_entryPhase70(void) {
    if (x1_fadeEndChk() != 0) {
        int retCode = x1_battleRetCodeGet();

        if ((retCode == 1 || retCode == 3) && (x1_cfEventGet() & 0x10) == 0) {
            x1_calcPara2Org();
            battleDispMode = 2;
            x1_resultProcInit();
            battleSeq = x1_entryPhase80;
        } else {
            battleDispMode = 0;
            battleSeq = x1_entryPhase100;
        }
        x1_battleProcEnd();
    }
    return 1;
}

extern const char x1_entryFirstInitExpMoneyText[];
extern const char x1_entryFirstInitTpEpSpText[];
extern const char x1_entryFirstInitGrpItemText[];
extern int x1_entryPhase90(void);


/*
 * Prints the battle's gain totals and each monster's group and item, then
 * advances to entryPhase90.
 */
int x1_entryPhase80(void) {
    int i;
    MonsGain *gain;

    i = 0;
    gain = x1_monsGainPtrGet();
    printf(x1_entryFirstInitExpMoneyText, gain->exp, gain->money);
    printf(x1_entryFirstInitTpEpSpText, gain->tp, gain->ep, gain->sp);
    for (; i < gain->num; i++) {
        printf(x1_entryFirstInitGrpItemText, i, x1_monsGainWord(MONS_GAIN_GRP_WORD + i),
               x1_monsGainWord(MONS_GAIN_ITEM_WORD + i));
    }
    battleSeq = x1_entryPhase90;
    return 1;
}

extern int x1_resultProc(void);

int x1_entryPhase90(void) {
    if (x1_resultProc() == 0) {
        battleSeq = x1_entryPhase100;
    }
    return 1;
}

extern void x1_calcDeadReset(void);
extern void x1_dataLeaderReload(void);

int x1_entryPhase100(void) {
    x1_calcDeadReset();
    x1_dataLeaderReload();
    x1_sndMuStop();
    return 0;
}

extern void x1_sefCreateEffect(SefEffectRequest *request);

/* Creates one encounter effect for each set bit of cfEncount. */
void x1_encountEffDisp(void) {
    SefEffectRequest params;

    memset(&params, 0, sizeof(params));
    if (x1_cfEncountGet() & 1) {
        params.effect_no = 0xA42;
        x1_sefCreateEffect(&params);
    }
    if (x1_cfEncountGet() & 2) {
        params.effect_no = 0xA43;
        x1_sefCreateEffect(&params);
    }
    if (x1_cfEncountGet() & 4) {
        params.effect_no = 0xA44;
        x1_sefCreateEffect(&params);
    }
}

extern ObjectTask *x1_vramCopyObjCreate(int srcAddr, int dstAddr);

/*
 * Keeps the last picture of the field in the third buffer: the copy runs in the draw pass
 * of this frame, before the battle draws anything.
 */
void x1_cfSnap(void) {
    int dispIdx;
    int unused;

    x1_grDBIdxGet(&dispIdx, &unused);
    x1_vramCopyObjCreate(dispIdx, x1_grBBIdxGet());
}

extern void x1_mapDisp(int mapNo);
extern void x1_ACT_draw(void);
extern void x1_GameDrawShadow(void);
extern void x1_SeisanDisp(void);

/*
 * The next frame advances by pieces: the battle view is shown, without the encounter effect or
 * a full screen movie. The battle's text windows (the message windows, the analysis window, the
 * ether and item lists) are drawn by the logic once per logic frame, together with the steps of
 * their animations, and have no draw of their own to repeat: while one is up the battle keeps
 * whole logic frames.
 */
static int battleFramePieces(void) {
    if (x1_MMv2IsPlaying()) {
        return 0;
    }
    if (battleDispMode == 2) {
        /* The result view draws between logic frames once its tasks are up. */
        return x1_SeisanDrawable();
    }
    if (battleDispMode != 1) {
        return 0;
    }
    /* The windows that the logic prints (messages, the ether and item lists, the analysis
     * window) are kept by the font module for the frames that start no logic frame. */
    return 1;
}

/*
 * Draws the battle for the current display mode: the battle view for mode 1, the
 * result view for mode 2, and nothing for mode 0.
 */
int x1_battleDisp(void) {
    switch (battleDispMode) {
    case 0: break;
    case 1:
        /* The camera and the movies advanced with the logic frame (battleProc). The picture
         * shows the part of the logic frame that the frame reaches. */
        x1_MBattleShow(battleReached);
        x1_xglStudioFlushActiveCamera();
        /* The port's lighting panel: values a tester holds are written again before the draw. */
        x1_debug_light_frame();
        /* The world's passes enter their models with the game camera, also while the port's free
         * camera is on: it draws them in the render step (x1_freecam.h). */
        x1_mapDisp(x1_mapNoGet());
        x1_ACT_draw();
        x1_GameDrawShadow();
        break;
    case 2:
        if (!battleFramePieces()) {
            x1_SeisanDisp();
        } else if (x1_StepDrawTick) {
            x1_SeisanDispReached(battleReached);
        } else {
            x1_SeisanDrawAgain(battleReached);
        }
        break;
    }
    return 1;
}

void x1_vramCopyDummy(void);
void x1_vramCopyObj(ObjectTask *task);

/* The update steps of the entry tasks, as the object system calls them. The original stored
 * the functions themselves. */
static int vramCopyStep(XglTaskPrefix *task) {
    (void)task;
    x1_vramCopyDummy();
    return 0;
}

ObjectTask *x1_vramCopyObjCreate(int srcAddr, int dstAddr) {
    ObjectTask *task;
    VramCopyObjTask *self;

    task = x1_objEntry2(vramCopyStep, x1_vramCopyObj);
    x1_objStdInit(task);
    self = (VramCopyObjTask *)task;
    self->srcAddr = srcAddr;
    self->dstAddr = dstAddr;
    return task;
}

void x1_vramCopyDummy(void) {}


void x1_vramCopyObj(ObjectTask *task) {
    VramCopyObjTask *self = (VramCopyObjTask *)task;

    x1_grVramCopyFBtoFB(self->srcAddr, self->dstAddr);
    x1_objRemove(task);
}

void x1_fadeInObj(ObjectTask *task);
void x1_fadeOutObj(FadeObjTask *self);
void x1_fadeObjDraw(FadeObjTask *self);

/* The fade that a logic frame stepped last, the direction of its step (1 up, -1 down) and the
 * logic frame, plus one: the pictures between two logic frames show its life part of the way. */
static const FadeObjTask *fadeStepped;
static int fadeStepSign;
static uint64_t fadeStepFrame;

static int fadeInStep(XglTaskPrefix *task) {
    x1_fadeInObj((ObjectTask *)task);
    return 0;
}

static int fadeOutStep(XglTaskPrefix *task) {
    x1_fadeOutObj((FadeObjTask *)task);
    return 0;
}

static void fadeDraw(ObjectTask *task) {
    /* The fade covers the screen: over the whole width of a wider picture. */
    x1_frame_anchor_apply(ZR_ANCHOR_FILL);
    x1_fadeObjDraw((FadeObjTask *)task);
    x1_frame_anchor_apply(x1_frame_anchor());
}

FadeObjTask *x1_fadeIn(int speed, int delay) {
    FadeObjTask *self;

    self = (FadeObjTask *)x1_objEntry2(fadeInStep, fadeDraw);
    self->delay = delay;
    self->speed = speed;
    self->life = 0;
    fadeFlag = 0;
    return self;
}

FadeObjTask *x1_fadeOut(int speed, int delay) {
    FadeObjTask *self;

    self = (FadeObjTask *)x1_objEntry2(fadeOutStep, fadeDraw);
    self->delay = delay;
    self->speed = speed;
    self->life = FADE_LIFE_FULL;
    fadeFlag = 0;
    return self;
}

int x1_fadeEndChk(void) {
    return fadeFlag;
}

/*
 * Counts the delay down, then raises life by speed. Once life passes FADE_LIFE_FULL,
 * sets the end flag and removes the task.
 */
void x1_fadeInObj(ObjectTask *task) {
    FadeObjTask *self = (FadeObjTask *)task;

    if (self->delay != 0) {
        self->delay--;
        return;
    }
    self->life += self->speed;
    fadeStepped = self;
    fadeStepSign = 1;
    fadeStepFrame = x1_xglStepLogicFrame() + 1;
    if ((unsigned int)self->life > FADE_LIFE_FULL) {
        fadeFlag = 1;
        x1_objRemove(task);
    }
}

/*
 * Counts the delay down, then lowers life by speed. At zero it draws the fade once
 * more, sets the end flag and removes the task.
 */
void x1_fadeOutObj(FadeObjTask *self) {
    if (self->delay != 0) {
        self->delay--;
        return;
    }

    self->life -= self->speed;
    fadeStepped = self;
    fadeStepSign = -1;
    fadeStepFrame = x1_xglStepLogicFrame() + 1;
    if (self->life == 0) {
        /* A second store of 0 to life is kept from the original, though life
         * is already 0 on this path. */
        self->life = 0;
        /* The original draws the fade from here: the draw pass of the objects does (battleObjectDrawHook). */
        fadeOutBlack = 1;
        fadeFlag = 1;
        x1_objRemove(&self->node.base);
    }
}

/* The corners and depth of the fade's rectangle: the whole picture, in the original's
 * drawing space (sixteenths of a pixel offset by the window offset). */
#define FADE_X0 0x7000
#define FADE_Y0 0x7200
#define FADE_X1 0x9000
#define FADE_Y1 0x8E00
#define FADE_DEPTH 0xFFFFFC

/* The life of a fade that a picture shows: while the logic frame that stepped the fade is
 * drawn, the part of the step that the picture reaches, from the life before the step. */
static int fadeLifeShown(const FadeObjTask *self) {
    if (self == fadeStepped && fadeStepFrame == x1_xglStepDrawLogicFrame() + 1 && x1_StepPhase > 0.0f &&
        x1_StepPhase < 1.0f) {
        return self->life - fadeStepSign * (int)((float)self->speed * (1.0f - x1_StepPhase));
    }
    return self->life;
}

/*
 * Draws the fade: a rectangle over the whole picture that multiplies it by the fade's life
 * (Cd * FIX, 128 leaves it as it is), where the depth test "greater or equal" passes.
 */
void x1_fadeObjDraw(FadeObjTask *self) {
    GrPacket packet;
    ZrState state;
    GrSpr sprite;

    x1_grGpInit(&packet);
    zr_state_default(&state);
    state.blend = ZR_BLEND_DARKEN_FIXED;
    state.fixed_alpha = (unsigned char)fadeLifeShown(self);
    state.depth_test = ZR_DEPTH_GEQUAL;
    state.texture.kind = ZR_TEXTURE_NONE;
    x1_grSetState(&packet, &state);

    memset(&sprite, 0, sizeof(sprite));
    sprite.vertex[0].x = FADE_X0;
    sprite.vertex[0].y = FADE_Y0;
    sprite.vertex[0].z = FADE_DEPTH;
    sprite.vertex[1].x = FADE_X1;
    sprite.vertex[1].y = FADE_Y1;
    sprite.vertex[1].z = FADE_DEPTH;
    /* A full-screen pass over the scene and the interface drawn before it. */
    x1_frame_layer_begin(ZR_LAYER_POST);
    x1_grOpenSpr(&packet);
    x1_grPutSpr(&packet, &sprite, 1);
    x1_grCloseSpr();
    x1_grPacketSend(&packet);
    x1_frame_layer_end();
}

/*
 * The state of the encounter grid: textured from the third buffer, which holds the field's
 * last picture, drawn as it is (the original's alpha equation Cs), the depth test always
 * passing, the texture filtered. env, the effect task's life, is not read.
 */
void x1_encEnvMake(GrPacket *packet, int env) {
    ZrState state;

    (void)env;
    zr_state_default(&state);
    x1_grBufferTexture(&state, x1_grFBAdrGet(x1_grBBIdxGet()));
    state.blend = ZR_BLEND_NONE;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.filter_linear = 1;
    state.texture_alpha = 1;
    state.texture_function = ZR_TFX_MODULATE;
    x1_grSetState(packet, &state);
}

/*
 * The encounter effect: the field's last picture, kept in the third buffer by cfSnap, cut
 * into a grid of 64 x 64 cells that turns around the centre of the screen, the inner rings
 * faster than the outer ones, while it brightens. When the battle is loaded (entryPhase20)
 * the turn runs back to rest while a growing square of the battle picture is copied into the
 * middle of the grid's picture, and the cells darken back to their own colors. Then the
 * effect ends and the battle is seen.
 */

/* One effect object per grid cell: its active flag, the distance class of its four corners
 * (which rotation each corner follows), its four corners around the centre of the screen,
 * and the quad drawn for it. */
typedef struct EncEffObj {
    short active;
    short idx[4];
    Vector4 v[4];
    GrFT4STQVertices prim;
} EncEffObj;

/* One lattice point of the encounter grid: its position, a unit w, and the distance class n
 * (the ring the point lies on, counted from the edge) that selects its rotation. */
typedef struct EncGridPt {
    float x;
    float y;
    float z;
    float w;
    int n;
} EncGridPt;

/* The grid and its objects. The original placed both at fixed addresses of the battle's
 * memory. */
static EncGridPt encGrid[ENC_GRID_POINTS][ENC_GRID_POINTS];
static EncEffObj encEffObjs[ENC_GRID_CELLS * ENC_GRID_CELLS];

/* The depth of a cell's corners. */
#define ENC_CELL_DEPTH 16777213.0f
/* The turn of one frame, and a whole turn. */
#define ENC_THETA_STEP 0.032724924f
#define ENC_THETA_TURN 6.2831855f
/* Frames the effect stays at rest before it ends, and the growth of the battle's square. */
#define ENC_END_DELAY 4
#define ENC_WINDOW_GROWTH 0x10

static GrFT4STQVertices ft4Base;
static int encObjCnt;
extern const char x1_entryFirstInitFreeTopEndText[];
static float theta;
static float thetaInc;
/* What the logic frame before the picture changed, for the pictures between two logic frames:
 * the turn, the command, the colours and the square's size before the step, and the logic frame
 * (plus one) that stepped. */
static float encThetaBefore;
static int encCmdBefore;
static int encSizeBefore;
static unsigned char encColorBefore[ENC_GRID_CELLS * ENC_GRID_CELLS][3];
static uint64_t encStepFrame;
void x1_encEffObj(ObjectTask *task);
void x1_encEffObjDraw(FadeObjTask *self);
void x1_encEffVramCopy(int size);
void x1_encEffAppend(void);
void x1_effCalcMatrix(ObjectTask *task, Matrix4 matrix, int index);
extern void x1_xglVectorMulMat(Vector4 *destination, Matrix4 matrix, const Vector4 *vector);

/*
 * The project's Vector4/Matrix4 (include/shared.h) match the layouts the transform helpers
 * use (src/ov01/gr_gp_init.c and the main program's matrix library).
 */
extern void x1_xglMatrixTrans(Matrix4 destination, const Matrix4 source, const float translation[4]);
/* grRotMatrix only reads angles->x/y/z (Y/X/Z Euler angles). */
extern void x1_grRotMatrix(Matrix4 destination, Matrix4 source, Vector4 *angles);

static int encEffStep(XglTaskPrefix *task) {
    x1_encEffObj((ObjectTask *)task);
    return 0;
}

static void encEffDraw(ObjectTask *task) {
    /* The encounter grid shatters the whole last picture of the field: a pass over everything. */
    x1_frame_layer_begin(ZR_LAYER_POST);
    /* The grid of the field's last picture and the copies it makes cover the screen: over the
     * whole width of a picture wider than the original's. */
    x1_frame_anchor_apply(ZR_ANCHOR_FILL);
    x1_encEffObjDraw((FadeObjTask *)task);
    x1_frame_anchor_apply(x1_frame_anchor());
    x1_frame_layer_end();
}

/*
 * Builds the encounter effect grid: the lattice positions and distance classes, then
 * one effect object per grid cell with its corners, texture positions and colour. Queues the
 * effect task at the end.
 */
void x1_encEffObjInit(void) {
    EncEffObj *obj;
    EncGridPt *g;
    FadeObjTask *task;
    int i;
    int j;
    int l;
    int t;
    int p;
    int u;
    int a;
    int b;
    float dx;
    float dy;

    obj = encEffObjs;
    encObjCnt = 0;
    theta = 0.0f;
    thetaInc = ENC_THETA_STEP;
    encLoadFrames = 0;
    encEffCmd = 0;
    encStepFrame = 0;

    /* Lattice point positions, 8 pixels apart, each pulled by half its row's or column's
     * distance from the middle line. */
    for (i = 0; i < ENC_GRID_POINTS; i++) {
        for (j = 0; j < ENC_GRID_POINTS; j++) {
            g = &encGrid[j][i];
            g->y = (i * 8) - 256;
            g->z = 1.0f;
            g->w = 1.0f;
            g->x = (j * 8) - 256;
            if ((i == 0) || (i == ENC_GRID_CELLS)) {
                dy = 0.0f;
            } else {
                p = j - 32;
                if (p < 0) {
                    p = 32 - j;
                }
                if (i >= 32) {
                    dy = -(p / 2);
                } else {
                    dy = p / 2;
                }
            }
            if ((j == 0) || (j == ENC_GRID_CELLS)) {
                dx = 0.0f;
            } else {
                u = i - 32;
                if (u < 0) {
                    u = 32 - i;
                }
                if (j >= 32) {
                    dx = -(u / 2);
                } else {
                    dx = u / 2;
                }
            }
            g->y += dy;
            g->x += dx;
        }
    }

    /* Distance class of each lattice point: its ring, counted from the edge. */
    for (i = 0; i < 33; i++) {
        for (j = 0; j < ENC_GRID_POINTS; j++) {
            if (!((j < i) || (j > (ENC_GRID_CELLS - i)))) {
                t = i;
            } else {
                t = (j <= 32) ? (j) : (ENC_GRID_CELLS - j);
            }
            encGrid[j][i].n = t;
            encGrid[j][ENC_GRID_CELLS - i].n = t;
        }
    }

    /* One effect object per grid cell, with corners taken from the cell's lattice points in
     * the order of a strip, and the cell's 8 x 7 texels of the picture. */
    for (i = 0; i < ENC_GRID_CELLS; i++) {
        for (j = 0; j < ENC_GRID_CELLS; j++) {
            for (l = 0; l < 4; l++) {
                a = l & 1;
                b = l >> 1;
                g = &encGrid[j + a][i + b];
                obj->v[l].x = g->x;
                obj->v[l].y = g->y;
                obj->v[l].z = g->z;
                obj->v[l].w = 1.0f;
                obj->prim.points[l] = ft4Base.points[l];
                obj->prim.s[l] = ft4Base.s[l] + ((float)(j * 8));
                obj->prim.t[l] = ft4Base.t[l] + ((float)(i * 7));
                obj->idx[l] = g->n;
            }

            obj->active = 1;
            memcpy(obj->prim.color, ft4Base.color, sizeof(obj->prim.color));
            encObjCnt++;
            obj++;
        }
    }

    printf(x1_entryFirstInitFreeTopEndText, 0, encObjCnt);
    task = (FadeObjTask *)x1_objEntry2(encEffStep, encEffDraw);
    encEffLive = task != 0;
    task->life = FADE_LIFE_FULL;
    task->speed = 8;
    task->delay = 0;
}

/*
 * Per-frame update of the encounter effect. encEffCmd selects whether theta grows,
 * shrinks (then the task waits out its delay and removes itself), and whether the
 * colours fade up or down. Each object's corners are turned and placed on the screen.
 */
void x1_encEffObj(ObjectTask *task) {
    FadeObjTask *self = (FadeObjTask *)task;
    float mats[ENC_GRID_POINTS][4][4];
    Vector4 transformed;
    EncEffObj *obj;
    int i;
    int objIndex;
    int cx = ENC_SCREEN_CENTER_X;
    int cy = ENC_SCREEN_CENTER_Y;

    obj = encEffObjs;
    encThetaBefore = theta;
    encCmdBefore = encEffCmd;
    encSizeBefore = self->speed;
    switch (encEffCmd) {
    case 0:
        encLoadFrames++;
        theta += thetaInc;
        if (theta > ENC_THETA_TURN) {
            theta -= ENC_THETA_TURN;
        }
        break;
    case 1:
        theta -= thetaInc;
        if (theta <= 0.0f) {
            encEffCmd = 2;
            theta = 0.0f;
            self->delay = ENC_END_DELAY;
        }
        break;
    default:
        if (--self->delay == 0) {
            x1_objRemove(task);
            encEffLive = 0;
            return;
        }
        break;
    }
    self->life = FADE_LIFE_FULL;
    if (encEffCmd != 0) {
        self->speed += ENC_WINDOW_GROWTH;
    }
    /* Transform matrix of each ring for this frame. */
    for (i = 0; i < ENC_GRID_POINTS; i++) {
        x1_effCalcMatrix(task, mats[i], i);
    }
    /* Place each object's corners on the screen and fade its colour. */
    for (objIndex = 0; objIndex < encObjCnt; objIndex++, obj++) {
        memcpy(encColorBefore[objIndex], obj->prim.color, sizeof(encColorBefore[objIndex]));
        for (i = 0; i < 4; i++) {
            x1_xglVectorMulMat(&transformed, mats[obj->idx[i]], &obj->v[i]);
            obj->prim.points[i].x = (int)(cx + transformed.x);
            obj->prim.points[i].y = (int)(cy + transformed.y);
            obj->prim.points[i].z = ENC_CELL_DEPTH;
        }
        switch (encEffCmd) {
        case 0:
            for (i = 0; i < 3; i++) {
                obj->prim.color[i] += ENC_COLOR_FADE_STEP;
                if (obj->prim.color[i] > ENC_COLOR_FADE_MAX)
                    obj->prim.color[i] = ENC_COLOR_FADE_MAX;
            }
            break;
        case 1:
            for (i = 0; i < 3; i++) {
                obj->prim.color[i] -= ENC_COLOR_FADE_STEP;
                if (obj->prim.color[i] < ENC_COLOR_FADE_MIN)
                    obj->prim.color[i] = ENC_COLOR_FADE_MIN;
            }
            break;
        }
    }
    encStepFrame = x1_xglStepLogicFrame() + 1;
}

/* Whether the picture being drawn lies inside the logic frame that stepped the effect, and the
 * part of it that the picture reaches. */
static int encEffShown(float *reached) {
    if (encStepFrame != x1_xglStepDrawLogicFrame() + 1 || !(x1_StepPhase > 0.0f && x1_StepPhase < 1.0f)) {
        return 0;
    }
    *reached = x1_StepPhase;
    return 1;
}

/* The turn at the part of the step that a picture reaches. A turn that wraps past a whole turn
 * wraps where the logic's does. */
static float encEffThetaAt(float reached) {
    float shown;

    switch (encCmdBefore) {
    case 0:
        shown = encThetaBefore + thetaInc * reached;
        if (shown > ENC_THETA_TURN) {
            shown -= ENC_THETA_TURN;
        }
        return shown;
    case 1:
        shown = encThetaBefore - thetaInc * reached;
        return shown <= 0.0f ? 0.0f : shown;
    default: return 0.0f;
    }
}

/* Builds the transform of ring index: a Z rotation of theta * index / 8. */
void x1_effCalcMatrix(ObjectTask *task, Matrix4 matrix, int index) {
    Vector4 rotation;
    Vector4 translation;
    Vector4 scale;

    (void)task;
    x1_xglMatrixUnit(matrix);

    translation.x = 0.0f;
    translation.y = 0.0f;
    translation.z = 0.0f;
    translation.w = 1.0f;

    rotation.x = 0.0f;
    rotation.y = 0.0f;
    rotation.w = 1.0f;
    rotation.z = theta * (float)index * 0.125f;

    scale.x = 1.0f;
    scale.y = 1.0f;
    scale.z = 1.0f;
    scale.w = 1.0f;

    x1_xglMatrixTrans(matrix, matrix, &translation.x);
    x1_grRotMatrix(matrix, matrix, &rotation);
    x1_xglMatrixScale(matrix, matrix, &scale.x);
}

/*
 * Draws the encounter effect: while it runs back, first the battle's square goes into the
 * grid's picture, then every active cell is drawn as a textured quad, then the picture is
 * mixed with itself one pixel off (encEffAppend). The original sent the cells in blocks of
 * 50; here they are drawn as they are put.
 */
void x1_encEffObjDraw(FadeObjTask *self) {
    GrPacket packet;
    EncEffObj *obj;
    int i;
    float reached = 1.0f;
    int shown = encEffShown(&reached);
    float mats[ENC_GRID_POINTS][4][4];
    float logicTheta = theta;

    obj = encEffObjs;
    if (encEffCmd != 0) {
        /* The square of the battle grows by a step per logic frame. */
        x1_encEffVramCopy(shown ? encSizeBefore + (int)((float)(self->speed - encSizeBefore) * reached)
                                : self->speed);
    }
    if (shown) {
        /* The grid turns part of the way along the step, from the turn before it. */
        theta = encEffThetaAt(reached);
        for (i = 0; i < ENC_GRID_POINTS; i++) {
            x1_effCalcMatrix((ObjectTask *)self, mats[i], i);
        }
        theta = logicTheta;
    }
    x1_grGpInit(&packet);
    x1_encEnvMake(&packet, self->life);
    for (i = 0; i < encObjCnt; i++, obj++) {
        if (obj->active == 1) {
            GrFT4STQVertices quad;

            if (shown) {
                Vector4 transformed;
                int corner;
                int channel;

                quad = obj->prim;
                for (corner = 0; corner < 4; corner++) {
                    x1_xglVectorMulMat(&transformed, mats[obj->idx[corner]], &obj->v[corner]);
                    quad.points[corner].x = (int)(ENC_SCREEN_CENTER_X + transformed.x);
                    quad.points[corner].y = (int)(ENC_SCREEN_CENTER_Y + transformed.y);
                    quad.points[corner].z = ENC_CELL_DEPTH;
                }
                for (channel = 0; channel < 3; channel++) {
                    const int before = encColorBefore[i][channel];

                    quad.color[channel] =
                        (unsigned char)(before + (int)((float)(obj->prim.color[channel] - before) * reached));
                }
            }
            x1_grOpenFT4(&packet);
            x1_grPutFT4(&packet, shown ? &quad : &obj->prim, 0);
            x1_grCloseFT4();
        }
    }
    x1_grPacketSend(&packet);
    x1_encEffAppend();
}

/* The corners of encEffAppend's rectangles in the original's drawing space, their last
 * texel, and their depth. */
#define ENC_APPEND_X0 0x7000
#define ENC_APPEND_Y0 0x7200
#define ENC_APPEND_X1 0x9000
#define ENC_APPEND_Y1 0x8E00
#define ENC_APPEND_U1 0x1FF
#define ENC_APPEND_V1 0x1BF
#define ENC_APPEND_DEPTH 0xFFFFFD

/*
 * Draws the picture the original named the drawing buffer, the last finished picture, over
 * the frame twice, one pixel down and right then one pixel up and left, mixed by the
 * picture's alpha ((Cs - Cd) * As + Cd), unfiltered. The port keeps no copy of the last
 * finished picture: the frame as it is at this point stands in for it (x1_grBufferTexture),
 * so the frame is mixed with itself rather than with the frame before.
 */
void x1_encEffAppend(void) {
    GrPacket packet;
    ZrState state;
    GrSpr sprite;
    int drawingIndex;
    int currentIndex;
    int dx;
    int dy;
    int i;

    x1_grDBIdxGet(&drawingIndex, &currentIndex);
    x1_grGpInit(&packet);
    zr_state_default(&state);
    x1_grBufferTexture(&state, x1_grFBAdrGet(drawingIndex));
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.texture_alpha = 1;
    state.texture_function = ZR_TFX_MODULATE;
    x1_grSetState(&packet, &state);

    for (i = 0; i < 2; i++) {
        if (i == 0) {
            dx = 1;
            dy = 1;
        } else {
            dx = -1;
            dy = -1;
        }
        memset(&sprite, 0, sizeof(sprite));
        sprite.col[0] = sprite.col[1] = sprite.col[2] = sprite.col[3] = 0x80;
        sprite.vertex[0].x = dx * 16 + ENC_APPEND_X0;
        sprite.vertex[0].y = dy * 16 + ENC_APPEND_Y0;
        sprite.vertex[0].z = ENC_APPEND_DEPTH;
        sprite.vertex[1].x = dx * 16 + ENC_APPEND_X1;
        sprite.vertex[1].y = dy * 16 + ENC_APPEND_Y1;
        sprite.vertex[1].z = ENC_APPEND_DEPTH;
        sprite.u[1] = ENC_APPEND_U1;
        sprite.v[1] = ENC_APPEND_V1;
        x1_grOpenSpr(&packet);
        x1_grPutSpr(&packet, &sprite, 1);
        x1_grCloseSpr();
    }
    x1_grPacketSend(&packet);
}

/*
 * Copies the centred size x size square (clamped to 0x200 x 0x1C0) of the picture the frame
 * draws into, which holds the battle drawn so far, into the third buffer, the grid's
 * picture. The original then flushed the texture cache of the graphics chip, which has no
 * counterpart.
 */
void x1_encEffVramCopy(int size) {
    GrVramCopyParams params;
    int dispIdx;
    int current;
    int w;
    int h;

    x1_grDBIdxGet(&dispIdx, &current);
    w = size;
    if (size > ENC_SCREEN_WIDTH) {
        w = ENC_SCREEN_WIDTH;
    }
    h = size;
    if (size > ENC_SCREEN_HEIGHT) {
        h = ENC_SCREEN_HEIGHT;
    }
    params.source = x1_grFBAdrGet(current);
    params.destination = x1_grFBAdrGet(x1_grBBIdxGet());
    params.destination_x = ENC_SCREEN_CENTER_X - w / 2;
    params.destination_y = ENC_SCREEN_CENTER_Y - h / 2;
    params.source_x = ENC_SCREEN_CENTER_X - w / 2;
    params.source_y = ENC_SCREEN_CENTER_Y - h / 2;
    params.width = w;
    params.height = h;
    x1_grVramCopy(&params);
}

static int pauseFlag = 0;

/* The quad every cell starts from: corners with w = 1, the color 128 (as it is) and the
 * texels of an 8 x 7 cell. */
static GrFT4STQVertices ft4Base = {.points = {{0.0f, 0.0f, 0.0f, 1.0f},
                                              {0.0f, 0.0f, 0.0f, 1.0f},
                                              {0.0f, 0.0f, 0.0f, 1.0f},
                                              {0.0f, 0.0f, 0.0f, 1.0f}},
                                   .color = {0x80, 0x80, 0x80, 0x80},
                                   .s = {0.0f, 8.0f, 0.0f, 8.0f},
                                   .t = {0.0f, 0.0f, 7.0f, 7.0f}};

const char x1_entryFirstInitBattleStartText[24] = "** Battle Start! **\n";

const char x1_entryFirstInitPAUSEText[16] = "\013\r\000PAUSE";

const char x1_entryFirstInitBattleEndText[24] = "** Battle End! **\n";

const char x1_entryFirstInitExpMoneyText[24] = "** Exp = %d Money = %d\n";

const char x1_entryFirstInitTpEpSpText[32] = "** Tp = %d Ep = %d Sp = %d\n";

const char x1_entryFirstInitGrpItemText[24] = "** %d: grp=%d item=%d\n";

const char x1_entryFirstInitFreeTopEndText[24] = "** free top=%X end=%X\n";

static unsigned char battleSeqWk[32];

static int encEffCmd;

static int encObjCnt;

static float theta;

static float thetaInc;
