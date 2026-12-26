/* The game's tester panels of the debug overlay (x1_debug_actions.h): where am I, travel,
 * battle, party, character, money and items, play time and save.
 *
 * The panels only read the game's records. A button queues a request of an action
 * (x1_debug_actions.c) with the same text the console and the command line take, and the field
 * runs it at its gate. Names come from the game's own text: the main menu's character names,
 * the item tables, the save screen's place names. */
#include "x1_debug_actions.h"

#include "x1_overlay.h"
#include "main/data.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/menu_1.h"
#include "main/party.h"
#include "main/script.h"
#include "main/xgl_sound.h"

#include "zohar/zdbg_content.h"
#include "zohar/zstr.h"

#include <stdio.h>
#include <string.h>

#undef printf

/* main/menu_1.c, main/map_1.c, main/party.c, main/script.c */
int x1_MenuScenarioNoGet(void);
char *x1_MapGetName(int map_no);
int x1_PartyAttackerCheck(int id);
int x1_SCRIPT_getEventActiveFlag(void);

/* ov01 */
void *x1_dataUnitOrgGet(int unitOrgId);
struct PlCharacter *x1_dataPlChaGet(int cid);
int x1_thinkNoGet(void);
int x1_monsSetNoGet(void);

#define OVERLAY_FIELD 1
#define OVERLAY_TITLE 2
#define OVERLAY_CARD_GAME 10
#define OVERLAY_CASINO 11
#define OVERLAY_AGWS_GAME 12

#define COLOR_DIM 0xFFA0A0A0u
#define COLOR_GOOD 0xFF60E060u
#define COLOR_WARN 0xFF40C0FFu

#define TEXT_SIZE 256

/* ---- Small helpers ---- */

static const char *text(const char *key) {
    return zstr_get(key);
}

static void format1(char *out, size_t size, const char *key, const char *a) {
    const char *args[1] = {a};
    x1_debug_format(out, size, 0, key, args, 1);
}

static void format2(char *out, size_t size, const char *key, const char *a, const char *b) {
    const char *args[2] = {a, b};
    x1_debug_format(out, size, 0, key, args, 2);
}

static void row(const char *label_key, const char *value, ZdbgState state, const char *tooltip_key) {
    zdbg_value_row(text(label_key), value, state);
    if (tooltip_key)
        zdbg_tooltip(text(tooltip_key));
}

static void scene_name(char *out, size_t size, int id) {
    snprintf(out, size, "%s%04d", (id & 0x10000000) ? "ev" : "cf", (id & 0x0FFFFFFF) % 10000);
}

static void time_text(char *out, size_t size, unsigned int seconds) {
    snprintf(out, size, "%u:%02u:%02u", seconds / 3600, seconds / 60 % 60, seconds % 60);
}

/* The mode of the game, named as the original's modes (main/game.h). The title's overlay also
 * runs the U.M.N. terminal, which the main program marks (x1_overlay.h). */
static const char *mode_key(void) {
    switch (x1_overlay_current()) {
    case OVERLAY_FIELD: break;
    case OVERLAY_TITLE: return x1_overlay_umn_running() ? "x1.debug.mode.umn" : "x1.debug.mode.title";
    case OVERLAY_CARD_GAME: return "x1.debug.mode.card_game";
    case OVERLAY_CASINO: return "x1.debug.mode.casino";
    case OVERLAY_AGWS_GAME: return "x1.debug.mode.agws_game";
    default: return "x1.debug.mode.other";
    }
    switch (x1_GameLoopState.kind) {
    case GAME_MODE_INIT: return "x1.debug.mode.init";
    case GAME_MODE_PAUSE: return "x1.debug.mode.pause";
    case GAME_MODE_CF_MAIN: return "x1.debug.mode.field";
    case GAME_MODE_CF_EVENT: return "x1.debug.mode.event";
    case GAME_MODE_BATTLE: return "x1.debug.mode.battle";
    case GAME_MODE_EVT_DEBUG: return "x1.debug.mode.event_debug";
    case GAME_MODE_EVT_TOOLS: return "x1.debug.mode.event_tools";
    case GAME_MODE_DEBUG_MENU: return "x1.debug.mode.debug_menu";
    default: return "x1.debug.mode.other";
    }
}

static int in_game_loop(void) {
    return x1_overlay_current() == OVERLAY_FIELD;
}

/* The place of the current map: the save screen's name when the map has a save point, else
 * the name of its map model. */
static void place_text(char *out, size_t size, int english) {
    int map = x1_GameLoopState.map_number;
    const char *place = x1_debug_place_name(map);
    const char *model = map >= 0 ? x1_MapGetName(map) : 0;
    char number[16];
    const char *args[3];

    snprintf(number, sizeof(number), "%d", map);
    args[0] = number;
    args[1] = place ? place : (model ? model : "");
    args[2] = model ? model : "";
    if (map < 0)
        x1_debug_format(out, size, english, "x1.debug.where.no_map", args, 0);
    else if (place)
        x1_debug_format(out, size, english, "x1.debug.where.map_named", args, 3);
    else if (model)
        x1_debug_format(out, size, english, "x1.debug.where.map_model", args, 3);
    else
        x1_debug_format(out, size, english, "x1.debug.where.map_number", args, 1);
}

/* The party's attack line by name, the leader marked. */
static void party_text(char *out, size_t size, int english) {
    const PartyDataPrefix *data = x1_PartyDataGet();
    size_t used = 0;
    int slot;

    out[0] = 0;
    for (slot = 0; slot < 3; slot++) {
        int id = data->attack_slots[slot].party_id;
        const char *name = x1_debug_member_name(id);
        char member[80];
        if (id == 0)
            continue;
        if (name && x1_PartyLeaderCheck(id)) {
            const char *args[1] = {name};
            x1_debug_format(member, sizeof(member), english, "x1.debug.where.leader", args, 1);
        } else {
            snprintf(member, sizeof(member), "%s", name ? name : "?");
        }
        used += (size_t)snprintf(out + used, used < size ? size - used : 0, "%s%s", used ? ", " : "", member);
        if (used >= size)
            break;
    }
    if (!out[0])
        x1_debug_format(out, size, english, "x1.debug.where.no_party", 0, 0);
}

bool x1_debug_in_battle(void) {
    return in_game_loop() && x1_GameLoopState.kind == GAME_MODE_BATTLE;
}

bool x1_debug_in_cutscene(void) {
    if (x1_debug_in_battle())
        return false;
    if (x1_SoundWork.stream.playback.type != SOUND_STREAM_NONE)
        return true;
    if (!in_game_loop())
        return false;
    if (x1_GameLoopState.kind == GAME_MODE_CF_EVENT || x1_SCRIPT_getEventActiveFlag() != 0)
        return true;
    return x1_GameLoopState.kind == GAME_MODE_CF_MAIN && (x1_GameLoopState.current_event_id & 0x10000000) != 0;
}

bool x1_debug_in_cutscene_view(void) {
    int kind;

    if (!in_game_loop())
        return false;
    kind = x1_GameLoopState.kind == GAME_MODE_PAUSE ? x1_GameLoopState.saved_kind : x1_GameLoopState.kind;
    if (kind == GAME_MODE_BATTLE)
        return false;
    if (kind == GAME_MODE_CF_EVENT || x1_SCRIPT_getEventActiveFlag() != 0)
        return true;
    return kind == GAME_MODE_CF_MAIN && (x1_GameLoopState.current_event_id & 0x10000000) != 0;
}

/* ---- The module's sentences ---- */

static void where(char *buffer, size_t size, int english) {
    char scene[16], mode[64], place[160], party[200], played[24], story[16], control[160];
    const char *args[7];
    const char *wait;

    x1_debug_format(mode, sizeof(mode), english, mode_key(), 0, 0);
    if (!in_game_loop()) {
        args[0] = mode;
        x1_debug_format(buffer, size, english, "x1.debug.where.outside", args, 1);
        return;
    }
    scene_name(scene, sizeof(scene), x1_GameLoopState.current_event_id);
    place_text(place, sizeof(place), english);
    party_text(party, sizeof(party), english);
    time_text(played, sizeof(played), x1_debug_play_seconds());
    snprintf(story, sizeof(story), "%d", x1_MenuScenarioNoGet());
    wait = x1_debug_gate_wait_reason();
    x1_debug_format(control, sizeof(control), english, wait ? wait : "x1.debug.where.in_control", 0, 0);
    args[0] = scene;
    args[1] = place;
    args[2] = mode;
    args[3] = control;
    args[4] = party;
    args[5] = story;
    args[6] = played;
    x1_debug_format(buffer, size, english, "x1.debug.where.sentence", args, 7);
}

void x1_debug_where_text(char *buffer, int size) {
    if (size > 0)
        where(buffer, (size_t)size, 1);
}

void x1_debug_where_text_translated(char *buffer, size_t size) {
    where(buffer, size, 0);
}

void x1_debug_state_text(char *buffer, int size, int detail) {
    char scene[16], mode[64], numbers[24];
    const char *args[2] = {scene, numbers};
    int english = detail == 0;

    if (size <= 0)
        return;
    if (!in_game_loop() || x1_GameLoopState.kind == GAME_MODE_INIT) {
        x1_debug_format(buffer, (size_t)size, english, mode_key(), 0, 0);
        return;
    }
    scene_name(scene, sizeof(scene), x1_GameLoopState.current_event_id);
    if (x1_GameLoopState.kind == GAME_MODE_BATTLE) {
        snprintf(numbers, sizeof(numbers), "%d.%d", x1_thinkNoGet(), x1_monsSetNoGet());
        x1_debug_format(buffer, (size_t)size, english, detail ? "x1.debug.state.battle" : "x1.debug.state.battle_short",
                        args, 2);
        return;
    }
    if (detail == 0) {
        /* The statistics line's label: the mode and the scene, plain words. */
        x1_debug_format(mode, sizeof(mode), 1, mode_key(), 0, 0);
        snprintf(buffer, (size_t)size, "%s %s", mode, scene);
        return;
    }
    {
        char place[160], control[160];
        const char *wait = x1_debug_gate_wait_reason();
        const char *more[4] = {scene, place, mode, control};
        x1_debug_format(mode, sizeof(mode), 0, mode_key(), 0, 0);
        place_text(place, sizeof(place), 0);
        x1_debug_format(control, sizeof(control), 0, wait ? wait : "x1.debug.where.in_control", 0, 0);
        x1_debug_format(buffer, (size_t)size, 0, "x1.debug.state.field", more, 4);
    }
}

/* ---- Shared parts of the panels ---- */

/* Says whether the field takes requests now, how many wait, and what the last one did. */
static void gate_line(void) {
    const char *wait = x1_debug_gate_wait_reason();
    int pending = zdbg_actions_pending_count();
    int records = zdbg_action_record_count();
    ZdbgActionRecord record;
    char line[TEXT_SIZE], number[16];

    if (wait) {
        format1(line, sizeof(line), "x1.debug.gate.waits", text(wait));
        zdbg_text_wrapped("%s", line);
    } else {
        zdbg_text_colored(COLOR_GOOD, "%s", text("x1.debug.gate.ready"));
    }
    zdbg_tooltip(text("x1.debug.gate.help"));
    if (pending > 0) {
        snprintf(number, sizeof(number), "%d", pending);
        format1(line, sizeof(line), "x1.debug.gate.pending", number);
        zdbg_text_colored(COLOR_WARN, "%s", line);
    }
    if (records > 0 && zdbg_action_record(records - 1, &record)) {
        format2(line, sizeof(line), "x1.debug.gate.last", record.line, x1_debug_result_translated(record.result));
        if (record.status != Z_OK)
            zdbg_badge(text("x1.debug.gate.refused"), ZDBG_STATE_WARNING);
        zdbg_text_wrapped("%s", line);
    }
    zdbg_separator();
}

static void request(const char *line) {
    zdbg_action_request(line);
}

static const char *need_field(void *user) {
    (void)user;
    return in_game_loop() ? 0 : "x1.debug.wait.not_field";
}

/* ---- Where am I ---- */

static void draw_where(void *user) {
    char value[TEXT_SIZE], sentence[512];
    const char *wait;
    (void)user;

    x1_debug_where_text_translated(sentence, sizeof(sentence));
    zdbg_text_wrapped("%s", sentence);
    zdbg_separator();
    if (!zdbg_begin_table("where", 2, 0))
        return;
    x1_debug_format(value, sizeof(value), 0, mode_key(), 0, 0);
    row("x1.debug.where.mode", value, ZDBG_STATE_PLAIN, "x1.debug.where.mode.help");
    if (in_game_loop()) {
        X1ScriptSlotInfo slot;
        char scene[16], entrance[16];
        const Actor *player = x1_GameLoopState.controlled_actor;

        scene_name(scene, sizeof(scene), x1_GameLoopState.current_event_id);
        x1_SCRIPT_getSlot(0, &slot);
        format2(value, sizeof(value), "x1.debug.where.scene_value", scene, slot.active ? slot.active : "-");
        row("x1.debug.where.scene", value, ZDBG_STATE_PLAIN, "x1.debug.where.scene.help");
        place_text(value, sizeof(value), 0);
        row("x1.debug.where.place", value, ZDBG_STATE_PLAIN, "x1.debug.where.place.help");
        snprintf(entrance, sizeof(entrance), "%d", x1_GameLoopState.entrance);
        row("x1.debug.where.entrance", entrance, ZDBG_STATE_PLAIN, "x1.debug.where.entrance.help");
        wait = x1_debug_gate_wait_reason();
        row("x1.debug.where.control", text(wait ? wait : "x1.debug.where.in_control"),
            wait ? ZDBG_STATE_WARNING : ZDBG_STATE_GOOD, "x1.debug.where.control.help");
        if (player && x1_GameLoopState.kind != GAME_MODE_BATTLE) {
            snprintf(value, sizeof(value), "x %.1f, y %.1f, z %.1f", player->position.x, player->position.y,
                     player->position.z);
            row("x1.debug.where.position", value, ZDBG_STATE_PLAIN, "x1.debug.where.position.help");
        }
        party_text(value, sizeof(value), 0);
        row("x1.debug.where.party", value, ZDBG_STATE_PLAIN, "x1.debug.where.party.help");
        snprintf(value, sizeof(value), "%d", x1_MenuScenarioNoGet());
        row("x1.debug.where.story", value, ZDBG_STATE_PLAIN, "x1.debug.where.story.help");
    }
    time_text(value, sizeof(value), x1_debug_play_seconds());
    row("x1.debug.where.play_time", value, ZDBG_STATE_PLAIN, "x1.debug.where.play_time.help");
    snprintf(value, sizeof(value), "%d G", x1_dataMoneyBoxChk());
    row("x1.debug.where.money", value, ZDBG_STATE_PLAIN, "x1.debug.where.money.help");
    zdbg_end_table();
    if (in_game_loop() && zdbg_collapsing_header(text("x1.debug.details"), false)) {
        zdbg_text_colored(COLOR_DIM, "event id 0x%08x, kind %u, kindDetail %u, map %d, flags 0x%08x, status %d",
                          (unsigned int)x1_GameLoopState.current_event_id, (unsigned int)x1_GameLoopState.kind,
                          (unsigned int)x1_GameLoopState.kindDetail, (int)x1_GameLoopState.map_number,
                          (unsigned int)x1_GameLoopState.flags, (int)x1_GameLoopState.status);
    }
}

/* ---- Travel ---- */

static int sTravelScene = 210;
static int sTravelEntrance;

static void draw_travel(void *user) {
    static ZdbgChoice scenes[1200];
    char line[128], scene[16];
    int count;
    (void)user;

    gate_line();
    zdbg_text_wrapped("%s", text("x1.debug.travel.intro"));
    /* The action's own list of the pack's scenes. */
    count = x1_debug_scene_choices(scenes, (int)(sizeof(scenes) / sizeof(scenes[0])));
    zdbg_combo(text("x1.debug.travel.scene"), scenes, count, &sTravelScene);
    zdbg_tooltip(text("x1.debug.travel.scene.help"));
    zdbg_input_int(text("x1.debug.travel.entrance"), &sTravelEntrance);
    zdbg_tooltip(text("x1.debug.travel.entrance.help"));
    if (sTravelEntrance < -1)
        sTravelEntrance = -1;
    scene_name(scene, sizeof(scene), sTravelScene);
    snprintf(line, sizeof(line), "x1.travel scene=%s entrance=%d", scene, sTravelEntrance);
    if (zdbg_button(text("x1.debug.travel.go")))
        request(line);
    zdbg_tooltip(line);
    if (sTravelScene & 0x10000000) {
        zdbg_badge(text("x1.debug.attention"), ZDBG_STATE_WARNING);
        zdbg_text_wrapped("%s", text("x1.debug.travel.event_warning"));
    }

    /* A map alone, loaded into the scene that runs (x1.map): the maps no scene loads are seen only so. */
    {
        static ZdbgChoice maps[400];
        static int sMapNumber = 600, sMapEntrance = -1;
        int i, name = -1;

        zdbg_separator();
        zdbg_text_wrapped("%s", text("x1.debug.travel.map_intro"));
        count = x1_debug_map_choices(maps, (int)(sizeof(maps) / sizeof(maps[0])));
        zdbg_combo(text("x1.debug.travel.map"), maps, count, &sMapNumber);
        zdbg_tooltip(text("x1.debug.travel.map.help"));
        zdbg_input_int(text("x1.debug.travel.map_entrance"), &sMapEntrance);
        zdbg_tooltip(text("x1.debug.travel.map_entrance.help"));
        if (sMapEntrance < -1)
            sMapEntrance = -1;
        for (i = 0; i < count; i++) {
            if (maps[i].value == sMapNumber)
                name = i;
        }
        if (name >= 0) {
            snprintf(line, sizeof(line), "x1.map map=%s entrance=%d", maps[name].name, sMapEntrance);
            if (zdbg_button(text("x1.debug.travel.map_go")))
                request(line);
            zdbg_tooltip(line);
        }
    }

    /* Direct launchers for all four minigames (x1.minigame). */
    {
        static const struct {
            const char *label_key;
            const char *command;
        } kMinigames[] = {
            {"x1.debug.minigame.agws", "x1.minigame game=agws"},
            {"x1.debug.minigame.card", "x1.minigame game=card"},
            {"x1.debug.minigame.casino", "x1.minigame game=casino"},
            {"x1.debug.minigame.drill", "x1.minigame game=drill"},
        };
        int i;

        zdbg_separator();
        zdbg_text_wrapped("%s", text("x1.debug.travel.minigame_intro"));
        for (i = 0; i < 4; i++) {
            if (i == 1 || i == 3)
                zdbg_same_line();
            if (zdbg_button(text(kMinigames[i].label_key)))
                request(kMinigames[i].command);
            zdbg_tooltip(kMinigames[i].command);
        }
    }
}

/* ---- Battle ---- */

static int sThink = 1, sSet = 1, sLevel, sMember[3], sMap = 1;
static bool sInvinciblePartyOn, sInvincibleEnemiesOn, sOneHitOn, sKitOn, sPilotOn;

static void draw_battle(void *user) {
    static ZdbgChoice members[16];
    char line[TEXT_SIZE];
    int count, i;
    (void)user;

    gate_line();
    zdbg_text_wrapped("%s", text("x1.debug.battle.intro"));
    zdbg_input_int(text("x1.debug.battle.think"), &sThink);
    zdbg_tooltip(text("x1.debug.battle.think.help"));
    zdbg_input_int(text("x1.debug.battle.set"), &sSet);
    zdbg_tooltip(text("x1.debug.battle.set.help"));
    zdbg_input_int(text("x1.debug.battle.level"), &sLevel);
    zdbg_tooltip(text("x1.debug.battle.level.help"));
    sThink = sThink < 0 ? 0 : sThink > 99 ? 99 : sThink;
    sSet = sSet < 0 ? 0 : sSet > 99 ? 99 : sSet;
    sLevel = sLevel < 0 ? 0 : sLevel > 99 ? 99 : sLevel;
    count = x1_debug_battle_member_choices(members, 16);
    for (i = 0; i < 3; i++) {
        char label[64], number[8];
        snprintf(number, sizeof(number), "%d", i + 1);
        format1(label, sizeof(label), "x1.debug.battle.member", number);
        snprintf(label + strlen(label), sizeof(label) - strlen(label), "##member%d", i);
        zdbg_combo(label, members, count, &sMember[i]);
    }
    zdbg_checkbox(text("x1.debug.battle.invincible_party"), &sInvinciblePartyOn);
    zdbg_checkbox(text("x1.debug.battle.invincible_enemies"), &sInvincibleEnemiesOn);
    zdbg_checkbox(text("x1.debug.battle.one_hit"), &sOneHitOn);
    zdbg_checkbox(text("x1.debug.battle.kit"), &sKitOn);
    zdbg_tooltip(text("x1.debug.battle.kit.help"));
    zdbg_checkbox(text("x1.debug.battle.pilot"), &sPilotOn);
    zdbg_tooltip(text("x1.debug.battle.pilot.help"));
    snprintf(line, sizeof(line),
             "x1.battle think=%d set=%d level=%d member1=%d member2=%d member3=%d map=%d invincible_party=%d "
             "invincible_enemies=%d one_hit=%d kit=%d pilot=%d",
             sThink, sSet, sLevel, sMember[0], sMember[1], sMember[2], sMap, sInvinciblePartyOn, sInvincibleEnemiesOn,
             sOneHitOn, sKitOn, sPilotOn);
    if (zdbg_button(text("x1.debug.battle.go")))
        request(line);
    zdbg_tooltip(line);
    zdbg_badge(text("x1.debug.attention"), ZDBG_STATE_WARNING);
    zdbg_text_wrapped("%s", text("x1.debug.battle.warning"));
}

/* ---- Party ---- */

static void draw_party(void *user) {
    const PartyDataPrefix *data = x1_PartyDataGet();
    char line[128];
    int id, slot, filled = 0;
    (void)user;

    while (filled < 3 && data->attack_slots[filled].party_id != 0)
        filled++;
    gate_line();
    if (!zdbg_begin_table("party", 4, 0))
        return;
    zdbg_table_column(text("x1.debug.party.member"));
    zdbg_table_column(text("x1.debug.party.joined_column"));
    zdbg_table_column(text("x1.debug.party.line_column"));
    zdbg_table_column(text("x1.debug.party.leader_column"));
    zdbg_table_headers();
    for (id = 1; id <= 7; id++) {
        const char *name = x1_debug_member_name(id);
        bool joined;
        if (!name)
            continue;
        joined = x1_PartyFriendCheck(id) != 0;
        zdbg_push_id(id);
        zdbg_table_next_row();
        zdbg_table_next_column();
        zdbg_text("%s", name);
        zdbg_table_next_column();
        if (zdbg_checkbox("##joined", &joined)) {
            snprintf(line, sizeof(line), "x1.party_member member=%d join=%d", id, joined ? 1 : 0);
            request(line);
        }
        zdbg_tooltip(text("x1.debug.party.joined.help"));
        zdbg_table_next_column();
        for (slot = 0; slot < 3; slot++) {
            if (data->attack_slots[slot].party_id == id) {
                char number[8];
                snprintf(number, sizeof(number), "%d", slot + 1);
                format1(line, sizeof(line), "x1.debug.party.in_slot", number);
                zdbg_text("%s", line);
                break;
            }
        }
        if (slot == 3 && joined) {
            /* The slots of the line and the next empty one: the line has no gaps. */
            for (slot = 0; slot < 3 && slot <= filled; slot++) {
                char label[32];
                snprintf(label, sizeof(label), "%d", slot + 1);
                if (slot)
                    zdbg_same_line();
                if (zdbg_button(label)) {
                    snprintf(line, sizeof(line), "x1.party_attack slot=%d member=%d", slot + 1, id);
                    request(line);
                }
                zdbg_tooltip(text("x1.debug.party.put_in_slot"));
            }
        }
        zdbg_table_next_column();
        if (in_game_loop() && x1_PartyAttackerCheck(id) && x1_PartyLeaderCheck(id)) {
            zdbg_text_colored(COLOR_GOOD, "%s", text("x1.debug.party.is_leader"));
        } else if (x1_PartyAttackerCheck(id)) {
            if (zdbg_button(text("x1.debug.party.make_leader"))) {
                snprintf(line, sizeof(line), "x1.party_leader member=%d", id);
                request(line);
            }
            zdbg_tooltip(text("x1.debug.party.make_leader.help"));
        }
        zdbg_pop_id();
    }
    zdbg_end_table();
    for (slot = filled - 1; slot == filled - 1 && slot > 0; slot--) {
        char label[64], number[8];
        snprintf(number, sizeof(number), "%d", slot + 1);
        format1(label, sizeof(label), "x1.debug.party.empty_slot", number);
        if (slot)
            zdbg_same_line();
        if (zdbg_button(label)) {
            snprintf(line, sizeof(line), "x1.party_attack slot=%d member=0", slot + 1);
            request(line);
        }
    }
}

/* ---- Character ---- */

static int sCharacter = 3;
static int sNewLevel = 10, sExperience = 100, sTech = -1, sEther = -1, sSkill = -1, sHp = -1, sEp = -1;

static void draw_character(void *user) {
    static ZdbgChoice characters[16];
    const MenuUnitOrg *org;
    const MenuPlayerRecord *player;
    char value[TEXT_SIZE], line[160];
    int count;
    (void)user;

    gate_line();
    count = x1_debug_character_choices(characters, 16);
    zdbg_combo(text("x1.debug.character.who"), characters, count, &sCharacter);
    org = (const MenuUnitOrg *)x1_dataUnitOrgGet(sCharacter);
    player = (const MenuPlayerRecord *)(const void *)x1_dataPlChaGet(sCharacter);
    if (!org || !player)
        return;
    if (zdbg_begin_table("character", 2, 0)) {
        snprintf(value, sizeof(value), "%d", org->level);
        row("x1.debug.character.level", value, ZDBG_STATE_PLAIN, "x1.debug.character.level.help");
        snprintf(value, sizeof(value), "%d", player->exp);
        row("x1.debug.character.exp", value, ZDBG_STATE_PLAIN, "x1.debug.character.exp.help");
        snprintf(value, sizeof(value), "%d", player->nextExp);
        row("x1.debug.character.next", value, ZDBG_STATE_PLAIN, "x1.debug.character.next.help");
        snprintf(value, sizeof(value), "%d / %d", org->hp, org->maxHp);
        row("x1.debug.character.hp", value, org->hp > 0 ? ZDBG_STATE_PLAIN : ZDBG_STATE_WARNING,
            "x1.debug.character.hp.help");
        snprintf(value, sizeof(value), "%d / %d", org->ep, org->maxEp);
        row("x1.debug.character.ep", value, ZDBG_STATE_PLAIN, "x1.debug.character.hp.help");
        snprintf(value, sizeof(value), "%d / %d / %d", player->points, player->etherPoints, player->skillPoints);
        row("x1.debug.character.points", value, ZDBG_STATE_PLAIN, "x1.debug.character.points.help");
        zdbg_end_table();
    }
    zdbg_separator();
    zdbg_input_int(text("x1.debug.character.new_level"), &sNewLevel);
    zdbg_same_line();
    snprintf(line, sizeof(line), "x1.level character=%d level=%d", sCharacter, sNewLevel);
    if (zdbg_button(text("x1.debug.character.raise")))
        request(line);
    zdbg_tooltip(text("x1.debug.action.level.help"));
    zdbg_input_int(text("x1.debug.character.gain"), &sExperience);
    zdbg_same_line();
    snprintf(line, sizeof(line), "x1.experience character=%d amount=%d", sCharacter, sExperience);
    if (zdbg_button(text("x1.debug.character.give_exp")))
        request(line);
    zdbg_tooltip(text("x1.debug.action.experience.help"));
    zdbg_input_int(text("x1.debug.character.tech"), &sTech);
    zdbg_input_int(text("x1.debug.character.ether"), &sEther);
    zdbg_input_int(text("x1.debug.character.skill"), &sSkill);
    snprintf(line, sizeof(line), "x1.points character=%d tech=%d ether=%d skill=%d", sCharacter, sTech, sEther, sSkill);
    if (zdbg_button(text("x1.debug.character.set_points")))
        request(line);
    zdbg_tooltip(text("x1.debug.action.points.help"));
    zdbg_input_int(text("x1.debug.character.new_hp"), &sHp);
    zdbg_input_int(text("x1.debug.character.new_ep"), &sEp);
    snprintf(line, sizeof(line), "x1.hp character=%d hp=%d ep=%d", sCharacter, sHp, sEp);
    if (zdbg_button(text("x1.debug.character.set_hp")))
        request(line);
    zdbg_tooltip(text("x1.debug.action.hp.help"));
    zdbg_same_line();
    if (zdbg_button(text("x1.debug.character.recover")))
        request("x1.recover");
    zdbg_tooltip(text("x1.debug.action.recover.help"));
}

/* ---- Money and items ---- */

static int sMoney = 10000, sCategory = ITEM_CATEGORY_ITEM, sItem = 1, sCount = 1;

static void draw_items(void *user) {
    static const struct {
        int category;
        const char *key, *word;
    } categories[] = {
        {ITEM_CATEGORY_ITEM, "x1.debug.items.category.item", "item"},
        {ITEM_CATEGORY_WEAPON, "x1.debug.items.category.weapon", "weapon"},
        {ITEM_CATEGORY_BULLET, "x1.debug.items.category.ammo", "ammo"},
        {ITEM_CATEGORY_ACCESSORY, "x1.debug.items.category.accessory", "accessory"},
        {ITEM_CATEGORY_EVENT, "x1.debug.items.category.event_item", "event_item"},
    };
    static ZdbgChoice categoryChoices[5];
    static ZdbgChoice items[256];
    static char itemLabels[256][72];
    char value[64], line[128];
    const char *word = "item";
    int i, count = 0, held = 0;
    (void)user;

    gate_line();
    snprintf(value, sizeof(value), "%d", x1_dataMoneyBoxChk());
    format1(line, sizeof(line), "x1.debug.items.money_now", value);
    zdbg_text("%s", line);
    zdbg_tooltip(text("x1.debug.where.money.help"));
    zdbg_input_int(text("x1.debug.items.money"), &sMoney);
    sMoney = sMoney < 0 ? 0 : sMoney > MONEY_BOX_MAX ? MONEY_BOX_MAX : sMoney;
    snprintf(line, sizeof(line), "x1.money amount=%d", sMoney);
    if (zdbg_button(text("x1.debug.items.set_money")))
        request(line);
    zdbg_tooltip(text("x1.debug.action.money.help"));
    zdbg_separator();
    for (i = 0; i < 5; i++) {
        categoryChoices[i].value = categories[i].category;
        categoryChoices[i].name = categories[i].word;
        categoryChoices[i].label = text(categories[i].key);
        if (categories[i].category == sCategory)
            word = categories[i].word;
    }
    zdbg_combo(text("x1.debug.items.category"), categoryChoices, 5, &sCategory);
    for (i = 1; i <= x1_debug_item_last_id(sCategory) && count < 256; i++) {
        const char *name = x1_debug_item_name(sCategory, i);
        if (!name)
            continue;
        snprintf(itemLabels[count], sizeof(itemLabels[0]), "%s (%d)", name, i);
        items[count].value = i;
        items[count].name = 0;
        items[count].label = itemLabels[count];
        count++;
    }
    zdbg_combo(text("x1.debug.items.which"), items, count, &sItem);
    zdbg_input_int(text("x1.debug.items.count"), &sCount);
    sCount = sCount < -DATA_BOX_QUANTITY_MAX  ? -DATA_BOX_QUANTITY_MAX
             : sCount > DATA_BOX_QUANTITY_MAX ? DATA_BOX_QUANTITY_MAX
                                              : sCount;
    snprintf(line, sizeof(line), "x1.give_item category=%s id=%d count=%d", word, sItem, sCount);
    if (zdbg_button(text("x1.debug.items.give")))
        request(line);
    zdbg_tooltip(text("x1.debug.action.give_item.help"));
    zdbg_separator();
    if (zdbg_begin_table("held", 2, 220)) {
        zdbg_table_column(text("x1.debug.items.name_column"));
        zdbg_table_column(text("x1.debug.items.count_column"));
        zdbg_table_headers();
        for (i = 1; i <= x1_debug_item_last_id(sCategory); i++) {
            int n = x1_dataBoxChk(sCategory, i);
            const char *name;
            if (n == 0)
                continue;
            name = x1_debug_item_name(sCategory, i);
            zdbg_table_next_row();
            zdbg_table_next_column();
            zdbg_text("%s", name ? name : "?");
            zdbg_same_line();
            zdbg_text_colored(COLOR_DIM, "%d", i);
            zdbg_table_next_column();
            snprintf(value, sizeof(value), "%d", n);
            format1(line, sizeof(line), "x1.debug.items.of_99", value);
            zdbg_text("%s", line);
            held++;
        }
        zdbg_end_table();
    }
    if (held == 0)
        zdbg_text_colored(COLOR_DIM, "%s", text("x1.debug.items.none_held"));
}

/* ---- Play time ---- */

static int sHours, sMinutes, sSeconds;

static void draw_play_time(void *user) {
    char value[24], line[128];
    (void)user;

    gate_line();
    time_text(value, sizeof(value), x1_debug_play_seconds());
    format1(line, sizeof(line), "x1.debug.play_time.now", value);
    zdbg_text("%s", line);
    zdbg_tooltip(text("x1.debug.where.play_time.help"));
    zdbg_input_int(text("x1.debug.play_time.hours"), &sHours);
    zdbg_input_int(text("x1.debug.play_time.minutes"), &sMinutes);
    zdbg_input_int(text("x1.debug.play_time.seconds"), &sSeconds);
    sHours = sHours < 0 ? 0 : sHours > 99 ? 99 : sHours;
    sMinutes = sMinutes < 0 ? 0 : sMinutes > 59 ? 59 : sMinutes;
    sSeconds = sSeconds < 0 ? 0 : sSeconds > 59 ? 59 : sSeconds;
    snprintf(line, sizeof(line), "x1.play_time hours=%d minutes=%d seconds=%d", sHours, sMinutes, sSeconds);
    if (zdbg_button(text("x1.debug.play_time.set")))
        request(line);
    zdbg_tooltip(text("x1.debug.action.play_time.help"));
}

/* ---- Save ---- */

static void draw_save(void *user) {
    (void)user;
    gate_line();
    zdbg_text_wrapped("%s", text("x1.debug.save.intro"));
    if (zdbg_button(text("x1.debug.save.open")))
        request("x1.save");
    zdbg_tooltip(text("x1.debug.action.save.help"));
}

/* ---- Registration ---- */

static void add_panel(const char *id, const char *title_key, const char *help_key, void (*draw)(void *),
                      ZdbgUnavailable unavailable, unsigned flags) {
    ZdbgPanelDesc p;

    memset(&p, 0, sizeof(p));
    p.id = id;
    p.title_key = title_key;
    p.group = ZDBG_GROUP_TEST;
    p.audience = ZDBG_FOR_TESTER;
    p.help_key = help_key;
    p.draw = draw;
    p.unavailable = unavailable;
    p.flags = flags;
    zdbg_add_panel(&p);
}

void x1_debug_tester_register(void) {
    add_panel("x1.where", "x1.debug.where.title", "x1.debug.where.help", draw_where, 0, 0);
    add_panel("x1.travel", "x1.debug.travel.title", "x1.debug.travel.help", draw_travel, 0, ZDBG_CHANGES_GAME);
    add_panel("x1.battle", "x1.debug.battle.title", "x1.debug.battle.help", draw_battle, 0, ZDBG_CHANGES_GAME);
    add_panel("x1.party", "x1.debug.party.title", "x1.debug.party.help", draw_party, need_field, ZDBG_CHANGES_GAME);
    add_panel("x1.character", "x1.debug.character.title", "x1.debug.character.help", draw_character, need_field,
              ZDBG_CHANGES_GAME);
    add_panel("x1.items", "x1.debug.items.title", "x1.debug.items.help", draw_items, need_field, ZDBG_CHANGES_GAME);
    add_panel("x1.play_time", "x1.debug.play_time.title", "x1.debug.play_time.help", draw_play_time, need_field,
              ZDBG_CHANGES_GAME);
    add_panel("x1.save", "x1.debug.save.title", "x1.debug.save.help", draw_save, need_field, ZDBG_CHANGES_GAME);
    zdbg_add_layout("tester", 0, "x1.where");
    x1_debug_tester2_register();
}
