/* The battle tools of the port, see x3_battle_tools.h. */
#include "x3_battle_tools.h"

#include "x3_autosave.h"

#include "x3_battle_pilot.h"
#include "x3_battle_report.h"
#include "x3_boot.h"
#include "x3_cheats.h"
#include "x3_debug_data.h"
#include "x3_debug_tools.h"
#include "x3_detectors.h"
#include "x3_effect_probe.h"
#include "main/battle_shared.h"
#include "main/characterResourceTable.h"
#include "main/equipSkill.h"
#include "main/gameLoop.h"
#include "main/gameLoopRuntime.h"
#include "main/partyRoster.h"
#include "main/rg_dispmodel.h"
#include "ov02/battle_advance.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_drops.h"
#include "ov02/battle_unit_slots.h"
#include "ov02/boost_gauge.h"
#include "ov02/calc.h"
#include "ov02/exp_record.h"
#include "ov02/formation_records.h"
#include "ov02/unit_tbl.h"

#include "zohar/zdbg_content.h"
#include "zohar/zgame.h"
#include "zohar/zlog.h"
#include "zohar/zrt.h"
#include "zohar/zstr.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void x3_battleRequestSet(s32 effectMode, s32 first, s32 second, s32 third, s32 audibleFlag);

/* The formations of the battle data (formationPickEntry scans 1 to 400). */
#define FORMATION_FIRST 1
#define FORMATION_LAST 400
/* The key of a battle map (setBattleMap): this base plus the map's number, which the formations name as their rank. */
#define BATTLE_MAP_BASE 0x1010000u
/* The enemy ids a battle request carries (gameRequestScriptedBattle copies three). */
#define REQUEST_IDS 3
/* The loop flags the tools read beyond gameLoop.h's: a place is loading, a battle is requested. */
#define LOOP_FLAG_LOADING 0x1
#define LOOP_FLAG_BATTLE_REQUEST 0x10000
/* The player unit's model flag that tells that the player takes the pad (gameMainPlayStep). */
#define MODEL_PLAYER_CONTROLLED 0x400000
/* The party's units, by key: 1 to 17. */
#define PARTY_KEYS 17
#define PARTY_SIZE 3
#define MEMBER_FIRST 1
#define MEMBER_LAST_CHARACTER 10
#define MEMBER_FIRST_ES BATTLE_ROSTER1_FIRST_ENTRY_ID
#define MEMBER_LAST_ES BATTLE_ROSTER1_LAST_ENTRY_ID
/* Player model flag bit 0x100: enlarged E.S. field unit (sets battleFlags |= 1 in gameRequestScriptedBattle). */
#define MODEL_ES_FLAG 0x100
/* Skill board unlock bits (0x04 | 0x08 | 0x10) opening rows 1-6 of pages 2 and 3. */
#define SKILL_BOARD_UNLOCK_ALL 0x1C

static struct {
    int pilot, turn_limit, invincible, ichigeki, defeat, stock, quit;
    int party[PARTY_SIZE];
    int party_set;
    int level;
    int learn;
    int pending;       /* the formation of battle= not yet requested */
    int battle_due;    /* main_turn decided the field is ready for battle= */
    int asked;         /* the formation the next battle was asked with, 0 for one the game started */
    int setup_applied; /* party=/level=/learn= already applied by request before battle_tools_begin */
    int in_battle, after_battle;
    int levels[PARTY_KEYS + 1]; /* the levels of the party when the battle began */
} tools;

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x3.battle");
    return channel;
}

/* ---- The game arguments ---- */

static int read_int(const char *text, int *out) {
    char *end;
    long value;

    if (!text || !*text)
        return 0;
    value = strtol(text, &end, 0);
    if (*end)
        return 0;
    *out = (int)value;
    return 1;
}

static int read_bool(const char *text, int *out) {
    if (!strcmp(text, "1") || !strcmp(text, "on") || !strcmp(text, "true") || !strcmp(text, "yes")) {
        *out = 1;
        return 1;
    }
    if (!strcmp(text, "0") || !strcmp(text, "off") || !strcmp(text, "false") || !strcmp(text, "no")) {
        *out = 0;
        return 1;
    }
    return 0;
}

static int read_invincible(const char *text, int *out) {
    static const char *const names[] = {"off", "party", "enemy", "both"};
    int i;

    for (i = 0; i < 4; i++) {
        if (!strcmp(text, names[i])) {
            *out = i;
            return 1;
        }
    }
    if (!strcmp(text, "none") || !strcmp(text, "0")) {
        *out = X3_INVINCIBLE_NONE;
        return 1;
    }
    return 0;
}

static int member_id_valid(int id) {
    return (id >= MEMBER_FIRST && id <= MEMBER_LAST_CHARACTER) || (id >= MEMBER_FIRST_ES && id <= MEMBER_LAST_ES);
}

static int read_party(const char *text) {
    int party[PARTY_SIZE] = {0, 0, 0};
    int count = 0, has_char = 0, has_es = 0;
    char copy[64];
    char *field, *next;

    if (!text || !*text || strlen(text) >= sizeof(copy))
        return 0;
    strcpy(copy, text);
    for (field = copy; field; field = next) {
        int id = 0;

        if (count >= PARTY_SIZE)
            return 0;
        next = strchr(field, '+');
        if (next)
            *next++ = 0;
        if (!read_int(field, &id) || (id != 0 && !member_id_valid(id)))
            return 0;
        if (id >= MEMBER_FIRST && id <= MEMBER_LAST_CHARACTER)
            has_char = 1;
        else if (id >= MEMBER_FIRST_ES && id <= MEMBER_LAST_ES)
            has_es = 1;
        party[count++] = id;
    }
    if (has_char && has_es)
        return 0;
    memcpy(tools.party, party, sizeof(party));
    tools.party_set = 1;
    return 1;
}

int x3_battle_tools_read(const char *key, const char *value) {
    int number, ok;
    int *flag = 0;

    if (!key || !value)
        return 0;
    if (!strcmp(key, "pilot")) {
        ok = read_bool(value, &number);
        if (ok)
            x3_battle_pilot_enable(number);
    } else if (!strcmp(key, "turns")) {
        ok = read_int(value, &number) && number >= 0;
        if (ok)
            tools.turn_limit = number;
    } else if (!strcmp(key, "party")) {
        ok = read_party(value);
    } else if (!strcmp(key, "level")) {
        ok = read_int(value, &number) && number >= 1 && number <= EXP_LEVEL_LIMIT;
        if (ok)
            tools.level = number;
    } else if (!strcmp(key, "invincible")) {
        ok = read_invincible(value, &number);
        if (ok)
            tools.invincible = number;
    } else {
        if (!strcmp(key, "ichigeki"))
            flag = &tools.ichigeki;
        else if (!strcmp(key, "defeat"))
            flag = &tools.defeat;
        else if (!strcmp(key, "stock"))
            flag = &tools.stock;
        else if (!strcmp(key, "learn"))
            flag = &tools.learn;
        else if (!strcmp(key, "quit"))
            flag = &tools.quit;
        else
            return 0;
        ok = read_bool(value, &number);
        if (ok)
            *flag = number;
    }
    if (!ok)
        zlog_write(log_channel(), ZLOG_WARN, "battle tools: %s=%s is not a value of %s, ignored", key, value, key);
    return 1;
}

int x3_battle_tools_read_argument(const char *argument) {
    char key[32];
    const char *equals;
    size_t length;

    if (!argument)
        return 0;
    equals = strchr(argument, '=');
    if (!equals)
        return 0;
    length = (size_t)(equals - argument);
    if (length == 0 || length >= sizeof(key))
        return 0;
    memcpy(key, argument, length);
    key[length] = 0;
    return x3_battle_tools_read(key, equals + 1);
}

int x3_battle_tools_read_list(const char *text) {
    char item[64];
    int all = 1;

    while (text && *text) {
        const char *comma = strchr(text, ',');
        size_t length = comma ? (size_t)(comma - text) : strlen(text);

        if (length > 0) {
            if (length >= sizeof(item))
                length = sizeof(item) - 1;
            memcpy(item, text, length);
            item[length] = 0;
            if (!x3_battle_tools_read_argument(item)) {
                zlog_write(log_channel(), ZLOG_WARN, "battle tools: %s is not a key of battle=, ignored", item);
                all = 0;
            }
        }
        text = comma ? comma + 1 : 0;
    }
    return all;
}

int x3_battle_tools_read_battle(const char *text) {
    char *end;
    long formation;

    if (!text)
        return 0;
    formation = strtol(text, &end, 0);
    if (end == text || (*end && *end != ',') || formation < FORMATION_FIRST || formation > FORMATION_LAST) {
        zlog_write(log_channel(), ZLOG_WARN, "battle=%s: the formation is a number from %d to %d", text,
                   FORMATION_FIRST, FORMATION_LAST);
        return 0;
    }
    tools.pending = (int)formation;
    if (*end == ',')
        x3_battle_tools_read_list(end + 1);
    return 1;
}

int x3_battle_tools_battle_pending(void) {
    return tools.pending;
}

/* ---- The switches ---- */

void x3_battle_tools_set_invincible(int who) {
    tools.invincible = who >= X3_INVINCIBLE_NONE && who <= X3_INVINCIBLE_BOTH ? who : X3_INVINCIBLE_NONE;
}
int x3_battle_tools_invincible(void) {
    return tools.invincible;
}
void x3_battle_tools_set_ichigeki(int on) {
    tools.ichigeki = on != 0;
}
int x3_battle_tools_ichigeki(void) {
    return tools.ichigeki;
}
void x3_battle_tools_set_defeat(int on) {
    tools.defeat = on != 0;
}
int x3_battle_tools_defeat(void) {
    return tools.defeat;
}
void x3_battle_tools_set_stock(int on) {
    tools.stock = on != 0;
}
int x3_battle_tools_stock(void) {
    return tools.stock;
}
int x3_battle_tools_turn_limit(void) {
    return tools.turn_limit;
}
int x3_battle_tools_level(void) {
    return tools.level;
}
int x3_battle_tools_learn(void) {
    return tools.learn;
}

int x3_battle_tools_raise_member(int id, int level) {
    BattleStats *slot;
    const BattleStats *total;
    int current;

    if (!member_id_valid(id) || !x3_debug_data_ready())
        return -1;
    slot = x3_battleEntrySlot(id);
    if (!slot)
        return -1;
    if (level > EXP_LEVEL_LIMIT)
        level = EXP_LEVEL_LIMIT;
    current = slot->expLevel;
    while (current < level && current < EXP_LEVEL_LIMIT) {
        const ExpRecord *record = x3_expRecordGet(id);
        int start = current, gained, lv;

        if (!record)
            break;
        gained = x3_expAdd(id, record->expToNext > 0 ? record->expToNext : 1);
        if (gained <= 0)
            break;
        for (lv = start + 1; lv <= start + gained; lv++)
            x3_groupEntryApply(id, lv);
        current = slot->expLevel;
    }
    total = x3_unitGetValueById(id);
    if (total) {
        slot->hp = total->maxHp;
        slot->ep = total->maxEp;
    }
    return slot->expLevel;
}

int x3_battle_tools_set_start(const char *party, int level, int learn) {
    int ok = 1;

    tools.level = level < 0 ? 0 : level > EXP_LEVEL_LIMIT ? EXP_LEVEL_LIMIT : level;
    tools.learn = learn != 0;
    tools.party_set = 0;
    if (party != 0 && party[0] != 0)
        ok = read_party(party);
    return ok;
}

static void learn_all(void) {
    int id, lv, page, row, col, item, last;

    if (!x3_debug_data_ready())
        return;
    x3_gBattleRosterTable.unlockFlags |= SKILL_BOARD_UNLOCK_ALL;
    for (id = MEMBER_FIRST; id <= MEMBER_LAST_CHARACTER; id++) {
        for (lv = 1; lv <= EXP_LEVEL_LIMIT; lv++)
            x3_groupEntryApply(id, lv);
    }
    for (id = MEMBER_FIRST; id < BATTLE_ROSTER0_CURSOR_ENTRY_ID_LIMIT; id++) {
        for (page = 0; page < 4; page++) {
            for (row = 0; row < 8; row++) {
                int cols;

                if (!x3_skillBoardRowVisible(id, page, row))
                    continue;
                cols = row == 7 ? 1 : 4;
                for (col = 0; col < cols; col++) {
                    if (!x3_skillBoardRowBitTest(id, page, row, col) &&
                        x3_skillBoardNodeValueGet(id, page, row, col) != 0)
                        x3_skillBoardNodeLearn(id, page, row, col);
                }
            }
        }
    }
    last = x3_debug_item_last(0);
    for (item = 1; item <= last; item++) {
        if (x3_itemCountGet(0, item) < 99)
            x3_itemCountSet(0, item, 99);
    }
    for (id = MEMBER_FIRST; id <= MEMBER_LAST_ES; id++) {
        BattleStats *slot;
        const BattleStats *total;

        if (!member_id_valid(id))
            continue;
        slot = x3_battleEntrySlot(id);
        total = x3_unitGetValueById(id);
        if (slot && total) {
            slot->hp = total->maxHp;
            slot->ep = total->maxEp;
        }
    }
}

static int party_is_es(void) {
    int i;

    for (i = 0; i < PARTY_SIZE; i++) {
        const int id = tools.party[i];

        if (id != 0 && (id >= MEMBER_FIRST_ES || x3_characterInfoHasFlag800(id)))
            return 1;
    }
    return 0;
}

static void apply_party_setup(int rebuild_player) {
    int i, roster_index;

    if (tools.party_set) {
        const int es_roster = party_is_es();
        BattleRoster *roster = x3_battleRosterGet(es_roster);
        int cursor = 0, count = 0;

        roster->entryIdCount = 0;
        roster->cursor = 0;
        for (i = 0; i < PARTY_SIZE; i++) {
            const int id = tools.party[i];

            if (id == 0)
                continue;
            if ((id >= MEMBER_FIRST_ES) != es_roster)
                continue;
            x3_battleRosterEntryIdAdd(id);
            if (!es_roster && count == 0 && id >= BATTLE_ROSTER0_CURSOR_ENTRY_ID_LIMIT)
                cursor = -1;
            if (!es_roster && cursor < 0 && id < BATTLE_ROSTER0_CURSOR_ENTRY_ID_LIMIT)
                cursor = count;
            count++;
        }
        if (count > 0) {
            x3_battleCurrentRosterIndexSet(es_roster);
            x3_battleRosterCursorSet(cursor >= 0 ? cursor : 0, es_roster);
            if (rebuild_player) {
                RgDispModel *player;

                x3_battleRosterCacheRefresh();
                player = x3_RgDispModelFindByKey(0);
                if (player != 0) {
                    if (es_roster)
                        player->modelFlags |= MODEL_ES_FLAG;
                    else
                        player->modelFlags &= ~MODEL_ES_FLAG;
                }
                if (es_roster)
                    x3_gBattleRequest.battleFlags |= 1;
            } else if (!es_roster) {
                x3_formationBuild();
            }
        }
    }
    roster_index = x3_battleCurrentRosterIndexGet();
    if (tools.level > 0) {
        const int count = x3_battleRosterEntryIdCountGet(roster_index);

        for (i = 0; i < count; i++) {
            const int id = x3_battleRosterEntryIdGet(i, roster_index);

            if (member_id_valid(id))
                x3_battle_tools_raise_member(id, tools.level);
        }
    }
    if (tools.learn)
        learn_all();
}

/* ---- The state of the game ---- */

int x3_battle_tools_in_battle(void) {
    return tools.in_battle;
}

int x3_battle_tools_after_battle(void) {
    return tools.after_battle;
}

int x3_battle_tools_place_has_map(void) {
    /* The script of a place with battles names its battle map (setBattleMap), and the place's set-up loads the battle
     * script of that map. Without one the battle's scene step finds no script image and waits for good, as the
     * original would. */
    return GAME_LOOP_BLOCK->pendingHandle != 0;
}

int x3_battle_tools_request_fits(int count, const int *ids) {
    /* formationPickEntry's rule: a formation whose lead is the request's first enemy, whose rank is none or the
     * place's battle map, and whose enemies the request all names. Without one the battle would hold the lead
     * enemy alone and outside its map, whose battle script has not loaded its model. */
    const unsigned int map = (unsigned int)GAME_LOOP_BLOCK->activeHandle;
    const int rank = map > BATTLE_MAP_BASE ? (int)(map - BATTLE_MAP_BASE) : 0;
    int formation, i, k;

    for (formation = FORMATION_FIRST; formation <= FORMATION_LAST; formation++) {
        const BlockEntry *entry = x3_battleFormationEntryGet(formation);
        int listed = 1;

        if (count <= 0 || entry->ids[0] != ids[0] || (entry->unk_06 != 0 && entry->unk_06 != rank))
            continue;
        for (i = 0; i < 5 && listed; i++) {
            if (entry->ids[i] == 0)
                continue;
            for (k = 0; k < count && entry->ids[i] != ids[k]; k++) {
            }
            listed = k < count;
        }
        if (listed)
            return 1;
    }
    return 0;
}

int x3_battle_tools_field_in_control(void) {
    /* The rule of the automatic save and of the debug gate: the field runs its play step with the place loaded and
     * faded in, no menu or event has the pad, and the player's unit takes the stick. */
    return !tools.in_battle && x3_autosave_wait_reason() == 0;
}

static int unit_key(const BattleUnit *unit) {
    return unit && unit->stats ? unit->stats->lookupKey : -1;
}

static int unit_side(const BattleUnit *unit) {
    return unit_key(unit) >= X3_BATTLE_PARTY_KEY_LIMIT;
}

/* The units the battle has had, in the order they came: a unit's number in the report is its place here, so that two
 * enemies of one kind are two units. A record of the pool that a later unit of another key takes is a new unit. */
#define SEEN_LIMIT 32
static struct {
    const BattleUnit *unit;
    int key;
} seen[SEEN_LIMIT];
static int seen_count;

int x3_battle_tools_unit_number(const BattleUnit *unit) {
    const int key = unit_key(unit);
    int i;

    if (key < 0)
        return -1;
    for (i = seen_count - 1; i >= 0; i--)
        if (seen[i].unit == unit && seen[i].key == key)
            return i;
    if (seen_count >= SEEN_LIMIT)
        return -1;
    seen[seen_count].unit = unit;
    seen[seen_count].key = key;
    return seen_count++;
}

static int number_side(int number) {
    return number >= 0 && number < seen_count ? seen[number].key >= X3_BATTLE_PARTY_KEY_LIMIT : -1;
}

static int unit_alive(const BattleUnit *unit) {
    return unit && unit->stats && !(unit->targetingFlags & BATTLE_UNIT_UNTARGETABLE) && unit->stats->hp > 0;
}

BattleUnit *x3_battle_tools_unit_at(int slot) {
    BattleUnit **units;
    const int count = x3_unitTblGet(2, &units);

    if (!tools.in_battle || slot < 0 || slot >= count)
        return 0;
    return units[slot] && units[slot]->stats ? units[slot] : 0;
}

/* ---- Requesting a battle ---- */

static void say(char *out, size_t size, const char *key, int a, int b) {
    char first[16], second[16];
    const char *args[2] = {first, second};

    snprintf(first, sizeof(first), "%d", a);
    snprintf(second, sizeof(second), "%d", b);
    x3_debug_format(out, size, 0, key, args, 2);
}

int x3_battle_tools_request(int formation, char *why, size_t size) {
    const BlockEntry *entry;
    int ids[REQUEST_IDS] = {0, 0, 0};
    int count = 0, i, j;

    if (!x3_debug_data_ready()) {
        say(why, size, "x3.debug.battle.not_ready", 0, 0);
        return 0;
    }
    if (!x3_battle_tools_field_in_control()) {
        say(why, size, "x3.debug.battle.busy", 0, 0);
        return 0;
    }
    if (!x3_battle_tools_place_has_map()) {
        say(why, size, "x3.debug.battle.no_map", 0, 0);
        return 0;
    }
    entry = formation >= FORMATION_FIRST && formation <= FORMATION_LAST ? x3_battleFormationEntryGet(formation) : 0;
    if (!entry || entry->ids[0] == 0) {
        say(why, size, "x3.debug.battle.no_formation", formation, 0);
        return 0;
    }
    /* formationPickEntry takes a formation whose first id is the request's first and whose ids the request all
     * names: the request carries the formation's distinct ids, the lead first. */
    for (i = 0; i < 5; i++) {
        if (entry->ids[i] == 0)
            continue;
        for (j = 0; j < count && ids[j] != entry->ids[i]; j++) {
        }
        if (j < count)
            continue;
        if (count == REQUEST_IDS) {
            say(why, size, "x3.debug.battle.too_many", formation, 0);
            return 0;
        }
        ids[count++] = entry->ids[i];
    }
    if (!x3_battle_tools_request_fits(count, ids)) {
        say(why, size, "x3.debug.battle.other_map", formation, entry->unk_06);
        return 0;
    }
    tools.asked = formation;
    apply_party_setup(1);
    tools.setup_applied = !(tools.party_set && party_is_es());
    x3_battleRequestSet(count, ids[0], ids[1], ids[2], 1);
    zlog_write(log_channel(), ZLOG_INFO,
               "battle: formation %d requested with enemies %d %d %d (rank %d, the place's battle map 0x%X)", formation,
               ids[0], ids[1], ids[2], entry->unk_06, (unsigned int)GAME_LOOP_BLOCK->activeHandle);
    say(why, size, "x3.debug.battle.requested", formation, 0);
    return 1;
}

/* ---- The hooks ---- */

static void report_units(void) {
    BattleUnit **units;
    const int count = x3_unitTblGet(2, &units);
    int i;

    for (i = 0; i < count; i++)
        if (units[i] && units[i]->stats)
            x3_battle_report_unit(x3_battle_tools_unit_number(units[i]), unit_key(units[i]), unit_side(units[i]),
                                  units[i]->stats->maxHp, units[i]->stats->expLevel);
}

void x3_battle_tools_begin(void) {
    int key;

    tools.in_battle = 1;
    tools.after_battle = 0;
    seen_count = 0;
    if (!tools.setup_applied && (tools.party_set || tools.level > 0 || tools.learn))
        apply_party_setup(0);
    tools.setup_applied = 0;
    for (key = 1; key <= PARTY_KEYS; key++)
        tools.levels[key] = x3_gBattleKeySlots[key - 1].expLevel;
    x3_battle_report_begin(tools.asked, x3_advanceBlockGet()->blockEntryNumber, x3_gBattleRequest.battleFlags,
                           tools.turn_limit);
    tools.asked = 0;
    /* The units the set-up created before this point. */
    report_units();
    x3_battle_pilot_begin();
}

void x3_battle_tools_end(void) {
    extern s32 x3_gSoftResetPressed;
    const AdvanceBlock *advance = x3_advanceBlockGet();
    const BattleSpoils *spoils = x3_battleSpoilsGet();
    int status = advance->advanceStatus;

    /* The detectors no longer wait for the battle's last turn: a soft reset leaves the battle inside a turn. */
    x3_detect_battle_end();
    if (!tools.in_battle)
        return;
    if (x3_gSoftResetPressed)
        status = X3_BATTLE_END_RESET;
    else if (status < X3_BATTLE_END_RUNNING || status > X3_BATTLE_END_ENEMIES_FLED)
        status = X3_BATTLE_END_RUNNING;
    x3_battle_report_end(status, advance->roundCount);
    if (spoils)
        x3_battle_report_result(spoils->exp, spoils->skillPoints, spoils->moneyEarned, spoils->itemCount);
    zlog_write(log_channel(), ZLOG_INFO, "battle: formation %d ended %s after %lu turns", advance->blockEntryNumber,
               x3_battle_report_end_name(status), x3_battle_report_turns());
    x3_battle_pilot_end();
    x3_effect_probe_battle_end();
    tools.in_battle = 0;
    tools.after_battle = 1;
}

void x3_battle_tools_frame(void) {
    if (!tools.in_battle)
        return;
    x3_effect_probe_frame();
    if (tools.stock) {
        struct BoostGauge *gauge = x3_boostGaugeAt(0);

        if (gauge)
            gauge->stock = gauge->maxStock;
    }
}

void x3_battle_tools_unit(BattleUnit *unit, int side) {
    if (!unit || !unit->stats)
        return;
    x3_battle_report_unit(x3_battle_tools_unit_number(unit), unit_key(unit), side != 0, unit->stats->maxHp,
                          unit->stats->expLevel);
}

void x3_battle_tools_turn(BattleUnit *unit, int round) {
    if (!unit || !unit->stats)
        return;
    x3_detect_battle_turn(1, unit_side(unit) == 0);
    x3_battle_report_turn(x3_battle_tools_unit_number(unit), unit_side(unit), round);
}

void x3_battle_tools_turn_end(BattleUnit *unit) {
    x3_detect_battle_turn(0, unit_side(unit) == 0);
}

void x3_battle_tools_command(BattleUnit *unit, int kind, int argument) {
    x3_battle_report_command(x3_battle_tools_unit_number(unit), kind, argument);
}

void x3_battle_tools_hit_begin(BattleUnit *attacker, BattleUnit *target, int kind, int result) {
    x3_battle_report_hit_begin(x3_battle_tools_unit_number(attacker), x3_battle_tools_unit_number(target), kind,
                               result);
}

void x3_battle_tools_hit_end(void) {
    x3_battle_report_hit_end();
}

int x3_battle_tools_hp(BattleUnit *unit, int before, int after) {
    const int attacker = x3_battle_report_attacker();
    int kept = after;

    if (!unit || !unit->stats)
        return after;
    if (tools.in_battle && after < before) {
        const int side = unit_side(unit);
        const int held = side ? (tools.invincible & X3_INVINCIBLE_ENEMY) : (tools.invincible & X3_INVINCIBLE_PARTY);

        if (held)
            kept = before;
        else if (side && number_side(attacker) == 0 && tools.ichigeki)
            kept = 0;
        else if (!side && number_side(attacker) == 1 && tools.defeat)
            kept = 0;
    }
    x3_battle_report_hp(x3_battle_tools_unit_number(unit), after - before, before, kept);
    return kept;
}

void x3_battle_tools_effect(int key) {
    x3_battle_report_effect(key);
}

void x3_battle_tools_main_turn(void) {
    if (tools.after_battle && !x3_boot_in_game()) {
        /* The defeat took the session back to the title. */
        tools.after_battle = 0;
        if (tools.quit)
            zrt_coop_request_exit(Z_EXIT_QUIT);
        return;
    }
    if (!x3_battle_tools_field_in_control())
        return;
    if (tools.after_battle) {
        int key;

        tools.after_battle = 0;
        for (key = 1; key <= PARTY_KEYS; key++) {
            const int level = x3_gBattleKeySlots[key - 1].expLevel;

            if (level != tools.levels[key])
                x3_battle_report_level(key, tools.levels[key], level);
        }
        if (tools.quit) {
            zlog_write(log_channel(), ZLOG_INFO, "battle: over and the field has the control, quit=1 ends the run");
            zrt_coop_request_exit(Z_EXIT_QUIT);
        }
        return;
    }
    if (tools.pending)
        tools.battle_due = 1;
}

void x3_battle_tools_battle_start(void) {
    char why[160];
    int formation;

    if (!tools.battle_due)
        return;
    tools.battle_due = 0;
    if (!tools.pending)
        return;
    formation = tools.pending;
    tools.pending = 0;
    if (!x3_battle_tools_request(formation, why, sizeof(why)))
        zlog_write(log_channel(), ZLOG_WARN, "battle=%d: %s", formation, why);
}

/* ---- The actions ---- */

static int set_side_hp(int side, int tool) {
    BattleUnit **units;
    const int count = x3_unitTblGet(side, &units);
    int i, done = 0;

    for (i = 0; i < count; i++) {
        if (!unit_alive(units[i]))
            continue;
        /* calcHp itself, so that the hook sees the change; the switches do not hold a tool's change. */
        {
            const int saved = tools.invincible;
            const bool saved_cheat = x3_cheat_no_damage();

            tools.invincible = X3_INVINCIBLE_NONE;
            x3_cheat_set_no_damage(false);
            x3_calcHp(units[i], -units[i]->stats->hp);
            x3_cheat_set_no_damage(saved_cheat);
            tools.invincible = saved;
        }
        x3_battle_report_tool(x3_battle_tools_unit_number(units[i]), tool, 0);
        done++;
    }
    return done;
}

int x3_battle_tools_finish(int party_wins, char *out, size_t size) {
    if (!tools.in_battle) {
        say(out, size, "x3.debug.battle.no_battle", 0, 0);
        return 0;
    }
    set_side_hp(party_wins ? 1 : 0, party_wins ? X3_BATTLE_TOOL_WIN : X3_BATTLE_TOOL_LOSE);
    say(out, size, party_wins ? "x3.debug.battle.won" : "x3.debug.battle.lost", 0, 0);
    return 1;
}

int x3_battle_tools_set_hp(int slot, int hp, char *out, size_t size) {
    BattleUnit *unit = x3_battle_tools_unit_at(slot);
    int saved;

    if (!tools.in_battle) {
        say(out, size, "x3.debug.battle.no_battle", 0, 0);
        return 0;
    }
    if (!unit) {
        say(out, size, "x3.debug.battle.no_unit", slot, 0);
        return 0;
    }
    if (hp < 0)
        hp = 0;
    if (hp > unit->stats->maxHp)
        hp = unit->stats->maxHp;
    saved = tools.invincible;
    {
        const bool saved_cheat = x3_cheat_no_damage();

        tools.invincible = X3_INVINCIBLE_NONE;
        x3_cheat_set_no_damage(false);
        x3_calcHp(unit, hp - unit->stats->hp);
        x3_cheat_set_no_damage(saved_cheat);
    }
    tools.invincible = saved;
    x3_battle_report_tool(x3_battle_tools_unit_number(unit), X3_BATTLE_TOOL_SET_HP, hp);
    say(out, size, "x3.debug.battle.hp_set", slot, unit->stats->hp);
    return 1;
}

static const char *no_battle(void *user) {
    (void)user;
    return tools.in_battle ? 0 : zstr_get("x3.debug.battle.no_battle");
}

static const char *not_in_game(void *user) {
    (void)user;
    return x3_boot_in_game() ? 0 : zstr_get("x3.debug.battle.not_in_game");
}

__attribute__((weak)) const char *x3_debug_action_at_gate(void *user);
__attribute__((weak)) void x3_debug_action_take_frame(void);

static const char *start_unavailable(void *user) {
    if (x3_debug_action_at_gate)
        return x3_debug_action_at_gate(user);
    return not_in_game(user);
}

static int run_start(void *user, const int *values, const char *const *texts, char *result, size_t size) {
    (void)user;
    (void)texts;
    x3_battle_pilot_enable(values[1]);
    if (!x3_battle_tools_request(values[0], result, size))
        return Z_ERROR_BUSY;
    if (x3_debug_action_take_frame)
        x3_debug_action_take_frame();
    return Z_OK;
}

static int run_win(void *user, const int *values, const char *const *texts, char *result, size_t size) {
    (void)values;
    (void)texts;
    return x3_battle_tools_finish(user != 0, result, size) ? Z_OK : Z_ERROR_BUSY;
}

static int run_set_hp(void *user, const int *values, const char *const *texts, char *result, size_t size) {
    (void)user;
    (void)texts;
    return x3_battle_tools_set_hp(values[0], values[1], result, size) ? Z_OK : Z_ERROR_NOT_FOUND;
}

static int run_switches(void *user, const int *values, const char *const *texts, char *result, size_t size) {
    const char *args[5];
    char text[5][16];
    int i;

    (void)user;
    x3_battle_pilot_enable(values[0]);
    for (i = 1; i < 5; i++) {
        /* A switch the request does not name keeps its state. */
        if (!texts[i] || !*texts[i])
            continue;
        if (i == 1)
            x3_battle_tools_set_invincible(values[1]);
        else if (i == 2)
            tools.ichigeki = values[2] != 0;
        else if (i == 3)
            tools.defeat = values[3] != 0;
        else
            tools.stock = values[4] != 0;
    }
    snprintf(text[0], sizeof(text[0]), "%d", x3_battle_pilot_enabled());
    snprintf(text[1], sizeof(text[1]), "%d", tools.invincible);
    snprintf(text[2], sizeof(text[2]), "%d", tools.ichigeki);
    snprintf(text[3], sizeof(text[3]), "%d", tools.defeat);
    snprintf(text[4], sizeof(text[4]), "%d", tools.stock);
    for (i = 0; i < 5; i++)
        args[i] = text[i];
    x3_debug_format(result, size, 0, "x3.debug.battle.switches_set", args, 5);
    return Z_OK;
}

static int invincible_choices(void *user, ZdbgChoice *out, int max) {
    static const char *const names[] = {"off", "party", "enemy", "both"};
    static const char *const labels[] = {"x3.debug.battle.invincible.off", "x3.debug.battle.invincible.party",
                                         "x3.debug.battle.invincible.enemy", "x3.debug.battle.invincible.both"};
    int i;

    (void)user;
    for (i = 0; i < 4 && i < max; i++) {
        out[i].value = i;
        out[i].name = names[i];
        out[i].label = zstr_get(labels[i]);
    }
    return 4;
}

static void request(const char *format, ...) ZOHAR_PRINTF(1, 2);
static void request(const char *format, ...) {
    char line[128];
    va_list args;

    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    zdbg_action_request(line);
}

static int panelFormation = 1, panelSlot, panelHp;
static bool panelPilot;

static void draw_units(void *user) {
    BattleUnit **units;
    int count, i;

    (void)user;
    if (!tools.in_battle) {
        zdbg_text_wrapped("%s", zstr_get("x3.debug.battle.no_battle"));
        zdbg_input_int(zstr_get("x3.debug.battle.formation"), &panelFormation);
        zdbg_checkbox(zstr_get("x3.debug.battle.pilot"), &panelPilot);
        if (zdbg_button(zstr_get("x3.debug.action.battle_start")))
            request("x3.battle_start formation=%d pilot=%d", panelFormation, panelPilot ? 1 : 0);
        zdbg_tooltip(zstr_get("x3.debug.action.battle_start.help"));
        return;
    }
    zdbg_text("%s %d", zstr_get("x3.debug.battle.formation"), x3_advanceBlockGet()->blockEntryNumber);
    zdbg_text("%s %d", zstr_get("x3.debug.battle.round"), x3_advanceBlockGet()->roundCount);
    count = x3_unitTblGet(2, &units);
    if (zdbg_begin_table("x3.battle_units", 5, 0)) {
        zdbg_table_column(zstr_get("x3.debug.battle.slot"));
        zdbg_table_column(zstr_get("x3.debug.battle.unit"));
        zdbg_table_column(zstr_get("x3.debug.battle.hp"));
        zdbg_table_column(zstr_get("x3.debug.battle.ep"));
        zdbg_table_column(zstr_get("x3.debug.battle.state"));
        zdbg_table_headers();
        for (i = 0; i < count; i++) {
            const BattleUnit *unit = units[i];
            char name[64];
            const int key = unit_key(unit);

            if (!unit || !unit->stats)
                continue;
            if (key < X3_BATTLE_PARTY_KEY_LIMIT)
                x3_debug_member_name(key, name, sizeof(name));
            else
                x3_debug_enemy_name(key, name, sizeof(name));
            zdbg_table_next_row();
            zdbg_table_next_column();
            zdbg_text("%d", i);
            zdbg_table_next_column();
            zdbg_text("%d %s", key, name);
            zdbg_table_next_column();
            zdbg_text("%d / %d", unit->stats->hp, unit->stats->maxHp);
            zdbg_table_next_column();
            zdbg_text("%d / %d", unit->stats->ep, unit->stats->maxEp);
            zdbg_table_next_column();
            zdbg_text("%s", zstr_get(unit_alive(unit) ? "x3.debug.battle.alive" : "x3.debug.battle.down"));
        }
        zdbg_end_table();
    }
    zdbg_separator();
    if (zdbg_confirm_button(zstr_get("x3.debug.action.battle_win"), zstr_get("x3.debug.battle.win.question")))
        request("x3.battle_win");
    zdbg_same_line();
    if (zdbg_confirm_button(zstr_get("x3.debug.action.battle_lose"), zstr_get("x3.debug.battle.lose.question")))
        request("x3.battle_lose");
    zdbg_input_int(zstr_get("x3.debug.battle.slot"), &panelSlot);
    zdbg_input_int(zstr_get("x3.debug.battle.hp"), &panelHp);
    if (zdbg_button(zstr_get("x3.debug.action.battle_set_hp")))
        request("x3.battle_set_hp slot=%d hp=%d", panelSlot, panelHp);
}

void x3_battle_tools_register(void) {
    static const ZdbgParam start_params[] = {
        {"formation", ZDBG_PARAM_INT, FORMATION_FIRST, FORMATION_LAST, 1, 0},
        {"pilot", ZDBG_PARAM_BOOL, 0, 0, 0, 0},
    };
    static const ZdbgParam hp_params[] = {
        {"slot", ZDBG_PARAM_INT, 0, 7, 0, 0},
        {"hp", ZDBG_PARAM_INT, 0, 99999, 1, 0},
    };
    static const ZdbgParam switch_params[] = {
        {"pilot", ZDBG_PARAM_BOOL, 0, 0, 0, 0},    {"invincible", ZDBG_PARAM_CHOICE, 0, 0, 0, invincible_choices},
        {"ichigeki", ZDBG_PARAM_BOOL, 0, 0, 0, 0}, {"defeat", ZDBG_PARAM_BOOL, 0, 0, 0, 0},
        {"stock", ZDBG_PARAM_BOOL, 0, 0, 0, 0},
    };
    ZdbgActionDesc action;
    ZdbgPanelDesc panel;

    memset(&action, 0, sizeof(action));
    action.id = "x3.battle_start";
    action.label_key = "x3.debug.action.battle_start";
    action.help_key = "x3.debug.action.battle_start.help";
    action.audience = ZDBG_FOR_TESTER;
    action.params = start_params;
    action.param_count = 2;
    action.safe_point = ZDBG_AT_GAME_GATE;
    action.unavailable = start_unavailable;
    action.run = run_start;
    action.flags = ZDBG_CHANGES_GAME;
    zdbg_add_action(&action);

    memset(&action, 0, sizeof(action));
    action.id = "x3.battle_win";
    action.label_key = "x3.debug.action.battle_win";
    action.help_key = "x3.debug.action.battle_win.help";
    action.audience = ZDBG_FOR_TESTER;
    action.safe_point = ZDBG_AT_ANY_FRAME;
    action.unavailable = no_battle;
    action.run = run_win;
    action.user = (void *)1;
    action.flags = ZDBG_CHANGES_GAME | ZDBG_ACTION_CONFIRM;
    zdbg_add_action(&action);

    action.id = "x3.battle_lose";
    action.label_key = "x3.debug.action.battle_lose";
    action.help_key = "x3.debug.action.battle_lose.help";
    action.user = 0;
    zdbg_add_action(&action);

    memset(&action, 0, sizeof(action));
    action.id = "x3.battle_set_hp";
    action.label_key = "x3.debug.action.battle_set_hp";
    action.help_key = "x3.debug.action.battle_set_hp.help";
    action.audience = ZDBG_FOR_TESTER;
    action.params = hp_params;
    action.param_count = 2;
    action.safe_point = ZDBG_AT_ANY_FRAME;
    action.unavailable = no_battle;
    action.run = run_set_hp;
    action.flags = ZDBG_CHANGES_GAME;
    zdbg_add_action(&action);

    memset(&action, 0, sizeof(action));
    action.id = "x3.battle_switches";
    action.label_key = "x3.debug.action.battle_switches";
    action.help_key = "x3.debug.action.battle_switches.help";
    action.audience = ZDBG_FOR_TESTER;
    action.params = switch_params;
    action.param_count = 5;
    action.safe_point = ZDBG_AT_ANY_FRAME;
    action.run = run_switches;
    action.flags = ZDBG_CHANGES_GAME;
    zdbg_add_action(&action);

    memset(&panel, 0, sizeof(panel));
    panel.id = "x3.battle_units";
    panel.title_key = "x3.debug.panel.battle_units";
    panel.group = ZDBG_GROUP_TEST;
    panel.audience = ZDBG_FOR_TESTER;
    panel.help_key = "x3.debug.panel.battle_units.help";
    panel.draw = draw_units;
    panel.unavailable = not_in_game;
    panel.flags = ZDBG_CHANGES_GAME;
    zdbg_add_panel(&panel);
}
