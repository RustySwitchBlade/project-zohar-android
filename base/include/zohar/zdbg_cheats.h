/* Shared runtime Cheats panel for the F1 overlay menu bar (ZDBG_GROUP_CHEATS).
 *
 * Games declare their supported toggles, reward multipliers, global currencies, per-member
 * progression points, base stats, and party heal callbacks via ZdbgCheatsBackend and call
 * zdbg_cheats_register() from register_debug. The panel is always available under F1 -> Cheats
 * without requiring debug.tester_tools, starts with all cheats off each session (never persisted
 * to settings.toml), and notes overrides via zdbg_note_session_change() and zlog. */
#ifndef ZOHAR_ZDBG_CHEATS_H
#define ZOHAR_ZDBG_CHEATS_H

#include "zohar/zbase.h"
#include "zohar/zdbg_content.h"

ZOHAR_EXTERN_C_BEGIN

typedef enum ZdbgCheatSection {
    ZDBG_CHEAT_COMBAT = 0,
    ZDBG_CHEAT_LOOT = 1,
    ZDBG_CHEAT_FIELD = 2
} ZdbgCheatSection;

typedef struct ZdbgCheatToggle {
    const char *id;
    const char *label_key;
    const char *help_key;
    ZdbgCheatSection section;
    bool (*get)(void *user);
    void (*set)(void *user, bool enabled);
} ZdbgCheatToggle;

typedef struct ZdbgCheatMultiplier {
    const char *id;
    const char *label_key;
    const char *help_key;
    int min_value;
    int max_value;
    int (*get)(void *user);
    void (*set)(void *user, int value);
} ZdbgCheatMultiplier;

typedef struct ZdbgCheatGlobalValue {
    const char *id;
    const char *label_key;
    const char *help_key;
    int64_t min_value;
    int64_t max_value;
    int default_step;
    bool (*read)(void *user, int64_t *out_value);
    bool (*adjust)(void *user, int64_t delta);
} ZdbgCheatGlobalValue;

typedef struct ZdbgCheatMember {
    int id;
    const char *name;
    bool in_party;
} ZdbgCheatMember;

typedef struct ZdbgCheatMemberValue {
    const char *id;
    const char *label_key;
    const char *help_key;
    bool add_only;
    int64_t min_value;
    int64_t max_value;
    int default_step;
    bool (*read)(void *user, int member_id, int64_t *out_value);
    bool (*adjust)(void *user, int member_id, int64_t delta);
} ZdbgCheatMemberValue;

typedef struct ZdbgCheatStat {
    const char *id;
    const char *label_key;
    int min_value;
    int max_value;
    int default_step;
    bool (*read)(void *user, int member_id, int *out_value);
    bool (*adjust)(void *user, int member_id, int delta);
} ZdbgCheatStat;

typedef struct ZdbgCheatsBackend {
    const char *panel_id;
    const char *title_key;
    const char *help_key;
    void *user;

    const ZdbgCheatToggle *toggles;
    int toggle_count;

    const ZdbgCheatMultiplier *multipliers;
    int multiplier_count;

    ZdbgUnavailable values_unavailable;

    const ZdbgCheatGlobalValue *globals;
    int global_count;

    int (*list_members)(void *user, ZdbgCheatMember *out, int max);

    const ZdbgCheatMemberValue *member_values;
    int member_value_count;

    const ZdbgCheatStat *stats;
    int stat_count;

    bool (*heal_available)(void *user);
    bool (*heal_party)(void *user);
} ZdbgCheatsBackend;

/* Copies the descriptor tables and registers a single tabbed Cheats panel under ZDBG_GROUP_CHEATS
 * (flags = 0, visible to all players without debug.tester_tools). Main thread. */
void zdbg_cheats_register(const ZdbgCheatsBackend *backend);

ZOHAR_EXTERN_C_END

#endif
