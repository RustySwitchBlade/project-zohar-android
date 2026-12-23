/*
 * OV02 original TU 48: 0x00a92c88..0x00a936b8 (28 functions)
 */
#include "common.h"
#include "main/sound_driver.h"
#include "main/battle_shared.h"
#include "main/xc_decode.h"
#include "main/partyRoster.h"
#include "ov02/battle_unit_equip.h"
#include "ov02/battleMapRecord.h"
#include "ov02/battle_sound_slots.h"
#include "ov02/calc_hit.h"
#include "ov02/unit_tbl.h"
#include "ov02/boost_gauge.h"

/* Sound driver slots of the battle: the primary stream slot, the current action slot and the map's event slot. */
#define SOUND_SLOT_COUNT 8
#define SOUND_SLOT_PRIMARY 1
#define SOUND_SLOT_CURRENT 6
#define SOUND_SLOT_EVENT 7

/* Values of gSoundLoadState, the sound slot load state. */
#define SOUND_LOAD_START 0
#define SOUND_LOAD_WAIT 1
#define SOUND_LOAD_READY 2

/* The sound ids of a slot. */
typedef struct SoundSlotEntry {
    s32 id;         /* +0x00: the driver slot */
    s32 firstVoice; /* +0x04: the id of its voice 1 */
} SoundSlotEntry;

/* One 8-byte slot record of the driver state: the id and the handle of the running slot. */
typedef struct SoundBankSlot {
    s32 id;     /* +0x00 */
    void *bank; /* +0x04: the loaded bank, null when the slot is free */
} SoundBankSlot;

/* Sound driver state block (0x40 bytes), cleared by soundSlotSystemInit. */
typedef struct SoundDriverState {
    SoundBankSlot slots[SOUND_SLOT_COUNT]; /* +0x00 */
} SoundDriverState;

static s32 gSoundSlotHandles[SOUND_SLOT_COUNT];
static SoundDriverState gSoundDriverState;
static s32 gCurrentSoundSlot;
static s32 gSoundLoadState;
extern SoundSlotEntry x3_gSoundHandleSlots[];
/* The id of the current action slot is the first member of that entry of the handle table. */
#define CURRENT_SOUND_ID (x3_gSoundHandleSlots[SOUND_SLOT_CURRENT].id)
static s32 gSoundAlternateToggle;
int x3_soundBankSlotRelease(s32 soundId);

/* .rodata: the sound name strings of this file, in address order. */
const char x3_gSoundNameBatVoicePrefix[16] = "bat_voice\\";
const char x3_gSoundNameKeyAllen[8] = "allen";
const char x3_gSoundNameKeyCanan[8] = "canan";
const char x3_gSoundNameKeyMiyuki[8] = "miyuki";
const char x3_gSoundNameKeyJr[8] = "jr";
const char x3_gSoundNameKeyChaos[8] = "chaos";
const char x3_gSoundNameKeyKosmos[8] = "kosmos";
const char x3_gSoundNameKeyZiggy[8] = "ziggy";
const char x3_gSoundNameKeyMomo[8] = "momo";
const char x3_gSoundNameKeyJin[8] = "jin";
const char x3_gSoundNameKeyShion[8] = "shion";
const char x3_gSoundNameKindSp03a[8] = "sp03a";
const char x3_gSoundNameKindSp02a[8] = "sp02a";
const char x3_gSoundNameKindSp01a[8] = "sp01a";
const char x3_gSoundNameKindRec[8] = "rec";
const char x3_gSoundNameKindDead[8] = "dead";
const char x3_gSoundNameKindItm2[8] = "itm2";
const char x3_gSoundNameKindItm1[8] = "itm1";
const char x3_gSoundNameKindEtl5[8] = "etl5";
const char x3_gSoundNameKindEtl4[8] = "etl4";
const char x3_gSoundNameKindEtl3[8] = "etl3";
const char x3_gSoundNameKindEtl2[8] = "etl2";
const char x3_gSoundNameKindEtl1[8] = "etl1";
const char x3_gSoundNameKindBed[8] = "bed";
const char x3_gSoundNameKindBst[8] = "bst";
const char x3_gSoundNameSuffixTwo[8] = "2";
const char x3_gSoundNameSuffixOne[8] = "1";
const char x3_gSoundNameSuffixCommon[8] = "_";
const char x3_gSoundNameSuffixHighRoll[16] = "3";

/* Clears every sound slot handle. */
void x3_soundSlotTableClear(void) {
    memset(&gSoundSlotHandles, 0, sizeof(gSoundSlotHandles));
}

void x3_soundLayoutModeSelect(int value);
/* Resets the sound slots: handles 3 to 7 are cleared, handles 0 to 2 are kept while the roster entry still matches,
 * then the driver is initialised and song 1 is selected. */
void x3_soundSlotSystemReset(void) {
    s32 i;

    for (i = 3; i < SOUND_SLOT_COUNT; i++) {
        gSoundSlotHandles[i] = 0;
    }
    for (i = 0; i < 3; i++) {
        if (gSoundSlotHandles[i] != x3_battleRosterEntryIdGet(i, x3_battleCurrentRosterIndexGet())) {
            gSoundSlotHandles[i] = 0;
        }
    }
    x3_soundSlotSystemInit();
    x3_soundLayoutModeSelect(1);
}

/* Returns the slot already holding unitKey, or claims a free slot of its group (keys below BATTLE_UNIT_COUNT use slots
 * 0 to 2, the others 3 to 5); -1 when none is free. */
s32 x3_soundSlotClaim(s32 unitKey, void *bank) {
    s32 firstSlot;
    s32 lastSlot;
    s32 i;

    if (unitKey < BATTLE_UNIT_COUNT) {
        firstSlot = 0;
        lastSlot = 2;
    } else {
        firstSlot = 3;
        lastSlot = 5;
    }
    for (i = firstSlot; i <= lastSlot; i++) {
        if (gSoundSlotHandles[i] == unitKey) {
            return i;
        }
    }
    for (i = firstSlot; i <= lastSlot; i++) {
        if (gSoundSlotHandles[i] == 0) {
            gSoundSlotHandles[i] = unitKey;
            gSoundDriverState.slots[i].id = x3_gSoundHandleSlots[i].id;
            gSoundDriverState.slots[i].bank = bank;
            return i;
        }
    }
    return -1;
}

/* Clears the handle of a valid sound slot. */
void x3_soundSlotHandleClear(s32 soundSlot) {
    if ((soundSlot != -1) && (soundSlot < SOUND_SLOT_COUNT)) {
        gSoundSlotHandles[soundSlot] = 0;
    }
}

void x3_soundSlotSetDriverParam(s32 index, s32 value);
void x3_soundDriverSetEnable(s32 unusedArg, s32 flag);

/* Clears the driver state and stops the primary, current and driver voices. */
void x3_soundSlotSystemInit(void) {
    memset(&gSoundDriverState, 0, sizeof(gSoundDriverState));
    gCurrentSoundSlot = 0;
    gSoundLoadState = 0;
    x3_soundSlotStop(1);
    x3_soundSlotVoiceStop(SOUND_SLOT_CURRENT, 1);
    x3_soundDriverSetEnable(0, 0);
    x3_soundSlotSetDriverParam(1, 1);
}

void x3_seBankInstall(int id, void *bankAddress);

/* Installs the next slot with a loaded bank; returns 1 when none is left. */
s32 x3_soundSlotLoadNext(void) {
    s32 found;
    void *bank;

    found = 0;
    if (gCurrentSoundSlot < SOUND_SLOT_COUNT) {
        do {
            bank = gSoundDriverState.slots[gCurrentSoundSlot].bank;
            if (bank != 0) {
                x3_seBankInstall(gSoundDriverState.slots[gCurrentSoundSlot].id, bank);
                gCurrentSoundSlot++;
                found = 1;
                break;
            }
            gCurrentSoundSlot++;
        } while (gCurrentSoundSlot < SOUND_SLOT_COUNT);
    }
    if (found == 0) {
        x3_soundSlotSetDriverParam(1, 0);
        x3_soundDriverSetEnable(0, 1);
        return 1;
    }
    return 0;
}


/* Nonzero when the bank of the last loaded slot is no longer busy, that is when its load has ended.
 * PORT: treat a negative error status (-2 from X3_SNDF_BANK_ERROR) as no longer busy, matching
 * gameLoopRuntime.c and minigame_main.c (x3_seBankBusy(...) > 0), so a refused bank cannot
 * softlock x3_battleStepAwaitLoads. */
s32 x3_soundSlotCurrentBankReady(void) {
    return x3_seBankBusy(gSoundDriverState.slots[gCurrentSoundSlot - 1].id) <= 0;
}

/* Steps the load state machine (SOUND_LOAD_*); returns nonzero once every bank is ready. */
s32 x3_soundSlotLoadUpdate(void) {
    s32 ready = 0;

    switch (gSoundLoadState) {
    case SOUND_LOAD_START:
        if (x3_soundSlotLoadNext() != 0) {
            gSoundLoadState = SOUND_LOAD_READY;
        } else {
            gSoundLoadState = SOUND_LOAD_WAIT;
        }
        break;
    case SOUND_LOAD_WAIT:
        if (x3_soundSlotCurrentBankReady() != 0) {
            gSoundLoadState = SOUND_LOAD_START;
        }
        break;
    case SOUND_LOAD_READY: ready = 1; break;
    }

    return ready;
}

/* Claims a sound slot for the unit and stores it in its stats when one is free. */
void x3_unitSoundSlotAssign(BattleUnit *battleUnit, void *bank) {
    s32 soundSlot;

    soundSlot = x3_soundSlotClaim(battleUnit->stats->lookupKey, bank);
    if (soundSlot != -1) {
        battleUnit->stats->soundSlot = soundSlot;
    }
}

/* Stops the unit's sound and clears its slot. */
void x3_unitSoundSlotRelease(BattleUnit *battleUnit) {
    s32 soundSlot;

    soundSlot = battleUnit->stats->soundSlot;
    if (soundSlot >= 0 && soundSlot < SOUND_SLOT_COUNT) {
        x3_soundBankSlotRelease(x3_gSoundHandleSlots[soundSlot].id);
        x3_soundSlotHandleClear(soundSlot);
    }
}

/* Stores the current sound id and bank in the current slot. */
void x3_soundSlotStateSet(void *currentBank) {
    SoundDriverState *driverState = &gSoundDriverState;

    driverState->slots[SOUND_SLOT_CURRENT].id = CURRENT_SOUND_ID;
    driverState->slots[SOUND_SLOT_CURRENT].bank = currentBank;
}

/* Stops the current voice and the current sound id. */
void x3_soundSlotReleaseCurrent(void) {
    x3_soundSlotVoiceStop(SOUND_SLOT_CURRENT, 1);
    x3_soundBankSlotRelease(CURRENT_SOUND_ID);
}

/* Stores a bank in the event slot and marks that slot as loaded. */
void x3_soundSlotLoadEvent(void *bank) {
    gSoundDriverState.slots[SOUND_SLOT_EVENT].id = x3_gSoundHandleSlots[SOUND_SLOT_EVENT].id;
    gSoundDriverState.slots[SOUND_SLOT_EVENT].bank = bank;
    gSoundSlotHandles[SOUND_SLOT_EVENT] = 1;
}

/* Stops and clears the event slot when it is loaded.
 * kept: the local pointer to the event handle fixes the emitted order; a direct index does not match. */
void x3_soundSlotStopEvent(void) {
    s32 *handleTable;
    s32 *eventHandle;

    handleTable = gSoundSlotHandles;
    eventHandle = handleTable + SOUND_SLOT_EVENT;
    if (*eventHandle != 0) {
        x3_soundSlotVoiceStop(SOUND_SLOT_EVENT, 1);
        x3_soundBankSlotRelease(x3_gSoundHandleSlots[SOUND_SLOT_EVENT].id);
        *eventHandle = 0;
    }
}

/* Starts a voice with the default SE settings. */
void x3_seVoiceStartDefaultCall(u32 voice) {
    x3_seVoiceStartDefault(voice);
}

s32 x3_seVoiceStartDriver(s32 handle);

/* Starts voice idOffset of a valid sound slot. */
void x3_soundSlotVoiceStart(s32 soundSlot, s32 idOffset) {
    if (soundSlot != -1) {
        if (soundSlot < SOUND_SLOT_COUNT) {
            x3_seVoiceStartDriver(x3_gSoundHandleSlots[soundSlot].firstVoice + idOffset - 1);
        }
    }
}

/* Stops voice idOffset of a valid sound slot. */
void x3_soundSlotVoiceStop(s32 soundSlot, s32 idOffset) {
    if (soundSlot != -1) {
        if (soundSlot < SOUND_SLOT_COUNT) {
            x3_soundIdVoicesReset(x3_gSoundHandleSlots[soundSlot].firstVoice + idOffset - 1);
        }
    }
}

/* Starts voice number of the unit's sound slot for numbers 1 to 17. */
void x3_unitSoundSlotStart(BattleUnit *battleUnit, s32 number) {
    u32 numberIndex;

    numberIndex = number - 1;
    if (numberIndex < 0x11U) {
        x3_soundSlotVoiceStart(battleUnit->stats->soundSlot, number);
    }
}

/* Records the sound of a command: command kinds below 2 use the unit's slot, the others the current voice. */
void x3_unitSoundStartRecord(BattleUnit *battleUnit, CombatCommand *command) {
    s32 commandKind;

    commandKind = (u8)command->kind;
    if (commandKind < 2U) {
        x3_unitSoundSlotStart(battleUnit, command->soundCode);
        return;
    }
    x3_soundSlotVoiceStart(SOUND_SLOT_CURRENT, 1);
}

/* Starts voice 1 of the event slot when that slot is loaded. */
void x3_soundSlotStartIfFlag(void) {
    if (gSoundSlotHandles[SOUND_SLOT_EVENT] != 0) {
        x3_soundSlotVoiceStart(SOUND_SLOT_EVENT, 1);
    }
}

/* Plays a numbered file on the primary slot. */
void x3_soundSlotStartPrimary(const char *fileNumber) {
    x3_soundSlotStartNumbered(SOUND_SLOT_PRIMARY, fileNumber);
}

s32 x3_soundSlotStatus(s32 slot);

/* Nonzero while the primary slot status is 1 to 4. */
s32 x3_soundSlotPrimaryActive(void) {
    u32 primarySlotStatus;

    primarySlotStatus = x3_soundSlotStatus(SOUND_SLOT_PRIMARY) - 1;
    return primarySlotStatus < 4U;
}

extern const char *x3_gSoundNamePrefix;
extern const char *x3_gSoundNameKeyTable[];
extern const char *x3_gSoundNameKindTable[];
static char gSoundNameBuffer[64];
/* Builds the sound name of a unit and sound kind into gSoundNameBuffer; null for an out-of-range key or kind.
 * PORT: x3_gSoundNameKeyTable includes key 10 ("allen") directly instead of relying on cross-global adjacency into
 * x3_gSoundNameKindTable[0]. kept: the table sizes 10 and 14 and the roll thresholds 51 and 81 have no proven names. */
char *x3_unitSoundNameGet(BattleUnit *battleUnit, int soundKind) {
    const char *suffix;
    short lookupKey;
    int roll;
    u32 keyIndex;
    u32 kindIndex;

    lookupKey = battleUnit->stats->lookupKey;
    keyIndex = lookupKey - 1;
    if (keyIndex >= 10) {
        return 0;
    }
    kindIndex = soundKind - 1;
    if (kindIndex >= 14) {
        return 0;
    }
    strcpy(gSoundNameBuffer, x3_gSoundNamePrefix);
    strcat(gSoundNameBuffer, x3_gSoundNameKeyTable[lookupKey]);
    if (lookupKey == 5) {
        if (x3_saveProgressIsLate() != 0) {
            suffix = x3_gSoundNameSuffixTwo;
        } else {
            suffix = x3_gSoundNameSuffixOne;
        }
        strcat(gSoundNameBuffer, suffix);
    }
    strcat(gSoundNameBuffer, x3_gSoundNameSuffixCommon);
    strcat(gSoundNameBuffer, x3_gSoundNameKindTable[soundKind]);
    if (soundKind == 1) {
        roll = x3_rnd(100);
        if (roll >= 81) {
            suffix = x3_gSoundNameSuffixHighRoll;
        } else if (roll >= 51) {
            suffix = x3_gSoundNameSuffixTwo;
        } else {
            suffix = x3_gSoundNameSuffixOne;
        }
        strcat(gSoundNameBuffer, suffix);
    } else if (soundKind == 2) {
        if (x3_unitIsAtQuarter(battleUnit) != 0) {
            suffix = x3_gSoundNameSuffixTwo;
        } else {
            suffix = x3_gSoundNameSuffixOne;
        }
        strcat(gSoundNameBuffer, suffix);
    }
    return gSoundNameBuffer;
}

/* Plays the sound name of the unit when one is built. */
void x3_unitSoundPlay(BattleUnit *battleUnit, s32 soundKind) {
    char *text;

    text = x3_unitSoundNameGet(battleUnit, soundKind);
    if (text != 0) {
        x3_soundSlotStartPrimary(text);
    }
}

/* Plays a sound of a random targetable unit of side 0. */
void x3_unitSoundPlayRandom(s32 soundKind) {
    s32 sideUnitCount;
    s32 *sideUnitCountPtr;
    BattleUnit **sideUnits;
    BattleUnit *pickedUnit;

    sideUnitCount = x3_unitTblGet(0, &sideUnits);
    /* kept: the pointer to sideUnitCount fixes the emitted order; the plain index does not match. */
    do {
        do {
            pickedUnit = sideUnits[x3_rnd((*(sideUnitCountPtr = &sideUnitCount)) - 1)];
        } while (pickedUnit == 0);
    } while (pickedUnit->targetingFlags & BATTLE_UNIT_UNTARGETABLE);
    x3_unitSoundPlay(pickedUnit, soundKind);
}

/* Resets the alternate sound toggle. */
void x3_soundToggleReset(void) {
    gSoundAlternateToggle = 0;
}

/* Starts the voice picked by the alternate toggle, flips the toggle and returns the new value. */
s32 x3_soundSlotAlternateStart(void) {
    s32 nextToggle;

    x3_soundSlotVoiceStart(SOUND_SLOT_CURRENT, gSoundAlternateToggle + 2);
    nextToggle = (gSoundAlternateToggle + 1) & 1;
    gSoundAlternateToggle = nextToggle;
    return nextToggle;
}

static char gUnitSoundName[64];

/* Plays a named unit sound (sound number in values[3]); the late-progress variant applies to lookup key 5, and the id
 * base is 0x5200000. */
void x3_unitSoundPlayNamed(BattleUnit *battleUnit, CombatCommand *command) {
    s32 soundNumber;
    s32 soundId;

    soundNumber = command->values[3];
    if (soundNumber != 0) {
        soundId = soundNumber;
        if (battleUnit->stats->lookupKey == 5) {
            soundId = (x3_saveProgressIsLate() != 0) ? (soundId + 3) : soundId;
        }
        soundId += 0x5200000;
        strcpy(gUnitSoundName, x3_gSoundNamePrefix);
        strcat(gUnitSoundName, x3_xcKeyRecordName(soundId));
        x3_soundSlotStartPrimary(gUnitSoundName);
    }
}

/* .data: the initialized data of this file, in address order. PORT: key 10 (allen) is stored in x3_gSoundNameKeyTable
 * so lookupKey == 10 does not read past the end of the array into x3_gSoundNameKindTable[0]. */
SoundSlotEntry x3_gSoundHandleSlots[] = {
    {4, 96}, {5, 120}, {6, 144}, {8, 168}, {9, 192}, {10, 216}, {11, 240}, {7, 64}, {-1, -1},
};
const char *x3_gSoundNamePrefix = x3_gSoundNameBatVoicePrefix;
const char *x3_gSoundNameKeyTable[] = {
    0,
    x3_gSoundNameKeyShion,
    x3_gSoundNameKeyJin,
    x3_gSoundNameKeyMomo,
    x3_gSoundNameKeyZiggy,
    x3_gSoundNameKeyKosmos,
    x3_gSoundNameKeyChaos,
    x3_gSoundNameKeyJr,
    x3_gSoundNameKeyMiyuki,
    x3_gSoundNameKeyCanan,
    x3_gSoundNameKeyAllen,
};
const char *x3_gSoundNameKindTable[] = {
    0,                     x3_gSoundNameKindBst,  x3_gSoundNameKindBed,   x3_gSoundNameKindEtl1,  x3_gSoundNameKindEtl2,
    x3_gSoundNameKindEtl3, x3_gSoundNameKindEtl4, x3_gSoundNameKindEtl5,  x3_gSoundNameKindItm1,  x3_gSoundNameKindItm2,
    x3_gSoundNameKindDead, x3_gSoundNameKindRec,  x3_gSoundNameKindSp01a, x3_gSoundNameKindSp02a, x3_gSoundNameKindSp03a,
};

/* .bss: the uninitialized data of this file, in address order. */
static char gSoundNameBuffer[64];
static char gUnitSoundName[64];
static s32 gSoundSlotHandles[SOUND_SLOT_COUNT];
static SoundDriverState gSoundDriverState;
static s32 gCurrentSoundSlot;
static s32 gSoundLoadState;
static s32 gSoundAlternateToggle;
