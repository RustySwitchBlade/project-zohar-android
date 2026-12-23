/* The game's settings: the optional fixes of the original's defects (game.x1.fix.*), the
 * original's limits that can be raised (game.x1.limit.*) and the way into the original's debug
 * tools (game.x1.debug.*).
 *
 * Every option defaults to the original's behaviour. The game's code reads an option at the
 * site of the defect or limit through x1_option. games/x1/ORIGINAL_DEFECTS.txt lists every
 * defect and limit of the original that the port has met, with the options and the fixes that
 * are always on. */
#ifndef X1_OPTIONS_H
#define X1_OPTIONS_H

#include "zohar/zcfg.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum X1Option {
    /* Battle file areas with room for every model and motion pack of the disc (bool). */
    X1_OPTION_LIMIT_BATTLE_FILE_AREAS = 0,
    /* The card game's direct attack effect without the colours of atac_b.bin in its last
     * picture (bool). */
    X1_OPTION_FIX_CARD_ATTACK_PALETTE,
    /* The question of the U-TIC Card closes on a return visit too (bool, x1_utic_question.h). */
    X1_OPTION_FIX_UTIC_CARD_QUESTION,
    /* The original's debug tools, as the game argument debug=1 opens them (bool,
     * x1_debug_tools.h). */
    X1_OPTION_DEBUG_MENUS,
    /* English labels in the original's debug tools instead of the Japanese ones (bool,
     * x1_debug_text.h). */
    X1_OPTION_DEBUG_ENGLISH,
    X1_OPTION_COUNT
} X1Option;

/* Registers the options in the registry, the game module's register_options. The registry
 * must outlive every later x1_option call, or x1_options_register(0) forgets it. */
void x1_options_register(ZcfgRegistry *registry);
/* The option's value: 0 or 1 for a bool, the number of an int or enum. The default, which is
 * the original's behaviour, when no registry was given. */
int x1_option(X1Option option);
/* The option's settings key, null for an option that does not exist. */
const char *x1_option_key(X1Option option);

/* The options of the game's own options screen (src/main/menu_system.c), which the original kept
 * in each save. Here they are settings of the program (game.x1.system.*) that hold for every save:
 * the game writes them into its save data when a game starts or is loaded and at each scene, and
 * what a save brought is not used. The values are those the player sees, not the bytes of the
 * save data. */
typedef struct X1SystemOptions {
    int stereo;        /* sound output: 1 stereo, 0 mono */
    int cursor_memory; /* the menus keep their cursors */
    int vibration;
    int radar; /* the radar is shown in the field */
} X1SystemOptions;

/* The present values: those the game set last, or the settings when it set none since the last
 * main turn. The original's defaults when no registry was given. */
void x1_system_options_get(X1SystemOptions *values);
/* Keeps the values the player chose in the game's options screen for the next main turn. From
 * the game's threads. */
void x1_system_options_set(const X1SystemOptions *values);
/* Writes the values kept by x1_system_options_set into the settings. On the main thread, while
 * the game's threads wait. */
void x1_system_options_main_turn(void);

#ifdef __cplusplus
}
#endif

#endif
