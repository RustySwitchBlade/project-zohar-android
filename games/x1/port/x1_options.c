/* The game's settings: optional fixes, raised limits and the debug tools (x1_options.h). */
#include "x1_options.h"

#include <stddef.h>

typedef struct X1OptionSpec {
    const char *key;
    const char *description_key;
    int default_value;
    int apply; /* ZcfgApply */
} X1OptionSpec;

/* In the order of X1Option. The description of each is the interface string of its key: it
 * says what the original does and what the option changes. */
static const X1OptionSpec specs[X1_OPTION_COUNT] = {
    {"game.x1.limit.battle_file_areas", "settings.game.x1.limit.battle_file_areas", 0, ZCFG_APPLY_RESTART},
    {"game.x1.fix.card_attack_palette", "settings.game.x1.fix.card_attack_palette", 0, ZCFG_APPLY_NEXT_SCENE},
    {"game.x1.fix.utic_card_question", "settings.game.x1.fix.utic_card_question", 0, ZCFG_APPLY_NOW},
    {"game.x1.debug.menus", "settings.game.x1.debug.menus", 0, ZCFG_APPLY_RESTART},
    {"game.x1.debug.english", "settings.game.x1.debug.english", 0, ZCFG_APPLY_NOW},
};

static ZcfgOption *options[X1_OPTION_COUNT];

/* The options of the game's options screen, in the order of X1SystemOptions. */
enum { SYSTEM_STEREO, SYSTEM_CURSOR_MEMORY, SYSTEM_VIBRATION, SYSTEM_RADAR, SYSTEM_COUNT };

static const char *const sound_names[] = {"mono", "stereo"};
static ZcfgOption *system_options[SYSTEM_COUNT];
static const X1SystemOptions system_defaults = {1, 1, 1, 1};
/* What the game set since the last main turn. The game's threads and the main turn never run at
 * the same time. */
static X1SystemOptions system_pending;
static int system_pending_set;

static void register_system_options(ZcfgRegistry *registry) {
    ZcfgMeta meta = {NULL, ZCFG_APPLY_NEXT_SCENE};

    system_pending_set = 0;
    if (registry == NULL) {
        for (int i = 0; i < SYSTEM_COUNT; i++)
            system_options[i] = NULL;
        return;
    }
    system_options[SYSTEM_STEREO] =
        zcfg_register_enum(registry, "game.x1.system.sound", system_defaults.stereo, sound_names, 2, &meta);
    system_options[SYSTEM_CURSOR_MEMORY] =
        zcfg_register_bool(registry, "game.x1.system.cursor_memory", system_defaults.cursor_memory != 0, &meta);
    system_options[SYSTEM_VIBRATION] =
        zcfg_register_bool(registry, "game.x1.system.vibration", system_defaults.vibration != 0, &meta);
    system_options[SYSTEM_RADAR] =
        zcfg_register_bool(registry, "game.x1.system.radar", system_defaults.radar != 0, &meta);
    /* The screen position of the monitor settings was removed: the values that earlier versions wrote leave the
     * settings file. */
    zcfg_retire(registry, "game.x1.system.screen_x");
    zcfg_retire(registry, "game.x1.system.screen_y");
}

void x1_system_options_get(X1SystemOptions *values) {
    if (system_pending_set) {
        *values = system_pending;
        return;
    }
    *values = system_defaults;
    if (system_options[SYSTEM_STEREO] == NULL)
        return;
    values->stereo = zcfg_get_int(system_options[SYSTEM_STEREO]);
    values->cursor_memory = zcfg_get_bool(system_options[SYSTEM_CURSOR_MEMORY]) ? 1 : 0;
    values->vibration = zcfg_get_bool(system_options[SYSTEM_VIBRATION]) ? 1 : 0;
    values->radar = zcfg_get_bool(system_options[SYSTEM_RADAR]) ? 1 : 0;
}

void x1_system_options_set(const X1SystemOptions *values) {
    system_pending = *values;
    system_pending_set = 1;
}

void x1_system_options_main_turn(void) {
    const X1SystemOptions *v = &system_pending;

    if (!system_pending_set)
        return;
    system_pending_set = 0;
    if (system_options[SYSTEM_STEREO] == NULL)
        return;
    /* Only a value that changes is set, so that the settings file is written only for a change. */
    if (zcfg_get_int(system_options[SYSTEM_STEREO]) != v->stereo)
        zcfg_set_int(system_options[SYSTEM_STEREO], v->stereo);
    if (zcfg_get_bool(system_options[SYSTEM_CURSOR_MEMORY]) != (v->cursor_memory != 0))
        zcfg_set_bool(system_options[SYSTEM_CURSOR_MEMORY], v->cursor_memory != 0);
    if (zcfg_get_bool(system_options[SYSTEM_VIBRATION]) != (v->vibration != 0))
        zcfg_set_bool(system_options[SYSTEM_VIBRATION], v->vibration != 0);
    if (zcfg_get_bool(system_options[SYSTEM_RADAR]) != (v->radar != 0))
        zcfg_set_bool(system_options[SYSTEM_RADAR], v->radar != 0);
}

void x1_options_register(ZcfgRegistry *registry) {
    register_system_options(registry);
    for (int i = 0; i < X1_OPTION_COUNT; i++) {
        const X1OptionSpec *spec = &specs[i];
        ZcfgMeta meta = {spec->description_key, spec->apply};

        if (registry == NULL) {
            options[i] = NULL;
            continue;
        }
        options[i] = zcfg_register_bool(registry, spec->key, spec->default_value != 0, &meta);
    }
}

int x1_option(X1Option option) {
    if ((unsigned int)option >= X1_OPTION_COUNT)
        return 0;
    if (options[option] == NULL)
        return specs[option].default_value;
    return zcfg_get_bool(options[option]) ? 1 : 0;
}

const char *x1_option_key(X1Option option) {
    return (unsigned int)option < X1_OPTION_COUNT ? specs[option].key : NULL;
}
