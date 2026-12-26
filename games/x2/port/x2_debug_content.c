/* The game's debug content, declared once per session (the module's register_debug), and the
 * sentences of where and what state the play is in (x2_debug_content.h). */
#include "x2_debug_content.h"

#include "x2_battle_tools.h"
#include "x2_boot.h"
#include "x2_cheats.h"
#include "x2_debug_actions.h"
#include "x2_debug_data.h"
#include "x2_debug_panels.h"
#include "x2_debug_places.h"
#include "x2_debug_tester2.h"
#include "x2_debug_tester.h"
#include "x2_detectors.h"
#include "x2_script_debug.h"
#include "x2_debug_world.h"
#include "x2_freecam.h"
#include "x2_pick.h"
#include "x2_sound.h"
#include "main/game_data.h"
#include "main/msg_balance.h"
#include "main/pt_member.h"
#include "main/sound_driver.h"
#include "main/xgl_cd.h"

#include "zohar/zdbg_content.h"
#include "zohar/zstr.h"

#include <stdio.h>
#include <string.h>

void x2_debug_register(void) {
    x2_debug_panels_register();
    x2_script_debug_register();
    x2_detectors_register();
    x2_debug_actions_register();
    x2_debug_tester_register();
    x2_debug_places_register();
    x2_debug_tester2_register();
    x2_debug_world_register();
    x2_freecam_register();
    x2_pick_register();
    x2_cheats_register();
    zdbg_add_layout("tester", 0, "x2.where,x2.travel,x2.tester,x2.party,x2.battle,x2.members,x2.items,x2.time_save");
    zdbg_add_layout("scripts", "overlay.layout.scripts",
                    "x2.script_threads,x2.script_debugger,x2.script_calls,x2.script_memory");
}

/* ---- Text ---- */

void x2_debug_format(char *text, size_t size, int english, const char *key, const char *const *args, int count) {
    const char *source = english ? zstr_english(key) : zstr_get(key);
    size_t used = 0;

    if (size == 0)
        return;
    if (!source)
        source = key;
    while (*source && used + 1 < size) {
        if (source[0] == '{' && source[1] >= '1' && source[1] <= '9' && source[2] == '}' && source[1] - '1' < count) {
            const char *arg = args[source[1] - '1'] ? args[source[1] - '1'] : "";

            while (*arg && used + 1 < size)
                text[used++] = *arg++;
            source += 3;
        } else if ((source[0] == '{' && source[1] == '{') || (source[0] == '}' && source[1] == '}')) {
            text[used++] = source[0];
            source += 2;
        } else {
            text[used++] = *source++;
        }
    }
    text[used] = 0;
}

int x2_debug_in_game(void) {
    return x2_boot_in_game();
}

void x2_debug_party_text(char *out, size_t size, int english) {
    size_t used = 0;
    int slot;

    out[0] = 0;
    for (slot = 0; slot < PARTY_FRONT_SLOTS; slot++) {
        const PartyMember *member = x2_ptState.slots[slot];
        char name[48];

        if (member == 0)
            continue;
        /* The member's id and, when the game's name table is loaded, its name. */
        x2_debug_member_name(member->id, name, sizeof(name));
        used += (size_t)snprintf(out + used, used < size ? size - used : 0, "%s%d%s%s", used ? ", " : "", member->id,
                                 name[0] ? " " : "", name);
        if (used >= size)
            break;
    }
    if (!out[0])
        x2_debug_format(out, size, english, "x2.debug.where.no_party", 0, 0);
}

void x2_debug_play_time_text(char *out, size_t size) {
    XglClock now;
    unsigned int seconds;

    if (x2_ptState.progress == 0) {
        snprintf(out, size, "-");
        return;
    }
    x2_xglClockRead(&now);
    seconds = x2_xglClockDayTime2UInt(&now) - x2_ptState.progress->playTime;
    /* The menus show at most 99:59:59. */
    if (seconds > 99u * 3600u + 59u * 60u + 59u)
        seconds = 99u * 3600u + 59u * 60u + 59u;
    snprintf(out, size, "%u:%02u:%02u", seconds / 3600, seconds / 60 % 60, seconds % 60);
}

static void where(char *buffer, size_t size, int english) {
    char place[16], next[16], entry[16], control[16], party[96], played[24], balance[16], state[160];
    const char *args[8];
    const char *wait;

    if (!x2_debug_in_game()) {
        x2_debug_format(buffer, size, english, "x2.debug.where.outside", 0, 0);
        return;
    }
    snprintf(place, sizeof(place), "%d", x2_gameWork.mapId);
    snprintf(next, sizeof(next), "%d", x2_gameWork.nextMap);
    snprintf(entry, sizeof(entry), "%d", x2_gameWork.entryKey);
    snprintf(control, sizeof(control), "%x", (unsigned int)x2_gameWork.control);
    snprintf(balance, sizeof(balance), "%d", x2_msgBalanceGet());
    x2_debug_party_text(party, sizeof(party), english);
    x2_debug_play_time_text(played, sizeof(played));
    wait = x2_debug_gate_wait_reason();
    x2_debug_format(state, sizeof(state), english, wait ? wait : "x2.debug.where.in_control", 0, 0);
    args[0] = place;
    args[1] = entry;
    args[2] = next;
    args[3] = state;
    args[4] = party;
    args[5] = control;
    args[6] = played;
    args[7] = balance;
    x2_debug_format(buffer, size, english, "x2.debug.where.sentence", args, 8);
}

void x2_debug_where_text(char *buffer, int size) {
    if (size > 0)
        where(buffer, (size_t)size, 1);
}

void x2_debug_where_text_translated(char *buffer, size_t size) {
    where(buffer, size, 0);
}

bool x2_debug_in_battle(void) {
    return x2_debug_in_game() && x2_battle_tools_in_battle() != 0;
}

bool x2_debug_in_cutscene(void) {
    if (!x2_debug_in_game())
        return false;
    if ((x2_gameWork.control & CONTROL_CFE_SCENE) != 0)
        return true;
    if (x2_debug_in_battle())
        return false;
    if ((x2_gameWork.control & CONTROL_SCRIPTED) != 0)
        return true;
    if (x2_soundCtrl.slots[1].ramp.pause_value == 0) {
        const int status = x2_soundSlotStatus(1);
        if (status == X2_SND_STREAM_PLAYING || status == X2_SND_STREAM_DECEND)
            return true;
    }
    return false;
}

bool x2_debug_in_cutscene_view(void) {
    return x2_debug_in_game() && (x2_gameWork.control & CONTROL_CFE_SCENE) != 0;
}

void x2_debug_state_text(char *buffer, int size, int detail) {
    char place[16], state[96];
    const char *args[2] = {place, state};
    const char *wait;
    int english = detail == 0;

    if (size <= 0)
        return;
    if (!x2_debug_in_game()) {
        x2_debug_format(buffer, (size_t)size, english, "x2.debug.state.outside", 0, 0);
        return;
    }
    snprintf(place, sizeof(place), "%d", x2_gameWork.mapId);
    if (detail == 0) {
        x2_debug_format(buffer, (size_t)size, 1,
                        x2_battle_tools_in_battle() ? "x2.debug.state.battle_short" : "x2.debug.state.field_short",
                        args, 1);
        return;
    }
    if (x2_battle_tools_in_battle()) {
        x2_debug_format(buffer, (size_t)size, 0, "x2.debug.state.battle", args, 1);
        return;
    }
    wait = x2_debug_gate_wait_reason();
    x2_debug_format(state, sizeof(state), 0, wait ? wait : "x2.debug.where.in_control", 0, 0);
    x2_debug_format(buffer, (size_t)size, 0, "x2.debug.state.field", args, 2);
}
