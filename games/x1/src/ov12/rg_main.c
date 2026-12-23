/*
 * OV12 original TU 1: 0x00a00088..0x00a01ff8 (38 functions)
 */
#include "common.h"
#include "shared.h"
#include "main/xgl_pad.h"
#include "main/step_loop.h"
#include "main/xgl_render.h"
#include "ov12/assert_prog.h"
#include "ov12/rg_actor_charid.h"
#include "ov12/rg_announce.h"
#include "ov12/rg_battle_init.h"
#include "ov12/rg_battlemgr.h"
#include "ov12/rg_draw.h"
#include "ov12/rg_error.h"
#include "ov12/rg_filesys.h"
#include "ov12/rg_get_frame_time.h"
#include "ov12/rg_help.h"
#include "ov12/rg_select_agws.h"
#include "ov12/rg_select_subcon.h"
#include "ov12/rg_title.h"
#include "ov12/rg_weapon_db.h"
#include "ov12/xrg_pad.h"
#include "ov12/xrg_bxx_pic.h"
#include "ov12/xrg_paint2d.h"
#include "ov12/xrg_rand_int.h"
#include "ov12/xrg_sound.h"
#include "ov12/xrg_sysinit.h"
#include "ov12/xrg_v_log.h"
#include "rg_main.h"
#include "x1_text.h"
#include "x1_frame.h"
#include "zohar/zr.h"
#include "zohar/zstep.h"

/* libgcc float-to-double helper (shared.h cannot declare it: main/matrix_print.c uses another result type). */
extern double fptodp(float value);

extern XglPadRecord x1_PadData[2];

/* Stages of one round, driven by _OneBattle. */
enum {
    RG_BATTLE_PHASE_START,      /* announce the round */
    RG_BATTLE_PHASE_ROUND_CALL, /* "round N" shown, READY next */
    RG_BATTLE_PHASE_READY,      /* READY shown, FIGHT next */
    RG_BATTLE_PHASE_FIGHT,      /* players in control until the round ends */
    RG_BATTLE_PHASE_PAUSED,
    RG_BATTLE_PHASE_RESULT,      /* result banner, then the next-step choice */
    RG_BATTLE_PHASE_GAME_OVER,   /* GAME OVER banner until START or timeout */
    RG_BATTLE_PHASE_STAGE_CLEAR, /* stage clear tally */
    RG_BATTLE_PHASE_GAME_CLEAR,  /* final tally */
    RG_BATTLE_PHASE_DONE
};

/* Seconds each phase waits before moving on. */
#define RG_BATTLE_CALL_TIME 1.0f
#define RG_BATTLE_READY_TIME 1.5f
#define RG_BATTLE_RESULT_TIME 3.0f
#define RG_BATTLE_GAME_OVER_TIME 4.0f
#define RG_BATTLE_STAGE_CLEAR_TIME 5.0f
#define RG_BATTLE_GAME_CLEAR_TIME 60.0f

extern const char x1_mainAssertStageDataNotNil[];
extern const char x1_mainStageSerialOverEnemyFormat[];
extern const char x1_mainEmptyWeaponName[];

static void _GetStageData(int stageId, RgBattleInit *data);
static void _GetEnemyChar(RgBattleInitPlayer *names, int player);
static void _GetHardEnemyChar(RgBattleInitPlayer *names, int player, unsigned int stage);
static int _OneBattle(RgBattleMgr *battle, RgBattleInit *init, RgGameInfo *info, int difficulty);
static int _SelectOneChar(RgBattleInit *init, int player);
static void _push(void);
static void _pop(void);
static int _Title(int mode);
static void _VsCpuGame(int difficulty);
static void _2PGame(void);

/* The game against the computer that is running, for the achievements. */
static const RgGameInfo *s_achGame;

/* For the achievements (port/x1_achievements.c): the wins of the stage and, at +8, the stage, all
 * zero while no game against the computer runs. */
const void *x1_achRobotGame(void) {
    static const RgGameInfo none;
    return s_achGame ? s_achGame : &none;
}
static void _Help(void);

static int _IsEndOfMode(void) {
    int result;
    u16 pause;   /* PadData[0].pressed: START gates the debug shortcut */
    u16 buttons; /* PadData[0].buttons: SELECT is the button it reports */

    buttons = x1_PadData[0].buttons;
    pause = x1_PadData[0].pressed;
    result = 0;
    if (x1_InstanceOfRgDebugFlags()->modeEnabled != 0 && (pause & PAD_START) != 0) {
        if (buttons & PAD_SELECT) {
            result = 1;
        }
    }
    return result;
}

/* Returns the controller (0 or 1) whose START press pauses in this battle mode, or -1. */
static int _DoAnyOnePausing(unsigned int mode) {
    switch (mode) {
    case RG_BATTLE_MODE_PLAYER1_ONLY:
        if ((x1_PadData[0].pressed & PAD_START) != 0) {
            return 0;
        }
        break;
    case RG_BATTLE_MODE_NO_HUMANS:
        if ((x1_PadData[0].pressed & PAD_START) != 0) {
            return 0;
        }
        break;
    case RG_BATTLE_MODE_PLAYER2_ONLY:
        if ((x1_PadData[1].pressed & PAD_START) != 0) {
            return 1;
        }
        break;
    case RG_BATTLE_MODE_BOTH_HUMANS:
        if ((x1_PadData[0].pressed & PAD_START) != 0) {
            return 0;
        }
        if ((x1_PadData[1].pressed & PAD_START) != 0) {
            return 1;
        }
        break;
    }
    return -1;
}

/* Returns PAD_START when START was pressed on controller (on either pad when it is negative), else 0. */
static int _IsEndOfPause(int controller) {
    u16 held;

    if (controller < 0) {
        held = x1_PadData[0].pressed | x1_PadData[1].pressed;
    } else {
        held = x1_PadData[controller].pressed;
    }
    return held & PAD_START;
}

/*
 * The loops of this overlay advance by the pieces of a frame (main/step_loop.h). The logic of a
 * logic frame runs on the frame that starts one and the picture is drawn on every frame, at the
 * part of the logic frame that it reaches. The display code reads that part and whether the frame
 * starts a logic frame from the globals of rg_get_frame_time.h.
 */

/*
 * Begins a frame of a loop. On the frame that starts a logic frame the values that the pictures
 * between logic frames wrote are given back to the logic before it runs.
 */
static void _FrameBegin(X1StepFrame *frame) {
    x1_StepFrameBegin(frame);
    x1_RgShownTrack = zstep_active();
    x1_RgShownTick = frame->tick;
    x1_RgShownReached = frame->reached;
    if (frame->tick && x1_RgShownTrack) {
        x1_RgShownGiveBack();
        x1_RgShownSerial++;
    }
}

/*
 * Flushes the 2D paint, particle and draw queues, places what moves for the picture and runs the
 * draw job, then ends the frame.
 */
static void _EndOfFrame(X1StepFrame *frame) {
    x1_XrgPaint2DFlush(x1_InstanceOfXrgPaint2D());
    x1_XrgParticleDriverDisp(x1_InstanceOfXrgParticleDriver());
    x1_RgShownPlace();
    x1_RgDrawJob(x1_InstanceOfRgDraw());
    x1_StepFrameEnd(frame);
}

/* Leaves a loop of frames: the logic gets its values back and the display code is whole again. */
static void _FrameLeave(void) {
    if (x1_RgShownTrack) {
        x1_RgShownLeave();
    }
    x1_RgShownTrack = 0;
    x1_RgShownTick = 1;
    x1_RgShownReached = 1.0f;
}

const char x1_mainSourcePath[] = "../rg_main.euc.c";

/*
 * Fills data with the background name, start positions and facing of stageId.
 * Unknown stages report an error.
 */
static void _GetStageData(int stageId, RgBattleInit *data) {
    RgBattleInitPlayer *player[2];
    float zero;
    float height;

    if (data == 0) {
        x1_assert_prog(x1_mainAssertStageDataNotNil, x1_mainSourcePath, 123);
    }
    player[0] = &data->players[0];
    player[1] = &data->players[1];
    switch (stageId) {
    case 0:
        zero = 0.0f;
        height = 1.5f;
        __builtin_strcpy(data->bg, "BG_TOWN");
        x1_XrgSetVectorXYZ(player[0]->position, zero, height, -80.0f);
        x1_XrgSetVectorXYZ(player[1]->position, zero, height, 80.0f);
        x1_XrgSetVectorXYZ(player[0]->direction, 0.0f, zero, 1.0f);
        x1_XrgSetVectorXYZ(player[1]->direction, 0.0f, zero, -1.0f);
        break;
    case 1:
        __builtin_strcpy(data->bg, "BG_AIRCAR");
        zero = 0.0f;
        height = 1.5f;
        x1_XrgSetVectorXYZ(player[0]->position, zero, height, -97.5f);
        x1_XrgSetVectorXYZ(player[1]->position, zero, height, 68.0f);
        x1_XrgSetVectorXYZ(player[0]->direction, 0.0f, zero, 1.0f);
        x1_XrgSetVectorXYZ(player[1]->direction, 0.0f, zero, -1.0f);
        break;
    case 2:
        zero = 0.0f;
        height = 1.5f;
        __builtin_strcpy(data->bg, "BG_COL");
        x1_XrgSetVectorXYZ(player[0]->position, zero, height, -10.0f);
        x1_XrgSetVectorXYZ(player[1]->position, zero, height, 10.0f);
        x1_XrgSetVectorXYZ(player[0]->direction, 0.0f, zero, 1.0f);
        x1_XrgSetVectorXYZ(player[1]->direction, 0.0f, zero, -1.0f);
        break;
    case 3:
        height = 1.5f;
        __builtin_strcpy(data->bg, "BG_BLOCK");
        zero = 0.0f;
        x1_XrgSetVectorXYZ(player[0]->position, -90.0f, height, -80.0f);
        x1_XrgSetVectorXYZ(player[1]->position, 90.0f, height, 80.0f);
        x1_XrgSetVectorXYZ(player[0]->direction, 0.0f, zero, 1.0f);
        x1_XrgSetVectorXYZ(player[1]->direction, 0.0f, zero, -1.0f);
        break;
    case 4:
        zero = 0.0f;
        height = 1.5f;
        __builtin_strcpy(data->bg, "BG_VS1");
        x1_XrgSetVectorXYZ(player[0]->position, zero, height, -10.0f);
        x1_XrgSetVectorXYZ(player[1]->position, zero, height, 10.0f);
        x1_XrgSetVectorXYZ(player[0]->direction, 0.0f, zero, 1.0f);
        x1_XrgSetVectorXYZ(player[1]->direction, 0.0f, zero, -1.0f);
        break;
    default: x1_RgError("unknown stage ID %d", x1_mainSourcePath, 163, stageId); return;
    }
}

const char x1_mainStageSerialOverEnemyFormat[] = "over stage-serial ID for enemy (%d)";

/* Stage id per serial, indexed 0..3. */
static int s_aeBgTbl_0[RG_STAGE_COUNT] = {0, 1, 2, 3};

/* Stage data for serial; an out-of-range serial warns and uses stage 2. */
static void _GetStageDataBySerial(u32 serial, void *data) {
    if (serial < RG_STAGE_COUNT) {
        _GetStageData(s_aeBgTbl_0[serial], data);
        return;
    }
    x1_RgWarn(x1_mainStageSerialOverEnemyFormat, x1_mainSourcePath, 180, serial);
    _GetStageData(2, data);
}

/*
 * Same (serial, data) interface as _GetStageDataBySerial. The hard data is
 * always stage 3 and the serial is ignored; the caller's record is forwarded
 * untouched.
 */
static void _GetStageHardDataBySerial(int serial, void *data) {
    _GetStageData(3, data);
}

/* Normal-mode enemy level per serial, indexed 0..3. */
static int s_anEnemyLevel_1[RG_STAGE_COUNT] = {0x1000, 0x0B15, 0x05FE, 0x1DEF};

static int _GetEnemyLevelBySerial(u32 serial) {
    int level;

    level = 0;
    if (serial < RG_STAGE_COUNT) {
        level = s_anEnemyLevel_1[serial];
    } else {
        x1_RgWarn(x1_mainStageSerialOverEnemyFormat, x1_mainSourcePath, 0x103, serial);
    }
    return level;
}

const char x1_mainStageSerialOverHardEnemyFormat[] = "over stage-serial ID for (hard) enemy (%d)";

/* Enemy level per serial for hard mode, indexed 0..3. */
static int s_anEnemyLevel_2[RG_STAGE_COUNT] = {0x1DEF, 0x1DEF, 0x1DEF, 0x1DEF};

static int _GetEnemyHardLevelBySerial(u32 serial) {
    int level;

    level = 0;
    if (serial < RG_STAGE_COUNT) {
        level = s_anEnemyLevel_2[serial];
    } else {
        x1_RgWarn(x1_mainStageSerialOverHardEnemyFormat, x1_mainSourcePath, 325, serial);
    }
    return level;
}

static int abInit_3[2] = {0, 0};

/* The late drawing hooks of the render step, kept while the robot game runs. */
static XglRenderFadeCallback x1_s_stack[8];

/* Picks the enemy character for the player slot and writes its name and three weapon names. */
static void _GetEnemyChar(RgBattleInitPlayer *names, int player) {
    RgWeaponEssence *weapons[3];
    int charId;
    unsigned int i;

    charId = x1_RgSelectGetEnemyChar();
    if (x1_RgSelectGetEnemyWeapons(weapons, charId) != 0) {
        i = 0;
        while (i < 3) {
            strcpy(names[player].weapons.names[i], weapons[i]->databaseName);
            i++;
        }
    }
    strcpy(names[player].actorName, x1_RgActorCharIDToName(charId));
}

/*
 * Fills the player slot with the hard-mode enemy of stage. Stages 9999 and 9998
 * select the special opponents; other stages use a normal enemy.
 */
static void _GetHardEnemyChar(RgBattleInitPlayer *names, int player, unsigned int stage) {
    switch (stage) {
    case 0:
        strcpy(names[player].actorName, x1_RgActorCharIDToName(2));
        strcpy(names[player].weapons.names[0], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_SMG32_VX));
        strcpy(names[player].weapons.names[1], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_BA15_VX));
        strcpy(names[player].weapons.names[2], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_SMP53_AG));
        break;
    case 1:
        strcpy(names[player].actorName, x1_RgActorCharIDToName(3));
        strcpy(names[player].weapons.names[0], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_DLC02_AG4));
        strcpy(names[player].weapons.names[1], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_UNARMED));
        strcpy(names[player].weapons.names[2], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_CB85_VX));
        break;
    case 2:
        strcpy(names[player].actorName, x1_RgActorCharIDToName(1));
        strcpy(names[player].weapons.names[0], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_HMP_AG5));
        strcpy(names[player].weapons.names[1], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_HGG_AG5));
        strcpy(names[player].weapons.names[2], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_BMP_AG5));
        break;
    case 3:
        strcpy(names[player].actorName, x1_RgActorCharIDToName(4));
        strcpy(names[player].weapons.names[0], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_HG75_VX));
        strcpy(names[player].weapons.names[1], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_HG75_VX));
        strcpy(names[player].weapons.names[2], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_ECM1_VX));
        break;
    case 9999:
        strcpy(names[player].actorName, x1_RgActorCharIDToName(5));
        strcpy(names[player].weapons.names[0], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_LG10_AG));
        strcpy(names[player].weapons.names[1], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_BSW13_AG));
        strcpy(names[player].weapons.names[2], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_AIRD_AG2));
        break;
    case 9998:
        strcpy(names[player].actorName, x1_RgActorCharIDToName(0));
        strcpy(names[player].weapons.names[0], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_FLM64_AG));
        strcpy(names[player].weapons.names[1], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_LG24_VX));
        strcpy(names[player].weapons.names[2], x1_text(X1_TEXT_OV12_MAIN_WEAPON_NAME_BMP45_VX));
        break;
    default: _GetEnemyChar(names, player); break;
    }
}

const char x1_mainRobotSpecFileName[] = "rg_robot_spec.info";

const char x1_mainShotInfoFileName[] = "rg_shot.info";

const char x1_mainWeaponInfoFileName[] = "rg_weapon.info";

/* Reads the robot, shot and weapon databases from their info files. */
static void _InitDataBase(void) {
    RgReadText *robotText;

    robotText = x1_CreateRgReadText(x1_mainRobotSpecFileName);
    x1_RgRobotDBRead(x1_InstanceOfRgRobotDB(), robotText);
    x1_DisposeRgReadText(robotText);
    x1_RgWeaponDBClear(x1_InstanceOfRgWeaponDB());
    x1_RgShotDBClear(x1_InstanceOfRgShotDB());
    x1_RgShotDBRead(x1_InstanceOfRgShotDB(), x1_mainShotInfoFileName);
    x1_RgWeaponDBRead(x1_InstanceOfRgWeaponDB(), x1_mainWeaponInfoFileName);
}

/* Runs the title screen for mode until it returns a result or the mode ends; returns the result. */
static int _Title(int mode) {
    RgTitle *title;
    int result;

    result = 0;
    x1_RgFileSysPrepareFile(x1_InstanceOfRgFileSys(), "title.npr", "data\\nisimori\\");
    title = x1_CreateRgTitle(mode);
    {
        X1StepFrame frame = X1_STEP_FRAME_INIT;

        for (;;) {
            _FrameBegin(&frame);
            if (frame.tick) {
                if (_IsEndOfMode() || result != 0) {
                    break;
                }
                x1_RgTitlePassTime(title, x1_RgGetFrameTime());
            }
            x1_RgTitleDisp(title);
            if (frame.tick) {
                result = x1_RgTitleGetResult(title);
            }
            _EndOfFrame(&frame);
        }
        _FrameLeave();
    }
    x1_DisposeRgTitle(title);
    x1_RgFileSysDisposePrepares(x1_InstanceOfRgFileSys());
    return result;
}

static struct RgSelectAGWSData s_ainData_4[2];

/*
 * Runs the character select for player slot. Returns the select result; the
 * chosen character and its weapon names are copied into init only when it is 1.
 */
static int _SelectOneChar(RgBattleInit *init, int player) {
    RgWeaponEssence *weapons[3];
    RgSelectAGWS *selector;
    struct RgSelectAGWSData *selection;
    RgBattleInitPlayer *character;
    int result;
    unsigned int i;

    result = 0;
    if (init == 0) {
        x1_assert_prog("pInfo != NIL", x1_mainSourcePath, 473);
    }
    x1_XrgSleep();
    if (abInit_3[player] == 0) {
        selection = &s_ainData_4[player];
        x1_InitRgSelectAGWSData(selection);
        s_ainData_4[player].selectedCharacter = 0;
        s_ainData_4[player].availableCharacters = x1_RgSelectGetPlayerChars();
        abInit_3[player] = 1;
    }
    selector = x1_CreateRgSelectAGWS();
    x1_RgSelectAGWSSetSelectData(selector, &s_ainData_4[player]);
    switch (player) {
    case 0: x1_RgSelectAGWSSetMode(selector, 0); break;
    case 1: x1_RgSelectAGWSSetMode(selector, 1); break;
    }
    {
        X1StepFrame frame = X1_STEP_FRAME_INIT;

        for (;;) {
            _FrameBegin(&frame);
            if (frame.tick) {
                if (_IsEndOfMode()) {
                    break;
                }
                result = x1_RgSelectAGWSIsEnd(selector);
                if (result != 0) {
                    break;
                }
                x1_RgSelectAGWSPassTime(selector, RG_FRAME_TIME);
            }
            x1_RgSelectAGWSDisp(selector);
            _EndOfFrame(&frame);
        }
        _FrameLeave();
    }
    x1_XrgSleep();
    if (result == 1) {
        character = &init->players[player];
        x1_RgSelectAGWSGetSelectData(selector, &s_ainData_4[player]);
        strcpy(character->actorName, x1_RgActorCharIDToName(x1_RgSelectAGWSGetCollectData(selector, weapons)));
        for (i = 0; i < 3; i++) {
            if (weapons[i] == 0) {
                character->weapons.names[i][0] = x1_mainEmptyWeaponName[0];
            } else {
                strcpy(character->weapons.names[i], weapons[i]->databaseName);
            }
        }
    }
    x1_DisposeRgSelectAGWS(selector);
    x1_XrgSleep();
    x1_XrgSleep();
    return result;
}

const char x1_mainEmptyWeaponName[16] = {0};

static void _AnnSetRound(RgAnnounce *pAnn, u32 round) {
    switch (round) {
    case 0: x1_RgAnnounceDispInit(pAnn, RG_ANNOUNCE_ROUND1); return;
    case 1: x1_RgAnnounceDispInit(pAnn, round); return;
    case 2: x1_RgAnnounceDispInit(pAnn, round); return;
    }
}

/* Banner for a finished round, from the viewpoint of the human player(s) in humanMask. */
static void _AnnSetResult(RgAnnounce *announcement, int battleResult, int humanMask, float timer) {
    int winner;
    int endedKind;
    int humans;

    winner = battleResult & RG_BATTLE_RESULT_WINNER_MASK;
    endedKind = battleResult & RG_BATTLE_RESULT_ENDED_MASK;
    if (winner == RG_BATTLE_RESULT_DRAW) {
        x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_DRAW);
        return;
    }
    if (endedKind == RG_BATTLE_RESULT_TIME_OVER && timer > 1.5f) {
        x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_TIME_OVER);
        return;
    }
    humans = humanMask & RG_BATTLE_MODE_BOTH_HUMANS;
    if (humans == RG_BATTLE_MODE_PLAYER1_ONLY) {
        if (winner == RG_BATTLE_RESULT_PLAYER1_WINS) {
            x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_YOU_WIN);
            return;
        }
        x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_YOU_LOSE);
        return;
    }
    if (humans == RG_BATTLE_MODE_PLAYER2_ONLY) {
        if (winner == RG_BATTLE_RESULT_PLAYER1_WINS) {
            x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_YOU_LOSE);
            return;
        }
        x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_YOU_WIN);
        return;
    }
    if (humans == RG_BATTLE_MODE_BOTH_HUMANS) {
        if (winner == RG_BATTLE_RESULT_PLAYER1_WINS) {
            x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_YOU_WIN_YOU_LOSE);
            return;
        }
        x1_RgAnnounceDispInit(announcement, RG_ANNOUNCE_YOU_LOSE_YOU_WIN);
        return;
    }
}

static void _GameInfoInit(RgGameInfo *info) {
    int stage;

    info->playerResult[0] = 0;
    info->playerResult[1] = 0;
    info->stage = 0;
    info->activePlayer = 0;
    for (stage = 0; stage < RG_STAGE_COUNT; stage++) {
        info->playTime[stage] = 0;
        info->damage[stage] = 0;
    }
}

static void _GameInfoEndOfBattle(RgGameInfo *info, int player, RgBattleMgr *battleMgr) {
    if (player >= 0) {
        info->playerResult[player]++;
        info->activePlayer++;
    }
    info->playTime[info->stage] += (int)(x1_RgBattleMgrGetPlayTime(battleMgr) * 100.0f);
    info->damage[info->stage] += x1_RgBattleMgrGetPlayerDamage(battleMgr, 0);
}

static int _GameInfoIsPlayerGetGame(RgGameInfo *info, int player) {
    if ((unsigned int)info->playerResult[player] < RG_ROUNDS_TO_WIN) {
        return 0;
    }
    return 1;
}

static int _GameInfoGetCurrentPlayTime(RgGameInfo *info) {
    return info->playTime[info->stage];
}

static float _GameInfoGetCurrentDamage(RgGameInfo *info) {
    return info->damage[info->stage];
}

static void _GameInfoNextStage(RgGameInfo *info) {
    info->playerResult[0] = 0;
    info->playerResult[1] = 0;
    info->stage++;
    info->activePlayer = 0;
}

static int _GameInfoGetStage(RgGameInfo *info) {
    return info->stage;
}

static int _GameInfoIsEndOfGame(RgGameInfo *info) {
    int result;

    result = 0;
    if ((u32)info->playerResult[0] >= RG_ROUNDS_TO_WIN || (u32)info->playerResult[1] >= RG_ROUNDS_TO_WIN) {
        result = 1;
    }
    return result;
}

static void _GameInfoSetDispLife(RgGameInfo *info, RgDispLife *dispLife, int winner) {
    if (winner < 0) {
        x1_RgDispLifeSetWin(dispLife, info->playerResult[0], info->playerResult[1], 0);
        return;
    }
    x1_RgDispLifeSetWin(dispLife, info->playerResult[0], info->playerResult[1], 1 << winner);
}

static void _LoadBattleData(void) {
    x1_RgEffectEnvLoadData(x1_InstanceOfRgEffectEnv());
    x1_RgBattleCommonDataLoad(x1_InstanceOfRgBattleCommonData());
    x1_RgMotionInfoDBLoad(x1_InstanceOfRgMotionInfoDB());
}

static void _DisposeBattleDatas(void) {
    x1_RgMotionInfoDBDispose(x1_InstanceOfRgMotionInfoDB());
    x1_RgBattleCommonDataDispose(x1_InstanceOfRgBattleCommonData());
    x1_RgEffectEnvDisposeData(x1_InstanceOfRgEffectEnv());
    x1_XrgSoundSystemDisposeSequence(0);
}

/* The pause banner's blend colour: r, g, b, a = 0x5A, 0x5A, 0x5A, 0x7F. */
static const XrgPaint2DRGBA x1_mainPauseColor = {0x5A, 0x5A, 0x5A, 0x7F};

/* Draws the PAUSE banner, its panel and text, when the weapon font and paint handle exist. */
static void _DispPause(void) {
    XrgPaint2D *paint;
    RgFont *font;

    paint = x1_InstanceOfXrgPaint2D();
    font = x1_RgBattleCommonDataDispWeaponFont(x1_InstanceOfRgBattleCommonData());
    if (font != 0 && paint != 0) {
        x1_XrgPaint2DAlpha(paint, 1);
        x1_XrgPaint2DColor(paint, &x1_mainPauseColor);
        x1_XrgPaint2DDrawXYWH(paint, 0, 0xE2, 0xCC, 0x3C, 0x1C);
        x1_XrgPaint2DAlpha(paint, 2);
        x1_XrgPaint2DColor(paint, &x1_mainPauseColor);
        x1_XrgPaint2DDrawXYWH(paint, 0, 0xE4, 0xCE, 0x38, 0x18);
        x1_RgFontStr(paint, font, x1_text(X1_TEXT_OV12_MAIN_PAUSE_TEXT), 0xEC, 0xD2, 0);
    }
}

static void _disp_hardmode(void) {
    RgFont *weaponFont;

    weaponFont = x1_RgBattleCommonDataDispWeaponFont(x1_InstanceOfRgBattleCommonData());
    if (weaponFont == 0) {
        return;
    }
    /* The note sits at the left edge. */
    x1_frame_anchor_set(ZR_ANCHOR_LEFT);
    x1_RgFontStr(x1_InstanceOfXrgPaint2D(), weaponFont, x1_text(X1_TEXT_OV12_MAIN_HARD_MODE_TEXT), 8, 0x64, 0);
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

const char x1_mainAssertBattleMgrNotNil[] = "pMgr != NIL";

/*
 * Runs one battle through its phases (round call, ready, fight, pause, result,
 * game over, stage clear, game clear). Returns nonzero when the mode ended, which
 * tells the caller to stop playing.
 */
static int _OneBattle(RgBattleMgr *battle, RgBattleInit *init, RgGameInfo *info, int difficulty) {
    RgAnnounce *announce;
    RgDispLife *dispLife;
    unsigned int mode;
    float frameTime;
    float phaseTimer;
    unsigned int battlePhase;
    int simulateFrame;
    int logicFrames;
    int hardModeShown;
    X1StepFrame frame = X1_STEP_FRAME_INIT;
    int pauseController;
    int battleResult;
    int playTime;
    float damage;
    int modeEnded;

    logicFrames = 0;
    hardModeShown = 0;
    pauseController = -1;
    if (battle == 0) {
        x1_assert_prog(x1_mainAssertBattleMgrNotNil, x1_mainSourcePath, 755);
    }
    battlePhase = RG_BATTLE_PHASE_START;
    announce = x1_CreateRgAnnounce();
    x1_RgBattleMgrInitBattle(battle, init);
    dispLife = x1_RgBattleMgrGetDispLife(battle);
    phaseTimer = RG_BATTLE_CALL_TIME;
    _GameInfoSetDispLife(info, dispLife, -1);
    battleResult = 0;
    mode = x1_RgBattleMgrGetMode(battle);
    for (;;) {
        _FrameBegin(&frame);
        simulateFrame = 0;
        if (frame.tick) {
            if ((modeEnded = _IsEndOfMode()) != 0 || battlePhase == RG_BATTLE_PHASE_DONE) {
                break;
            }
            hardModeShown = 0;
            frameTime = x1_RgGetFrameTime();
            phaseTimer -= frameTime;
            simulateFrame = 1;
            if (battlePhase < RG_BATTLE_PHASE_DONE) {
                /* Each case sets the phase for the next frame. */
                switch (battlePhase) {
                case RG_BATTLE_PHASE_START:
                    battlePhase = RG_BATTLE_PHASE_ROUND_CALL;
                    _AnnSetRound(announce, info->activePlayer);
                    /* fallthrough */
                case RG_BATTLE_PHASE_ROUND_CALL:
                    if (phaseTimer < 0.0f) {
                        phaseTimer = RG_BATTLE_READY_TIME;
                        battlePhase = RG_BATTLE_PHASE_READY;
                        x1_RgAnnounceDispInit(announce, RG_ANNOUNCE_READY);
                    }
                    break;
                case RG_BATTLE_PHASE_READY:
                    if (phaseTimer < 0.0f) {
                        battlePhase = RG_BATTLE_PHASE_FIGHT;
                        x1_RgAnnounceDispInitTime(announce, RG_ANNOUNCE_FIGHT, 0.5f);
                        x1_RgBattleMgrSetPlayerControl(battle, 1);
                    }
                    break;
                case RG_BATTLE_PHASE_FIGHT:
                    battleResult = x1_RgBattleMgrGetResult(battle);
                    pauseController = _DoAnyOnePausing(mode);
                    if (pauseController >= 0) {
                        battlePhase = RG_BATTLE_PHASE_PAUSED;
                    }
                    if (battleResult != 0) {
                        int winner;

                        x1_RgBattleMgrActivateTimer(battle, 0);
                        phaseTimer = RG_BATTLE_RESULT_TIME;
                        battlePhase = RG_BATTLE_PHASE_RESULT;
                        winner = battleResult & RG_BATTLE_RESULT_WINNER_MASK;
                        switch (winner) {
                        default: _GameInfoEndOfBattle(info, -1, battle); break;
                        case RG_BATTLE_RESULT_PLAYER1_WINS:
                            _GameInfoEndOfBattle(info, 0, battle);
                            _GameInfoSetDispLife(info, dispLife, 0);
                            break;
                        case RG_BATTLE_RESULT_PLAYER2_WINS:
                            _GameInfoEndOfBattle(info, 1, battle);
                            _GameInfoSetDispLife(info, dispLife, 1);
                            break;
                        }
                    }
                    break;
                case RG_BATTLE_PHASE_RESULT:
                    _AnnSetResult(announce, battleResult, x1_RgBattleMgrGetMode(battle), phaseTimer);
                    if (!(phaseTimer >= 0.0f)) {
                        int winner;

                        x1_RgBattleMgrSetPlayerControl(battle, 0);
                        winner = battleResult & RG_BATTLE_RESULT_WINNER_MASK;
                        /* After the result banner, the mode picks the next step. */
                        switch (mode) {
                        case RG_BATTLE_MODE_PLAYER1_ONLY:
                            if (winner == mode && _GameInfoIsPlayerGetGame(info, 0) != 0) {
                                battlePhase = RG_BATTLE_PHASE_STAGE_CLEAR;
                                playTime = _GameInfoGetCurrentPlayTime(info);
                                damage = _GameInfoGetCurrentDamage(info);
                                phaseTimer = RG_BATTLE_STAGE_CLEAR_TIME;
                                x1_RgAnnounceDispInit(announce, RG_ANNOUNCE_STAGE_CLEAR);
                                x1_RgAnnounceSetStageClear(announce, playTime, damage);
                            } else if (winner == RG_BATTLE_RESULT_PLAYER2_WINS && _GameInfoIsPlayerGetGame(info, 1) != 0) {
                                phaseTimer = RG_BATTLE_GAME_OVER_TIME;
                                battlePhase = RG_BATTLE_PHASE_GAME_OVER;
                                x1_RgAnnounceDispInit(announce, RG_ANNOUNCE_GAME_OVER);
                            } else {
                                battlePhase = RG_BATTLE_PHASE_DONE;
                            }
                            break;
                        case RG_BATTLE_MODE_BOTH_HUMANS:
                            if (_GameInfoIsEndOfGame(info) != 0) {
                                x1_RgAnnounceDispInit(announce, RG_ANNOUNCE_GAME_OVER);
                                phaseTimer = RG_BATTLE_GAME_OVER_TIME;
                                battlePhase = RG_BATTLE_PHASE_GAME_OVER;
                            } else {
                                battlePhase = RG_BATTLE_PHASE_DONE;
                            }
                            break;
                        case RG_BATTLE_MODE_NO_HUMANS:
                        case RG_BATTLE_MODE_PLAYER2_ONLY:
                        default: battlePhase = RG_BATTLE_PHASE_DONE; break;
                        }
                    }
                    break;
                case RG_BATTLE_PHASE_GAME_OVER:
                    if (phaseTimer <= 0.0f) {
                        battlePhase = RG_BATTLE_PHASE_DONE;
                    }
                    x1_XrgPadSetID(0);
                    if (x1_XrgPadIsStart() != 0) {
                        battlePhase = RG_BATTLE_PHASE_DONE;
                    }
                    x1_XrgPadSetID(1);
                    if (x1_XrgPadIsStart() != 0) {
                        battlePhase = RG_BATTLE_PHASE_DONE;
                    }
                    break;
                case RG_BATTLE_PHASE_STAGE_CLEAR:
                    x1_XrgPadSetID(0);
                    if (phaseTimer <= 0.0f || x1_XrgPadIsStart() != 0) {
                        if (_GameInfoGetStage(info) == 3) {
                            phaseTimer = RG_BATTLE_GAME_CLEAR_TIME;
                            battlePhase = RG_BATTLE_PHASE_GAME_CLEAR;
                            x1_RgAnnounceDispInit(announce, RG_ANNOUNCE_GAME_CLEAR);
                            x1_RgAnnounceSetGameClear(announce, info->playTime, info->damage, RG_STAGE_COUNT);
                        } else {
                            battlePhase = RG_BATTLE_PHASE_DONE;
                        }
                    }
                    if (difficulty != 0) {
                        _disp_hardmode();
                        hardModeShown = 1;
                    }
                    break;
                case RG_BATTLE_PHASE_GAME_CLEAR:
                    x1_XrgPadSetID(0);
                    if (x1_XrgPadIsStart() != 0 || phaseTimer <= 0.0f) {
                        battlePhase = RG_BATTLE_PHASE_DONE;
                    }
                    if (difficulty != 0) {
                        _disp_hardmode();
                        hardModeShown = 1;
                    }
                    break;
                case RG_BATTLE_PHASE_PAUSED:
                    simulateFrame = 0;
                    if (_IsEndOfPause(pauseController) != 0) {
                        battlePhase = RG_BATTLE_PHASE_FIGHT;
                    }
                    break;
                }
            }
            /* Simulate unless paused; the battle is drawn from the second logic frame on. */
            if (simulateFrame != 0) {
                x1_RgBattleMgrControl(battle);
                x1_RgBattleMgrPassTime(battle, frameTime);
                x1_RgAnnouncePassTime(announce, frameTime);
            }
            logicFrames++;
        } else if (hardModeShown != 0) {
            /* The text that the logic frame drew stays on the frames between. */
            _disp_hardmode();
        }
        if (logicFrames >= 2) {
            x1_RgBattleMgrDisp(battle);
        }
        x1_RgAnnounceDisp(announce);
        if (battlePhase == RG_BATTLE_PHASE_PAUSED) {
            _DispPause();
        }
        _EndOfFrame(&frame);
    }
    _FrameLeave();
    x1_XrgSleep();
    x1_XrgSleep();
    x1_XrgSoundSystemStop();
    x1_DisposeRgAnnounce(announce);
    return modeEnded;
}

/*
 * Plays battles of one game until it is over or a battle ends the mode. Returns
 * nonzero when the mode was not ended.
 */
static int _OneGame(RgBattleInit *init, RgGameInfo *info, int difficulty) {
    RgBattleMgr *battle;
    int continuing;

    continuing = 1;
    x1_XrgSoundSystemPlayBGM(0);
    while (continuing && !_GameInfoIsEndOfGame(info)) {
        battle = x1_CreateRgBattleMgr();
        continuing = _OneBattle(battle, init, info, difficulty) == 0;
        x1_RgBattleMgrSetPlayerControl(battle, 0);
        x1_DisposeRgBattleMgr(battle);
    }
    return continuing;
}

const char x1_mainHardModeWarning[] = "This game is 'HARD' mode";

const char x1_mainLogSeparatorFormat[] = "--------------------------------------------------\n";

const char x1_mainLogStageLevelFormat[] = "stage %s : level %d\n";

const char x1_mainLogModeFormat[] = "mode %x\n";

const char x1_mainLogEnemyLevelFormat[] = "enemy lev %x\n";

const char x1_mainLogNewlineFormat[] = "\n";

const char x1_mainLogPlayer1Format[] = "player 1 '%s'\n";

const char x1_mainLogPositionFormat[] = "pos %f %f %f\n";

const char x1_mainLogDirectionFormat[] = "dir %f %f %f\n";

const char x1_mainLogWeaponLeftFormat[] = "weapon left  '%s'\n";

const char x1_mainLogWeaponRightFormat[] = "weapon right '%s'\n";

const char x1_mainLogWeaponBackFormat[] = "weapon back  '%s'\n";

const char x1_mainLogPlayer2Format[] = "player 2 '%s'\n";

/*
 * Plays the vs-CPU game: character select, then the stages in order, each with
 * its enemy, until the game ends early or all stages are played. difficulty
 * selects the hard data.
 */
static void _VsCpuGame(int difficulty) {
    RgBattleInit init;
    RgGameInfo info = {0};
    int serial;

    s_achGame = &info;
    x1_InitRgBattleInit(&init);
    _LoadBattleData();
    if (difficulty != 0) {
        x1_RgWarn(x1_mainHardModeWarning, x1_mainSourcePath, 1039);
    }
    if (_SelectOneChar(&init, 0) == 1) {
        _GameInfoInit(&info);
        while ((unsigned int)_GameInfoGetStage(&info) < RG_STAGE_COUNT) {
            serial = _GameInfoGetStage(&info);
            serial %= RG_STAGE_COUNT;
            if (difficulty != 0) {
                init.enemyType = _GetEnemyHardLevelBySerial(serial);
            } else {
                init.enemyType = _GetEnemyLevelBySerial(serial);
            }
            if (difficulty != 0) {
                _GetStageDataBySerial(serial, &init);
            } else {
                _GetStageDataBySerial(serial, &init);
            }
            init.mode = RG_BATTLE_MODE_VS_CPU;
            if (difficulty != 0) {
                _GetHardEnemyChar(init.players, 1, serial);
            } else {
                _GetEnemyChar(init.players, 1);
            }
            /* Logs the battle setup: mode, enemy level and both players. */
            x1_XrgLog(x1_mainLogSeparatorFormat, x1_mainSourcePath, 1091);
            x1_XrgLog(x1_mainLogStageLevelFormat, x1_mainSourcePath, 1092, init.bg, serial);
            x1_XrgLog(x1_mainLogModeFormat, x1_mainSourcePath, 1093, init.mode);
            x1_XrgLog(x1_mainLogEnemyLevelFormat, x1_mainSourcePath, 1094, init.enemyType);
            x1_XrgLog(x1_mainLogNewlineFormat, x1_mainSourcePath, 1095);
            x1_XrgLog(x1_mainLogPlayer1Format, x1_mainSourcePath, 1096, &init);
            x1_XrgLog(x1_mainLogPositionFormat, x1_mainSourcePath, 1097, fptodp(init.players[0].position[0]),
                   fptodp(init.players[0].position[1]), fptodp(init.players[0].position[2]));
            x1_XrgLog(x1_mainLogDirectionFormat, x1_mainSourcePath, 1098, fptodp(init.players[0].direction[0]),
                   fptodp(init.players[0].direction[1]), fptodp(init.players[0].direction[2]));
            x1_XrgLog(x1_mainLogWeaponLeftFormat, x1_mainSourcePath, 1099, init.players[0].weapons.names[0]);
            x1_XrgLog(x1_mainLogWeaponRightFormat, x1_mainSourcePath, 1100, init.players[0].weapons.names[1]);
            x1_XrgLog(x1_mainLogWeaponBackFormat, x1_mainSourcePath, 1101, init.players[0].weapons.names[2]);
            x1_XrgLog(x1_mainLogPlayer2Format, x1_mainSourcePath, 1102, &init.players[1]);
            x1_XrgLog(x1_mainLogPositionFormat, x1_mainSourcePath, 1103, fptodp(init.players[1].position[0]),
                   fptodp(init.players[1].position[1]), fptodp(init.players[1].position[2]));
            x1_XrgLog(x1_mainLogDirectionFormat, x1_mainSourcePath, 1104, fptodp(init.players[1].direction[0]),
                   fptodp(init.players[1].direction[1]), fptodp(init.players[1].direction[2]));
            x1_XrgLog(x1_mainLogWeaponLeftFormat, x1_mainSourcePath, 1105, init.players[1].weapons.names[0]);
            x1_XrgLog(x1_mainLogWeaponRightFormat, x1_mainSourcePath, 1106, init.players[1].weapons.names[1]);
            x1_XrgLog(x1_mainLogWeaponBackFormat, x1_mainSourcePath, 1107, init.players[1].weapons.names[2]);
            x1_XrgLog(x1_mainLogSeparatorFormat, x1_mainSourcePath, 1108);
            if (_OneGame(&init, &info, difficulty) == 0 || !_GameInfoIsPlayerGetGame(&info, 0)) {
                break;
            }
            _GameInfoNextStage(&info);
        }
        x1_XrgSoundSystemStopSequence();
    }
    s_achGame = 0;
    _DisposeBattleDatas();
}

/* Two-player game: selects both characters, then plays stage 4 when both selections are valid. */
static void _2PGame(void) {
    int result[2];
    RgBattleInit init;
    RgGameInfo info = {0};

    x1_InitRgBattleInit(&init);
    _LoadBattleData();
    result[0] = 0;
    result[1] = 0;
    do {
        result[0] = _SelectOneChar(&init, 0);
        if (result[0] == 2) {
            break;
        }
        result[1] = _SelectOneChar(&init, 1);
    } while (result[1] != 1);
    _GetStageData(4, &init);
    init.mode = RG_BATTLE_MODE_TWO_PLAYERS;
    if (result[0] == 1 && result[1] == result[0]) {
        _GameInfoInit(&info);
        _OneGame(&init, &info, 0);
    }
    x1_XrgSoundSystemStopSequence();
    _DisposeBattleDatas();
}

const char x1_mainHelpFileName[16] = "help.npr";

const char x1_mainUnknownTitleStatusFormat[24] = "unknown title status";

/* Runs the help screen until it reports the end or the mode ends. */
static void _Help(void) {
    RgHelp *help;
    int done;

    done = 0;
    x1_RgFileSysPrepareFile(x1_InstanceOfRgFileSys(), x1_mainHelpFileName, "data\\nisimori\\");
    help = x1_CreateRgHelp();
    {
        X1StepFrame frame = X1_STEP_FRAME_INIT;

        for (;;) {
            _FrameBegin(&frame);
            if (frame.tick) {
                if (done || _IsEndOfMode()) {
                    break;
                }
                x1_RgHelpPassTime(help, x1_RgGetFrameTime());
            }
            x1_RgHelpDisp(help);
            if (frame.tick) {
                done = x1_RgHelpIsEnd(help);
            }
            _EndOfFrame(&frame);
        }
        _FrameLeave();
    }
    x1_DisposeRgHelp(help);
    x1_RgFileSysDisposePrepares(x1_InstanceOfRgFileSys());
}

/* Saves the render step's late drawing hooks into s_stack and clears them. */
static void _push(void) {
    int i;

    for (i = 0; i < 8; i++) {
        x1_s_stack[i] = x1_sRender.final_packet_callback[i];
        x1_sRender.final_packet_callback[i] = 0;
    }
}

/* Restores the render step's late drawing hooks from s_stack. */
static void _pop(void) {
    int i;

    for (i = 0; i < 8; i++) {
        x1_sRender.final_packet_callback[i] = x1_s_stack[i];
    }
}

/* Entry point of the robot game: runs the title menu and the chosen mode until the player exits. */
void x1_RobotGameMain(void) {
    int running;
    int titleCount;

    running = 1;
    _push();
    titleCount = 0;
    x1_XrgSleep();
    x1_XrgSystemInit();
    x1_InitXrgSoundSystem();
    while (running) {
        int selection;

        x1_XrgSystemInit();
        x1_XrgSoundSystemPlayBGM(3);
        _InitDataBase();
        selection = _Title(titleCount++);
        x1_XrgSleep();
        switch (selection) {
        case 1: _VsCpuGame(0); break;
        case 2: _VsCpuGame(1); break;
        case 3: _2PGame(); break;
        case 4: _Help(); break;
        case 0: running = 0; break;
        case 5: running = 0; break;
        default: x1_RgError(x1_mainUnknownTitleStatusFormat, x1_mainSourcePath, 1258); break;
        }
        x1_RgDrawCreateDrawStudioFullScreen(x1_InstanceOfRgDraw());
        x1_RgFileSysClear(x1_InstanceOfRgFileSys());
        x1_XrgSystemDispose();
        x1_XrgSleep();
        x1_XrgSleep();
    }
    x1_DisposeXrgSoundSystem();
    /* The pictures of the archives go with the game. */
    x1_XrgBxxPicturesRelease();
    _pop();
}

/* Does nothing. */
void x1_RobotGameMainDebug(void) {}

const char x1_mainAssertStageDataNotNil[16] = "pInitDat != NIL";
