#include "x3_overlay.h"
#include "x3_achievements.h"

#include "common.h"
#include "main/battle_shared.h"
#include "main/battle_stats.h"
#include "main/gameLoop.h"
#include "main/gameLoopRuntime.h"
#include "main/hudPanels.h"
#include "main/partyRoster.h"
#include "main/sound_driver.h"
#include "main/stageState.h"
#include "main/sv_get_image_item.h"
#include "ov02/battleMapRecord.h"
#include "ov02/calc_hit.h"
#include "ov02/robo_battle_table.h"
#include "ov04/option_state.h"
#include "x3_sound.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The set's two discs. */
static const ZGameAchievementDisc kDiscs[] = {
    {"SLUS-21389, SLUS-21417", 0, "717edfb946efc9b078216d0aa8fdf04d"},
    {"SLUS-21389", 0, "717edfb946efc9b078216d0aa8fdf04d"},
    {"SLUS-21417", 0, "74814a149ccbe11243ce74ce792f8e74"},
};

extern GameStateBlock x3_gGameStateBlockStorage;
extern s32 x3_gSaveBitmapA[32];
extern unsigned char x3_gSaveFlagBytes[32];
extern s32 x3_gSaveWordTable[128];
extern s32 x3_gSaveBitmapB[32];
extern signed char x3_gInventoryTable[1728];
extern s32 x3_gStoryProgress;
extern BattleStats x3_gBattleKeySlots[18];
extern BattleStats x3_gBattlePoolA[10];
extern BattleStats x3_gBattlePoolB[5];
extern SlotRecord x3_gLayoutSlotRecords[3];
extern BattleCounterBlock x3_gBattleCounters;
extern u8 x3_gSceneListChoice;
extern u8 x3_gEpisodeTwoBonusFlag;
void *x3_battleSpoilsGet(void);

/* The values the set reads are laid out as the original had them; these hold the port's copies to it. */
_Static_assert(offsetof(GameLoopBlock, placeNumber) == 8 && offsetof(GameLoopBlock, camera) == 0x28,
               "the game loop block");
_Static_assert(offsetof(GameStateBlock, pendingValue) == 4 && offsetof(GameStateBlock, stageModel) == 0x830,
               "the block of the place");
_Static_assert(sizeof(BattleRosterTable) == 0x2B0, "the rosters and skill boards");
_Static_assert(offsetof(BattleStats, expLevel) == 0x14 && offsetof(BattleStats, lookupKey) == 0x3E &&
                   offsetof(BattleStats, weapons) == 0x40 && offsetof(BattleStats, waitWeight) == 0x76,
               "a unit's stats");
_Static_assert(sizeof(BattleCounterBlock) == 0x56C, "the battle counts");
_Static_assert(offsetof(SlotRecord, stepEnd) - offsetof(SlotRecord, wordE) == 0x148 - 0x124, "a battle panel");

/* Blocks the port keeps whole, in the original's layout. */
typedef struct Mapped {
    uint32_t address, size;
    const void *start;
    int overlay; /* owning overlay number, or 0 for main program memory */
} Mapped;

static const Mapped kMapped[] = {
    {0x004CC350, sizeof(x3_gBattleCounters), &x3_gBattleCounters, 0}, /* how often each attack was used */
    {0x003E46B0, 0x100, &x3_gGameLoopRuntimeStorage, 0},              /* the loop's flags and the place */
    {0x003E48B0, sizeof(x3_gSaveBitmapA), x3_gSaveBitmapA, 0},        /* the saved flags */
    {0x003E4930, sizeof(x3_gSaveFlagBytes), x3_gSaveFlagBytes, 0},
    {0x003E4950, sizeof(x3_gSaveWordTable), x3_gSaveWordTable, 0},
    {0x003E4B50, sizeof(x3_gSaveBitmapB), x3_gSaveBitmapB, 0},
    {0x003E4BD0, sizeof(x3_gInventoryTable), x3_gInventoryTable, 0},  /* the items held */
    {0x003E6B80, sizeof(x3_gBattleRosterTable), &x3_gBattleRosterTable, 0}, /* the party and its skill boards */
    {0x00550960, sizeof(x3_gStoryProgress), &x3_gStoryProgress, 0},
    {0x00550964, sizeof(x3_gInventoryMoney), &x3_gInventoryMoney, 0},
    {0x00550C30, sizeof(x3_gSceneListChoice), &x3_gSceneListChoice, 0},
    {0x0055CC00, 0x830, &x3_gGameStateBlockStorage, 0},               /* the place being loaded and the one entered */
    {0x00AAD620, sizeof(OptionState), &x3_gOptionWords, 4},           /* HaKox (ov04) */
};

/* The original's addresses of what needs more than a copy. */
#define WAIT_FRAMES_ADDRESS 0x003E4870  /* a word of the loop block that lies further on in the port */
#define KEY_SLOTS_ADDRESS 0x004CAC00    /* the party's stats */
#define POOL_A_ADDRESS 0x00AC3C60       /* the battle's copies of them */
#define POOL_B_ADDRESS 0x00AC4570       /* the enemies' */
#define STATS_SIZE 0xE8u
#define STATS_PLAIN 0xD0u /* from here on a unit's stats hold pointers */
#define STREAM_STATE_ADDRESS 0x004F3DF1 /* the sound stream and the two movie handles at a chapter's end */
#define MOVIE_A_ADDRESS 0x00501EF8
#define MOVIE_B_ADDRESS 0x00501F38
#define MUSIC_SECTORS_ADDRESS 0x004F3DB4 /* the music stream's length */
#define EFFECT_KEY_ADDRESS 0x00ABD148    /* the last attack played */
#define LOADED_EFFECT_ADDRESS 0x0047F504 /* the key of the effect file in list 8: an item's, for one */
#define SELECTED_SLOT_ADDRESS 0x005514A1
#define PANELS_ADDRESS 0x005C25C0 /* the three battle panels of the party */
#define PANEL_SIZE 0xCF0u
#define PANEL_WORDS 0x124u
#define EARLIER_CLEAR_ADDRESS 0x007E806C /* a name read from Episode II's clear data */
#define SPOILS_ADDRESS 0x00ABD2B0        /* what the won battle pays */
#define SCENE_FRAMES_ADDRESS 0x00ABD31C
#define ES_FRAMES_ADDRESS 0x00AC7DBC

static int stats_byte(const BattleStats *pool, uint32_t offset, uint8_t *out) {
    const uint32_t within = offset % STATS_SIZE;

    if (within >= STATS_PLAIN)
        return 0;
    *out = pool != NULL ? ((const uint8_t *)&pool[offset / STATS_SIZE])[within] : 0;
    return 1;
}

/* The music player's sectors. The set counts a battle's start by the original reading "unknown" between two
 * tracks, which is given for one whole frame for every file started however fast the port reads it. */
static uint32_t music_value;
static int music_sampled; /* music_value is this frame's */

static void new_frame(void) {
    music_sampled = 0;
}

static uint32_t music_sample(void) {
    static uint32_t seen;
    const SoundSlot *slot = x3_soundSlotGet(0);
    uint32_t starts = 0;

    if (slot == NULL || slot->stream == NULL)
        return X3_SND_STREAM_SECTORS_UNKNOWN;

    const uint32_t sectors = x3_snd_stream_file_sectors(slot->stream, &starts);

    if (starts == seen)
        return sectors;
    seen = starts;
    return X3_SND_STREAM_SECTORS_UNKNOWN;
}

static uint32_t music_sectors(void) {
    if (!music_sampled) {
        music_value = music_sample();
        music_sampled = 1;
    }
    return music_value;
}

static int read_byte(uint32_t address, uint8_t *out) {
    for (size_t i = 0; i < sizeof kMapped / sizeof kMapped[0]; i++) {
        const Mapped *m = &kMapped[i];

        if (address >= m->address && address - m->address < m->size) {
            *out = (m->overlay == 0 || x3_overlay_current() == m->overlay)
                       ? ((const uint8_t *)m->start)[address - m->address]
                       : 0;
            return 1;
        }
    }

    uint32_t word = 0, at = 0;

    if (address >= KEY_SLOTS_ADDRESS && address < KEY_SLOTS_ADDRESS + 18 * STATS_SIZE)
        return stats_byte(x3_gBattleKeySlots, address - KEY_SLOTS_ADDRESS, out);
    if (address >= POOL_A_ADDRESS && address < POOL_A_ADDRESS + 10 * STATS_SIZE)
        return stats_byte(x3_overlay_current() == 2 ? x3_gBattlePoolA : NULL, address - POOL_A_ADDRESS, out);
    if (address >= POOL_B_ADDRESS && address < POOL_B_ADDRESS + 5 * STATS_SIZE)
        return stats_byte(x3_overlay_current() == 2 ? x3_gBattlePoolB : NULL, address - POOL_B_ADDRESS, out);
    if (address >= PANELS_ADDRESS && address < PANELS_ADDRESS + 3 * PANEL_SIZE) {
        const SlotRecord *panel = &x3_gLayoutSlotRecords[(address - PANELS_ADDRESS) / PANEL_SIZE];
        const uint32_t within = (address - PANELS_ADDRESS) % PANEL_SIZE;

        if (within < PANEL_WORDS || within >= PANEL_WORDS + 40)
            return 0;
        *out = ((const uint8_t *)&panel->wordE)[within - PANEL_WORDS];
        return 1;
    }
    if (address >= SPOILS_ADDRESS && address < SPOILS_ADDRESS + 0x6C) {
        *out = x3_overlay_current() == 2 ? ((const uint8_t *)x3_battleSpoilsGet())[address - SPOILS_ADDRESS] : 0;
        return 1;
    }
    if (address >= EARLIER_CLEAR_ADDRESS && address < EARLIER_CLEAR_ADDRESS + 6) {
        /* Not the data itself: the game keeps only that it found them. */
        *out = x3_gEpisodeTwoBonusFlag ? (uint8_t) "Vector"[address - EARLIER_CLEAR_ADDRESS] : 0;
        return 1;
    }
    /* A chapter's end is the set's place number with the closing scene's stream and movie running. The port has
     * no handles like the original's, and its places for those scenes are entered only there: they read as
     * running. The first byte is the state of the original's second stream player, sound slot 1 here (seen
     * playing at places 7036 and 7300). It stays fixed, as a chapter's end whose scene the port ran under
     * another state would never count. */
    if (address == STREAM_STATE_ADDRESS) {
        *out = 3;
        return 1;
    }
    if (address == MOVIE_A_ADDRESS || address == MOVIE_B_ADDRESS) {
        *out = 6;
        return 1;
    }
    if (address == SELECTED_SLOT_ADDRESS) {
        *out = (uint8_t)x3_achSelectedSlot();
        return 1;
    }

    if (address >= WAIT_FRAMES_ADDRESS && address < WAIT_FRAMES_ADDRESS + 4) {
        at = address - WAIT_FRAMES_ADDRESS;
        word = (uint32_t)x3_gGameLoopRuntimeStorage.waitFrames;
    } else if (address >= SCENE_FRAMES_ADDRESS && address < SCENE_FRAMES_ADDRESS + 4) {
        at = address - SCENE_FRAMES_ADDRESS;
        word = x3_overlay_current() == 2 ? (uint32_t)x3_battleSceneFrameCountGet() : 0;
    } else if (address >= ES_FRAMES_ADDRESS && address < ES_FRAMES_ADDRESS + 4) {
        at = address - ES_FRAMES_ADDRESS;
        word = x3_overlay_current() == 2 ? (uint32_t)x3_gRoboBattleTable.frameCounter : 0;
    } else if (address >= EFFECT_KEY_ADDRESS && address < EFFECT_KEY_ADDRESS + 4) {
        at = address - EFFECT_KEY_ADDRESS;
        word = x3_overlay_current() == 2 ? (uint32_t)x3_battleRecordBlockGet()->unk_428 : 0;
    } else if (address >= LOADED_EFFECT_ADDRESS && address < LOADED_EFFECT_ADDRESS + 4) {
        at = address - LOADED_EFFECT_ADDRESS;
        word = (uint32_t)x3_svResourceTypeLists[8].effectKey;
    } else {
        return 0;
    }
    *out = (uint8_t)(word >> (8 * at));
    return 1;
}

/* A read that leaves what the port knows reads as nothing, as a whole. */
static uint32_t read_mapped(uint32_t address, uint8_t *buffer, uint32_t num_bytes) {
    if (address >= MUSIC_SECTORS_ADDRESS && address - MUSIC_SECTORS_ADDRESS < 4 &&
        num_bytes <= 4 - (address - MUSIC_SECTORS_ADDRESS)) {
        const uint32_t sectors = music_sectors(), at = address - MUSIC_SECTORS_ADDRESS;

        for (uint32_t i = 0; i < num_bytes; i++)
            buffer[i] = (uint8_t)(sectors >> (8 * (at + i)));
        return num_bytes;
    }
    for (uint32_t i = 0; i < num_bytes; i++)
        if (!read_byte(address + i, &buffer[i]))
            return 0;
    return num_bytes;
}

static int at_title(void) {
    return x3_overlay_current() == 1; /* the logos and the title */
}

const ZGameAchievements x3_achievements = {
    .discs = kDiscs,
    .disc_count = sizeof kDiscs / sizeof kDiscs[0],
    .read = read_mapped,
    .screen_frames = NULL, /* its 60 Hz screens count logic frames */
    .new_frame = new_frame,
    .at_title = at_title,
};
