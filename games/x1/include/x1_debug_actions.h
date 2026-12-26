/* The game's tester tools of the debug overlay: the actions that change the game (travel, battle,
 * party, character, money and items, play time, save), the panels that give them, and the "where
 * am I" sentences of the module.
 *
 * Every action runs at the field gate: the place in the field's frame where the field itself
 * would let the pause screen or the main menu open (no script holds the player, no window is
 * open, nothing is loading). game.c asks x1_debug_gate_pending there and then calls
 * x1_debug_gate, beside the port's battle entry. Each action calls the functions that the
 * game's own menus, scripts and debug menu call for the same change. */
#ifndef X1_DEBUG_ACTIONS_H
#define X1_DEBUG_ACTIONS_H

#include <stddef.h>
#include <stdbool.h>

/* Registers the actions (x1_debug_actions.c) and the panels (x1_debug_tester.c). */
void x1_debug_actions_register(void);
void x1_debug_tester_register(void);

/* True when a debug action waits in the queue: the field then reaches its gate on a frame
 * without the pause or menu buttons. False when nothing is queued, so that a run without
 * actions takes exactly the field's own path. */
int x1_debug_gate_pending(void);
/* Runs the queued gate actions. Returns 1 when one of them took the frame (a travel, a battle,
 * the save screen, a new leader): the field's frame then ends at once, as it does after the
 * port's battle entry. */
int x1_debug_gate(void);
/* Null when the field gate can be reached now, else a key of one sentence that says what the
 * game is doing instead ("an event holds the player"). Reads only. */
const char *x1_debug_gate_wait_reason(void);

/* The lighting panel's point in a frame (x1_debug_light.c): game.c's GameDrawSync and the
 * battle's display call it after the frame's scripts ran and before the scene is drawn. It
 * notes when the scene's own code changed a value the tester edited and, for the values the
 * tester holds, writes the tester's value again. It returns at once while nothing was edited. */
void x1_debug_light_frame(void);
/* Registers the lighting panel and its actions (x1_debug_light.c). */
void x1_debug_light_register(void);

/* The condition of every gate action (ZdbgActionDesc.unavailable): null only while the gate runs
 * and no action took the frame yet. */
const char *x1_debug_at_gate(void *user);
/* Says that the running gate action took the frame (a travel, a battle, a screen of its own). */
void x1_debug_gate_take(void);
/* The field place and entrance the last travel left from, for the way back after an event.
 * Returns 0 before any travel. */
int x1_debug_travel_origin(int *scene, int *entrance);

/* ---- Names and lists, from the game's own text ---- */

/* A party member, character or A.G.W.S. by its party id, as the main menu names it. */
const char *x1_debug_member_name(int party_id);
/* An item's name, as the menus name it: category is one of ITEM_CATEGORY_* (main/data.h). Null
 * when it has none or the names cannot be read now. */
const char *x1_debug_item_name(int category, int id);
/* A game text without the font's control codes, trimmed. */
void x1_debug_plain_text(char *out, size_t size, const char *text);
/* The highest id of a category that has a name in the game's tables, 0 for an unknown one. */
int x1_debug_item_last_id(int category);
/* The place name of the save screen for a map number (data\endou\savemap.bin), or null when the
 * map has no save point of its own. */
const char *x1_debug_place_name(int map_number);
/* The play time as the game counts it, in seconds, read without moving the game's clock. */
unsigned int x1_debug_play_seconds(void);

/* The choice lists of the actions' parameters, for the panels: the scenes of the pack
 * (cfNNNN, evNNNN), the characters (party ids 1 to 11 that have a name), and the battle's
 * party slots (the characters after "keep"). Each fills at most max entries and returns how
 * many there are. */
struct ZdbgChoice;
int x1_debug_scene_choices(struct ZdbgChoice *out, int max);
/* The maps of the game's map table whose model is in the pack (the choices of x1.map). */
int x1_debug_map_choices(struct ZdbgChoice *out, int max);
int x1_debug_character_choices(struct ZdbgChoice *out, int max);
int x1_debug_battle_member_choices(struct ZdbgChoice *out, int max);

/* Fills text with an interface string (zstr) whose {1} to {9} are args, in the chosen language
 * or in English (for logs and reports). An argument that starts with X1_DEBUG_KEY_ARG is the key
 * of a word, given in the language of the sentence. */
#define X1_DEBUG_KEY_ARG "\x01"
void x1_debug_format(char *text, size_t size, int english, const char *key, const char *const *args, int count);
/* The result sentence of an action: written in English into result (for the log and the run
 * report) and kept in the reader's language for the panels. */
void x1_debug_result(char *result, size_t size, const char *key, const char *const *args, int count);
/* The reader's form of a result sentence that x1_debug_result wrote lately, else english itself. */
const char *x1_debug_result_translated(const char *english);

/* Part 2: equipment, abilities, A.G.W.S., story flags, events and movies, the original's
 * collision display, the sound test and the text check (x1_debug_actions2.c,
 * x1_debug_tester2.c). */
void x1_debug_actions2_register(void);
void x1_debug_tester2_register(void);

/* The kinds of the abilities and A.G.W.S. parts of part 2's actions. */
enum { X1_ABILITY_ETHER = 0, X1_ABILITY_SKILL = 1, X1_ABILITY_TECH = 2, X1_ABILITY_FRAME = 3, X1_ABILITY_ENGINE = 4 };
/* The name of an ether, skill, tech attack, frame or engine from the battle data's tables, or
 * null (no name, or the tables are not loaded now). */
const char *x1_debug_ability_name(int kind, int id);
/* The highest id with a name of a kind. */
int x1_debug_ability_last(int kind);
/* Whether a character has learned an ether, skill or tech attack. */
int x1_debug_ability_learned(int character, int kind, int id);
/* The tech attacks a character can have, as the tech menu lists them. */
int x1_debug_tech_range(int character, int *first, int *last);
/* The hit points an A.G.W.S. frame has at most, with its parts. */
int x1_debug_agws_max_hp(int id);
/* Whether a copy of the story flags is kept (x1.flags_copy). */
int x1_debug_flags_copy_kept(void);
/* The movies of the original's movie player. */
int x1_debug_movie_count(void);
const char *x1_debug_movie_name(int index);
/* The playable characters (1 to 7) and the A.G.W.S. units, as the actions take them. */
int x1_debug_playable_choices(struct ZdbgChoice *out, int max);
int x1_debug_agws_choices(struct ZdbgChoice *out, int max);

/* The story flags' scripts (x1_debug_flag_scripts.c): every getFlags and setFlags call of the
 * pack's script volumes with a constant bit and count. Build reads the volumes once (the first
 * call) and returns the number of calls found. */
int x1_debug_flag_scripts_build(void);
int x1_debug_flag_scripts_volumes(void);
/* Calls whose bit or count is computed, which the list cannot place. */
int x1_debug_flag_scripts_computed(void);
/* The volumes that read or write a flag field that overlaps bits [bit, bit + count), as
 * "ST0210 (reads), SCE01004 (writes)". Returns how many volumes. */
int x1_debug_flag_scripts_text(int bit, int count, int english, char *out, size_t size);
/* The distinct fields the scripts name, in bit order. */
int x1_debug_flag_scripts_field_count(void);
int x1_debug_flag_scripts_used(int index, int *bit, int *count);

/* The module's hooks (ZGameModule.where_text and state_text). */
void x1_debug_where_text(char *buffer, int size);
void x1_debug_state_text(char *buffer, int size, int detail);
/* ZGameModule.in_battle: the game's mode is the battle. */
bool x1_debug_in_battle(void);
/* ZGameModule.in_cutscene: an in-game cutscene (event mode or evXXXX scene) is running. */
bool x1_debug_in_cutscene(void);
/* ZGameModule.in_cutscene_view: an in-engine cutscene (event mode or evXXXX) is on screen. */
bool x1_debug_in_cutscene_view(void);
/* The where text in the chosen language, for the panel. */
void x1_debug_where_text_translated(char *buffer, size_t size);

#endif
