/* Debug content: what a game and the program declare for the debug overlay, the console and the
 * command line, in one registry of the process.
 *
 * - Panels are drawn by the overlay (F1), listed in its menu bar by group.
 * - Actions are requests with typed parameters, given from a panel, the console or the command
 *   line (--debug-action) by the same text, queued, and run by the game at its safe points.
 * - Watch values are figures with a unit and limits, read on the main thread.
 * - Detectors are checks run once per main turn that report problems (zdbg_problems.h).
 *
 * A game declares its content in the function its module gives the program
 * (ZGameModule.register_debug), which the program calls once per session, after the overlay
 * exists and also in a session without a window. Every text and table given here is copied, so
 * descriptors may live on the stack. Ids are stable words with dots: "GAME.thing" for a game's,
 * "base.thing" for the program's. Adding an entry whose id is already registered replaces it in
 * its place.
 *
 * Reading never changes the game: panels that only read, watch values and detectors must leave a
 * run identical whether they are shown or not. Everything that changes the game is an action
 * flagged ZDBG_CHANGES_GAME, run through the game's own functions at a safe point. Such panels
 * and actions are reachable from the overlay only while the program allows it (the setting
 * debug.tester_tools, zdbg_set_game_changes_allowed); the command line always may.
 *
 * Calls are for the main thread unless they say otherwise. */
#ifndef ZOHAR_ZDBG_CONTENT_H
#define ZOHAR_ZDBG_CONTENT_H

#include "zohar/zbase.h"
#include "zohar/zdbg.h"

ZOHAR_EXTERN_C_BEGIN

/* Who an entry is for. A tester entry has translated texts (zstr keys); a developer entry has
 * plain English texts and a "dev" tag in the menu. */
typedef enum ZdbgAudience { ZDBG_FOR_TESTER = 0, ZDBG_FOR_DEVELOPER = 1 } ZdbgAudience;

/* The groups of the menu bar, in this order. Another word makes a group at the end. */
#define ZDBG_GROUP_CHEATS "cheats"     /* player runtime cheats: combat, loot, field, multipliers, values */
#define ZDBG_GROUP_TEST "test"         /* tester tools: where am I, travel, battle, party, speed */
#define ZDBG_GROUP_PROBLEMS "problems" /* problems, log, watch values */
#define ZDBG_GROUP_STATE "state"       /* the game's records: events and flags, resources */
#define ZDBG_GROUP_SOUND "sound"
#define ZDBG_GROUP_GRAPHICS "graphics" /* performance, scene */
#define ZDBG_GROUP_SCRIPTS "scripts"
#define ZDBG_GROUP_PROGRAM "program"   /* memory, console */

/* Flags of panels and actions. */
enum {
    /* It changes the game's state: shown and accepted from the overlay only while allowed, and
     * an action of it marks the session as modified. */
    ZDBG_CHANGES_GAME = 1u << 0,
    /* A panel's button for it asks first (zdbg_confirm_button). */
    ZDBG_ACTION_CONFIRM = 1u << 1
};

/* Null when the entry can be used now, else a zstr key (or plain English for a developer entry)
 * of one sentence that says why not: "only in a field place". */
typedef const char *(*ZdbgUnavailable)(void *user);

/* ---- Panels ---- */

typedef struct ZdbgPanelDesc {
    const char *id;        /* "x1.party": --overlay-panels, the layout file and the console use it */
    const char *title_key; /* zstr key for a tester panel, plain English for a developer panel */
    const char *group;     /* ZDBG_GROUP_* */
    ZdbgAudience audience;
    const char *help_key;  /* null, or one or two sentences shown by a (?) mark at the top */
    void (*draw)(void *user); /* builds the contents with the calls of zdbg.h */
    void *user;
    ZdbgUnavailable unavailable; /* null for always; the panel shows the sentence instead */
    unsigned flags;              /* ZDBG_CHANGES_GAME */
} ZdbgPanelDesc;

void zdbg_add_panel(const ZdbgPanelDesc *desc);
void zdbg_remove_panel(const char *id);

/* A named set of panels that the overlay's Layout menu opens together, the others closed:
 * "tester", "performance", "scripts". Adding to a layout id that exists appends the panel ids
 * (comma separated) to it, so a game adds its own panels to the program's layouts. Panels not
 * registered are skipped when it opens. */
void zdbg_add_layout(const char *id, const char *title_key, const char *panel_ids);

/* ---- Actions ---- */

typedef enum ZdbgParamKind {
    ZDBG_PARAM_INT = 0,    /* decimal or 0x hexadecimal, checked against min and max when min < max */
    ZDBG_PARAM_BOOL = 1,   /* 1, 0, true, false, on, off, yes, no */
    ZDBG_PARAM_CHOICE = 2, /* a name of the choices list, or its value as a number */
    ZDBG_PARAM_TEXT = 3    /* any text; in double quotes when it has spaces */
} ZdbgParamKind;

typedef struct ZdbgParam {
    const char *name; /* "field", "entrance", "level" */
    ZdbgParamKind kind;
    int min, max;      /* for INT: the range, unchecked when min >= max */
    int default_value; /* the value when the request does not give the parameter */
    /* For CHOICE: writes at most max entries and returns how many there are (called with max 0 to
     * count them). Called when a panel or the console shows the list and when a request runs,
     * on the main thread; the list may depend on the game's state. Names must stay valid until
     * the next call. */
    int (*choices)(void *user, ZdbgChoice *out, int max);
} ZdbgParam;

/* Where a game runs its queued actions (zdbg_actions_run_pending). */
typedef enum ZdbgSafePoint {
    ZDBG_AT_ANY_FRAME = 0, /* once per main turn: actions that do not touch the game's records */
    ZDBG_AT_GAME_GATE = 1  /* where the game allows its records to change (a field with the
                            * player in control); an action waits there until the game reaches it */
} ZdbgSafePoint;

typedef struct ZdbgActionDesc {
    const char *id;        /* "x1.teleport", "speed.pause", "base.note" */
    const char *label_key; /* zstr key for a tester action, plain English for a developer action */
    const char *help_key;  /* null, or one or two sentences for the console's help */
    ZdbgAudience audience;
    const ZdbgParam *params;
    int param_count;
    ZdbgSafePoint safe_point;
    ZdbgUnavailable unavailable; /* checked at the safe point, before run */
    /* Runs at the safe point. values[i] is parameter i's value (0 for TEXT), texts[i] its text as
     * given ("" when not given). Writes one sentence into result (what was done, or why not) and
     * returns Z_OK or an error. */
    int (*run)(void *user, const int *values, const char *const *texts, char *result, size_t size);
    void *user;
    unsigned flags; /* ZDBG_CHANGES_GAME, ZDBG_ACTION_CONFIRM */
} ZdbgActionDesc;

void zdbg_add_action(const ZdbgActionDesc *desc);

/* Where a request comes from. The overlay's requests (panels and console) of an action that
 * changes the game are refused while that is not allowed; the command line's always pass. */
/* ZDBG_FROM_SETTINGS: asked for again and again by a setting (the cheats of the Android version). Allowed as from the
 * command line, and neither logged nor kept in the record, which it would fill. */
typedef enum ZdbgSource { ZDBG_FROM_OVERLAY = 0, ZDBG_FROM_COMMAND_LINE = 1, ZDBG_FROM_SETTINGS = 2 } ZdbgSource;

/* Queues a request, "x1.teleport field=cf0210 entrance=1" (parameters by name, or by position in
 * their order), optionally after "@N" (not before logic frame N) or "@ready" (wait until the
 * action is available instead of failing). Checks the id, the parameter names and the numbers at
 * once: returns Z_OK, or an error with one sentence in error (may be null). Choice names are
 * looked up when the request runs. Any thread. */
int zdbg_action_submit(const char *line, ZdbgSource source, char *error, size_t size);
/* zdbg_action_submit from the overlay, with the reason of a refusal in the log. */
int zdbg_action_request(const char *line);
/* Runs the queued requests of this safe point whose frame has come and whose action is
 * available, in the order they were given, on the thread that runs the game. Returns at once
 * when nothing is queued. */
void zdbg_actions_run_pending(ZdbgSafePoint point);
int zdbg_actions_pending_count(void); /* any thread */
void zdbg_actions_cancel_pending(void); /* any thread */

/* What a request did, kept for the console and the run report (the last 256). */
typedef struct ZdbgActionRecord {
    char line[256];   /* the request as given */
    char result[256]; /* the sentence of run, or why it did not run */
    int status;       /* Z_OK, or the error */
    uint64_t frame;   /* the logic frame it ran or failed at */
    unsigned flags;   /* the action's flags */
} ZdbgActionRecord;

/* Records ever made, the oldest kept first; zdbg_action_record takes a number below that count
 * and returns false for one no longer kept. Any thread. */
int zdbg_action_record_count(void);
bool zdbg_action_record(int number, ZdbgActionRecord *out);
/* How many actions that change the game ran with success: a session with any is "modified by
 * debug actions". Any thread. */
int zdbg_session_changes(void);
/* Notes a player-facing runtime override (such as a cheat toggle or value edit) in the session
 * change counter so problem reports record that the session was modified, without requiring
 * debug.tester_tools. Any thread. */
void zdbg_note_session_change(void);

/* Whether the overlay may show and request what changes the game (the setting
 * debug.tester_tools). Off until the program says otherwise. */
void zdbg_set_game_changes_allowed(bool allowed);
bool zdbg_game_changes_allowed(void);

/* ---- Watch values ---- */

typedef struct ZdbgWatchDesc {
    const char *id;        /* "x1.resource_slots" */
    const char *label_key; /* zstr key, or plain English for a developer watch */
    const char *group;     /* ZDBG_GROUP_*, for the order of the Watch panel */
    ZdbgUnit unit;
    /* Thresholds, 0 for none: a value at or above them is yellow or red. */
    double warn_at, error_at;
    double limit;               /* the original's limit, 0 for none: shown as "12 of 64" with a bar */
    double (*get)(void *user);  /* main thread, cheap, reads only */
    /* Null, or a sentence shown in place of the formatted number ("cf2130, entrance 0"). */
    void (*text)(void *user, char *out, size_t size);
    void *user;
} ZdbgWatchDesc;

void zdbg_add_watch(const ZdbgWatchDesc *desc);

typedef struct ZdbgWatchValue {
    const char *id, *label_key, *group; /* valid while the watch stays registered */
    ZdbgUnit unit;
    double value, highest, limit;
    ZdbgState state;
    char text[128]; /* the sentence, or the formatted value */
} ZdbgWatchValue;

int zdbg_watch_count(void);
/* Reads watch number index (registration order) now; also keeps the highest value read. */
bool zdbg_watch_read(int index, ZdbgWatchValue *out);
int zdbg_watch_find(const char *id); /* its index, or -1 */

/* ---- Detectors ---- */

/* What a detector's check is told each main turn. */
typedef struct ZdbgDetectorContext {
    uint64_t frame;          /* logic frames so far (zrt_clock_frame_count) */
    uint64_t now_ns;         /* wall time of this turn */
    bool deterministic;      /* a --step run: no real-time figure means anything */
    bool settings_page_open; /* the program's settings page holds the person's attention */
    bool unfocused;          /* the window lost the focus: a person is not watching */
} ZdbgDetectorContext;

enum {
    /* Not run in deterministic runs (timing checks). */
    ZDBG_DETECTOR_REAL_TIME_ONLY = 1u << 0
};

typedef struct ZdbgDetectorDesc {
    const char *id;        /* "frame.slow", "x1.script.wait" */
    const char *label_key; /* zstr key: what it watches, for a list of detectors */
    ZdbgAudience audience;
    unsigned flags;        /* ZDBG_DETECTOR_* */
    int period_turns;      /* check every this many main turns, 0 or 1 for every turn */
    /* Reads, compares and reports through zdbg_problem (zdbg_problems.h). Never changes the
     * game. Main thread. */
    void (*check)(void *user, const ZdbgDetectorContext *context);
    void (*reset)(void *user); /* null, or forgets what it saw (zdbg_detectors_reset) */
    void *user;
} ZdbgDetectorDesc;

void zdbg_add_detector(const ZdbgDetectorDesc *desc);
/* Turns one detector off or on (all are on when added); switching it on calls its reset. Returns
 * Z_ERROR_NOT_FOUND for an unknown id. */
int zdbg_detector_set_enabled(const char *id, bool enabled);
/* The program calls this once per main turn, while the game's threads are parked. */
void zdbg_detectors_run(const ZdbgDetectorContext *context);
/* Calls every detector's reset, after a change that makes what they saw meaningless. */
void zdbg_detectors_reset(void);

/* A detector as the registry keeps it, for a list of detectors. */
typedef struct ZdbgDetectorInfo {
    const char *id, *label_key; /* valid while the detector stays registered */
    ZdbgAudience audience;
    unsigned flags;             /* ZDBG_DETECTOR_* */
    bool enabled;
    uint64_t fired;             /* times it reported a problem (zdbg_detector_fired) */
} ZdbgDetectorInfo;
int zdbg_detector_count(void);
/* Detector number index (registration order). Main thread. */
bool zdbg_detector_info(int index, ZdbgDetectorInfo *out);
/* Whether the detector of this id is on: true for an id that is not registered, so that a check
 * made outside a detector's turn (a callback of a device) reports by default. Any thread. */
bool zdbg_detector_enabled(const char *id);
/* Counts one report of the detector of this id (the Detectors panel shows the count). Any
 * thread; an unknown id is ignored. */
void zdbg_detector_fired(const char *id);

/* Removes every panel, action, watch, detector, queued request and record, and sets the
 * allowance back to off: for tests. */
void zdbg_content_clear(void);

ZOHAR_EXTERN_C_END

#endif
