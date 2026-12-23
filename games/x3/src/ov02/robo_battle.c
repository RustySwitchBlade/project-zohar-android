/*
 * OV02 original TU 69: 0x00aa00f8..0x00aa1908 (41 functions)
 */
#include "common.h"
#include "ov02/battle_model_load.h"
#include "main/poolBlock.h"
#include "main/xgl_matrix_stack.h"
#include "ov02/battleSoundNatives.h"
#include "ov02/batNativesMapLook.h"
#include "ov02/battleFogLight.h"
#include "ov02/battle_sound_slots.h"
#include "main/nml_model_set.h"
#include "ov02/battle_camera_shot.h"
#include "main/control_entry.h"
#include "main/gameLoop.h"
#include "ov02/robo_res.h"
#include "ov02/robo_cmd.h"
#include "ov02/robo_deadseq.h"
#include "ov02/robo_history.h"
#include "ov02/robo_kaogura.h"
#include "ov02/robo_menu.h"
#include "ov02/robo_pos.h"
#include "ov02/robo_think.h"
#include "ov02/robo_attackseq_state.h"
#include "ov02/robo_unit_natives.h"
#include "ov02/roboFacing.h"
#include "main/battle_shared.h"
#include "main/hudSequence.h"
#include "ov02/robo_battle_table.h"
#include "ov02/robo_battle.h"
#include "main/xgl_render.h"
#include "main/gs_packet_setup.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "ov02/sound_effect.h"
#include "ov02/unit_tbl.h"
#include "main/assert_fail.h"
#include "ov02/robo.h"
#include "ov02/robo_state.h"
#include "ov02/robo_order.h"
#include "ov02/robo_script.h"
#include "ov02/robo_param.h"
#include "ov02/robo_attackseq.h"
#include "ov02/robo_motion.h"
#include "ov02/robo_map.h"
#include "main/partyRoster.h"
#include "main/xenoActor.h"
#include "ov02/formation_records.h"
#include "main/battleMode.h"
#include "main/runtime.h"
#include "x3_cheats.h"
#include "x3_frame.h"

const char x3_gRoboBattleAdrTag[8] = "adr";

const char x3_gRoboBattleSourceFile[24] = "robo_battle.euc.c";

/* JP: バトルマップのメモリが確保されていません
 * EN: The battle map memory is not allocated. */
const char x3_gRoboBattleMapMemoryMissingText[48] =
    "\245\320\245\310\245\353\245\336\245\303\245\327\244\316\245\341\245\342\245\352\244\254\263\316\312\335\244\265"
    "\244\354\244\306\244\244\244\336\244\273\244\363";

/* JP: リーダーを確認 %s
 * EN: Check the leader %s */
const char x3_gRoboBattleCheckLeaderFormat[24] = "\245\352\241\274\245\300\241\274\244\362\263\316\307\247 %s";

const char x3_gRoboBattleLeaderSettingName[16] = "bLeaderSetting";

/* JP: バトル突入時にリーダーが設定されていません
 * EN: The leader is not set when entering battle. */
const char x3_gRoboBattleLeaderNotSetText[48] =
    "\245\320\245\310\245\353\306\315\306\376\273\376\244\313\245\352\241\274\245\300\241\274\244\254\300\337\304\352"
    "\244\265\244\354\244\306\244\244\244\336\244\273\244\363";

const char x3_gRoboBattleMainLoopName[16] = "mainLoop";

void x3_faceCutInsDraw(XglPacket *packet);
/* Unprototyped: it takes a unit index, which roboCurrentBattleUnitGet leaves in $a0 from its own caller. */
void x3_sefResetEffectWorld(void);
void x3_sefReleaseUnlistedEffects(void);
/* void here: declared s32 roboBattleTurnBegin differs by 2 words. */

#include "main/xgl_pad.h"
#include "vu0_macro.h"

/* Declarations of functions of other files that have no header yet. */
void x3_pxySetFieldMode(s32 enabled);
void x3_faceCutInVoiceSetPaused(s32 paused);
void x3_faceCutInsUpdate(void);
void x3_sefFrameUpdate(void);
void x3_pxyEnableFlag80000(void);
s32 x3_padHeldAll(PadRecord *pad, s32 buttons);
s32 x3_padPressedAll(PadRecord *pad, s32 buttons);

extern s32 x3_gSoftResetPressed;
#include "ov02/battle_bench.h"
#define gRoboStartupStage (x3_gBattleBench.stage[BATTLE_BENCH_STAGE_MAIN_LOOP])
extern void x3_xglCameraSetWindow(XglCamera *camera, int left, int top, int right, int bottom);
extern void x3_sefSetSceneMode(s32 sceneMode);
extern void x3_scSampleEnableClear(void);
extern void x3_sefSetFieldType(s32 fieldType);
#include "main/xgl_light.h"
void x3_xglLightSetDefaults(XglLightSet *lightSet);
void x3_pxyEnableFlag8(void);
void x3_XenoActorDoit(void);
void x3_XenoActorDisp(void);

/* Battle startup: prepares the scene and the camera, counts the enemy and player rosters, initializes the units, starts
 * the script and the main loop thread, and hooks the scene callback. */
void x3_roboBattleStartup(void) {
    s32 i;
    s32 rosterCount;
    s32 monsRecordHandle;
    void *battlePoolBlock;
    s32 threadStatus;
    s32 entryId;
    s32 enemyIndex;
    s32 playerCount;
    s32 currentWord;
    s32 cursorEntryId;
    s32 found;
    s32 x3_gMapFieldType;
    BattleActor *actor;
    struct XenoActor *motionActor;
    float rotationY;
    Vector4 slotPosition;

    monsRecordHandle = x3_mapModelKeyMake(x3_battleMapNumberGet());
    battlePoolBlock = x3_poolBlockFindByTag(0, 1, 0xCF010001, -1);
    x3_gEnvFlags.color.red = 0;
    x3_gEnvFlags.color.green = 0;
    x3_gEnvFlags.color.blue = 0;
    x3_gEnvFlags.color.alpha = 0x80;
    x3_xglCameraSetWindow(x3_xglStudioSelectGetActiveCamera(0), 0, 0, 512, 448);
    x3_gRoboBattleTable.startMode = 0;
    threadStatus = x3_gBattleRequest.battleFlags;
    if ((threadStatus & 0x20) != 0) {
        x3_gRoboBattleTable.startMode = 5;
    } else if (x3_gBattleRequest.battleMode == 3) {
        x3_gRoboBattleTable.startMode = 2;
    } else if (x3_gBattleRequest.battleMode == 2) {
        x3_gRoboBattleTable.startMode = 1;
    } else if ((threadStatus & 0x8) != 0 && x3_gBattleRequest.battleMode == 0) {
        x3_gRoboBattleTable.startMode = 3;
    }
    x3_roboEnemyListBuild();
    if (battlePoolBlock == 0) {
        x3_assertFailedWithFormat(x3_gRoboBattleAdrTag, x3_gRoboBattleSourceFile, 214, x3_gRoboBattleMapMemoryMissingText);
    }
    x3_poolBlockTagWordSet(battlePoolBlock, 0, monsRecordHandle);
    x3_roboMapInit(&x3_gRoboBattleTable.state, monsRecordHandle);
    x3_sefSetSceneMode(0);
    x3_scSampleEnableClear();
    /* The enemies start at unit slot ROBO_BATTLE_PLAYER_COUNT; the first five of them attach to a unit side. */
    for (enemyIndex = 0; enemyIndex < x3_gRoboEnemyList.count; enemyIndex++) {
        actor = x3_roboBattleUnitGet(enemyIndex + ROBO_BATTLE_PLAYER_COUNT, x3_gRoboBattleSourceFile, 226);
        x3_battleActorInit(actor, x3_gRoboEnemyList.ids[enemyIndex]);
        if (enemyIndex < 5) {
            x3_battleActorAttachUnitSide(actor);
            x3_roboActorLoadModelResources(actor);
        }
    }
    if (x3_gRoboEnemyList.count >= 6) {
        x3_gRoboBattleTable.enemyResult = 5;
    } else {
        x3_gRoboBattleTable.enemyResult = x3_gRoboEnemyList.count;
    }
    playerCount = 0;
    i = 0;
    x3_roboRemainingEnemiesSet(x3_gRoboEnemyList.count);
    rosterCount = x3_battleCurrentRosterEntryCountGet();
    if (rosterCount > 0) {
        do {
            entryId = x3_battleCurrentRosterEntryIdGet(i);
            i++;
            if (entryId != 0) {
                actor = x3_roboBattleUnitGet(playerCount, x3_gRoboBattleSourceFile, 261);
                x3_battleActorInit(actor, entryId);
                if (playerCount < 3) {
                    x3_battleActorAttachUnitSide(actor);
                    x3_roboActorLoadModelResources(actor);
                }
                playerCount++;
            }
        } while (i < rosterCount);
    }
    if (playerCount >= 4) {
        x3_gRoboBattleTable.playerResult = 3;
    } else {
        x3_gRoboBattleTable.playerResult = playerCount;
    }
    /* The leader is the unit whose battleKey is the roster cursor entry; it is marked active. */
    cursorEntryId = x3_battleCurrentRosterCursorEntryIdGet();
    found = 0;
    for (i = 0; i < ROBO_BATTLE_PLAYER_COUNT; i++) {
        actor = x3_roboBattleUnitGet(i, x3_gRoboBattleSourceFile, 290);
        if (x3_battleActorHasUnitHandle(actor) && actor->battleKey == cursorEntryId) {
            x3_debugLogSourcePosition(x3_gRoboBattleSourceFile, 292, x3_gRoboBattleCheckLeaderFormat, actor->name);
            actor->isLeader = 1;
            found = 1;
            break;
        }
    }
    if (found == 0) {
        x3_assertWarnFormatted(x3_gRoboBattleLeaderSettingName, x3_gRoboBattleSourceFile, 299, x3_gRoboBattleLeaderNotSetText);
    }
    x3_roboScriptStart();
    x3_roboScriptEnqueueRequest(x3_gRoboBattleMainLoopName, 3, 0, 0, 0);
    x3_roboScriptRunThreads();
    /* Each of the four order bits places the state block at a height: 0x4 at +15, 0x80 at -10, 0x100 at -20, 0x200 at
     * -30. */
    currentWord = x3_roboSpecialFlagsGet();
    if ((currentWord & 0x4) != 0) {
        memset(&slotPosition, 0, sizeof(slotPosition));
        slotPosition.y = 15.0f;
        x3_roboMapSetPosition(&x3_gRoboBattleTable.state, &slotPosition);
    }
    currentWord = x3_roboSpecialFlagsGet();
    if ((currentWord & 0x80) != 0) {
        memset(&slotPosition, 0, sizeof(slotPosition));
        slotPosition.y = -10.0f;
        x3_roboMapSetPosition(&x3_gRoboBattleTable.state, &slotPosition);
    }
    currentWord = x3_roboSpecialFlagsGet();
    if ((currentWord & 0x100) != 0) {
        memset(&slotPosition, 0, sizeof(slotPosition));
        slotPosition.y = -20.0f;
        x3_roboMapSetPosition(&x3_gRoboBattleTable.state, &slotPosition);
    }
    currentWord = x3_roboSpecialFlagsGet();
    if ((currentWord & 0x200) != 0) {
        memset(&slotPosition, 0, sizeof(slotPosition));
        slotPosition.y = -30.0f;
        x3_roboMapSetPosition(&x3_gRoboBattleTable.state, &slotPosition);
    }
    x3_gMapFieldType = x3_batMapFieldTypeGet();
    x3_sefSetFieldType(x3_gMapFieldType);
    x3_roboMapSetFieldType(&x3_gRoboBattleTable.state, x3_gMapFieldType);
    rotationY = x3_batMapAngleGet();
    x3_roboMapSetYaw(&x3_gRoboBattleTable.state, rotationY);
    if (x3_roboMapIsAirField(&x3_gRoboBattleTable.state) == 0) {
        i = 0;
        do {
            actor = x3_roboBattleUnitGet(i, x3_gRoboBattleSourceFile, 352);
            i++;
            if (x3_battleActorHasUnitHandle(actor)) {
                motionActor = (actor->battleUnit != 0) ? actor->battleUnit->motionActor : 0;
                motionActor->shadowKind = 2;
            }
        } while (i < ROBO_BATTLE_UNIT_COUNT);
    }
    x3_xglLightSetDefaults((XglLightSet *)x3_lightBlockGet());
    x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_ROBO_SCENE] = x3_roboSceneHookCall;
}

/* The records of enemyRecordTableGet that are listed; entryId is 0 if the slot is unused. The table has
 * ENEMY_RECORD_COUNT (6) records, but a formation holds at most five enemies (BlockEntry.ids[5]): formationPickEntry
 * clears records 0..4 and formationBuild places five (formationPlaceRecords(..., 5)), so the sixth record is never
 * filled and the list stops at five. */
#define ENEMY_RECORD_SLOTS 5

/* The type of its definition in main/xgl_2.c; not declared in xgl_2.h: that header redefines the struct XglCamera of
 * main/battleMode.h (included above), and main/filter.c needs a u32 declaration (1 byte differs with this one). */
unsigned short x3_xglSRand(void);

/* Collects the enemy ids of the enemy record table, then adds copies of randomly chosen ones as formationPickEntry
 * asks. */
void x3_roboEnemyListBuild(void) {
    s32 i;
    s32 pending = 0;
    s32 listedCount;
    FormationRecord *enemyRecords;

    memset(&x3_gRoboEnemyList, 0, sizeof(x3_gRoboEnemyList));
    /* Empty delay loops (unk_04 here, one per listed enemy at the end). */
    for (i = 0; i < x3_gBattleRequest.unk_04; i++) {
    }
    if (x3_gBattleRequest.unk_00 != 0) {
        pending = x3_formationPickEntry();
    }
    enemyRecords = x3_enemyRecordTableGet();
    /* Pointer walk: compiled with the table indexed by i, 4 words differ. */
    for (i = 0; i < ENEMY_RECORD_SLOTS; i++, enemyRecords++) {
        if (enemyRecords->entryId != 0) {
            x3_gRoboEnemyList.ids[x3_gRoboEnemyList.count++] = enemyRecords->entryId;
        }
    }
    listedCount = x3_gRoboEnemyList.count;
    for (i = 0; i < pending; i++) {
        x3_gRoboEnemyList.ids[x3_gRoboEnemyList.count++] = x3_gRoboEnemyList.ids[x3_xglSRand() % listedCount];
    }
    for (i = 0; i < x3_gRoboEnemyList.count; i++) {
    }
}

/* Runs once at the start of the battle (not per round): starts the turn order, resets the flow, the attack sequence and
 * every actor, and enters flow state 1. */
void x3_roboBattleStart(void) {
    s32 battleSlot;
    s32 orderFlag;
    s32 orderCounter;
    BattleActor *actor;

    x3_roboOrderStart(x3_gRoboBattleTable.startMode);
    x3_roboPosLayoutBattle();
    /* unk_2840 is cleared first: with resumeRequested first, 4 words differ. */
    x3_gRoboBattleTable.unk_2840 = 0;
    x3_gRoboBattleTable.resumeRequested = 0;
    x3_roboBattleFlowInit();
    x3_battleSourceEntryEnd();
    x3_roboAttackSeqClear();
    for (battleSlot = 0; battleSlot < ROBO_BATTLE_UNIT_COUNT; battleSlot++) {
        actor = x3_roboBattleUnitGet(battleSlot, x3_gRoboBattleSourceFile, 0x1BF);
        if (x3_battleActorHasUnitHandle(actor) != 0) {
            x3_battleActorResetToStart(actor);
        }
    }
    for (battleSlot = 0; battleSlot < ROBO_BATTLE_UNIT_COUNT; battleSlot++) {
        actor = x3_roboBattleUnitGet(battleSlot, x3_gRoboBattleSourceFile, 0x1CA);
        if (x3_battleActorHasUnitHandle(actor) != 0 && x3_roboParamPointsAreFixed(actor) != 0) {
            ROBO_ACTOR_STATS(actor)->currentPoints = 0;
        }
    }
    orderFlag = x3_roboOrderGetCursor();
    orderCounter = x3_roboOrderGetCounter();
    if (orderFlag >= orderCounter) {
        x3_assertFailed("RBOrderGetCurrentPos() < RBOrderGetNum()", x3_gRoboBattleSourceFile, 0x1D3);
    }
    x3_roboBattleFlowSetState(1, x3_gRoboBattleSourceFile, 0x1D5);
}


/*
 * PORT: a frame that holds no start of a logic frame draws the E.S. battle again as the logic
 * frame before it left it, with no time gone by (x3_StepDrawRun): the cameras and the actors at
 * the part of the logic frame that the picture shows, the settings of the model library's frame
 * and the light that the logic frame gave, and in the render step what the logic frame's hooks
 * and text drew.
 */
static void roboBattleDrawRun(void) {
    x3_StepDrawRun = 1;
    x3_StepShown = x3_StepReached;
    x3_xglStudioStepShow(x3_StepReached);
    x3_pxyFrameSettingsAgain();
    x3_pxyLoadCurrentLight();
    x3_XenoActorDrawAgainBegin();
    x3_XenoActorDisp();
    x3_sefFrameUpdate();
    x3_xglSleepFrame();
    x3_StepDrawRun = 0;
}

static void roboCheatRefillAnimaAndEn(void) {
    const int refill_anima = x3_cheat_max_anima();
    const int refill_en = x3_cheat_infinite_ep();
    s32 slot;
    s32 updated = 0;

    if (!refill_anima && !refill_en) {
        return;
    }
    for (slot = 0; slot < ROBO_BATTLE_PLAYER_COUNT; slot++) {
        BattleActor *a = x3_roboBattleUnitGet((u32)slot, x3_gRoboBattleSourceFile, __LINE__);
        BattleStats *stats;

        if (a == 0 || x3_battleActorHasUnitHandle(a) == 0) {
            continue;
        }
        if (a->battleKey <= 0 || a->battleKey >= BATTLE_UNIT_COUNT) {
            continue;
        }
        stats = ROBO_ACTOR_STATS(a);
        if (stats == 0) {
            continue;
        }
        if (refill_en && stats->hp > 0 && stats->ep < stats->maxEp) {
            stats->ep = stats->maxEp;
            updated = 1;
        }
        if (refill_anima && x3_roboParamPointsAreFixed(a) == 0 && stats->modeNumber > 0 &&
            stats->modeNumber <= ROBO_MODE_COUNT) {
            s32 maxPts = x3_roboParamCurrentModeCost(a);
            if (maxPts >= 400) {
                maxPts = 399;
            }
            if (stats->currentPoints < maxPts) {
                stats->currentPoints = (s16)maxPts;
                updated = 1;
            }
        }
    }
    if (updated != 0 && x3_gMainGlobals[0].sequenceEnable != 0 && (x3_gMainGlobals[0].sequenceFlags & 8) != 0) {
        x3_publishEntryRecords();
    }
}

/* Battle main loop thread: starts the round, then updates every unit each frame until a resume is requested. Once the
 * battle has ended, the pad buttons 0x4, 0x8 and 0x100 held with 0x800 pressed request the exit.
 *
 * PORT: a frame shorter than a logic frame advances in pieces (zstep.h). The E.S. battle runs its logic frame on the
 * piece that starts one, and a frame that holds no start of a logic frame runs the draw code again
 * (roboBattleDrawRun). */
void x3_roboBattleMainLoop(void) {
    PadRecord *pad;
    s32 i;
    s32 ranFrame;

    pad = x3_padGetPortData(0);
    x3_roboBattleStart();
    ranFrame = 0;
    for (;;) {
        if (!x3_GameStepFrameBegin()) {
            roboBattleDrawRun();
            continue;
        }
        if (ranFrame != 0) {
            if (x3_gRoboBattleTable.softResetAllowed != 0 && x3_padHeldAll(pad, 4) != 0 && x3_padHeldAll(pad, 8) != 0 &&
                x3_padHeldAll(pad, 0x100) != 0 && x3_padPressedAll(pad, 0x800) != 0) {
                x3_gRoboBattleTable.exitRequested = 1;
            }
            if (x3_gRoboBattleTable.softResetAllowed != 0 && x3_gRoboBattleTable.exitRequested != 0) {
                x3_gameAbortRequest();
                x3_gSoftResetPressed = 1;
                gRoboStartupStage = 0;
                x3_roboResumeRequest(3);
                x3_roboBattleFlowSetState(4, x3_gRoboBattleSourceFile, 0x252);
            }
        }
        x3_StepShown = x3_StepReached;
        if (x3_gRoboBattleTable.resumeRequested != 0) {
            break;
        }
        if (x3_gRoboBattleTable.openingSoundStarted == 0 && x3_seReleaseIfReady() != 0) {
            x3_soundSlotStartIfFlag();
            x3_roboSoftResetAllowSet();
            x3_gRoboBattleTable.openingSoundStarted = 1;
        }
        x3_pxyEnableFlag8();
        x3_pxySetFieldMode(1);
        if (x3_roboIsEnabled() != 0) {
            x3_faceCutInVoiceSetPaused(0);
            x3_faceCutInsUpdate();
            for (i = 0; i < ROBO_BATTLE_UNIT_COUNT;) {
                x3_battleActorApplyEntryFlags(x3_roboBattleUnitGet(i++, x3_gRoboBattleSourceFile, 0x202));
            }
            for (i = 0; i < ROBO_BATTLE_UNIT_COUNT;) {
                x3_battleActorRunCallback(x3_roboBattleUnitGet(i++, x3_gRoboBattleSourceFile, 0x207));
            }
            roboCheatRefillAnimaAndEn();
            x3_roboBattleFlowStep(pad);
            x3_roboAttackSeqUpdate();
            for (i = 0; i < ROBO_BATTLE_UNIT_COUNT;) {
                x3_roboActorSteerTowardTarget(x3_roboBattleUnitGet(i++, x3_gRoboBattleSourceFile, 0x212));
            }
            x3_roboMapApplyTransform(&x3_gRoboBattleTable.state);
            x3_XenoActorDoit();
            x3_roboAttackSeqResetKeyRanges();
            x3_sefFrameUpdate();
            x3_battleCameraShotUpdate();
            x3_entryCancelCurrent();
            /* The flag counter stops at 0xFFFFFFFF. */
            if ((u32)x3_gRoboBattleTable.frameCounter < 0xFFFFFFFFU) {
                x3_gRoboBattleTable.frameCounter++;
            }
        } else {
            x3_faceCutInVoiceSetPaused(1);
        }
        x3_pxyEnableFlag80000();
        x3_pxyLoadCurrentLight();
        /* PORT: keep the model library's pre-draw frame settings before XenoActorDisp so per-actor
         * drawFlags bits are not leaked into the start of draw runs. */
        if (zstep_active()) {
            x3_pxyFrameSettingsKeep();
        }
        /* PORT: keep and apply the picture camera before XenoActorDisp so model/map culling matches
         * the camera pxyFlush draws with, and notify the renderer on camera cuts. */
        x3_xglStudioStepKeep(x3_xglStepLogicFrame());
        if (x3_xglStudioStepCut(0)) {
            x3_frame_camera_cut();
        }
        x3_xglStudioStepShow(x3_StepReached);
        x3_XenoActorDisp();
        ranFrame = 1;
        x3_xglSleepFrame();
    }
    x3_StepShown = 1.0f;
}

/* Calls the scene hook faceCutInsDraw. */
void x3_roboSceneHookCall(XglPacket *packet) {
    x3_faceCutInsDraw(packet);
}

/* Returns the number of enemies still standing. */
s32 x3_roboRemainingEnemiesGet(void) {
    return x3_gRoboBattleTable.remainingEnemies;
}

/* Stores the enemy count, clamped at zero. */
void x3_roboRemainingEnemiesSet(s32 remainingEnemies) {
    x3_gRoboBattleTable.remainingEnemies = remainingEnemies;
    if (remainingEnemies < 0) {
        x3_gRoboBattleTable.remainingEnemies = 0;
    }
}

/* Returns the start mode of the robo battle table (secondaryCounter, the argument of roboOrderStart). */
s32 x3_roboStartModeGet(void) {
    return x3_gRoboBattleTable.startMode;
}

/* Requests the exit that roboBattleMainLoop carries out once battleEnded is set. No caller found. */
void x3_roboBattleExitRequest(void) {
    x3_gRoboBattleTable.exitRequested = 1;
}

/* Sets battleEnded, the flag that allows the soft reset. */
void x3_roboSoftResetAllowSet(void) {
    x3_gRoboBattleTable.softResetAllowed = 1;
}

/* Clears battleEnded: no soft reset while reserves load. */
void x3_roboSoftResetAllowClear(void) {
    x3_gRoboBattleTable.softResetAllowed = 0;
}


/* Resets every battle actor, begins the entry of the order's current unit and sets battle flow state 0. */
void x3_roboBattleTurnBegin(void) {
    s32 actorBattleSlot;
    BattleActor *actor;

    if (x3_roboOrderGetCursor() == 0) {
        x3_battleActiveRecordsRebuild();
    }
    x3_roboParamEnsureActive();
    x3_roboEffectsCleanup(0);
    x3_roboAttackSeqClear();
    x3_roboFacingOffsetClear(x3_roboBattleStateBlockGet());
    x3_entryTeardown();
    for (actorBattleSlot = 0; actorBattleSlot < ROBO_BATTLE_UNIT_COUNT; actorBattleSlot++) {
        x3_battleActorResetForTurn(x3_roboBattleUnitGet(actorBattleSlot, x3_gRoboBattleSourceFile, 0x2B2));
    }
    roboCheatRefillAnimaAndEn();
    actor = x3_roboBattleUnitGet(x3_roboOrderCursorKey(), x3_gRoboBattleSourceFile, 0x2B5);
    x3_battleActorBeginEntry(actor);
    x3_roboScriptEnqueueRequest("think", 4, actor, 0, 0);
    x3_roboActorStartEntry(actor);
    x3_roboBattleFlowSetState(0, x3_gRoboBattleSourceFile, 0x2BE);
    x3_gRoboBattleTable.deadListCount = 0;
}

/* Appends a unit to the dead list (apDeadList of the assert), after the assert that the list has room. */
void x3_roboDeadListAdd(BattleActor *battleUnit) {
    RoboBattleTable *battleTable = &x3_gRoboBattleTable;
    s32 *deadListCounter;

    if (battleTable->deadListCount >= ROBO_BATTLE_UNIT_COUNT) {
        x3_assertFailed("s_RB.nDeadListNum < (int)NUM_OF(s_RB.apDeadList)", x3_gRoboBattleSourceFile, 0x2C7);
    }
    x3_debugLogSourcePosition(x3_gRoboBattleSourceFile, 0x2C9, "DEAD LIST ADD %s", battleUnit->name);
    deadListCounter = &battleTable->deadListCount;
    battleTable->deadList[*deadListCounter] = battleUnit;
    *deadListCounter += 1;
}

/* BattleActor.actorFlags: a reserve member is to take the place of a dead unit ("RESERVER REPLASE"). */
#define ROBO_ACTOR_FLAG_RESERVE_REPLACE 0x20


/* Brings in the reserve actor if it is flagged: takes a dead unit of its side out of the registered units
   (players also swap roster entries) and appends the actor to the order. */
void x3_roboBattleReserveReplace(BattleActor *actor) {
    BattleActor *dead;
    BattleActor *candidate;
    struct XenoActor *motion;
    s32 deadRosterIndex;
    s32 actorRosterIndex;
    s32 i;

    if (actor->actorFlags & ROBO_ACTOR_FLAG_RESERVE_REPLACE) {
        x3_debugLogSourcePosition(x3_gRoboBattleSourceFile, 0x2D5, "RESERVER REPLASE new:%s", actor->name);
        x3_roboActorLoadModelResources(actor);
        dead = 0;
        if (!x3_roboMapIsAirField(x3_roboBattleStateBlockGet())) {
            motion = actor->battleUnit != 0 ? actor->battleUnit->motionActor : 0;
            motion->shadowKind = 2;
        }
        x3_battleActorStateSet(actor, 1, 0, 0);
        if (x3_roboCurrentIsPlayer(actor)) {
            for (i = 0; i < x3_gRoboBattleTable.deadListCount; i++) {
                candidate = x3_gRoboBattleTable.deadList[i];
                if (candidate != 0 && x3_roboCurrentIsPlayer(candidate)) {
                    x3_gRoboBattleTable.deadList[i] = 0;
                    dead = candidate;
                    break;
                }
            }
            if (dead == 0) {
                x3_assertFailed("pDead", x3_gRoboBattleSourceFile, 0x2EA);
            }
            deadRosterIndex = x3_battleRosterEntryIdIndexGet(dead->battleKey);
            actorRosterIndex = x3_battleRosterEntryIdIndexGet(actor->battleKey);
            x3_battleRosterEntrySwap(deadRosterIndex, actorRosterIndex, 1);
        } else {
            for (i = 0; i < x3_gRoboBattleTable.deadListCount; i++) {
                candidate = x3_gRoboBattleTable.deadList[i];
                if (candidate != 0 && x3_roboCurrentIsEnemy(candidate)) {
                    x3_gRoboBattleTable.deadList[i] = 0;
                    dead = candidate;
                    break;
                }
            }
        }
        if (dead == 0) {
            x3_assertFailed("pDead", x3_gRoboBattleSourceFile, 0x2FB);
        }
        x3_roboOrderAppend(x3_roboBattleUnitSlot(actor));
        x3_battleActorSlotsClearFlags();
        actor->actorFlags &= ~ROBO_ACTOR_FLAG_RESERVE_REPLACE;
    }
}

/* Empty step: does nothing. */
void x3_roboNoopStep(void) {}

/* The start velocity of the stick move: all zero. */
static const DoublewordAlignedVector4 gRoboMoveStartVelocity = {0.0f, 0.0f, 0.0f, 0.0f};
extern f32 x3_cameraYawOpposite(void);
extern void x3_xglPadGetAnalog(PadRecord *pad, f32 *axisX, f32 *axisY, s32 useDpad);
extern void x3_xglVectorLength(float *destination, const Vector4 *vector);
extern void x3_xglDirectionToRotation(Vector4 *rotation, const Vector4 *direction);
extern float x3_xglWrapAngleSigned(float angle);

/* Turn angle limits of the stick move: pi/4 walks forward, 3*pi/4 turns the unit around. */
#define ROBO_TURN_FORWARD_LIMIT 0.7853982f
#define ROBO_TURN_AROUND_LIMIT 2.3561945f

/* Per-frame movement of a player unit from the pad record: the button 0x4 lifts it by 0.6 and the button 0x1 lowers it,
 * and the stick moves it along the camera's opposite yaw and turns it toward the stick. The move state is 7 forward or
 * rising, 10 turning around or lowering, 8 and 9 for the two turn sides, 2 idle. */
void x3_roboPlayerMoveFromPad(BattleActor *actor, PadRecord *pad) {
    float cameraYaw;
    float lift;
    float turn;
    float absTurn;
    Vector4 dir;
    DoublewordAlignedVector4 velocity;
    Vector4 stickAngles;
    Vector4 nextPosition;
    float stickLength;

    cameraYaw = x3_cameraYawOpposite();
    velocity = gRoboMoveStartVelocity;
    lift = 0.0f;
    if (x3_padHeldAll(pad, 4) != 0) {
        lift = 0.6f;
    } else if (x3_padHeldAll(pad, 1) != 0) {
        lift = -0.6f;
    }
    x3_xglPadGetAnalog(pad, &dir.x, &dir.z, 1);
    dir.y = 0.0f;
    dir.w = 1.0f;
    x3_xglVectorLength(&stickLength, &dir);
    if (0.1f < stickLength) {
        dir.x = -dir.x;
        dir.z = -dir.z;
        x3_xglDirectionToRotation(&stickAngles, &dir);
        velocity.x = 0.0f;
        velocity.y = 0.0f;
        velocity.z = stickLength;
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackRotY(stickAngles.y + cameraYaw);
        x3_xglMatrixStackMulVector(&velocity, &velocity);
        turn = x3_xglWrapAngleSigned(stickAngles.y + cameraYaw - actor->rotation.y);
        absTurn = __builtin_fabsf(turn);
        if (absTurn < ROBO_TURN_FORWARD_LIMIT) {
            if (actor->actorState != 7) {
                x3_battleActorStateSet(actor, 7, 0, 0);
            }
        } else if (ROBO_TURN_AROUND_LIMIT < absTurn) {
            if (actor->actorState != 10) {
                x3_battleActorStateSet(actor, 10, 0, 0);
            }
        } else if (turn < 0.0f) {
            if (actor->actorState != 8) {
                x3_battleActorStateSet(actor, 8, 0, 0);
            }
        } else {
            if (actor->actorState != 9) {
                x3_battleActorStateSet(actor, 9, 0, 0);
            }
        }
    } else {
        if (0.1f <= lift) {
            if (actor->actorState != 7) {
                x3_battleActorStateSet(actor, 7, 0, 0);
            }
        } else if (lift < 0.0f) {
            if (actor->actorState != 10) {
                x3_battleActorStateSet(actor, 10, 0, 0);
            }
        } else {
            if (actor->actorState != 2) {
                x3_battleActorStateSet(actor, 2, 0, 0);
            }
        }
    }
    Vu0AddVectorXYZ(&nextPosition, &actor->position, &velocity);
    nextPosition.y += lift;
    x3_battleActorSetPosition(actor, &nextPosition);
}

/* Address of the unit slot battleSlotIndex, with an assert on the index and the caller's file and line. */
void *x3_roboBattleUnitGet(u32 battleSlotIndex, const char *callerFile, s32 callerLine) {
    if (battleSlotIndex >= ROBO_BATTLE_UNIT_COUNT) {
        /* JP: 何を指定した？ %s:%d index:%d
         * EN: What was specified? %s:%d index:%d */
        x3_assertFailedWithFormat("0 <= nIndex && nIndex < RINST_NUM", x3_gRoboBattleSourceFile, 0x393,
                               "\262\277\244\362\273\330\304\352\244\267\244\277\241\251 %s:%d index:%d", callerFile,
                               callerLine, battleSlotIndex);
    }
    return &x3_gRoboBattleTable.units[battleSlotIndex];
}

/* Index of the unit slot whose address is actor, or -1 when no slot holds it. */
int x3_roboBattleUnitSlot(struct BattleActor *actor) {
    s32 unitSlot;

    for (unitSlot = 0; unitSlot < ROBO_BATTLE_UNIT_COUNT; unitSlot++) {
        if (actor == x3_roboBattleUnitGet(unitSlot, x3_gRoboBattleSourceFile, 0x39D)) {
            return unitSlot;
        }
    }
    return -1;
}

/* The battle actor whose battleUnit is unitSide, or 0. */
BattleActor *x3_roboBattleActorFindByUnit(BattleUnitSide *unitSide) {
    s32 battleSlot;
    BattleActor *actor;

    for (battleSlot = 0; battleSlot < ROBO_BATTLE_UNIT_COUNT; battleSlot++) {
        actor = x3_roboBattleUnitGet(battleSlot, x3_gRoboBattleSourceFile, 0x3A8);
        if (x3_battleActorHasUnitHandle(actor) != 0 && actor->battleUnit == unitSide) {
            return actor;
        }
    }
    return 0;
}

/* The battle actor of the unit at index of the unit table. */
void *x3_roboCurrentBattleUnitGet(s32 battleSlot) {
    BattleUnitSide *unitSide;

    unitSide = x3_unitTblEntryGet(battleSlot);
    return x3_roboBattleActorFindByUnit(unitSide);
}

/* Index of the unit's battle unit in the unit table 2, or -1. */
s32 x3_roboUnitTblIndexFind(BattleActor *actor) {
    BattleUnit **battleUnitPtrs;
    s32 battleUnitPtrCount;
    s32 battleSlot;

    if (actor != 0) {
        battleUnitPtrCount = x3_unitTblGet(2, &battleUnitPtrs);
        for (battleSlot = 0; battleSlot < battleUnitPtrCount; battleSlot++) {
            if (battleUnitPtrs[battleSlot] == actor->battleUnit) {
                return battleSlot;
            }
        }
    }
    return -1;
}

/* The state block of the robo battle table. */
RoboBattleState *x3_roboBattleStateBlockGet(void) {
    return &x3_gRoboBattleTable.state;
}

/* Whether the unit's slot is one of the player slots. */
s32 x3_roboCurrentIsPlayer(BattleActor *actor) {
    s32 actorBattleSlot = x3_roboBattleUnitSlot(actor);

    return actorBattleSlot >= 0 && actorBattleSlot < ROBO_BATTLE_PLAYER_COUNT;
}

/* Whether the unit's slot is one of the enemy slots. */
s32 x3_roboCurrentIsEnemy(BattleActor *actor) {
    s32 actorBattleSlot = x3_roboBattleUnitSlot(actor);

    return actorBattleSlot >= ROBO_BATTLE_PLAYER_COUNT &&
           actorBattleSlot < ROBO_BATTLE_PLAYER_COUNT + ROBO_ENEMY_SLOT_COUNT;
}

/* First unit slot of a side: the player slots start at 0, the enemy slots after them. */
s32 x3_roboFirstSlotForSide(s32 isPlayer) {
    return (isPlayer != 0) ? 0 : ROBO_BATTLE_PLAYER_COUNT;
}

/* Slot after the last unit slot of a side. */
s32 x3_roboEndSlotForSide(s32 isPlayer) {
    return (isPlayer != 0) ? ROBO_BATTLE_PLAYER_COUNT : ROBO_BATTLE_UNIT_COUNT;
}

/* Number of unit slots of a side: the player slots or the enemy slots. */
s32 x3_roboSlotCountForSide(s32 isPlayer) {
    return (isPlayer != 0) ? ROBO_BATTLE_PLAYER_COUNT : ROBO_ENEMY_SLOT_COUNT;
}

/* Slot range of the side of actor, or of the other side when sameSide is 0. */
void x3_roboGetSideRange(BattleActor *actor, s32 sameSide, s32 *sideFirstSlot, s32 *sideEndSlot) {
    if (x3_roboCurrentIsPlayer(actor) != 0) {
        if (sameSide != 0) {
            *sideFirstSlot = 0;
            *sideEndSlot = ROBO_BATTLE_PLAYER_COUNT;
        } else {
            *sideFirstSlot = ROBO_BATTLE_PLAYER_COUNT;
            *sideEndSlot = ROBO_BATTLE_UNIT_COUNT;
        }
    } else if (sameSide != 0) {
        *sideFirstSlot = ROBO_BATTLE_PLAYER_COUNT;
        *sideEndSlot = ROBO_BATTLE_UNIT_COUNT;
    } else {
        *sideFirstSlot = 0;
        *sideEndSlot = ROBO_BATTLE_PLAYER_COUNT;
    }
}

/* Always reports that no query is pending. */
s32 x3_roboQueryDisabled(void) {
    return 0;
}

/* Returns the flag word of the robo battle table. */
s32 x3_roboBattleFrameCountGet(void) {
    return x3_gRoboBattleTable.frameCounter;
}

/* Returns the serial of the robo battle table (see roboUnitTableSerialBump). */
s32 x3_roboSerialGet(void) {
    return x3_gRoboBattleTable.serial;
}

/* Increments the serial of the robo battle table. */
void x3_roboUnitTableSerialBump(void) {
    RoboBattleTable *battleTable = &x3_gRoboBattleTable;

    battleTable->serial += 1;
}

/* Counts the living player units into aliveCount and returns the player result. */
s32 x3_roboPlayerAliveScan(s32 *aliveCount) {
    s32 playerIndex;
    void *battleUnit;

    if (aliveCount != 0) {
        *aliveCount = 0;
        for (playerIndex = 0; playerIndex < ROBO_BATTLE_PLAYER_COUNT; playerIndex++) {
            battleUnit = x3_roboBattleUnitGet(playerIndex, x3_gRoboBattleSourceFile, 0x427);
            if (x3_battleActorHasUnitHandle(battleUnit) != 0) {
                *aliveCount += 1;
            }
        }
    }
    return x3_gRoboBattleTable.playerResult;
}

/* Counts the living enemy units into aliveCount and returns the enemy result. */
s32 x3_roboEnemyAliveScan(s32 *aliveCount) {
    s32 enemyIndex;
    void *battleUnit;

    if (aliveCount != 0) {
        *aliveCount = 0;
        for (enemyIndex = ROBO_BATTLE_PLAYER_COUNT; enemyIndex < ROBO_BATTLE_UNIT_COUNT; enemyIndex++) {
            battleUnit = x3_roboBattleUnitGet(enemyIndex, x3_gRoboBattleSourceFile, 0x438);
            if (x3_battleActorHasUnitHandle(battleUnit) != 0) {
                *aliveCount += 1;
            }
        }
    }
    return x3_gRoboBattleTable.enemyResult;
}

/* Motion actor of the current unit at index, or 0. */
void *x3_roboCurrentMotionActorGet(s32 battleSlot) {
    BattleActor *currentBattleActor;

    currentBattleActor = x3_roboCurrentBattleUnitGet(battleSlot);
    if (currentBattleActor != 0) {
        /* Ternary: nested ifs or a combined guard with separate returns differ by 6 words (13 words instead of 14). */
        return currentBattleActor->battleUnit != 0 ? currentBattleActor->battleUnit->motionActor : 0;
    }
    return 0;
}

/* Returns the battle key of the current unit at index; The null path returns the null the lookup left in the result register, which is 0. */
s32 x3_roboCurrentBattleKeyGet(s32 battleSlot) {
    BattleActor *currentBattleActor;

    currentBattleActor = x3_roboCurrentBattleUnitGet(battleSlot);
    if (currentBattleActor != 0) {
        return currentBattleActor->battleKey;
    }
    return 0;
}

/* Percent of the current unit at index as a ratio, or 5.0 when it has no stats; limit is always 10.0. */
void x3_roboCurrentPercentRatio(s32 battleSlot, f32 *ratio, f32 *limit) {
    BattleActor *currentBattleActor;
    BattleUnitSide *battleUnit;
    BattleStats *battleStats;

    currentBattleActor = x3_roboCurrentBattleUnitGet(battleSlot);
    if ((currentBattleActor != 0) && (battleUnit = currentBattleActor->battleUnit, (battleUnit != 0)) &&
        (battleStats = battleUnit->stats, (battleStats != 0))) {
        if (ratio != 0) {
            *ratio = battleStats->percent / 100.0f;
        }
    } else if (ratio != 0) {
        *ratio = 5.0f;
    }
    if (limit != 0) {
        *limit = 10.0f;
    }
}

/* Effect cleanup: resets the effect world when active is set, otherwise releases the effect records of unlisted
 * owners. */
void x3_roboEffectsCleanup(s32 active) {
    if (active != 0) {
        x3_sefResetEffectWorld();
        return;
    }
    x3_sefReleaseUnlistedEffects();
}

/* Stores the resume action of the thread block and sets resumeRequested. */
void x3_roboResumeRequest(s32 resumeAction) {
    x3_gBattleRequest.resumeAction = resumeAction;
    x3_gRoboBattleTable.resumeRequested = 1;
}

/* Always reports that the robo battle is enabled. */
s32 x3_roboIsEnabled(void) {
    return 1;
}

/* Activates the first player unit that is already active, or else the first one with a handle. */
void x3_roboParamEnsureActive(void) {
    s32 battleSlot;
    s32 foundIndex;
    BattleActor *actor;

    foundIndex = -1;
    for (battleSlot = 0; battleSlot < ROBO_BATTLE_PLAYER_COUNT; battleSlot++) {
        actor = x3_roboBattleUnitGet(battleSlot, x3_gRoboBattleSourceFile, 0x4AD);
        if (x3_battleActorHasUnitHandle(actor) != 0 && actor->isLeader != 0) {
            foundIndex = battleSlot;
            break;
        }
    }
    if (foundIndex == -1) {
        for (battleSlot = 0; battleSlot < ROBO_BATTLE_PLAYER_COUNT; battleSlot++) {
            actor = x3_roboBattleUnitGet(battleSlot, x3_gRoboBattleSourceFile, 0x4B8);
            if (x3_battleActorHasUnitHandle(actor) != 0) {
                x3_roboParamSetActive(actor, 1);
                break;
            }
        }
    }
}

/* .bss: the uninitialized data of this file, in address order. */
RoboBattleTable x3_gRoboBattleTable;
RoboEnemyList x3_gRoboEnemyList;
