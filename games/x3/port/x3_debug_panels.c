/* The panels that read, the where text and the watch values (x3_debug_panels.h). */
#include "x3_debug_panels.h"

#include "x3_battle_tools.h"
#include "x3_debug_actions.h"
#include "x3_debug_data.h"
#include "x3_debug_places.h"
#include "x3_debug_tester.h"
#include "x3_debug_tools.h"
#include "x3_files.h"
#include "x3_freecam.h"
#include "x3_overlay.h"
#include "main/gameLoop.h"
#include "main/gameLoopRuntime.h"
#include "main/gameRoutineStack.h"
#include "main/gameScene.h"
#include "main/nml_model_set.h"
#include "main/partyRoster.h"
#include "main/rg_dispmodel.h"
#include "main/sound_driver.h"
#include "main/xenoActor.h"
#include "main/xgl_2.h"
#include "main/xgl_cd.h"
#include "ov02/calc.h"

#include "zohar/zdbg_content.h"
#include "zohar/zrt.h"
#include "zohar/zstr.h"

#include <stdio.h>
#include <string.h>

/* The map unit table (main/rg_dispmodel.c) and actor pool (main/xenoActor.c). */
extern RgDispModel x3_gMapUnitTable[RG_DISPMODEL_SLOT_COUNT];
extern XenoActor **x3_XenoActorActiveTable;
extern int x3_XenoActorPoolCount;

#define CHANGE_LOG_SIZE 64
#define FLAGS_PER_PAGE 256
#define BYTE_FLAGS 32
#define ENTRY_STORED 0xFFFF
/* The live bit of a map unit's modelFlags. */
#define UNIT_LIVE 0x1

static const char *text(const char *key) {
    return zstr_get(key);
}

static void row(const char *label_key, const char *value, ZdbgState state, const char *tooltip_key) {
    zdbg_value_row(text(label_key), value, state);
    if (tooltip_key)
        zdbg_tooltip(text(tooltip_key));
}

static int entry_shown(void) {
    const unsigned int marker = GAME_LOOP_BLOCK->entryMarker;

    return marker == ENTRY_STORED ? -1 : (int)marker;
}

/* ---- Where the play is ---- */

bool x3_debug_in_battle(void) {
    GameRoutine routine;

    if (!x3_debug_in_game())
        return false;
    if (x3_battle_tools_in_battle())
        return true;
    routine = x3_gameRoutineCurrent();
    return routine == x3_gameRunBattle || routine == x3_gameRequestContactBattle ||
           routine == x3_gameRequestScriptedBattle || routine == x3_gameSuspendPlaceScript ||
           routine == x3_gameActorSetupStep;
}

int x3_eventViewerIsRunning(void);
int x3_narrEvIsRunning(void);
int x3_gameMovieScreenIsRunning(void);
int x3_soundSlotStatus(int soundSlotNumber);

bool x3_debug_in_cutscene(void) {
    if (x3_eventViewerIsRunning() != 0 || x3_narrEvIsRunning() != 0 || x3_gameMovieScreenIsRunning() != 0)
        return true;
    if (x3_debug_in_battle())
        return false;
    {
        const SoundSlot *slot = x3_soundSlotGet(1);
        if (slot != 0 && slot->ramp.set_level == 0) {
            const int status = x3_soundSlotStatus(1);
            if (status == X3_SND_STREAM_PLAYING || status == X3_SND_STREAM_DECEND)
                return true;
        }
    }
    return false;
}

bool x3_debug_in_cutscene_view(void) {
    return x3_eventViewerIsRunning() != 0;
}

static bool in_minigame(void) {
    return x3_debug_in_game() && x3_overlay_current() == OVERLAY_MINIGAME;
}

static int detector_game_time_runs(void) {
    return x3_debug_in_game() && !x3_debug_in_battle() && !in_minigame() &&
           !(GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_START_MENU_OPEN);
}

static int detector_script_holds_place(void) {
    return x3_debug_in_game() && !x3_debug_in_battle() && !in_minigame() && x3_debug_gate_wait_reason() != 0;
}

static int detector_map_id(void) {
    return x3_debug_in_game() ? (int)GAME_LOOP_BLOCK->placeNumber : -1;
}

static const X3DetectGameView kDetectorGameView = {
    detector_game_time_runs,
    detector_script_holds_place,
    detector_map_id,
};

const X3DetectGameView *x3_debug_detector_game_view(void) {
    return &kDetectorGameView;
}

void x3_debug_stats_text(char *buffer, int size) {
    const int in_game = x3_debug_in_game();

    snprintf(buffer, (size_t)size, "place=%d | prev=%d entry=%d flags=0x%x",
             in_game ? (int)GAME_LOOP_BLOCK->placeNumber : -1,
             in_game ? (int)GAME_LOOP_BLOCK->previousPlaceNumber : -1, in_game ? entry_shown() : -1,
             in_game ? (unsigned int)GAME_LOOP_BLOCK->loopFlags : 0u);
}

static void where(char *buffer, size_t size, int english) {
    char place[64], entry[16], previous[16], flags[16], party[160], played[24], money[16], state[160];
    const char *args[8] = {place, entry, previous, state, party, flags, played, money};
    const char *wait;
    const int number = GAME_LOOP_BLOCK->placeNumber;
    const char *label;

    if (!x3_debug_in_game()) {
        x3_debug_format(buffer, size, english, "x3.debug.where.outside", 0, 0);
        return;
    }
    label = x3_debug_place_label(number);
    snprintf(place, sizeof(place), "%04d%s%s", number, label[0] ? " " : "", label);
    snprintf(entry, sizeof(entry), "%d", entry_shown());
    snprintf(previous, sizeof(previous), "%04d", (int)GAME_LOOP_BLOCK->previousPlaceNumber);
    snprintf(flags, sizeof(flags), "%x", (unsigned int)GAME_LOOP_BLOCK->loopFlags);
    snprintf(money, sizeof(money), "%d", x3_itemCountGet(INVENTORY_KIND_MONEY, 0));
    x3_debug_party_text(party, sizeof(party), english);
    x3_debug_play_time_text(played, sizeof(played));
    wait = x3_debug_in_battle() ? "x3.debug.wait.battle"
           : in_minigame()      ? "x3.debug.wait.minigame"
                                : x3_debug_gate_wait_reason();
    x3_debug_format(state, sizeof(state), english, wait ? wait : "x3.debug.where.in_control", 0, 0);
    x3_debug_format(buffer, size, english, "x3.debug.where.sentence", args, 8);
}

void x3_debug_where_text(char *buffer, int size) {
    if (size > 0)
        where(buffer, (size_t)size, 1);
}

void x3_debug_where_text_translated(char *buffer, size_t size) {
    where(buffer, size, 0);
}

void x3_debug_state_text(char *buffer, int size, int detail) {
    char place[16], state[96];
    const char *args[2] = {place, state};
    const char *wait;
    const int english = detail == 0;

    if (size <= 0)
        return;
    if (!x3_debug_in_game()) {
        x3_debug_format(buffer, (size_t)size, english, "x3.debug.state.outside", 0, 0);
        return;
    }
    snprintf(place, sizeof(place), "%04d", (int)GAME_LOOP_BLOCK->placeNumber);
    if (detail == 0) {
        x3_debug_format(buffer, (size_t)size, 1,
                        x3_debug_in_battle() ? "x3.debug.state.battle_short"
                        : in_minigame()      ? "x3.debug.state.minigame_short"
                                             : "x3.debug.state.field_short",
                        args, 1);
        return;
    }
    if (x3_debug_in_battle()) {
        x3_debug_format(buffer, (size_t)size, 0, "x3.debug.state.battle", args, 1);
        return;
    }
    if (in_minigame()) {
        x3_debug_format(buffer, (size_t)size, 0, "x3.debug.state.minigame", args, 1);
        return;
    }
    wait = x3_debug_gate_wait_reason();
    x3_debug_format(state, sizeof(state), 0, wait ? wait : "x3.debug.where.in_control", 0, 0);
    x3_debug_format(buffer, (size_t)size, 0, "x3.debug.state.field", args, 2);
}

static void draw_where(void *user) {
    char sentence[512], value[96], party[160];
    const RgDispModel *player;
    const char *wait;
    (void)user;

    x3_debug_where_text_translated(sentence, sizeof(sentence));
    zdbg_text_wrapped("%s", sentence);
    zdbg_separator();
    if (!x3_debug_in_game()) {
        zdbg_text_state(ZDBG_STATE_INACTIVE, "%s", text("x3.debug.where.outside"));
        return;
    }
    if (!zdbg_begin_table("where", 2, 0))
        return;
    row("x3.debug.where.mode",
        text(x3_debug_in_battle() ? "x3.debug.mode.battle"
             : in_minigame()      ? "x3.debug.mode.minigame"
                                  : "x3.debug.mode.field"),
        ZDBG_STATE_PLAIN, "x3.debug.where.mode.help");
    snprintf(value, sizeof(value), "%04d %s", (int)GAME_LOOP_BLOCK->placeNumber,
             x3_debug_place_label(GAME_LOOP_BLOCK->placeNumber));
    row("x3.debug.where.place", value, ZDBG_STATE_PLAIN, "x3.debug.where.place.help");
    snprintf(value, sizeof(value), "%d", entry_shown());
    row("x3.debug.where.entry", value, ZDBG_STATE_PLAIN, "x3.debug.where.entry.help");
    snprintf(value, sizeof(value), "%04d", (int)GAME_LOOP_BLOCK->previousPlaceNumber);
    row("x3.debug.where.previous", value, ZDBG_STATE_PLAIN, "x3.debug.where.previous.help");
    snprintf(value, sizeof(value), "0x%x", (unsigned int)GAME_LOOP_BLOCK->loopFlags);
    row("x3.debug.where.loop_flags", value, ZDBG_STATE_PLAIN, "x3.debug.where.loop_flags.help");
    wait = in_minigame() ? "x3.debug.wait.minigame" : x3_debug_gate_wait_reason();
    row("x3.debug.where.control", text(wait ? wait : "x3.debug.where.in_control"),
        wait ? ZDBG_STATE_WARNING : ZDBG_STATE_GOOD, "x3.debug.where.control.help");
    player = x3_RgDispModelFindByKey(0);
    if (player != 0)
        snprintf(value, sizeof(value), "x %.2f, y %.2f, z %.2f", (double)player->position.x, (double)player->position.y,
                 (double)player->position.z);
    else
        snprintf(value, sizeof(value), "-");
    row("x3.debug.where.position", value, ZDBG_STATE_PLAIN, "x3.debug.where.position.help");
    x3_debug_party_text(party, sizeof(party), 0);
    row("x3.debug.where.party", party, ZDBG_STATE_PLAIN, "x3.debug.where.party.help");
    snprintf(value, sizeof(value), "%d", x3_storyProgressGet());
    row("x3.debug.where.story", value, ZDBG_STATE_PLAIN, "x3.debug.where.story.help");
    x3_debug_play_time_text(value, sizeof(value));
    row("x3.debug.where.play_time", value, ZDBG_STATE_PLAIN, "x3.debug.where.play_time.help");
    snprintf(value, sizeof(value), "%d", x3_itemCountGet(INVENTORY_KIND_MONEY, 0));
    row("x3.debug.where.money", value, ZDBG_STATE_PLAIN, "x3.debug.where.money.help");
    zdbg_end_table();
    if (zdbg_collapsing_header(text("x3.debug.where.details"), false)) {
        zdbg_text("%s: %d", text("x3.debug.where.disc"), x3_files_discs());
        zdbg_text("%s: %llu", text("x3.debug.where.frame"), (unsigned long long)zrt_clock_frame_count());
        zdbg_text("%s: %d", text("x3.debug.where.pending"), zdbg_actions_pending_count());
        zdbg_text("%s: %s", text("x3.debug.where.debug_option"),
                  text(x3_debug_tools_enabled() ? "x3.debug.on" : "x3.debug.off"));
    }
}

/* ---- The party ---- */

static void draw_roster(int roster) {
    const int count = x3_battleRosterEntryIdCountGet(roster);
    const int leader = x3_battleRosterCursorEntryIdGet(roster);
    char table[16];
    int i;

    snprintf(table, sizeof(table), "roster%d", roster);
    if (!zdbg_begin_table(table, 6, 0))
        return;
    zdbg_table_column(text("x3.debug.party.member"));
    zdbg_table_column(text("x3.debug.party.name"));
    zdbg_table_column(text("x3.debug.party.level"));
    zdbg_table_column(text("x3.debug.party.hp"));
    zdbg_table_column(text("x3.debug.party.ep"));
    zdbg_table_column(text("x3.debug.party.leader"));
    zdbg_table_headers();
    for (i = 0; i < count; i++) {
        const int id = x3_battleRosterEntryIdGet(i, roster);
        const BattleStats *slot = x3_battleEntrySlot(id);
        char name[48];

        zdbg_table_next_row();
        zdbg_table_next_column();
        zdbg_text("%d", id);
        zdbg_table_next_column();
        zdbg_text("%s", x3_debug_member_name(id, name, sizeof(name)));
        if (slot == 0 || id <= 0)
            continue;
        zdbg_table_next_column();
        zdbg_text("%d", (int)slot->expLevel);
        zdbg_table_next_column();
        zdbg_text("%d / %d", slot->hp, slot->maxHp);
        zdbg_table_next_column();
        zdbg_text("%d / %d", (int)slot->ep, (int)slot->maxEp);
        zdbg_table_next_column();
        zdbg_text("%s", id == leader ? "*" : "");
    }
    zdbg_end_table();
}

static void draw_party(void *user) {
    (void)user;

    if (!x3_debug_in_game()) {
        zdbg_text_state(ZDBG_STATE_INACTIVE, "%s", text("x3.debug.where.outside"));
        return;
    }
    zdbg_text("%s%s", text("x3.debug.party.characters"), x3_battleCurrentRosterIndexGet() == 0 ? " *" : "");
    draw_roster(0);
    zdbg_text("%s%s", text("x3.debug.party.es"), x3_battleCurrentRosterIndexGet() != 0 ? " *" : "");
    draw_roster(1);
    zdbg_text_wrapped("%s", text("x3.debug.party.help"));
}

/* ---- Flags (developer) ---- */

typedef struct FlagChange {
    unsigned long long frame;
    int kind; /* X3DebugFlagKind, or X3_DEBUG_FLAG_KINDS for the scenario number */
    int index;
    int before, after;
} FlagChange;

/* What the last turn saw: one value per flag of every kind, and the scenario number. */
static unsigned char sSeen[X3_DEBUG_FLAG_KINDS][2048];
static int sSeenStory;
static int sSeenValid;
static FlagChange sChanges[CHANGE_LOG_SIZE];
static int sChangeCount;
static int sFlagKind, sFlagPage, sFlagSearch;

static void log_change(unsigned long long frame, int kind, int index, int before, int after) {
    FlagChange *c = &sChanges[sChangeCount % CHANGE_LOG_SIZE];

    c->frame = frame;
    c->kind = kind;
    c->index = index;
    c->before = before;
    c->after = after;
    sChangeCount++;
}

/* A check of the program's turn that only reads: the changes of the flags since the turn before. A load of a save
 * or a new game changes many at once: they are all logged. */
static void flags_track(void *user, const ZdbgDetectorContext *context) {
    int kind, i;
    (void)user;

    if (!x3_debug_in_game()) {
        sSeenValid = 0;
        return;
    }
    for (kind = 0; kind < X3_DEBUG_FLAG_KINDS; kind++) {
        for (i = 0; i < x3_debug_flag_count(kind); i++) {
            const int now = x3_debug_flag_get(kind, i);

            if (sSeenValid && now != sSeen[kind][i])
                log_change(context->frame, kind, i, sSeen[kind][i], now);
            sSeen[kind][i] = (unsigned char)now;
        }
    }
    if (sSeenValid && x3_storyProgressGet() != sSeenStory)
        log_change(context->frame, X3_DEBUG_FLAG_KINDS, 0, sSeenStory, x3_storyProgressGet());
    sSeenStory = x3_storyProgressGet();
    sSeenValid = 1;
}

static void flags_reset(void *user) {
    (void)user;
    sSeenValid = 0;
}

static void draw_flags(void *user) {
    ZdbgChoice kinds[X3_DEBUG_FLAG_KINDS];
    int count, pages, base, i, shown;
    (void)user;

    if (!x3_debug_in_game()) {
        zdbg_text("The game is not in a play session.");
        return;
    }
    zdbg_text("Scenario number (getSceneFlag): %d", x3_storyProgressGet());
    for (i = 0; i < X3_DEBUG_FLAG_KINDS; i++) {
        kinds[i].value = i;
        kinds[i].name = x3_debug_flag_kind_name(i);
        kinds[i].label = 0;
    }
    zdbg_combo("kind", kinds, X3_DEBUG_FLAG_KINDS, &sFlagKind);
    zdbg_tooltip("bit: the bit area of getFlag and setFlag. byte: the flag bytes (getFlag with index bit 0x1000). "
                 "enemy, enemy2: the beaten-enemy bits of the two halves of the word table. treasure: the treasure "
                 "bits.");
    count = x3_debug_flag_count(sFlagKind);
    zdbg_input_int("number", &sFlagSearch);
    sFlagSearch = sFlagSearch < 0 ? 0 : sFlagSearch >= count ? count - 1 : sFlagSearch;
    zdbg_same_line();
    if (zdbg_button("show its page"))
        sFlagPage = sFlagSearch / FLAGS_PER_PAGE;
    zdbg_text("%d: %d", sFlagSearch, x3_debug_flag_get(sFlagKind, sFlagSearch));
    if (sFlagKind == X3_DEBUG_FLAG_BYTE) {
        zdbg_text("Flag bytes that are not 0:");
        shown = 0;
        for (i = 0; i < BYTE_FLAGS; i++) {
            if (x3_debug_flag_get(sFlagKind, i) != 0) {
                zdbg_text("%d=%d", i, x3_debug_flag_get(sFlagKind, i));
                if (++shown % 10 != 0)
                    zdbg_same_line();
            }
        }
        if (shown == 0)
            zdbg_text_state(ZDBG_STATE_INACTIVE, "none");
    } else {
        pages = count / FLAGS_PER_PAGE;
        zdbg_input_int("page (256 bits)", &sFlagPage);
        sFlagPage = sFlagPage < 0 ? 0 : sFlagPage >= pages ? pages - 1 : sFlagPage;
        base = sFlagPage * FLAGS_PER_PAGE;
        zdbg_text("Bits %d to %d that are set:", base, base + FLAGS_PER_PAGE - 1);
        shown = 0;
        for (i = base; i < base + FLAGS_PER_PAGE; i++) {
            if (x3_debug_flag_get(sFlagKind, i)) {
                zdbg_text("%d", i);
                if (++shown % 12 != 0)
                    zdbg_same_line();
            }
        }
        if (shown == 0)
            zdbg_text_state(ZDBG_STATE_INACTIVE, "none");
    }
    zdbg_separator();
    if (zdbg_collapsing_header("Changes since the session started", true)) {
        const int logged = sChangeCount < CHANGE_LOG_SIZE ? sChangeCount : CHANGE_LOG_SIZE;

        if (logged == 0)
            zdbg_text_state(ZDBG_STATE_INACTIVE, "no change yet");
        if (logged > 0 && zdbg_begin_table("flag_changes", 4, 200.0f)) {
            zdbg_table_column("frame");
            zdbg_table_column("kind");
            zdbg_table_column("index");
            zdbg_table_column("change");
            zdbg_table_headers();
            for (i = 0; i < logged; i++) {
                const FlagChange *c = &sChanges[(sChangeCount - 1 - i) % CHANGE_LOG_SIZE];

                zdbg_table_next_row();
                zdbg_table_next_column();
                zdbg_text("%llu", c->frame);
                zdbg_table_next_column();
                zdbg_text("%s", c->kind < X3_DEBUG_FLAG_KINDS ? x3_debug_flag_kind_name(c->kind) : "scenario");
                zdbg_table_next_column();
                zdbg_text("%d", c->index);
                zdbg_table_next_column();
                zdbg_text("%d -> %d", c->before, c->after);
            }
            zdbg_end_table();
        }
    }
}

/* ---- Map units (developer) ---- */

static int units_in_use(void) {
    int i, used = 0;

    for (i = 0; i < RG_DISPMODEL_SLOT_COUNT; i++)
        used += (x3_gMapUnitTable[i].modelFlags & UNIT_LIVE) != 0;
    return used;
}

static void draw_units(void *user) {
    int i;
    (void)user;

    if (!x3_debug_in_game()) {
        zdbg_text("The game is not in a play session.");
        return;
    }
    if (!zdbg_begin_table("units", 7, 0))
        return;
    zdbg_table_column("slot");
    zdbg_table_column("key");
    zdbg_table_column("kind");
    zdbg_table_column("flags");
    zdbg_table_column("position");
    zdbg_table_column("turn");
    zdbg_table_column("owner");
    zdbg_table_headers();
    for (i = 0; i < RG_DISPMODEL_SLOT_COUNT; i++) {
        const RgDispModel *u = &x3_gMapUnitTable[i];

        if (!(u->modelFlags & UNIT_LIVE))
            continue;
        zdbg_table_next_row();
        zdbg_table_next_column();
        zdbg_text("%d%s", i, u->lookupKey == 0 ? " *" : "");
        zdbg_table_next_column();
        zdbg_text("%d", u->lookupKey);
        zdbg_table_next_column();
        zdbg_text("0x%x", (unsigned int)u->spawnKind);
        zdbg_table_next_column();
        zdbg_text("0x%x", (unsigned int)u->modelFlags);
        zdbg_table_next_column();
        zdbg_text("%.2f %.2f %.2f", (double)u->position.x, (double)u->position.y, (double)u->position.z);
        zdbg_table_next_column();
        zdbg_text("%.2f", (double)u->rotation.y);
        zdbg_table_next_column();
        zdbg_text("%d", u->ownerModel != 0 ? (int)(u->ownerModel - x3_gMapUnitTable) : -1);
    }
    zdbg_end_table();
    zdbg_text("%d of %d units in use (* the player's, key 0)", units_in_use(), RG_DISPMODEL_SLOT_COUNT);
}

/* ---- Actor pool (developer) ---- */

static int unit_of_actor(const XenoActor *actor) {
    int i;

    for (i = 0; i < RG_DISPMODEL_SLOT_COUNT; i++) {
        if ((x3_gMapUnitTable[i].modelFlags & UNIT_LIVE) && x3_gMapUnitTable[i].actor == actor)
            return i;
    }
    return -1;
}

static void draw_actors(void *user) {
    int i, used = 0;
    (void)user;

    if (!x3_debug_in_game()) {
        zdbg_text("The game is not in a play session.");
        return;
    }
    if (x3_XenoActorActiveTable == 0) {
        zdbg_text("The actor pool is not initialized.");
        return;
    }
    if (!zdbg_begin_table("actors", 7, 0))
        return;
    zdbg_table_column("slot");
    zdbg_table_column("unit");
    zdbg_table_column("position");
    zdbg_table_column("facing");
    zdbg_table_column("draw flags");
    zdbg_table_column("parent");
    zdbg_table_column("model");
    zdbg_table_headers();
    for (i = 0; i < x3_XenoActorPoolCount; i++) {
        const XenoActor *a = x3_XenoActorActiveTable[i];
        const PxyModelHeader *model;

        if (a == 0)
            continue;
        used++;
        model = (const PxyModelHeader *)a->rsrc[XAct_Rsrc_MDL];
        zdbg_table_next_row();
        zdbg_table_next_column();
        zdbg_text("%d", i);
        zdbg_table_next_column();
        zdbg_text("%d", unit_of_actor(a));
        zdbg_table_next_column();
        zdbg_text("%.2f %.2f %.2f", (double)a->position.x, (double)a->position.y, (double)a->position.z);
        zdbg_table_next_column();
        zdbg_text("%.2f", (double)a->rotation.y);
        zdbg_table_next_column();
        zdbg_text("0x%x", (unsigned int)a->drawFlags);
        zdbg_table_next_column();
        zdbg_text("%s", a->parent != 0 ? "yes" : "-");
        zdbg_table_next_column();
        zdbg_text("%.32s", model != 0 ? model->name : "");
    }
    zdbg_end_table();
    zdbg_text("%d of %d pool slots in use", used, x3_XenoActorPoolCount);
}

/* ---- Camera (developer) ---- */

static void draw_camera(void *user) {
    char label[48], value[96];
    int id;
    (void)user;

    if (!x3_debug_in_game()) {
        zdbg_text("The game is not in a play session.");
        return;
    }
    if (!zdbg_begin_table("camera", 2, 0))
        return;
    for (id = 0; id < 2; id++) {
        const XglCamera *studio = x3_xglStudioGetCamera2(id);

        if (studio == 0)
            continue;
        snprintf(label, sizeof(label), "studio camera %d", id);
        snprintf(value, sizeof(value), "state %u, active %u", studio->cameraState, studio->active);
        zdbg_value_row(label, value, studio->active == 1 ? ZDBG_STATE_GOOD : ZDBG_STATE_PLAIN);
        snprintf(label, sizeof(label), "camera %d position", id);
        snprintf(value, sizeof(value), "%.3f %.3f %.3f", (double)studio->travel.position.x,
                 (double)studio->travel.position.y, (double)studio->travel.position.z);
        zdbg_value_row(label, value, ZDBG_STATE_PLAIN);
        snprintf(label, sizeof(label), "camera %d rotation / fov", id);
        snprintf(value, sizeof(value), "%.3f %.3f %.3f, fov %.3f", (double)studio->travel.rotation.x,
                 (double)studio->travel.rotation.y, (double)studio->travel.rotation.z, (double)studio->travel.fov);
        zdbg_value_row(label, value, ZDBG_STATE_PLAIN);
    }
    zdbg_value_row("free camera replaces the picture", x3_freecam_replacing() ? "yes" : "no",
                   x3_freecam_replacing() ? ZDBG_STATE_WARNING : ZDBG_STATE_PLAIN);
    zdbg_end_table();
}

/* ---- Watch values ---- */

static double watch_place(void *user) {
    (void)user;
    return x3_debug_in_game() ? (double)GAME_LOOP_BLOCK->placeNumber : -1.0;
}

static void text_place(void *user, char *out, size_t size) {
    (void)user;
    if (!x3_debug_in_game())
        snprintf(out, size, "-");
    else
        snprintf(out, size, "%04d %s", (int)GAME_LOOP_BLOCK->placeNumber,
                 x3_debug_place_label(GAME_LOOP_BLOCK->placeNumber));
}

static double watch_previous(void *user) {
    (void)user;
    return x3_debug_in_game() ? (double)GAME_LOOP_BLOCK->previousPlaceNumber : -1.0;
}

static double watch_entry(void *user) {
    (void)user;
    return x3_debug_in_game() ? (double)entry_shown() : -1.0;
}

static double watch_loop_flags(void *user) {
    (void)user;
    return x3_debug_in_game() ? (double)(unsigned int)GAME_LOOP_BLOCK->loopFlags : 0.0;
}

static void text_loop_flags(void *user, char *out, size_t size) {
    (void)user;
    snprintf(out, size, "0x%x", x3_debug_in_game() ? (unsigned int)GAME_LOOP_BLOCK->loopFlags : 0u);
}

static double watch_money(void *user) {
    (void)user;
    return x3_debug_in_game() ? (double)x3_itemCountGet(INVENTORY_KIND_MONEY, 0) : 0.0;
}

static double watch_units(void *user) {
    (void)user;
    return x3_debug_in_game() ? (double)units_in_use() : 0.0;
}

/* ---- Registration ---- */

static void add_panel(const char *id, const char *title, const char *group, ZdbgAudience audience, const char *help,
                      void (*draw)(void *user)) {
    ZdbgPanelDesc desc;

    memset(&desc, 0, sizeof(desc));
    desc.id = id;
    desc.title_key = title;
    desc.group = group;
    desc.audience = audience;
    desc.help_key = help;
    desc.draw = draw;
    zdbg_add_panel(&desc);
}

static void add_watch(const char *id, const char *label, ZdbgUnit unit, double limit, double (*get)(void *),
                      void (*text_of)(void *, char *, size_t)) {
    ZdbgWatchDesc watch;

    memset(&watch, 0, sizeof(watch));
    watch.id = id;
    watch.label_key = label;
    watch.group = ZDBG_GROUP_STATE;
    watch.unit = unit;
    watch.limit = limit;
    watch.warn_at = limit > 0 ? limit * 0.9 : 0;
    watch.error_at = limit;
    watch.get = get;
    watch.text = text_of;
    zdbg_add_watch(&watch);
}

void x3_debug_panels_register(void) {
    ZdbgDetectorDesc detector;

    add_panel("x3.where", "x3.debug.panel.where", ZDBG_GROUP_TEST, ZDBG_FOR_TESTER, "x3.debug.panel.where.help",
              draw_where);
    add_panel("x3.party", "x3.debug.panel.party", ZDBG_GROUP_TEST, ZDBG_FOR_TESTER, "x3.debug.panel.party.help",
              draw_party);
    add_panel("x3.flags", "Flags", ZDBG_GROUP_STATE, ZDBG_FOR_DEVELOPER,
              "The script flags of every kind (the bit area, the flag bytes, the beaten-enemy bits, the treasure "
              "bits), the scenario number and their changes.",
              draw_flags);
    add_panel("x3.units", "Map units", ZDBG_GROUP_STATE, ZDBG_FOR_DEVELOPER,
              "The map units of the place (gMapUnitTable): the player, the characters, the enemies, the objects and "
              "the effects, with their keys and positions.",
              draw_units);
    add_panel("x3.actors", "Actor pool", ZDBG_GROUP_STATE, ZDBG_FOR_DEVELOPER,
              "The actors of the pool (XenoActorActiveTable) with their map units, positions, flags and models.",
              draw_actors);
    add_panel("x3.camera", "Camera", ZDBG_GROUP_GRAPHICS, ZDBG_FOR_DEVELOPER,
              "The studio cameras that draw the picture, with their positions, rotations, field of view and free camera "
              "status.",
              draw_camera);

    /* A check of the program's turn that only reads: the flag changes. */
    memset(&detector, 0, sizeof(detector));
    detector.id = "x3.flags.changes";
    detector.label_key = "Records the changes of the flags for the Flags panel";
    detector.audience = ZDBG_FOR_DEVELOPER;
    detector.check = flags_track;
    detector.reset = flags_reset;
    zdbg_add_detector(&detector);

    add_watch("x3.place", "x3.watch.place", ZDBG_UNIT_NONE, 0, watch_place, text_place);
    add_watch("x3.previous_place", "x3.watch.previous_place", ZDBG_UNIT_NONE, 0, watch_previous, 0);
    add_watch("x3.entry_marker", "x3.watch.entry_marker", ZDBG_UNIT_NONE, 0, watch_entry, 0);
    add_watch("x3.loop_flags", "x3.watch.loop_flags", ZDBG_UNIT_NONE, 0, watch_loop_flags, text_loop_flags);
    add_watch("x3.money", "x3.watch.money", ZDBG_UNIT_NONE, 0, watch_money, 0);
    add_watch("x3.units_in_use", "x3.watch.units_in_use", ZDBG_UNIT_COUNT, RG_DISPMODEL_SLOT_COUNT, watch_units, 0);
}
