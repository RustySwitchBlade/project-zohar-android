/*
 * The think machine of the battle (OV01 original TU 6, 136 functions): the interpreter of the
 * enemies' AI programs and of the battle camera's scripts, its command handlers and the
 * battle message window.
 *
 * Think data is disc layout: a block of little-endian halfwords whose references are byte
 * offsets from its start. The enemy programs run on the battle's own copy of the map's think
 * file, so the data tables the programs fill (attack tables, unit lists, indirect registers)
 * never change the file. The camera scripts run on the camera part of the battle stage file.
 * Every access adds the base of the data at hand and is refused when it falls outside it.
 * Program counters are byte offsets, and the commands dispatch through a table of handlers.
 */
#include "common.h"
#include "shared.h"
#include "cmd.h"
#include "x1_run_report.h"
#include "zohar/zmem.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"

#include <string.h>

/* Process table, contexts and the data the machine runs. */
static ThinkProcess processBuf[THINK_PROCESS_COUNT];
static ThinkContext context[2];
/* The data the current command reads (pDataTop of the original) and the current context. */
static const ThinkImage *pDataTop;
static ThinkContext *pContext;
/* The battle's copy of the think data and the stage's camera data. */
static ThinkImage thinkImage;
static ThinkImage camImage;
/* Byte offsets of the monster set table in the think data and of the event table list in the
 * camera data. */
static int monsSetTop;
static int camSetTop;
static int thinkAccessErrors;

/*
 * The memory of the think copy and the file the next thinkInit copies. These survive a load
 * of the overlay, which restores the overlay's data: the scope must still be found to be
 * closed, and the file may be named before the battle starts.
 */
#if defined(__APPLE__)
#define THINK_KEPT_DATA __attribute__((section("__DATA,x1keep")))
#else
#define THINK_KEPT_DATA __attribute__((section("x1keep")))
#endif
static ZmemScope *thinkScope THINK_KEPT_DATA = 0;
static const void *thinkFile THINK_KEPT_DATA = 0;
static int thinkFileSize THINK_KEPT_DATA = 0;

static int msgPosX;
static int msgPosY;
static int cmdPutFlag;
MessageTask *x1_pMsgObj = 0;

/* Camera point the camera commands edit: camMode selects the view or the look-at point and
 * whether the commands set it at once (0, 1) or prepare a move (-1, -2). persMode and
 * bankMode do the same for the perspective (3, -3) and the bank (2, -4). */
static int camMode;
static int persMode;
static int bankMode;
static short camTblIdx;
static BattleUnit *pThinkUnit;

static MCamPointParams mcamView;
static MCamPointParams mcamLookAt;
static MCamPointParams mcamViewMove;
static MCamPointParams mcamLookAtMove;
static MCamPointParams mcamPers;
static MCamPointParams mcamPersMove;
static MCamPointParams mcamBank;
static MCamPointParams mcamBankMove;

/* Free position ids UNIT_CREATE picks from. */
static short posTbl[36];

const char x1_cmdThinkProcessExecSubErrText[32] = "thinkProcessExecSub: err -> %d\n";
const char x1_cmdCamInitText[24] = "** camInit ** %X\n";
const char x1_cmdThinkInitText[24] = "** thinkInit ** %X\n";
const char x1_cmdThinkTurnStartText[32] = "** thinkTurnStart ** %X\n";
const char x1_cmdThinkTurnEndText[24] = "** thinkTurnEnd ** %X\n";
const char x1_cmdThinkAtkText[32] = "** think Atk (%d) ** %X\n";
const char x1_cmdThinkDmgText[32] = "** think Dmg (%d) ** %X\n";
const char x1_cmdRegErrText[16] = "** reg err %d\n";
const char x1_cmdJpText[8] = "@";
const char x1_cmdRText[16] = "R%02d = %d\n";
const char x1_cmdCOUNTERBOOSTCHRText[32] = "** COUNTER BOOST CHR=%d\n";
const char x1_cmdUnitNoErrText[24] = "** unit No err -> %d\n";
const char x1_cmdThinkProcessAddOverText[24] = "thinkProcessAdd: over\n";
const char x1_cmdMonsSetOverText[24] = "** monsSet: over -> %d\n";
const char x1_cmdCamEventExecText[40] = "** camEventExec %d ** %X\n";
const char x1_cmdErrText[16] = "** cmd err %d\n";
const char x1_cmdGOSUBStackErrText[24] = "** GOSUB stack err\n";
const char x1_cmdRETURNStackErrText[32] = "** RETURN stack err\n";
const char x1_cmdONGOErrText[16] = "** ONGO err\n";
const char x1_cmdONGOSUBErrText[16] = "** ONGOSUB err\n";
const char x1_cmdONGOSUBStackErrText[24] = "** ONGOSUB stack err\n";
const char x1_cmdRmath1ErrText[16] = "** Rmath1 err\n";
const char x1_cmdRmath2ErrText[16] = "** Rmath2 err\n";
const char x1_cmdRPUSHStackErrText[24] = "** RPUSH stack err\n";
const char x1_cmdRPOPStackErrText[24] = "** RPOP stack err\n";
const char x1_cmdJpText2[8] = "%s\n";
const char x1_cmdMemDumpText[48] = "------------------ Mem Dump -----------------\n";
const char x1_cmdJpText3[8] = "%04X: ";
const char x1_cmdJpText4[8] = "%04X ";
const char x1_cmdJpText5[8] = "\n%04X: ";
const char x1_cmdJpText6[8] = "\n";
const char x1_cmdJpText7[48] = "---------------------------------------------\n";
const char x1_cmdTHINKSETErrTgtText[32] = "** THINKSET: err -> tgt %d\n";
const char x1_cmdThinkSetErrNormText[32] = "** ThinkSet: err -> norm %d\n";
const char x1_cmdThinkSetEtherLOSTText[32] = "** ThinkSet: ether LOST %d\n";
const char x1_cmdThinkSetErrEtherText[32] = "** ThinkSet: err -> ether %d\n";
const char x1_cmdTHINKSETErrCmdText[32] = "** THINKSET: err -> cmd %d\n";
const char x1_cmdUNITPARAErrText[24] = "** UNIT PARA err -> %d\n";
const char x1_cmdATKSETOVERText[32] = "** ATKSET OVER => %d/%d\n";
const char x1_cmdTECPARAErrText[32] = "** TEC PARA err -> %d\n";
const char x1_cmdCamLockErrText[24] = "** CamLock err **\n";
const char x1_cmdCamCopyErrText[24] = "** CamCopy err **\n";
const char x1_cmdCamCenterLengthErrText[32] = "** camCenterLength err **\n";

/* ---- Access to the think data ---- */

/*
 * The byte offset of `bytes` bytes at offset in image, or -1 when they are not all inside
 * it. The machine takes an offset as a signed halfword rounded down to an even value
 * (thinkAdrGet): a negative one lay before the data in the original and is refused here.
 */
static int thinkSpanAt(const ThinkImage *image, int offset, int bytes) {
    int at = (short)offset;

    if (image == 0 || image->bytes == 0 || at < 0) {
        thinkAccessErrors++;
        return -1;
    }
    at &= ~1;
    if (at + bytes > image->size) {
        thinkAccessErrors++;
        return -1;
    }
    return at;
}

/* The halfword at offset of image, 0 when it lies outside. */
static short thinkLoadIn(const ThinkImage *image, int offset) {
    int at = thinkSpanAt(image, offset, 2);

    if (at < 0) {
        printf("** think: read outside the data -> %X\n", offset & 0xFFFF);
        return 0;
    }
    return (short)(image->bytes[at] | (image->bytes[at + 1] << 8));
}

/* Stores a halfword at offset of image. A store outside the data is dropped. */
static void thinkStoreIn(const ThinkImage *image, int offset, int value) {
    int at = thinkSpanAt(image, offset, 2);

    if (at < 0) {
        printf("** think: write outside the data -> %X\n", offset & 0xFFFF);
        return;
    }
    image->bytes[at] = (unsigned char)value;
    image->bytes[at + 1] = (unsigned char)(value >> 8);
}

static short thinkLoad(int offset) {
    return thinkLoadIn(pDataTop, offset);
}

static void thinkStore(int offset, int value) {
    thinkStoreIn(pDataTop, offset, value);
}

/* A little-endian halfword of think data reached through a pointer that a spawn entry handed
 * out (CalcUnitParam.placement). */
static short thinkHalfAt(const short *field) {
    const unsigned char *bytes = (const unsigned char *)field;

    return (short)(bytes[0] | (bytes[1] << 8));
}

/*
 * The string at offset of the current data, with the number of bytes it takes in the
 * program: its length with the terminator, rounded up to an even count. Null when it has
 * no terminator inside the data.
 */
static const char *thinkString(int offset, int *programBytes) {
    const ThinkImage *image = pDataTop;
    int at = thinkSpanAt(image, offset, 1);
    const unsigned char *end;
    int length;

    if (at < 0) {
        printf("** think: string outside the data -> %X\n", offset & 0xFFFF);
        return 0;
    }
    end = memchr(image->bytes + at, 0, (size_t)(image->size - at));
    if (end == 0) {
        thinkAccessErrors++;
        printf("** think: string without end -> %X\n", offset & 0xFFFF);
        return 0;
    }
    length = (int)(end - (image->bytes + at)) + 1;
    *programBytes = length + (length & 1);
    return (const char *)image->bytes + at;
}

/* Makes image the data that the following commands read. */
void x1_thinkTopSet(const ThinkImage *image) {
    pDataTop = image;
}

void x1_thinkContextSet(ThinkContext *newContext) {
    pContext = newContext;
}

/* The address of the halfword at offset of the current data, or null when it lies outside. */
void *x1_thinkAdrGet(short offset) {
    int at = thinkSpanAt(pDataTop, offset, 2);

    return at < 0 ? 0 : pDataTop->bytes + at;
}

int x1_thinkAccessErrorCount(void) {
    return thinkAccessErrors;
}

int x1_thinkDataSizeGet(void) {
    return thinkImage.size;
}

void x1_thinkFileSet(const void *file, int size) {
    thinkFile = size > 0 ? file : 0;
    thinkFileSize = file != 0 && size > 0 ? size : 0;
}

/* Frees the copy of the think data. The processes that ran on it end. */
void x1_thinkRelease(void) {
    memset(processBuf, 0, sizeof(processBuf));
    if (thinkScope != 0) {
        zmem_scope_close(thinkScope);
        thinkScope = 0;
    }
    thinkImage.bytes = 0;
    thinkImage.size = 0;
    pDataTop = 0;
}

/*
 * Copies the think file into the battle's own block. The original copied 0x4000 bytes
 * whatever the file's size. The copy takes the file's bytes and no more, and a file larger
 * than the original buffer is cut to its size.
 */
static void thinkImageLoad(void) {
    const void *file = thinkFile;
    int size = thinkFileSize;
    unsigned char *bytes;

    if (file == 0) {
        file = x1_dataThinkAdrGet();
        size = THINK_DATA_CAPACITY;
    }
    x1_thinkRelease();
    if (file == 0 || size <= 0) {
        return;
    }
    if (size > THINK_DATA_CAPACITY) {
        printf("** think: data of %d bytes cut to %d\n", size, THINK_DATA_CAPACITY);
        size = THINK_DATA_CAPACITY;
    }
    thinkScope = zmem_scope_open(ZMEM_OVERLAY, "x1 battle think");
    bytes = thinkScope != 0 ? zmem_alloc(thinkScope, (size_t)size, 16, "think data") : 0;
    if (bytes == 0) {
        printf("** think: no memory for %d bytes\n", size);
        return;
    }
    memcpy(bytes, file, (size_t)size);
    thinkImage.bytes = bytes;
    thinkImage.size = size;
}

/* ---- Processes ---- */

void x1_thinkSysInit(void) {
    memset(processBuf, 0, sizeof(processBuf));
    memset(context, 0, sizeof(context));
}

/*
 * Copies a new process record into the first free slot of processBuf, clears its waitActive
 * flag and returns its slot number (1-16). Returns 0 after an overflow message when every
 * slot is in use.
 */
int x1_thinkProcessAdd(ThinkProcess *proc) {
    ThinkProcess *slot = processBuf;
    int i;

    for (i = 0; i < THINK_PROCESS_COUNT; i++) {
        if (slot->image == 0) {
            proc->waitActive = 0;
            *slot = *proc;
            return i + 1;
        }
        slot++;
    }
    printf(x1_cmdThinkProcessAddOverText);
    return 0;
}

/* Frees the slot of a process. Returns 1 when it was live. */
int x1_thinkProcessDel(ThinkProcess *proc) {
    if (proc->image != 0) {
        proc->image = 0;
        return 1;
    }
    return 0;
}

/* Returns whether process slot 1-16 is live; an out-of-range slot returns 0. */
int x1_thinkProcessChk(int slot) {
    if ((unsigned int)(slot - 1) >= THINK_PROCESS_COUNT) {
        return 0;
    }
    return processBuf[slot - 1].image != 0;
}

/* Counts the live processes of kind (0 enemy programs, 1 camera scripts). */
int x1_thinkProcessKindChk(int kind) {
    int count = 0;
    int i;

    for (i = 0; i < THINK_PROCESS_COUNT; i++) {
        if (processBuf[i].image != 0 && processBuf[i].kind == kind) {
            count++;
        }
    }
    return count;
}

/* Runs every live process once. */
int x1_thinkProcessExec(void) {
    int i;

    x1_dataVPadSet(0);
    for (i = 0; i < THINK_PROCESS_COUNT; i++) {
        if (processBuf[i].image != 0) {
            x1_thinkProcessExecSub(&processBuf[i]);
        }
    }
    return 1;
}

/*
 * Runs one process until a command returns a status other than 0. Status 1 deletes the
 * process; statuses other than 2 are printed as errors. A process that runs
 * THINK_COMMAND_LIMIT commands without waiting is ended.
 */
int x1_thinkProcessExecSub(ThinkProcess *proc) {
    int status;
    int count = 0;

    x1_thinkTopSet(proc->image);
    x1_thinkContextSet(proc->context);
    do {
        status = x1_thinkExecSub(proc);
        if (status == 0 && ++count >= THINK_COMMAND_LIMIT) {
            printf("** think: no wait after %d commands at %X\n", count, proc->pc & 0xFFFF);
            status = 1;
        }
    } while (status == 0);
    if (status == 1) {
        x1_thinkProcessDel(proc);
    } else if (status != 2) {
        printf(x1_cmdThinkProcessExecSubErrText, status);
    }
    return 1;
}

/* ---- Battle start, monster sets and camera tables ---- */

/* A field of monster set entry `set`. */
static short monsSetField(int set, size_t field) {
    return thinkLoadIn(&thinkImage, monsSetTop + set * (int)sizeof(MonsTblEntry) + (int)field);
}

/*
 * Takes the think data for the battle, resets the AI work area and the message state, then
 * checks the monster set number and selects the battle stage.
 */
void x1_thinkInit(void) {
    int monsSetNo;
    int mapNo;

    x1_thinkSysInit();
    thinkImageLoad();
    x1_thinkTopSet(&thinkImage);
    monsSetTop = thinkLoadIn(&thinkImage, 0);
    cmdPutFlag = 0;
    msgPosX = 100;
    msgPosY = 240;
    x1_pMsgObj = 0;
    camMode = 0;
    persMode = 3;
    bankMode = 2;
    monsSetNo = x1_monsSetNoGet();
    if (monsSetNo >= x1_thinkMonsTblNumGet() || monsSetNo < 0) {
        printf(x1_cmdMonsSetOverText, monsSetNo);
        x1_monsSetNoSet(0);
    }
    mapNo = monsSetField(x1_monsSetNoGet(), offsetof(MonsTblEntry, mapNo));
    if (mapNo == 0) {
        mapNo = x1_mapNoGet();
    }
    x1_mapNoSet(mapNo);
}

/*
 * Selects the current stage's camera data and resets the table index. The data is read in
 * place, up to the end of the block the stage file was loaded into.
 */
void x1_camInit(void) {
    unsigned char *top = x1_dataMapCameraAdrGet(x1_mapNoGet());
    unsigned char *block = top != 0 ? zmem_block_base(top) : 0;

    camImage.bytes = 0;
    camImage.size = 0;
    if (block != 0) {
        camImage.bytes = top;
        camImage.size = (int)(zmem_block_size(block) - (size_t)(top - block));
    } else if (top != 0) {
        printf("** camInit: camera data outside the game memory\n");
    }
    x1_thinkTopSet(&camImage);
    camSetTop = thinkLoadIn(&camImage, offsetof(CamTopEntry, camTblOffset));
    camTblIdx = 0;
}

/* Counts the monster sets up to the first one with a zero script_offset. */
int x1_thinkMonsTblNumGet(void) {
    int count = 0;

    while (monsSetField(count, offsetof(MonsTblEntry, script_offset)) != 0) {
        count++;
    }
    return count;
}

/* The spawn list of monster set monsSetNo, inside the think data. Null when it is not. */
ThinkMonsEntry *x1_thinkMonsTblGet(int monsSetNo) {
    int at;

    x1_thinkTopSet(&thinkImage);
    at = thinkSpanAt(&thinkImage, monsSetField(monsSetNo, offsetof(MonsTblEntry, script_offset)),
                     (int)sizeof(ThinkSpawnEntry));
    return at < 0 ? 0 : (ThinkMonsEntry *)(thinkImage.bytes + at);
}

/* Counts the camera tables up to the first zero entry. */
int x1_thinkCamTblNumGet(void) {
    int count = 0;

    while (thinkLoadIn(&camImage, camSetTop + count * 2) != 0) {
        count++;
    }
    return count;
}

/* Runs the camera init script when there is one; returns 1 when there is none. */
int x1_camInitExec(void) {
    short script = thinkLoadIn(&camImage, offsetof(CamTopEntry, initScript));

    x1_thinkContextSet(&context[1]);
    if (script != 0) {
        x1_thinkRegSet(THINK_REG_CAMERA_FLAG, x1_cameraFlagGet() & 0xFFFF);
        printf(x1_cmdCamInitText, script);
        return x1_camExec(script);
    }
    return 1;
}

/*
 * Looks up the camera event table of the current camTblIdx for the event's type. On a hit it
 * publishes the event's units as script registers, then runs the entry's camera script.
 * Returns 1 when no entry matches.
 */
int x1_camEventExec(ThinkCamEvent *event) {
    short idx;
    int script = 0;

    x1_thinkTopSet(&camImage);
    idx = thinkLoad(camSetTop + camTblIdx * 2);
    x1_thinkContextSet(&context[1]);
    if (idx == 0) {
        return 1;
    }
    for (;;) {
        short type = thinkLoad(idx);

        if (type == 0) {
            return 1;
        }
        if (type == event->type) {
            script = thinkLoad(idx + 2);
            break;
        }
        idx += 4;
    }
    switch (event->type) {
    case 2:
    case 3:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
    case 20:
        x1_thinkRegSet(THINK_REG_UNIT, x1_unitNoGet(event->unit) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_TARGET, x1_unitNoGet(event->target) & 0xFFFF);
        break;
    case 1:
    case 5:
    case 13:
    case 14:
    case 15:
    case 16:
    case 17:
    case 19:
    case 23:
    case 24:
    case 25: x1_thinkRegSet(THINK_REG_UNIT, x1_unitNoGet(event->unit) & 0xFFFF); break;
    }
    x1_thinkRegSet(THINK_REG_ARG, event->operand.arg);
    x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE0, x1_unitLiveNumGet(0) & 0xFFFF);
    x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE1, x1_unitLiveNumGet(1) & 0xFFFF);
    x1_thinkRegSet(THINK_REG_CAMERA_FLAG, x1_cameraFlagGet() & 0xFFFF);
    printf(x1_cmdCamEventExecText, event->type, script);
    return x1_camExec(script);
}

/* Runs the monster set's init script when there is one; returns 1 when there is none. */
int x1_thinkInitExec(void) {
    short script = monsSetField(x1_monsSetNoGet(), offsetof(MonsTblEntry, initScript));

    x1_thinkContextSet(context);
    if (script != 0) {
        printf(x1_cmdThinkInitText, script);
        x1_run_report_battle_note(X1_BATTLE_NOTE_SCRIPT, 0, X1_BATTLE_SCRIPT_INIT, script, 0);
        return x1_thinkExec(script);
    }
    return 1;
}

/* Runs the monster set's turn-start script with unit as the active unit; returns 1 when there is none. */
int x1_thinkTurnStartExec(BattleUnit *unit) {
    short script = monsSetField(x1_monsSetNoGet(), offsetof(MonsTblEntry, turnStartScript));

    x1_thinkContextSet(context);
    if (script != 0) {
        x1_thinkRegSet(THINK_REG_UNIT, x1_unitNoGet(unit) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE0, x1_unitLiveNumGet(0) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE1, x1_unitLiveNumGet(1) & 0xFFFF);
        printf(x1_cmdThinkTurnStartText, script);
        x1_run_report_battle_note(X1_BATTLE_NOTE_SCRIPT, x1_calcUPGet(unit)->charaId, X1_BATTLE_SCRIPT_TURN_START,
                                  script, x1_unitNoGet(unit));
        return x1_thinkExec(script);
    }
    return 1;
}

/* Runs the monster set's turn-end script with unit as the active unit; returns 1 when there is none. */
int x1_thinkTurnEndExec(BattleUnit *unit) {
    short script = monsSetField(x1_monsSetNoGet(), offsetof(MonsTblEntry, turnEndScript));

    x1_thinkContextSet(context);
    if (script != 0) {
        x1_thinkRegSet(THINK_REG_UNIT, x1_unitNoGet(unit) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE0, x1_unitLiveNumGet(0) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE1, x1_unitLiveNumGet(1) & 0xFFFF);
        printf(x1_cmdThinkTurnEndText, script);
        x1_run_report_battle_note(X1_BATTLE_NOTE_SCRIPT, x1_calcUPGet(unit)->charaId, X1_BATTLE_SCRIPT_TURN_END,
                                  script, x1_unitNoGet(unit));
        return x1_thinkExec(script);
    }
    return 1;
}

/*
 * The attack (field 2) or damage (field 3) script of a unit's spawn entry, which unitCreate
 * keeps in CalcUnitParam.placement. 0 for a unit that has none.
 */
static short unitSpawnScript(BattleUnit *unit, int field) {
    const short *placement = x1_calcUPGet(unit)->placement;

    return placement != 0 ? thinkHalfAt(placement + field) : 0;
}

/* Runs the attack script of unit's spawn entry with unit as the active unit; returns 1 when there is none. */
int x1_thinkUnitAtkExec(BattleUnit *unit) {
    short script = unitSpawnScript(unit, offsetof(ThinkSpawnEntry, script_offset) / 2);

    x1_thinkContextSet(context);
    if (script != 0) {
        pThinkUnit = unit;
        x1_thinkRegSet(THINK_REG_UNIT, x1_unitNoGet(unit) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_COMMAND, 1);
        x1_thinkRegSet(THINK_REG_ARG, 0);
        x1_thinkRegSet(THINK_REG_TARGET, 0);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE0, x1_unitLiveNumGet(0) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE1, x1_unitLiveNumGet(1) & 0xFFFF);
        printf(x1_cmdThinkAtkText, x1_unitNoGet(unit), script);
        x1_run_report_battle_note(X1_BATTLE_NOTE_SCRIPT, x1_calcUPGet(unit)->charaId, X1_BATTLE_SCRIPT_ATTACK,
                                  script, x1_unitNoGet(unit));
        return x1_thinkExec(script);
    }
    return 1;
}

/* Runs the damage script of unit's spawn entry, publishing info's attacker and values as
 * script registers; returns 1 when there is none. */
int x1_thinkUnitDmgExec(BattleUnit *unit, UnitDmgInfo *info) {
    short script = unitSpawnScript(unit, offsetof(ThinkSpawnEntry, dmgScript) / 2);

    x1_thinkContextSet(context);
    if (script != 0) {
        pThinkUnit = unit;
        x1_thinkRegSet(THINK_REG_UNIT, x1_unitNoGet(unit) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_ATTACKER, x1_unitNoGet(info->attacker) & 0xFFFF);
        x1_thinkRegSet(0x8015, info->reg8015);
        x1_thinkRegSet(0x8016, info->reg8016);
        x1_thinkRegSet(0x8017, info->reg8017);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE0, x1_unitLiveNumGet(0) & 0xFFFF);
        x1_thinkRegSet(THINK_REG_LIVE_NUM_SIDE1, x1_unitLiveNumGet(1) & 0xFFFF);
        printf(x1_cmdThinkDmgText, x1_unitNoGet(unit), script);
        x1_run_report_battle_note(X1_BATTLE_NOTE_SCRIPT, x1_calcUPGet(unit)->charaId, X1_BATTLE_SCRIPT_DAMAGE,
                                  script, x1_unitNoGet(unit));
        return x1_thinkExec(script);
    }
    return 1;
}

/* Queues a process that runs scriptOffset of the think data in the current context. Always returns 1. */
int x1_thinkExec(short scriptOffset) {
    ThinkProcess proc;

    memset(&proc, 0, sizeof(proc));
    proc.image = &thinkImage;
    proc.pc = scriptOffset;
    proc.context = pContext;
    proc.kind = 0;
    x1_thinkProcessAdd(&proc);
    return 1;
}

/* Queues a camera process for scriptOffset while the camera flag is set. Always returns 1. */
int x1_camExec(short scriptOffset) {
    ThinkProcess proc;

    if (x1_cameraFlagGet() != 0) {
        memset(&proc, 0, sizeof(proc));
        proc.image = &camImage;
        x1_run_report_battle_note(X1_BATTLE_NOTE_SCRIPT, 0, X1_BATTLE_SCRIPT_CAMERA, scriptOffset, 0);
        proc.pc = scriptOffset;
        proc.context = pContext;
        proc.kind = 1;
        x1_thinkProcessAdd(&proc);
    }
    return 1;
}

/* Returns 1 when no enemy program is running. */
int x1_thinkExecChk(void) {
    return x1_thinkProcessKindChk(0) == 0;
}

/* ---- The interpreter ---- */

static const ThinkCommandHandler cmdTbl[THINK_COMMAND_COUNT];

/*
 * Runs one command of a process. The handler returns 2 to wait, which rewinds the program
 * counter and sets waitActive. Any other result clears waitActive and, when cmdPutFlag is
 * 1, prints the executed command. An unknown command ends the process.
 */
int x1_thinkExecSub(ThinkProcess *proc) {
    int command;
    short startPc;
    int result;

    command = thinkLoad(proc->pc);
    if ((unsigned int)command < THINK_COMMAND_COUNT && cmdTbl[command] != 0) {
        startPc = proc->pc;
        proc->pc += 2;
        result = cmdTbl[command](proc);
        if (result == 2) {
            proc->pc = startPc;
            proc->waitActive = 1;
        } else {
            if (cmdPutFlag == 1) {
                x1_debugThinkPrint(command, startPc, proc->pc);
            }
            proc->waitActive = 0;
        }
    } else {
        printf(x1_cmdErrText, command);
        result = 1;
    }
    return result;
}

/* Returns 1 when operand has the register flag; otherwise prints an error and returns 0. */
int x1_regChk(int operand, int pc) {
    unsigned short reg = operand;

    (void)pc;
    if (!(reg & THINK_OPERAND_IS_REG)) {
        printf(x1_cmdRegErrText, reg);
        return 0;
    }
    return 1;
}

/* The register operand at pc. */
short x1_thinkRegNo(short pc) {
    short reg = thinkLoad(pc);

    x1_regChk(reg & 0xFFFF, pc);
    return reg;
}

/* Keeps the low 15 bits of value, sign-extended from bit 14. */
int x1_thinkValSet(int value) {
    value &= THINK_VALUE_MASK;
    if (value & 0x4000) {
        value |= ~THINK_VALUE_MASK;
    }
    return value;
}

/* The register of a register operand. A register number beyond the context's registers is
 * refused with a message. */
static short *thinkRegister(unsigned short reg) {
    int index = reg & THINK_REG_INDEX_MASK;

    if (pContext == 0 || index >= THINK_REGISTER_COUNT) {
        thinkAccessErrors++;
        printf(x1_cmdRegErrText, reg);
        return 0;
    }
    return &pContext->reg[index];
}

/* Returns the value of a register operand, following an offset into the data when
 * THINK_REG_INDIRECT is set. */
short x1_thinkRegGet(int regIndex) {
    unsigned short reg = regIndex;
    short *slot = thinkRegister(reg);
    int value;

    if (slot == 0) {
        return 0;
    }
    value = *slot;
    if (reg & THINK_REG_INDIRECT) {
        value = thinkLoad(value);
    }
    return (short)x1_thinkValSet((short)value);
}

/* Stores value in a register operand, writing into the data when THINK_REG_INDIRECT is set. */
void x1_thinkRegSet(int regOperand, int value) {
    unsigned short reg = regOperand;
    unsigned short regValue = value & THINK_VALUE_MASK;
    short *slot = thinkRegister(reg);

    if (slot == 0) {
        return;
    }
    if (reg & THINK_REG_INDIRECT) {
        thinkStore(*slot, regValue);
    } else {
        *slot = regValue;
    }
}

/* The value of the register operand at pc. */
short x1_cmdReg(short pc) {
    unsigned short reg = thinkLoad(pc);

    x1_regChk(reg, pc);
    return x1_thinkRegGet(reg);
}

/* Reads the operand at pc: a register reference (bit 0x8000) goes through cmdReg, otherwise
 * the literal is returned. */
short x1_cmdNum(short pc) {
    short value = thinkLoad(pc);

    if (value & THINK_OPERAND_IS_REG) {
        return x1_cmdReg(pc);
    }
    return (short)x1_thinkValSet(value);
}

/* Reads the next operand and advances the program counter past it. */
static int cmdOperand(ThinkProcess *proc) {
    int value = x1_cmdNum(proc->pc);

    proc->pc += 2;
    return value;
}

/* Reads the next register operand and advances the program counter past it. */
static int cmdRegOperand(ThinkProcess *proc) {
    int reg = x1_thinkRegNo(proc->pc);

    proc->pc += 2;
    return reg & 0xFFFF;
}

/* A unit of the unit table, with a message when there is none. */
static BattleUnit *cmdUnit(int unitNo) {
    BattleUnit *unit = x1_unitPtrGet(unitNo);

    if (unit == 0) {
        printf(x1_cmdUnitNoErrText, unitNo);
    }
    return unit;
}

/*
 * A unit as a word of a unit command list: its unit reference (x1_unitRefGet), which the
 * command code turns back into the unit. The original stored the unit's address in the int
 * word.
 */
static int cmdUnitWord(BattleUnit *unit) {
    return x1_unitRefGet(unit);
}

/* ---- Flow ---- */

int x1_cmdExit(void) {
    return 1;
}

int x1_cmdGo(ThinkProcess *proc) {
    proc->pc = x1_cmdNum(proc->pc);
    return 0;
}

/* Pushes the return address and jumps to the operand; fails when the return stack is full. */
int x1_cmdGosub(ThinkProcess *proc) {
    ThinkContext *ctx = pContext;

    if (ctx->returnDepth < THINK_RETURN_STACK_SIZE) {
        ctx->returnStack[ctx->returnDepth++] = proc->pc + 2;
    } else {
        printf(x1_cmdGOSUBStackErrText);
        return 1;
    }
    proc->pc = x1_cmdNum(proc->pc);
    return 0;
}

/* Pops a return address into the program counter; fails when the return stack is empty. */
int x1_cmdReturn(ThinkProcess *proc) {
    ThinkContext *ctx = pContext;

    if (ctx->returnDepth > 0) {
        proc->pc = ctx->returnStack[--ctx->returnDepth];
    } else {
        printf(x1_cmdRETURNStackErrText);
        return 1;
    }
    return 0;
}

/*
 * Conditional branch: compares the left and right operands by relation (0 ==, 1 !=, 2 >,
 * 3 >=, 4 <, 5 <=) and jumps to the following operand when it holds, otherwise skips it.
 */
int x1_cmdBra(ThinkProcess *proc) {
    int left = cmdOperand(proc);
    int relation = cmdOperand(proc);
    int right = cmdOperand(proc);
    int branch = 0;

    switch (relation) {
    case 0: branch = left == right; break;
    case 1: branch = left != right; break;
    case 2: branch = left > right; break;
    case 3: branch = left >= right; break;
    case 4: branch = left < right; break;
    case 5: branch = left <= right; break;
    }
    if (branch) {
        proc->pc = x1_cmdNum(proc->pc);
    } else {
        proc->pc += 2;
    }
    return 0;
}

/* Jumps to entry index of the table of targets after count; fails when index is greater than count. */
int x1_cmdOngo(ThinkProcess *proc) {
    int index = cmdOperand(proc);
    int count = cmdOperand(proc);

    if (count < index) {
        printf(x1_cmdONGOErrText);
        return 1;
    }
    proc->pc = x1_cmdNum(proc->pc + index * 2);
    return 0;
}

/* Like cmdOngo, but pushes the address after the table first; fails when the index is out
 * of range or the return stack is full. */
int x1_cmdOngosub(ThinkProcess *proc) {
    int index = cmdOperand(proc);
    int count = cmdOperand(proc);
    ThinkContext *ctx;

    if (count < index) {
        printf(x1_cmdONGOSUBErrText);
        return 1;
    }
    ctx = pContext;
    if (ctx->returnDepth < THINK_RETURN_STACK_SIZE) {
        ctx->returnStack[ctx->returnDepth++] = proc->pc + count * 2;
    } else {
        printf(x1_cmdONGOSUBStackErrText);
        return 1;
    }
    proc->pc = x1_cmdNum(proc->pc + index * 2);
    return 0;
}

/* ---- Registers ---- */

int x1_cmdRset(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int value = cmdOperand(proc) & 0xFFFF;

    x1_thinkRegSet(regNo, value);
    return 0;
}

/* Operation codes of cmdRmath1 (the command number itself). */
enum Rmath1Op {
    RMATH1_INCREMENT = 8,   /* Register + 1 */
    RMATH1_DECREMENT = 9,   /* Register - 1 */
    RMATH1_COMPLEMENT = 18, /* Bitwise NOT of the register */
    RMATH1_NEGATE = 19      /* Two's complement negation */
};

/* Applies the unary operation of the command number to a register. */
int x1_cmdRmath1(ThinkProcess *proc) {
    int opIndex = thinkLoad(proc->pc - 2);
    int regNo = cmdRegOperand(proc);
    int regValue = x1_thinkRegGet(regNo);
    short result;

    switch (opIndex) {
    case RMATH1_INCREMENT: result = regValue + 1; break;
    case RMATH1_DECREMENT: result = regValue - 1; break;
    case RMATH1_COMPLEMENT: result = ~(unsigned short)regValue; break;
    case RMATH1_NEGATE: result = ~(unsigned short)regValue + 1; break;
    default: printf(x1_cmdRmath1ErrText); return 1;
    }
    x1_thinkRegSet(regNo, result & 0xFFFF);
    return 0;
}

/*
 * Combines a register with the following operand by the operation of the command number,
 * truncated to a halfword. Command 20 takes a random value up to the operand. A division by
 * zero gives 0.
 */
int x1_cmdRmath2(ThinkProcess *proc) {
    short op = thinkLoad(proc->pc - 2);
    int regNo = cmdRegOperand(proc);
    int n = cmdOperand(proc);
    int v = x1_thinkRegGet(regNo);

    switch (op) {
    case 10: n = (short)(v + n); break;
    case 11: n = (short)(v - n); break;
    case 12: n = (short)(v * n); break;
    case 13: n = n != 0 ? (short)(v / n) : 0; break;
    case 14: n = n != 0 ? (short)(v % n) : 0; break;
    case 15: n = (short)(v & n); break;
    case 16: n = (short)(v | n); break;
    case 17: n = (short)(v ^ n); break;
    case 20: n = (short)x1_rnd(n); break;
    default: printf(x1_cmdRmath2ErrText); return 1;
    }
    x1_thinkRegSet(regNo, n & 0xFFFF);
    return 0;
}

int x1_cmdRpush(ThinkProcess *proc) {
    int value = cmdOperand(proc);
    ThinkContext *ctx = pContext;

    if (ctx->valueDepth < THINK_VALUE_STACK_SIZE) {
        ctx->valueStack[ctx->valueDepth++] = value;
    } else {
        printf(x1_cmdRPUSHStackErrText);
        return 1;
    }
    return 0;
}

int x1_cmdRpop(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    ThinkContext *ctx = pContext;
    short value;

    if (ctx->valueDepth > 0) {
        value = ctx->valueStack[--ctx->valueDepth];
    } else {
        printf(x1_cmdRPOPStackErrText);
        return 1;
    }
    x1_thinkRegSet(regNo, value & 0xFFFF);
    return 0;
}

/* TBLGET <register> <table> <entry>: loads one halfword of a data table into the register. */
int x1_cmdTblget(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int base = cmdOperand(proc);
    int index = cmdOperand(proc);

    x1_thinkRegSet(regNo, (unsigned short)thinkLoad(base + index * 2));
    return 0;
}

/* TBLSET <register> <table> <entry>: stores the register's value into one halfword of a data table. */
int x1_cmdTblset(ThinkProcess *proc) {
    int regOperand = cmdRegOperand(proc);
    int tableOffset = cmdOperand(proc);
    int entry = cmdOperand(proc);

    thinkStore(tableOffset + entry * 2, x1_thinkRegGet(regOperand));
    return 0;
}

int x1_cmdRput(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);

    if (regNo & THINK_REG_INDIRECT) {
        printf(x1_cmdJpText);
    }
    printf(x1_cmdRText, regNo & THINK_REG_INDEX_MASK, x1_thinkRegGet(regNo));
    return 0;
}

/* Prints the string at the program counter and skips it, including its padding to an even length. */
int x1_cmdPrint(ThinkProcess *proc) {
    int programBytes;
    const char *text = thinkString(proc->pc, &programBytes);

    if (text == 0) {
        return 1;
    }
    printf(x1_cmdJpText2, text);
    proc->pc += programBytes;
    return 0;
}

/* Prints count halfwords of the data starting at addr, eight per line, framed by a header and a footer. */
int x1_cmdMemdump(ThinkProcess *proc) {
    int addr = cmdOperand(proc);
    int count = cmdOperand(proc);
    int i;

    printf(x1_cmdMemDumpText);
    printf(x1_cmdJpText3, addr);
    for (i = 0; i < count; i++) {
        printf(x1_cmdJpText4, thinkLoad(addr + i * 2) & 0xFFFF);
        if (i % 8 == 7) {
            printf(x1_cmdJpText5, addr + i * 2 + 2);
        }
    }
    printf(x1_cmdJpText6);
    printf(x1_cmdJpText7);
    return 0;
}

int x1_cmdCmdputon(void) {
    cmdPutFlag = 1;
    return 0;
}

int x1_cmdCmdputoff(void) {
    cmdPutFlag = 0;
    return 0;
}

/* ---- Messages ---- */

/* Sets the message window position from two operands. */
int x1_cmdMsgPos(ThinkProcess *proc) {
    msgPosX = cmdOperand(proc);
    msgPosY = cmdOperand(proc);
    return 0;
}

/*
 * Shows the string at the program counter at the message position. A nonzero operand after
 * the string shows it for that many frames, 0 until its last page is read.
 */
int x1_cmdMsg(ThinkProcess *proc) {
    int programBytes;
    const char *text = thinkString(proc->pc, &programBytes);
    int n;

    if (text == 0) {
        return 1;
    }
    proc->pc = (unsigned short)proc->pc + programBytes;
    n = x1_cmdNum(proc->pc);
    proc->pc = (unsigned short)proc->pc + 2;
    if (n != 0) {
        x1_battleMsgPut(msgPosX, msgPosY, text, n);
    } else {
        x1_battleMsgPut2(msgPosX, msgPosY, text);
    }
    return 0;
}

int x1_battleMsgEndChk(void) {
    return x1_pMsgObj == 0;
}

/* The parameter records of eBattleWinOpen2 and eBattleWinOpen4 (src/main/e_battle_win_open.c). */
typedef struct BattleMsgOpen2Params {
    int x;
    int y;
    int style;
    int width;
    const char *text;
    const char *title;
} BattleMsgOpen2Params;

typedef struct BattleMsgOpen4Params {
    int x;
    int y;
    int style;
    const char *title;
    const char *text;
} BattleMsgOpen4Params;

extern void x1_eBattleWinOpen2(BattleMsgOpen2Params *params);
extern void x1_eBattleWinOpen4(BattleMsgOpen4Params *params);

/* The message window's style word. */
#define BATTLE_MSG_STYLE 0x00FFFFFD

static int msgObjTask(XglTaskPrefix *task) {
    x1_msgObj((MessageTask *)task);
    return 0;
}

static int msgObj2Task(XglTaskPrefix *task) {
    x1_msgObj2((MessageTask *)task);
    return 0;
}

/* A battle message window is up: the logic draws it, once per logic frame. */
int x1_battleMsgOpenChk(void) {
    return x1_pMsgObj != 0;
}

/* Opens a timed battle message window for frames frames and records its task in pMsgObj. */
void x1_battleMsgPut(int x, int y, const char *text, int frames) {
    BattleMsgOpen2Params params;
    MessageTask *task = (MessageTask *)x1_objEntryPure(msgObjTask);

    x1_run_report_battle_event(X1_BATTLE_EVENT_MESSAGE, 0, 0, text);
    if (task != 0) {
        task->remaining_frames = frames;
    }
    params.x = x;
    params.y = y;
    params.style = BATTLE_MSG_STYLE;
    params.text = text;
    params.width = 0x138;
    params.title = 0;
    x1_eBattleWinOpen2(&params);
    x1_pMsgObj = task;
}

/* Message task step: counts remaining_frames down, redrawing the window until it reaches
 * zero, then closes it and frees the task. */
void x1_msgObj(MessageTask *task) {
    task->remaining_frames--;
    if (task->remaining_frames != 0) {
        x1_eBattleWinMain2();
    } else {
        x1_eBattleWinClose2();
        x1_objRemovePure(&task->task);
        x1_pMsgObj = 0;
    }
}

/* Opens a battle message window with no timer; msgObj2 closes it once its last page is read. */
void x1_battleMsgPut2(int x, int y, const char *text) {
    BattleMsgOpen4Params params;
    MessageTask *task = (MessageTask *)x1_objEntryPure(msgObj2Task);

    x1_run_report_battle_event(X1_BATTLE_EVENT_MESSAGE, 0, 0, text);
    params.x = x;
    params.y = y;
    params.style = BATTLE_MSG_STYLE;
    params.text = text;
    params.title = 0;
    x1_eBattleWinOpen4(&params);
    x1_pMsgObj = task;
}

/* Message task step of battleMsgPut2: closes the window and frees the task once
 * eBattleWinPageCheck4 returns nonzero, otherwise redraws it. */
void x1_msgObj2(MessageTask *task) {
    if (x1_eBattleWinPageCheck4() != 0) {
        x1_eBattleWinClose4();
        x1_objRemovePure(&task->task);
        x1_pMsgObj = 0;
    } else {
        x1_eBattleWinMain4();
    }
}

/*
 * The battle's message windows keep their records in the end work area (eBattleWinInit takes
 * it through MenuWorkEndGet), and so does the settlement screen. SeisanInit clears the area
 * and lays its own records over the windows' while a timed message whose frames have not run
 * out (an enemy that flees as the last one, battle 76.2) is still a task: the original then
 * drew that window from the settlement's records, which on the host held a text address and a
 * callback of no meaning and stopped the program. The port ends such a message when the
 * settlement starts: its window is closed and its task removed. Reported once.
 */
void x1_battleMsgEnd(void) {
    static int reported;
    MessageTask *task = x1_pMsgObj;

    if (task == 0) {
        return;
    }
    if (!reported) {
        reported = 1;
        X1_ORIGINAL_DEFECT(B14,
                           "resultProcInit: a battle message is still open when the settlement takes its work area");
    }
    if (task->task.task.callback == msgObj2Task) {
        x1_eBattleWinClose4();
    } else {
        x1_eBattleWinClose2();
    }
    x1_objRemovePure(&task->task);
    x1_pMsgObj = 0;
}

/* ---- Enemy actions ---- */

/* Runs cmdThinksetSub, then ends the acting unit's turn (command 8). */
int x1_cmdThinkset(ThinkProcess *proc) {
    int commandList[8] = {0};
    int result = x1_cmdThinksetSub(proc);

    commandList[0] = 8;
    x1_unitCmdListSet(pThinkUnit, commandList);
    return result;
}

void x1_cmdThinkset2(ThinkProcess *proc) {
    x1_cmdThinksetSub(proc);
}

/*
 * Turns the registers THINK_REG_COMMAND, THINK_REG_ARG and THINK_REG_TARGET (the target unit)
 * into a command for the acting unit: 1 a normal technique of slot ARG, 2 the ether of slot
 * ARG, 3 an item, 4 defence, 6 a move to a position, 7 a command 0xD with ARG, 8 an escape.
 * An unknown command prints an error and does nothing.
 */
int x1_cmdThinksetSub(ThinkProcess *proc) {
    int list[8] = {0};
    int cmd = x1_thinkRegGet(THINK_REG_COMMAND);
    int arg = x1_thinkRegGet(THINK_REG_ARG);
    int tgt = x1_thinkRegGet(THINK_REG_TARGET);
    BattleUnit *unit = x1_unitPtrGet(tgt);
    CalcUnitParam *param = x1_calcUPGet(pThinkUnit);
    short id;

    (void)proc;
    if (unit == 0) {
        printf(x1_cmdTHINKSETErrTgtText, tgt);
        unit = x1_unitPtrGet(0);
    }
    switch (cmd) {
    case 1: {
        short tec = (unsigned int)arg < CALC_NORMAL_TECHNIQUE_COUNT ? param->normalTechniqueId[arg] : 0;

        if (tec != 0) {
            list[0] = 1;
            list[1] = tec;
            list[2] = cmdUnitWord(unit);
            list[3] = -1;
            x1_unitCmdListSet(pThinkUnit, list);
        } else {
            printf(x1_cmdThinkSetErrNormText, arg);
        }
    } break;
    case 2:
        if (x1_calcStatGet(pThinkUnit, 1, 0x1000) != 0) {
            printf(x1_cmdThinkSetEtherLOSTText, arg);
        } else {
            id = (unsigned int)arg < sizeof(param->etherId) / sizeof(param->etherId[0]) ? param->etherId[arg] : 0;
            if (id != 0) {
                list[0] = 2;
                list[1] = x1_dataEthGet(id)->tecId;
                list[2] = cmdUnitWord(unit);
                list[3] = id;
                x1_unitCmdListSet(pThinkUnit, list);
            } else {
                printf(x1_cmdThinkSetErrEtherText, arg);
            }
        }
        break;
    case 3:
        list[0] = 3;
        list[1] = 0;
        list[2] = cmdUnitWord(unit);
        list[3] = arg;
        x1_unitCmdListSet(pThinkUnit, list);
        break;
    case 4:
        list[0] = 4;
        x1_unitCmdListSet(pThinkUnit, list);
        break;
    case 6:
        if ((unsigned short)(arg - 10) < 0x1A) {
            list[0] = 6;
            list[1] = -arg;
            x1_unitCmdListSet(pThinkUnit, list);
        }
        break;
    case 7:
        list[0] = 0xD;
        list[1] = arg;
        list[2] = 0;
        x1_unitCmdListSet(pThinkUnit, list);
        break;
    case 8:
        list[0] = 0x2E;
        x1_unitCmdListSet(pThinkUnit, list);
        break;
    default: printf(x1_cmdTHINKSETErrCmdText, cmd);
    case 0: break;
    }
    return 0;
}

/* Returns the unit named by register reg; THINK_UNIT_SELF stands for the acting unit. */
BattleUnit *x1_thinkUnitPtrGetReg(int reg) {
    int unitNo = x1_thinkRegGet(reg & 0xFFFF);

    if (unitNo == THINK_UNIT_SELF) {
        unitNo = x1_unitNoGet(pThinkUnit);
    }
    return x1_unitPtrGet(unitNo);
}

/* Boosts the unit in THINK_REG_UNIT when calcBoostChk allows it. */
int x1_cmdCounterBoost(void) {
    BattleUnit *unit = x1_thinkUnitPtrGetReg(THINK_REG_UNIT);

    if (unit != 0 && x1_calcBoostChk(unit, 0) != 0) {
        x1_calcBoost(unit, 0);
        printf(x1_cmdCOUNTERBOOSTCHRText, x1_calcUPGet(unit)->charaId);
    }
    return 0;
}

/* Stores in the register whether the unit's actor flags hold any bit of the mask. */
int x1_cmdStatChk(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int mask = cmdOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));

    x1_thinkRegSet(regNo, unit != 0 && (unit->work->flags & mask) != 0);
    return 0;
}

int x1_cmdLineChk(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));

    x1_thinkRegSet(regNo, unit != 0 && x1_calcLineChk(unit) != 0);
    return 0;
}

int x1_cmdUnitparaGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int category = cmdOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));

    x1_thinkRegSet(regNo, unit != 0 ? x1_cmdUnitpara(unit, category, 0, 0) & 0xFFFF : 0);
    return 0;
}

int x1_cmdUnitparaSet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int category = cmdOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));

    if (unit != 0) {
        x1_cmdUnitpara(unit, category, x1_thinkRegGet(regNo) & THINK_VALUE_MASK, 1);
    }
    return 0;
}

/* Reads (mode 0) or writes (mode 1) the unit parameter of category; returns the value before. */
int x1_cmdUnitpara(BattleUnit *unit, int category, int value, int mode) {
    short size;
    void *field = x1_cmdUnitparaSub(unit, category, &size);
    int result;

    if (field == 0) {
        return 0;
    }
    if (size == 1) {
        result = *(signed char *)field;
        if (mode == 1) {
            *(signed char *)field = (signed char)value;
        }
    } else {
        result = *(short *)field;
        if (mode == 1) {
            *(short *)field = (short)value;
        }
    }
    return result;
}

/*
 * The unit parameter of category in the unit's CalcUnitParam, with its width in *size (1 or
 * 2 bytes). Category 0 to 26 selects the field; any other prints an error and returns null.
 */
void *x1_cmdUnitparaSub(BattleUnit *unit, short category, short *size) {
    CalcUnitParam *up = x1_calcUPGet(unit);

    *size = 2;
    switch (category) {
    case 0: return &up->maxHp;
    case 1: return &up->maxEp;
    case 2: return &up->baseAtk;
    case 3: return &up->phyDefense;
    case 4: return &up->magAttack;
    case 5: return &up->magDefense;
    case 10: return &up->coliMove;
    case 11: return &up->coliTarget;
    case 16: return &up->conditions;
    case 17: return &up->specDef;
    case 18: return &up->flags;
    case 19: return &up->unmodeled_1e[0]; /* +0x1E */
    case 20: return &up->currentHp;
    case 21: return &up->currentEp;
    case 22: return &up->charaId;
    case 23: return &up->posId;
    }
    *size = 1;
    switch (category) {
    case 6: return &up->hitStat;
    case 7: return &up->evadeStat;
    case 8: return &up->agility;
    case 9: return &up->moveKindId;
    case 12: return &up->level;
    case 13: return &up->sizeClass;
    case 14: return &up->counterRate;
    case 15: return &up->unmodeled_17[0]; /* +0x17 */
    case 24: return &up->dblActKind;
    case 25: return &up->unmodeled_1e[2]; /* +0x20 */
    case 26: return &up->bcValue;
    }
    printf(x1_cmdUNITPARAErrText, category);
    return 0;
}

/* Writes the numbers of the living units of a side into the data from outStart, and their
 * count into the register. */
int x1_cmdUnittbl(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int adr = cmdOperand(proc);
    int side = cmdOperand(proc);
    BattleUnit **table;
    int count = x1_unitTblGet(side, &table);
    short successCount = 0;
    int i;

    for (i = 0; i < count; i++) {
        if (table[i] != 0 && !(table[i]->work->flags & ACTOR_FLAG_DEAD)) {
            thinkStore(adr, x1_unitNoGet(table[i]));
            adr += 2;
            successCount++;
        }
    }
    x1_thinkRegSet(regNo, successCount & 0xFFFF);
    return 0;
}

/*
 * Creates a unit from the spawn entry at the first operand. It gathers the position ids from
 * start to hi that no enemy occupies, picks one at random for the new unit (the entry's posId
 * takes it), and queues two commands on it: 0x2A with the load count, then 0x25 with a
 * random argument below 8. The register receives the new unit's number, or -1 when no id is
 * free or the unit cannot be created.
 */
int x1_cmdUnitCreate(ThinkProcess *proc) {
    int list[8] = {0};
    BattleUnit **tbl;
    int regNo = cmdRegOperand(proc);
    short adr = cmdOperand(proc);
    int lo = cmdOperand(proc);
    int hi = cmdOperand(proc);
    int n = x1_unitTblGet(1, &tbl);
    int cnt = 0;
    int val = -1;
    int i;

    for (; lo <= hi; lo++) {
        int found = 0;

        for (i = 0; i < n; i++) {
            if (tbl[i] != 0) {
                int posId = x1_calcUPGet(tbl[i])->posId;

                if ((posId < 0 ? -posId : posId) == lo) {
                    found = 1;
                    break;
                }
            }
        }
        if (!found && cnt < (int)(sizeof(posTbl) / sizeof(posTbl[0]))) {
            posTbl[cnt++] = lo;
        }
    }
    if (cnt > 0) {
        int at = thinkSpanAt(pDataTop, adr, (int)sizeof(ThinkSpawnEntry));

        if (at >= 0) {
            short *pl = (short *)(pDataTop->bytes + at);
            int sync;
            BattleUnit *unit;

            thinkStore(adr + 2, posTbl[x1_rnd(cnt - 1)]);
            sync = x1_dataCdSync();
            unit = x1_unitEnCreate(pl);
            if (unit != 0) {
                list[0] = 0x2A;
                list[1] = sync;
                x1_unitCmdListSet(unit, list);
                list[0] = 0x25;
                list[1] = x1_rnd(8);
                x1_unitCmdListSet(unit, list);
                val = (short)x1_unitNoGet(unit);
            }
        }
    }
    x1_thinkRegSet(regNo, val & 0xFFFF);
    return 0;
}

/* Queues a 0x2B command (position id, target number) and a 0x25 command on the unit in
 * THINK_REG_UNIT; stores 1 when that unit exists. */
int x1_cmdUnitChange(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int targetNo = cmdOperand(proc);
    BattleUnit *unit = x1_thinkUnitPtrGetReg(THINK_REG_UNIT);
    int commandList[8] = {0};
    int changed = 0;

    if (unit != 0) {
        int posId = x1_calcUPGet(unit)->posId;

        commandList[0] = 0x2B;
        commandList[1] = posId < 0 ? -posId : posId;
        commandList[2] = targetNo;
        x1_unitCmdListSet(unit, commandList);
        commandList[0] = 0x25;
        commandList[1] = 0;
        x1_unitCmdListSet(unit, commandList);
        changed = 1;
    }
    x1_thinkRegSet(regNo, changed);
    return 0;
}

/*
 * Builds the attack table at the data offset outStart: for each of the first tecCount normal
 * techniques of the unit in THINK_REG_UNIT, every living target that calcAtkChk accepts adds
 * a (technique slot, unit number) pair after entry 0, which receives the pair count (also
 * stored in the register).
 */
int x1_cmdAtktbl(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    short outStart = cmdOperand(proc);
    int tecCount = cmdOperand(proc);
    BattleUnit *unit = x1_thinkUnitPtrGetReg(THINK_REG_UNIT);
    BattleUnit **table;
    short entry = 1;
    int slot;
    int i;

    for (slot = 0; unit != 0 && slot < tecCount && slot < CALC_NORMAL_TECHNIQUE_COUNT; slot++) {
        short tec = x1_calcUPGet(unit)->normalTechniqueId[slot];
        int targetCount;

        if (tec == 0) {
            continue;
        }
        targetCount = x1_unitTblGet(x1_calcTrg2PE(unit, x1_dataTecGet(tec)->attr), &table);
        for (i = 0; i < targetCount; i++) {
            if (table[i] != 0 && !(table[i]->work->flags & ACTOR_FLAG_DEAD) && x1_calcAtkChk(unit, table[i], tec)) {
                thinkStore(outStart + entry * 2, slot);
                entry++;
                thinkStore(outStart + entry * 2, x1_unitNoGet(table[i]));
                entry++;
            }
        }
    }
    entry = (entry - 1) / 2;
    x1_thinkRegSet(regNo, entry & 0xFFFF);
    thinkStore(outStart, entry);
    return 0;
}

/*
 * Copies pair idx of the attack table at base into registers THINK_REG_ARG and
 * THINK_REG_TARGET. An index at or past the table's count prints an error and takes pair 0.
 */
int x1_cmdAtkset(ThinkProcess *proc) {
    short base = cmdOperand(proc);
    int idx = cmdOperand(proc);
    short max = thinkLoad(base);
    int off;

    if (idx >= max) {
        printf(x1_cmdATKSETOVERText, idx, max);
        idx = 0;
    }
    /* The index is taken as a 15-bit signed value before it is scaled. */
    off = base + ((idx << 17) >> 15);
    x1_thinkRegSet(THINK_REG_ARG, (unsigned short)thinkLoad(off + 2));
    x1_thinkRegSet(THINK_REG_TARGET, (unsigned short)thinkLoad(off + 4));
    return 0;
}

void x1_cmdAtktblSort(ThinkProcess *proc) {
    proc->sortMode = 0;
    x1_cmdAtktblSortSub(proc);
}

void x1_cmdAtktblSortRev(ThinkProcess *proc) {
    proc->sortMode = 1;
    x1_cmdAtktblSortSub(proc);
}

/*
 * Sorts the pairs of the attack table at the first operand by the unit parameter the second
 * operand selects: cmdAtktblSort puts the largest value first, cmdAtktblSortRev the smallest.
 * Each pass swaps pair j into slot i whenever it beats the current best.
 */
int x1_cmdAtktblSortSub(ThinkProcess *proc) {
    short tableStart = cmdOperand(proc);
    short category = cmdOperand(proc);
    int count = thinkLoad(tableStart);
    int best = 0;
    int i;
    int j;

    tableStart += 2;
    for (i = 0; i < count - 1; i++) {
        for (j = i; j < count; j++) {
            BattleUnit *unit = cmdUnit(thinkLoad(tableStart + j * 4 + 2));
            int value = unit != 0 ? x1_cmdUnitpara(unit, category, 0, 0) : 0;

            if (i == j) {
                best = value;
            }
            if ((proc->sortMode == 0 && best < value) || (proc->sortMode == 1 && value < best)) {
                short jSlot = thinkLoad(tableStart + j * 4);
                short iSlot = thinkLoad(tableStart + i * 4);
                short jUnit;
                short iUnit;

                thinkStore(tableStart + j * 4, iSlot);
                thinkStore(tableStart + i * 4, jSlot);
                jUnit = thinkLoad(tableStart + j * 4 + 2);
                iUnit = thinkLoad(tableStart + i * 4 + 2);
                thinkStore(tableStart + j * 4 + 2, iUnit);
                thinkStore(tableStart + i * 4 + 2, jUnit);
                best = value;
            }
        }
    }
    return 0;
}

/*
 * Runs the program at the third operand once per pair of the attack table at the first
 * operand, with the unit number in THINK_REG_UNIT and the technique slot in THINK_REG_ARG,
 * and copies every pair the program accepts (THINK_REG_ACCEPT nonzero) into the table at the
 * second operand, whose entry 0 receives the accepted count (also stored in the register).
 * The program counter and both registers are restored afterwards.
 */
int x1_cmdAtktblSearch(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    short srcTable = cmdOperand(proc);
    short outStart = cmdOperand(proc);
    short script = cmdOperand(proc);
    int savedUnitReg = x1_thinkRegGet(THINK_REG_UNIT);
    int savedSlotReg = x1_thinkRegGet(THINK_REG_ARG);
    int count = thinkLoad(srcTable);
    short savedPc = proc->pc;
    int entry = 1;
    int i;

    srcTable += 2;
    for (i = 0; i < count; i++) {
        short slot = thinkLoad(srcTable + i * 4);
        short unitNo = thinkLoad(srcTable + i * 4 + 2);
        int steps = 0;

        x1_thinkRegSet(THINK_REG_UNIT, unitNo & 0xFFFF);
        x1_thinkRegSet(THINK_REG_ARG, slot & 0xFFFF);
        proc->pc = script;
        while (x1_thinkExecSub(proc) == 0 && ++steps < THINK_COMMAND_LIMIT) {
        }
        if (x1_thinkRegGet(THINK_REG_ACCEPT) != 0) {
            thinkStore(outStart + entry * 2, slot);
            entry++;
            thinkStore(outStart + entry * 2, unitNo);
            entry++;
        }
    }
    proc->pc = savedPc;
    x1_thinkRegSet(THINK_REG_ARG, savedSlotReg & 0xFFFF);
    x1_thinkRegSet(THINK_REG_UNIT, savedUnitReg & 0xFFFF);
    entry = (entry - 1) / 2;
    x1_thinkRegSet(regNo, entry & 0xFFFF);
    thinkStore(outStart, entry);
    return 0;
}

int x1_cmdTecparaGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int category = cmdOperand(proc);
    int tecId = cmdOperand(proc);

    x1_thinkRegSet(regNo, x1_cmdTecpara(x1_dataTecGet(tecId), category) & 0xFFFF);
    return 0;
}

int x1_cmdTecpara(TecRecord *tecRecord, int category) {
    short valueType;
    const unsigned char *field = x1_cmdTecparaSub(tecRecord, category, &valueType);

    if (field == 0) {
        return 0;
    }
    if (valueType == 1) {
        return field[0];
    }
    return (short)(field[0] | (field[1] << 8));
}

/*
 * The technique parameter of category inside a technique record of the battle data, with
 * its width in *valueType (1 or 2 bytes). Categories 0 to 9 select the field; any other
 * prints an error and returns null.
 */
const unsigned char *x1_cmdTecparaSub(TecRecord *tecRecord, short category, short *valueType) {
    static const unsigned char offset[10] = {0, 2, 4, 5, 12, 13, 14, 16, 17, 18};
    static const unsigned char width[10] = {1, 2, 1, 1, 1, 1, 2, 1, 1, 2};

    if (tecRecord == 0 || (unsigned short)category >= 10) {
        printf(x1_cmdTECPARAErrText, category);
        return 0;
    }
    *valueType = width[category];
    return (const unsigned char *)tecRecord + offset[category];
}

int x1_cmdMonsSetNoGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);

    x1_thinkRegSet(regNo, x1_monsSetNoGet() & 0xFFFF);
    return 0;
}

/* Stores the largest sizeClass among the units on side in the register. */
int x1_cmdPartySizeGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int side = cmdOperand(proc);
    BattleUnit **table;
    int count = x1_unitTblGet(side, &table);
    int maxSize = 0;
    int i;

    for (i = 0; i < count; i++) {
        if (table[i] != 0 && maxSize < x1_calcUPGet(table[i])->sizeClass) {
            maxSize = x1_calcUPGet(table[i])->sizeClass;
        }
    }
    x1_thinkRegSet(regNo, maxSize & 0xFFFF);
    return 0;
}

/* ---- Lights ---- */

/* Three or four operands scaled by 0.01 into a light vector with w 1. */
static void cmdLightVector(ThinkProcess *proc, XglLightVector *vector) {
    vector->value.x = (float)cmdOperand(proc) * 0.01f;
    vector->value.y = (float)cmdOperand(proc) * 0.01f;
    vector->value.z = (float)cmdOperand(proc) * 0.01f;
    vector->value.w = 1.0f;
}

/* Sets the ambient light from three operands, each scaled by 0.01. */
int x1_cmdLightAmb(ThinkProcess *proc) {
    XglLightVector ambient;
    StudioLight *light;

    cmdLightVector(proc, &ambient);
    x1_xglStudioGetLight(&light);
    x1_xglLightIntensityAmbient(light, &ambient.quadword);
    return 0;
}

/* Sets the color of light index from three operands, each scaled by 0.01. */
int x1_cmdLightCol(ThinkProcess *proc) {
    XglLightVector color;
    StudioLight *light;
    int index = cmdOperand(proc);

    cmdLightVector(proc, &color);
    x1_xglStudioGetLight(&light);
    x1_xglLightIntensityParallel(light, index, &color.quadword);
    return 0;
}

/* Sets the direction of light index from three operands, each scaled by 0.01. */
int x1_cmdLightDir(ThinkProcess *proc) {
    XglLightVector direction;
    StudioLight *light;
    int index = cmdOperand(proc);

    cmdLightVector(proc, &direction);
    x1_xglStudioGetLight(&light);
    x1_xglLightDirection(light, index, &direction.value);
    return 0;
}

/* ---- Camera ---- */

/* The camera point the current camMode edits. */
MCamPointParams *x1_mcamPtrGet(void) {
    switch (camMode) {
    case -1: return &mcamViewMove;
    case -2: return &mcamLookAtMove;
    case 0: return &mcamView;
    case 1: return &mcamLookAt;
    }
    return 0;
}

MCamPointParams *x1_mpersPtrGet(void) {
    return persMode == -3 ? &mcamPersMove : persMode == 3 ? &mcamPers : 0;
}

MCamPointParams *x1_mbankPtrGet(void) {
    return bankMode == -4 ? &mcamBankMove : bankMode == 2 ? &mcamBank : 0;
}

/* Applies params with MCamSet for camera modes 0 and above; the move modes only prepare a move. */
void x1_myMCamSet(int mode, MCamPointParams *params) {
    if (mode >= 0) {
        x1_MCamSet(mode, params);
    }
}

/* Returns unitNo, or 0 after an error message when it is 8 or more. */
int x1_unitNoChk(int unitNo) {
    if (unitNo >= 8) {
        printf(x1_cmdUnitNoErrText, unitNo);
        unitNo = 0;
    }
    return unitNo;
}

int x1_cmdCamRefMode(void) {
    camMode = 1;
    return 0;
}

int x1_cmdCamCamMode(void) {
    camMode = 0;
    return 0;
}

int x1_cmdCamRefMoveMode(void) {
    camMode = -2;
    return 0;
}

int x1_cmdCamCamMoveMode(void) {
    camMode = -1;
    return 0;
}

int x1_cmdCamPersMode(void) {
    persMode = 3;
    return 0;
}

int x1_cmdCamBankMode(void) {
    bankMode = 2;
    return 0;
}

int x1_cmdCamPersMoveMode(void) {
    persMode = -3;
    return 0;
}

int x1_cmdCamBankMoveMode(void) {
    bankMode = -4;
    return 0;
}

/* Sets the camera point to a fixed coordinate and applies it. */
static void cmdCamFix(MCamPointParams *cam, const Vector4 *coord) {
    cam->mode = 0;
    cam->coordOffset.mode = 0;
    cam->fixedCoord.x = coord->x;
    cam->fixedCoord.y = coord->y;
    cam->fixedCoord.z = coord->z;
    cam->fixedCoord.w = 1.0f;
    x1_myMCamSet(camMode, cam);
}

/*
 * Locks the camera point of camMode where it is now: its current coordinate becomes the
 * fixed coordinate, the actor tracking and the offset are cleared. A move mode prints an
 * error and does nothing.
 */
int x1_cmdCamLock(void) {
    Vector4 coord;

    if (camMode < 0) {
        printf(x1_cmdCamLockErrText);
        return 0;
    }
    x1_MCamGetCurrentCoord(&coord, camMode);
    cmdCamFix(x1_mcamPtrGet(), &coord);
    return 0;
}

/* Copies the current coordinate of the other camera point into the camera point of camMode
 * and applies it. */
int x1_cmdCamCopy(void) {
    Vector4 coord;
    int point;

    if (camMode == 1) {
        point = 0;
    } else if (camMode == 0) {
        point = 1;
    } else {
        printf(x1_cmdCamCopyErrText);
        return 0;
    }
    x1_MCamGetCurrentCoord(&coord, point);
    cmdCamFix(x1_mcamPtrGet(), &coord);
    return 0;
}

/* Three operands scaled by 0.01 into a vector with w 1. */
static void cmdCamVector(ThinkProcess *proc, Vector4 *vector) {
    vector->x = (float)cmdOperand(proc) * 0.01f;
    vector->y = (float)cmdOperand(proc) * 0.01f;
    vector->z = (float)cmdOperand(proc) * 0.01f;
    vector->w = 1.0f;
}

/* Sets the camera point to a fixed coordinate from three operands scaled by 0.01. */
int x1_cmdCamSetPos(ThinkProcess *proc) {
    MCamPointParams *cam = x1_mcamPtrGet();
    Vector4 coord;

    cmdCamVector(proc, &coord);
    if (cam != 0) {
        cmdCamFix(cam, &coord);
    }
    return 0;
}

/* The actor, character id and part of one tracked unit: a unit number and a part operand. */
static void cmdCamActor(ThinkProcess *proc, struct Actor **actor, int *unitId, int *part) {
    BattleUnit *unit = cmdUnit(x1_unitNoChk(cmdOperand(proc)));

    *actor = unit != 0 ? unit->x1_actor : 0;
    *unitId = unit != 0 ? x1_calcUPGet(unit)->charaId : 0;
    *part = cmdOperand(proc);
}

/* Tracks the actor of a unit (mode 1) at a part, with an offset scaled by 0.01. */
int x1_cmdCamSetAct(ThinkProcess *proc) {
    MCamPointParams *cam = x1_mcamPtrGet();
    MCamPointParams ignored;

    if (cam == 0) {
        cam = &ignored;
    }
    cam->mode = 1;
    cmdCamActor(proc, &cam->actor, &cam->unitId, &cam->partSelector);
    cam->coordOffset.mode = 1;
    cmdCamVector(proc, &cam->coordOffset.offset);
    x1_myMCamSet(camMode, cam);
    return 0;
}

/* Tracks a point between two units (mode 2) at the ratio of the last operand. */
int x1_cmdCamSetAct2(ThinkProcess *proc) {
    MCamPointParams *cam = x1_mcamPtrGet();
    MCamPointParams ignored;

    if (cam == 0) {
        cam = &ignored;
    }
    cam->mode = 2;
    cmdCamActor(proc, &cam->actorA, &cam->atkUnitId, &cam->partSelectorA);
    cmdCamActor(proc, &cam->actorB, &cam->defUnitId, &cam->partSelectorB);
    cam->coordOffset.mode = 1;
    cmdCamVector(proc, &cam->coordOffset.offset);
    cam->ratio = (float)cmdOperand(proc) * 0.01f;
    x1_myMCamSet(camMode, cam);
    return 0;
}

/* Tracks the range between two units (mode 3). */
int x1_cmdCamSetAct3(ThinkProcess *proc) {
    MCamPointParams *cam = x1_mcamPtrGet();
    MCamPointParams ignored;

    if (cam == 0) {
        cam = &ignored;
    }
    cam->mode = 3;
    cmdCamActor(proc, &cam->actorA, &cam->atkUnitId, &cam->partSelectorA);
    cmdCamActor(proc, &cam->actorB, &cam->defUnitId, &cam->partSelectorB);
    cam->coordOffset.mode = 1;
    cmdCamVector(proc, &cam->coordOffset.offset);
    x1_myMCamSet(camMode, cam);
    return 0;
}

/* Sets a position offset (offset mode 1) from three operands scaled by 0.01. */
int x1_cmdCamOffsPos(ThinkProcess *proc) {
    MCamPointParams *cam = x1_mcamPtrGet();
    Vector4 offset;

    cmdCamVector(proc, &offset);
    if (cam != 0) {
        cam->coordOffset.mode = 1;
        cam->coordOffset.offset = offset;
        x1_myMCamSet(camMode, cam);
    }
    return 0;
}

/* Sets a polar offset (offset mode 2): a distance scaled by 0.01 and two angles in degrees. */
int x1_cmdCamOffsAng(ThinkProcess *proc) {
    MCamPointParams *cam = x1_mcamPtrGet();
    float distance = (float)cmdOperand(proc) * 0.01f;
    float first = (float)cmdOperand(proc);
    float second = (float)cmdOperand(proc);

    if (cam != 0) {
        cam->coordOffset.mode = 2;
        cam->coordOffset.distance = distance;
        cam->coordOffset.pitch = (first / 180.0f) * 3.1415927f;
        cam->coordOffset.yaw = (second / 180.0f) * 3.1415927f;
        x1_myMCamSet(camMode, cam);
    }
    return 0;
}

/*
 * Starts a move of a camera point toward the point the move modes prepared: kind 0 the view
 * or look-at point, 1 the perspective, 2 the bank. The operands are the path, the
 * interpolation, the duration and whether the point stays fixed on arrival. The move record
 * takes a copy of the prepared point.
 */
int x1_cmdCamMove(ThinkProcess *proc) {
    MCamMoveRequest move;
    const MCamPointParams *source;
    int kind;
    int mode;

    memset(&move, 0, sizeof(move));
    move.path = cmdOperand(proc);
    move.mode = cmdOperand(proc);
    move.duration = cmdOperand(proc);
    move.fixOnArrival = cmdOperand(proc);
    kind = cmdOperand(proc);
    if (kind == 0) {
        if ((unsigned int)(camMode + 1) < 2) {
            mode = 0;
            source = &mcamViewMove;
        } else {
            mode = 1;
            source = &mcamLookAtMove;
        }
    } else if (kind == 1) {
        mode = 3;
        source = &mcamPersMove;
    } else if (kind == 2) {
        mode = 2;
        source = &mcamBankMove;
    } else {
        return 0;
    }
    move.target = *source;
    x1_MCamMove(mode, &move);
    return 0;
}

/* Shakes the camera with the five operands. */
int x1_cmdCamShake(ThinkProcess *proc) {
    int mode = cmdOperand(proc);
    int amplitude = cmdOperand(proc);
    int phaseStep = cmdOperand(proc);
    int holdFrames = cmdOperand(proc);
    int decayFrames = cmdOperand(proc);

    x1_MCamShake(mode, amplitude, phaseStep, holdFrames, decayFrames);
    return 0;
}

/* Stores the camera center length for camMode in the register, scaled by 100; errors when
 * camMode is a move mode. */
int x1_cmdCamCenterLength(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);

    if (camMode < 0) {
        printf(x1_cmdCamCenterLengthErrText);
        return 0;
    }
    x1_thinkRegSet(regNo, (int)(x1_MCamGetLengthActor(camMode) * 100.0f) & 0xFFFF);
    return 0;
}

/* Stores the height of the unit's null point 13, scaled by 100, in the register. */
int x1_cmdCamUnitHeight(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    BattleUnit *unit = cmdUnit((short)x1_unitNoChk(cmdOperand(proc)));
    Vector4 pos;

    if (unit == 0) {
        x1_thinkRegSet(regNo, 0);
        return 0;
    }
    x1_sefGetNullPosition(&pos, unit->x1_actor, 13, 0);
    x1_thinkRegSet(regNo, (int)(pos.y * 100.0f) & 0xFFFF);
    return 0;
}

/* Stores the camera x, y and z (scaled by 100) in three registers: the current camera point
 * for camMode 0 and above, otherwise the prepared fixed coordinate. */
int x1_cmdCamCoordGet(ThinkProcess *proc) {
    MCamPointParams *cam = x1_mcamPtrGet();
    int regX = cmdRegOperand(proc);
    int regY = cmdRegOperand(proc);
    int regZ = cmdRegOperand(proc);
    Vector4 coord = {0};

    if (camMode >= 0) {
        x1_MCamGetCurrentCoord(&coord, camMode);
    } else if (cam != 0) {
        coord = cam->fixedCoord;
    }
    x1_thinkRegSet(regX, (int)(coord.x * 100.0f) & 0xFFFF);
    x1_thinkRegSet(regY, (int)(coord.y * 100.0f) & 0xFFFF);
    x1_thinkRegSet(regZ, (int)(coord.z * 100.0f) & 0xFFFF);
    return 0;
}

/* Sets the bank angle from an operand in tenths of a degree, stored in radians. */
int x1_cmdCamBank(ThinkProcess *proc) {
    MCamPointParams *bank = x1_mbankPtrGet();
    float angle = (((float)cmdOperand(proc) * 0.1f) / 180.0f) * 3.1415927f;

    if (bank != 0) {
        bank->bank = angle;
        x1_myMCamSet(bankMode, bank);
    }
    return 0;
}

/* Sets the perspective angle from an operand in tenths. */
int x1_cmdCamPers(ThinkProcess *proc) {
    MCamPointParams *pers = x1_mpersPtrGet();
    float value = (float)cmdOperand(proc) * 0.1f;

    if (pers != 0) {
        pers->perspectiveAngle = value;
        x1_myMCamSet(persMode, pers);
    }
    return 0;
}

int x1_cmdCamTblSet(ThinkProcess *proc) {
    int tblNo = cmdOperand(proc);

    if (tblNo < x1_thinkCamTblNumGet()) {
        camTblIdx = tblNo;
    }
    return 0;
}

/* Stops the camera move; passes true unless camMode is a view mode (-1 or 0). */
int x1_cmdCamMoveStop(void) {
    x1_MCamStopMove((unsigned int)(camMode + 1) >= 2);
    return 0;
}

/* ---- Processes, waits and the battle ---- */

/* Starts a new process at the operand in the current data and context and stores its slot
 * number in the register. */
int x1_cmdEvent(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    ThinkProcess newProc;
    int handle;

    memset(&newProc, 0, sizeof(newProc));
    newProc.pc = cmdOperand(proc);
    newProc.image = pDataTop;
    newProc.context = pContext;
    newProc.kind = proc->kind;
    handle = x1_thinkProcessAdd(&newProc);
    x1_thinkRegSet(regNo, handle & 0xFFFF);
    return 0;
}

/* Waits while the process in the slot of the operand is live. */
int x1_cmdWaitEvent(ThinkProcess *proc) {
    if (proc->waitActive == 0) {
        proc->sortMode = x1_cmdNum(proc->pc);
        return 2;
    }
    if (x1_thinkProcessChk(proc->sortMode) != 0) {
        return 2;
    }
    proc->pc += 2;
    return 0;
}

/* Waits for the frame count of the operand. */
int x1_cmdWaitCnt(ThinkProcess *proc) {
    if (!proc->waitActive) {
        proc->sortMode = x1_cmdNum(proc->pc);
        return 2;
    }
    proc->sortMode--;
    if (proc->sortMode <= 0) {
        proc->pc += 2;
        return 0;
    }
    return 2;
}

/* Waits while the camera move of the current camMode is in progress. */
int x1_cmdWaitCamMove(ThinkProcess *proc) {
    if (!proc->waitActive) {
        proc->sortMode = (unsigned int)(camMode + 1) < 2 ? 0 : 1;
        return 2;
    }
    return x1_MCamIsMoving(proc->sortMode) == 0 ? 0 : 2;
}

/* Waits while the message window (pMsgObj) is open. */
int x1_cmdWaitMsg(ThinkProcess *proc) {
    if (proc->waitActive) {
        return x1_pMsgObj == 0 ? 0 : 2;
    }
    return 2;
}

int x1_cmdVPadEneble(void) {
    x1_dataVPadModeSet(1);
    return 0;
}

int x1_cmdVPadDisable(void) {
    x1_dataVPadModeSet(0);
    return 0;
}

int x1_cmdVPadSet(ThinkProcess *proc) {
    x1_dataVPadSet(cmdOperand(proc) & 0xFFFF);
    return 0;
}

/* Sets the map color multiplier from four operands, each scaled by 0.01. */
int x1_cmdMapMulSet(ThinkProcess *proc) {
    Vector4 mul;

    mul.x = (float)cmdOperand(proc) * 0.01f;
    mul.y = (float)cmdOperand(proc) * 0.01f;
    mul.z = (float)cmdOperand(proc) * 0.01f;
    mul.w = (float)cmdOperand(proc) * 0.01f;
    x1_mapMulSet((const union MapMultiplier *)&mul);
    return 0;
}

/* Stores the unit's HP as a percentage of its maximum HP in the register. */
int x1_cmdHpPerGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));
    CalcUnitParam *up = unit != 0 ? x1_calcUPGet(unit) : 0;
    int percent = 0;

    if (up != 0 && up->maxHp != 0) {
        percent = up->currentHp * 100 / up->maxHp;
    }
    x1_thinkRegSet(regNo, percent & 0xFFFF);
    return 0;
}

int x1_cmdEventSlotGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);

    x1_thinkRegSet(regNo, x1_menuTimeGet() & 0xFFFF);
    return 0;
}

/* Runs a CAM_EVENT_THINK camera event with the operand for the acting unit, then restores
 * the process and the enemy programs' data and context. */
int x1_cmdThinkCamEvent(ThinkProcess *proc) {
    ThinkCamEvent event;
    ThinkProcess saved;
    short param = cmdOperand(proc);

    saved = *proc;
    event.type = CAM_EVENT_THINK;
    event.operand.param = param;
    event.unit = pThinkUnit;
    event.target = 0;
    x1_camEventExec(&event);
    *proc = saved;
    x1_thinkTopSet(&thinkImage);
    x1_thinkContextSet(context);
    return 0;
}

int x1_cmdCfEncountGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);

    x1_thinkRegSet(regNo, x1_cfEncountGet() & 0xFFFF);
    return 0;
}

int x1_cmdCfEventGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);

    x1_thinkRegSet(regNo, x1_cfEventGet() & 0xFFFF);
    return 0;
}

int x1_cmdThinkNoGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);

    x1_thinkRegSet(regNo, x1_thinkNoGet() & 0xFFFF);
    return 0;
}

int x1_cmdStatGet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int category = cmdOperand(proc);
    int flag = cmdOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));

    x1_thinkRegSet(regNo, unit != 0 ? x1_calcStatGet(unit, category, flag) & 0xFFFF : 0);
    return 0;
}

int x1_cmdStatSet(ThinkProcess *proc) {
    int regNo = cmdRegOperand(proc);
    int category = cmdOperand(proc);
    int flag = cmdOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));

    x1_thinkRegSet(regNo, unit != 0 ? x1_calcStatSet(unit, category, flag, 0) & 0xFFFF : 0);
    return 0;
}

/* Resets one status category of a unit (calcStatReset with a zero fourth argument). */
int x1_cmdStatReset(ThinkProcess *proc) {
    int category = cmdOperand(proc);
    int mask = cmdOperand(proc);
    BattleUnit *unit = cmdUnit(cmdOperand(proc));

    if (unit != 0) {
        x1_calcStatReset(unit, category, mask, 0);
    }
    return 0;
}

/* Sets the dead-time rate of the unit's motion actor to the reciprocal of the duration. */
int x1_cmdDeadTime(ThinkProcess *proc) {
    BattleUnit *unit = cmdUnit(cmdOperand(proc));
    int duration = cmdOperand(proc);

    if (unit != 0 && unit->x1_actor != 0) {
        x1_actorBattle(unit->x1_actor)->posSnapX = zgs_console_div(1.0f, (float)duration);
    }
    return 0;
}

/* ---- The command table ---- */

/* Handlers whose original form takes no argument, in the table's form. */
#define THINK_COMMAND_WITHOUT_ARGUMENT(name)                                                                           \
    static int think_##name(ThinkProcess *proc) {                                                                      \
        (void)proc;                                                                                                    \
        return x1_##name();                                                                                            \
    }
THINK_COMMAND_WITHOUT_ARGUMENT(cmdExit)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCmdputon)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCmdputoff)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCounterBoost)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamRefMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamCamMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamPersMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamBankMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamRefMoveMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamCamMoveMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamPersMoveMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamBankMoveMode)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamLock)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamCopy)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdCamMoveStop)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdVPadEneble)
THINK_COMMAND_WITHOUT_ARGUMENT(cmdVPadDisable)

/* Handlers whose original form returns nothing. */
static int think_cmdThinkset2(ThinkProcess *proc) {
    x1_cmdThinkset2(proc);
    return 0;
}

static int think_cmdAtktblSort(ThinkProcess *proc) {
    x1_cmdAtktblSort(proc);
    return 0;
}

static int think_cmdAtktblSortRev(ThinkProcess *proc) {
    x1_cmdAtktblSortRev(proc);
    return 0;
}

/* The handlers by command number. 30 and 31 have none: a program that reaches them ends. */
static const ThinkCommandHandler cmdTbl[THINK_COMMAND_COUNT] = {
    think_cmdExit,         x1_cmdGo,
    x1_cmdGosub,           x1_cmdReturn,
    x1_cmdBra,             x1_cmdOngo,
    x1_cmdOngosub,         x1_cmdRset,
    x1_cmdRmath1,          x1_cmdRmath1,
    x1_cmdRmath2,          x1_cmdRmath2,
    x1_cmdRmath2,          x1_cmdRmath2,
    x1_cmdRmath2,          x1_cmdRmath2,
    x1_cmdRmath2,          x1_cmdRmath2,
    x1_cmdRmath1,          x1_cmdRmath1,
    x1_cmdRmath2,          x1_cmdRpush,
    x1_cmdRpop,            x1_cmdTblget,
    x1_cmdTblset,          x1_cmdRput,
    x1_cmdPrint,           x1_cmdMemdump,
    think_cmdCmdputon,     think_cmdCmdputoff,
    0,                     0,
    x1_cmdMsgPos,          x1_cmdMsg,
    x1_cmdThinkset,        think_cmdThinkset2,
    think_cmdCounterBoost, x1_cmdStatChk,
    x1_cmdLineChk,         x1_cmdUnitparaGet,
    x1_cmdUnitparaSet,     x1_cmdUnittbl,
    x1_cmdUnitCreate,      x1_cmdUnitChange,
    x1_cmdAtktbl,          x1_cmdAtkset,
    think_cmdAtktblSort,   think_cmdAtktblSortRev,
    x1_cmdAtktblSearch,    x1_cmdTecparaGet,
    x1_cmdMonsSetNoGet,    x1_cmdPartySizeGet,
    x1_cmdLightAmb,        x1_cmdLightCol,
    x1_cmdLightDir,        think_cmdCamRefMode,
    think_cmdCamCamMode,   think_cmdCamPersMode,
    think_cmdCamBankMode,  think_cmdCamRefMoveMode,
    think_cmdCamCamMoveMode, think_cmdCamPersMoveMode,
    think_cmdCamBankMoveMode, think_cmdCamLock,
    think_cmdCamCopy,      x1_cmdCamSetPos,
    x1_cmdCamSetAct,       x1_cmdCamSetAct2,
    x1_cmdCamSetAct3,      x1_cmdCamOffsPos,
    x1_cmdCamOffsAng,      x1_cmdCamMove,
    x1_cmdCamShake,        x1_cmdCamCenterLength,
    x1_cmdCamUnitHeight,   x1_cmdCamCoordGet,
    x1_cmdCamBank,         x1_cmdCamPers,
    x1_cmdCamTblSet,       think_cmdCamMoveStop,
    x1_cmdEvent,           x1_cmdWaitEvent,
    x1_cmdWaitCnt,         x1_cmdWaitCamMove,
    x1_cmdWaitMsg,         think_cmdVPadEneble,
    think_cmdVPadDisable,  x1_cmdVPadSet,
    x1_cmdMapMulSet,       x1_cmdHpPerGet,
    x1_cmdEventSlotGet,    x1_cmdThinkCamEvent,
    x1_cmdCfEncountGet,    x1_cmdCfEventGet,
    x1_cmdThinkNoGet,      x1_cmdStatGet,
    x1_cmdStatSet,         x1_cmdStatReset,
    x1_cmdDeadTime,
};

/* For the achievements (port/x1_achievements.c): the registers and stacks of the battle's scripts,
 * laid out as the original's, without a pointer among them. */
const void *x1_achThinkContexts(unsigned int *size) {
    *size = sizeof(context);
    return context;
}
