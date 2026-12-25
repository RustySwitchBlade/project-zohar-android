/* The rows of the launcher's settings screen (launcher_settings.h): which settings each category shows
 * and in what order, the words of a row and of its value, and the steps that Left and Right take.
 * The layout is the design demo's. The settings are the registry's (zohar/zcfg.h) and the bindings
 * those of input_options.h, and the settings page over a running game (game_menu.h) shows the same rows.
 *
 * Nothing here draws. Main thread only. */
#ifndef ZOHAR_APP_SETTINGS_ROWS_H
#define ZOHAR_APP_SETTINGS_ROWS_H

#include "input_options.h"
#include "save_files.h"

#include "zohar/zcfg.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

enum SettingsRowKind {
    SETTINGS_ROW_HEAD,      /* the title of a section */
    SETTINGS_ROW_VALUE,     /* a name and a value that Left and Right change */
    SETTINGS_ROW_BIND_HEAD, /* the heads of the two columns of bindings */
    SETTINGS_ROW_BIND,      /* a control with its keys and its gamepad buttons */
    SETTINGS_ROW_LINK,      /* opens a page of its own, or asks something of the launcher */
    SETTINGS_ROW_ITEM,      /* the same with a text at its end: a save and its date */
    SETTINGS_ROW_PATH,      /* a file or folder in a box: choosing the row selects one, the reset clears it */
    SETTINGS_ROW_TEXT,      /* a line that cannot be chosen */
    SETTINGS_ROW_ACHIEVEMENT /* an achievement: its picture, its name and what it says; locked until unlocked */
};

/* What a row asks of the launcher when it is chosen. */
enum SettingsLink {
    SETTINGS_LINK_NONE = 0,
    SETTINGS_LINK_FONT,     /* choose the font file */
    SETTINGS_LINK_DUMP,     /* choose the folder of the dumped images */
    SETTINGS_LINK_PROFILES,    /* make, copy, rename or delete control profiles */
    SETTINGS_LINK_ADD,         /* one more key or button for the page's control */
    SETTINGS_LINK_COMBINATION, /* and one more pair of them */
    SETTINGS_LINK_CLEAR,       /* none of them */
    SETTINGS_LINK_DEFAULT,     /* the page's control, the device's bindings or the program's controls as they came */
    SETTINGS_LINK_IMPORT,   /* import saves into the row's game */
    SETTINGS_LINK_EXPORT,   /* export the row's save */
    SETTINGS_LINK_EXPORT_ALL, /* export every save of the row's game into a card image */
    SETTINGS_LINK_LICENSES, /* open the row's folder of licenses */
    SETTINGS_LINK_ACCOUNT,  /* sign in to RetroAchievements, or out */
    SETTINGS_LINK_PORTABLE,  /* toggle portable.txt beside the executable */
    SETTINGS_LINK_CHECK_UPDATES, /* ask GitHub now whether a newer release is out (update.h) */
    SETTINGS_LINK_TOUCH          /* move and resize the gamepad on the screen (Android) */
};

/* A list of rows: a category, or a page that one of its rows opens and that Back leaves. */
enum SettingsPageKind { SETTINGS_PAGE_CATEGORY = 0, SETTINGS_PAGE_SAVES, SETTINGS_PAGE_LICENSES, SETTINGS_PAGE_CONTROLS,
                        SETTINGS_PAGE_SOURCES };
struct SettingsPage {
    int kind = SETTINGS_PAGE_CATEGORY;
    int category = 0;
    /* The control whose keys and buttons the last one lists: one of the game, or one of the program. */
    int control = -1;
    std::string program;
};

/* The settings of the controls that are no options of their own. slot is the pad or the source. */
enum SettingsControl {
    SETTINGS_CONTROL_NONE = 0,
    SETTINGS_CONTROL_GAME,     /* the control profile of one game */
    SETTINGS_CONTROL_EDIT,     /* the control profile whose bindings the page shows */
    SETTINGS_CONTROL_KEYBOARD, /* the pad that the keyboard and mouse drive */
    SETTINGS_CONTROL_PAD,      /* the gamepad that drives a pad */
    SETTINGS_CONTROL_DEVICE,   /* the device whose bindings the page shows */
    SETTINGS_CONTROL_TURBO,    /* the speed of a turbo binding */
    SETTINGS_CONTROL_MODE      /* how a key or button acts */
};

struct SettingsRow {
    int kind = SETTINGS_ROW_VALUE;
    std::string name; /* the text key of a row without an option, or a text as it is (a game's label) */
    ZcfgOption *option = nullptr; /* a row of the registry */
    int tuning = -1;              /* INPUT_ of input_options.h */
    std::string device;           /* the gamepads it is for, "" for any gamepad */
    int setting = SETTINGS_CONTROL_NONE;
    bool profile = false;         /* the control profile for all games */
    int control = -1;             /* the control of the game of a binding, -1 for one of the program */
    std::string program;          /* the program control of a binding */
    int link = SETTINGS_LINK_NONE;
    int page = SETTINGS_PAGE_CATEGORY; /* the page that it opens, SETTINGS_PAGE_CATEGORY for none */
    std::string text;                  /* the text at the end of an item */
    bool off = false;                  /* it is there to be read and cannot be chosen */
    std::string game;                  /* the id of the game of a save or a control profile */
    int slot = 0;                      /* the save's slot, the pad, or the place of a key or button among its control's */
    std::string folder;                /* the folder of a component's licenses, below licenses/ */
    std::string about;                 /* the text beside the list, for a row without an option */
    bool locked = false;               /* an achievement not unlocked yet */
    std::string note;                  /* the line under an achievement: when it was unlocked, how rare it is */
    std::string picture;               /* an achievement's picture file */
};

/* The saves of a game. ready: its data are there, and with them the saves' folder. */
struct SettingsSaves {
    std::string id, label;
    bool ready = false, readable = false;
    std::vector<SaveFilesSlot> slots;
};

/* A third-party component of the program: its name, the version it is pinned at, its folder below
 * licenses/ and the license and notice texts in it. */
struct SettingsComponent {
    const char *name, *version, *folder, *files;
};

struct SettingsRows {
    ZcfgRegistry *registry = nullptr;
    InputRuntime *input = nullptr;                          /* may be null: no controls */
    /* The device whose bindings the page of the controls shows. */
#if defined(__ANDROID__)
    std::string device = ZI_PROFILE_GAMEPAD;
#else
    std::string device = ZI_PROFILE_KEYBOARD;
#endif
    std::vector<std::pair<std::string, std::string>> games; /* id and label */
    std::function<std::vector<SettingsSaves>()> saves;      /* reads the saves of each game that can move them */
    std::vector<SettingsComponent> components;
    /* What the system has, read when a category is shown. The sound devices are read at the first change
     * of the device, because reading them starts the system's sound. */
    std::vector<std::string> resolutions; /* as video.exclusive_resolution has them */
    std::vector<std::string> displays; /* their names */
    int primary_display = 0;
    std::vector<std::string> devices;
    bool devices_read = false;
    bool in_game = false; /* shown over a running game: a change that waits says so */
    std::string running_game; /* id of the running game when in_game is true */
    std::vector<std::string> achievement_games; /* ids of the games whose achievements unlock */
    bool lists_fetching = false;                /* the achievement lists are on their way */
};

/* The categories in their order: the ids, null past the last. */
const char *settings_rows_category(int index);
std::string settings_rows_category_title(const SettingsRows &s, int index);
/* The first of the Achievements screen's tabs: a tab for each game's list, then its settings. */
int settings_rows_achievements(void);
bool settings_rows_achievement_list(int index);
bool settings_rows_category_present(const SettingsRows &s, int index);
/* The rows of a category. Reads the displays again. */
std::vector<SettingsRow> settings_rows_list(SettingsRows *s, int category);
/* The rows of a page, a category among them. Reads the saves again. */
std::vector<SettingsRow> settings_rows_page(SettingsRows *s, const SettingsPage &page);

/* The words in the interface language. */
std::string settings_row_name(const SettingsRow &row);
/* The help text beside the list for the focused row. */
std::string settings_row_description(const SettingsRow &row);
/* The same with the line that says when a change takes effect, for a row over a running game. */
std::string settings_row_description(const SettingsRows *s, const SettingsRow &row);
/* Whether a change of the row shows in the game's picture at once: over a game it can be adjusted with
 * the rest of the window out of the way. */
bool settings_row_live(const SettingsRow &row);
std::string settings_row_value(SettingsRows *s, const SettingsRow &row);
/* The keys, or the gamepad buttons, of a binding: a dash for none. */
std::string settings_row_binding(SettingsRows *s, const SettingsRow &row, bool keyboard);

/* Whether the row can be chosen: not a head, and not a setting that does nothing under the present
 * choice of another. */
bool settings_row_enabled(SettingsRows *s, const SettingsRow &row);
/* Whether a value has another one to the left (-1) or right (1). */
bool settings_row_can_step(SettingsRows *s, const SettingsRow &row, int direction);
/* Whether the row is a long scale, which a held arrow runs through faster. */
bool settings_row_long(const SettingsRow &row);
/* One step to the left (-1) or right (1). A number takes the smallest step there is, or with a larger
 * direction goes to the next multiple of that many of them. Stops at the ends. Returns a link when the step
 * needs the launcher (a file to choose), else SETTINGS_LINK_NONE. */
int settings_row_step(SettingsRows *s, const SettingsRow &row, int direction);
/* Back to the default, this row alone. */
void settings_row_reset(SettingsRows *s, const SettingsRow &row);
/* Which side of a two-column binding row settings_row_clear clears. */
enum SettingsClearScope { SETTINGS_CLEAR_ALL = 0, SETTINGS_CLEAR_KEYBOARD = 1, SETTINGS_CLEAR_GAMEPAD = 2 };
/* Whether the row is a binding row that currently has at least one key or button mapped. */
bool settings_row_can_clear(SettingsRows *s, const SettingsRow &row);
/* Unbinds the keys and/or gamepad buttons of a binding row, leaving it empty. */
void settings_row_clear(SettingsRows *s, const SettingsRow &row, int scope = SETTINGS_CLEAR_ALL);

/* The connected gamepads, a line each: the list of the page of the controls changes with them. */
std::vector<std::string> settings_gamepads(SettingsRows *s);
/* Takes one key or button away from the page's control. */
void settings_remove_source(SettingsRows *s, const SettingsPage &page, int which);

/* A key or button in a few letters, as on the device: "A", "LB", "D-pad up". */
std::string settings_source_text(const ZiBinding &b, int family);

#endif
