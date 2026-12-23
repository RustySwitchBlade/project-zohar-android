/* The mods of a session (zohar/zmod.h): the setting of each game's active mods, the mods of the
 * command line, their mounts and the generated layer above them. */
#ifndef ZOHAR_APP_MODS_H
#define ZOHAR_APP_MODS_H

#include "zohar/zcfg.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"
#include "zohar/zmod.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

/* Registers the setting files.mods.<id> of each game: the ids of the active mods, separated by
 * ',', the first lowest. Returns the options in the order of the ids. */
std::vector<ZcfgOption *> mods_register_options(ZcfgRegistry *settings, const std::vector<std::string> &game_ids);
/* The setting of a game, null before mods_register_options. */
ZcfgOption *mods_active_option(ZcfgRegistry *settings, const char *game_id);

/* ---- The manager page's model (the launcher's Mods screen shows it) ---- */

/* The ids of a setting's value: separated by ',', trimmed, empty ones and repeats left out. */
std::vector<std::string> mods_split_ids(const std::string &setting);
/* The setting's value of a list of ids. */
std::string mods_join_ids(const std::vector<std::string> &ids);
/* Enables or disables a mod in the list of active ids: enabled, it goes last (the highest);
 * disabled, it leaves the list. Returns false when nothing changed. */
bool mods_set_enabled(std::vector<std::string> &ids, const std::string &id, bool enabled);
/* Moves the id at index by delta places (-1 earlier, +1 later), stopping at the ends. Returns
 * false when it did not move. */
bool mods_move(std::vector<std::string> &ids, size_t index, int delta);

/* The mods a game's folder holds. */
struct ModsFound {
    ZmodList *list = nullptr;
    /* For each mod of list: it is a sound mod that names another game. */
    std::vector<bool> other_game;
    ModsFound() = default;
    ModsFound(const ModsFound &) = delete;
    ModsFound &operator=(const ModsFound &) = delete;
    ~ModsFound();
    /* Reads the game's mods folder again. */
    void scan(const ZGameModule *game);
    /* Reads a folder for the mods of the game with this id. */
    void scan_folder(const std::string &folder, const char *game_id);
    /* The first mod of the list with this id, valid ones first, or null. */
    const ZmodInfo *find(const std::string &id) const;
};

/* One conflict between enabled mods, with the names of both. */
struct ModsConflictRow {
    int kind = 0;              /* ZMOD_CONFLICT_ */
    std::string path;          /* as a mod folder holds it: textures/data/x.xtx/02.png */
    std::string id;            /* the row of a text or data table (ZMOD_CONFLICT_TEXT, _TABLE), empty for the others */
    std::string column;        /* the column of a data table's cell (ZMOD_CONFLICT_TABLE), empty for the others */
    std::string winner, loser; /* names, the id when a mod has none */
};
/* The conflicts of the mods that the ids enable, as the session would report them. main_pack is the
 * game's main pack (the disc packs beside it), whose data tables tell which cells of the mods'
 * tables change a value; empty when the game has no data yet. */
std::vector<ModsConflictRow> mods_conflict_rows(const ZGameModule *game, const std::string &main_pack,
                                                const ModsFound &found, const std::vector<std::string> &ids);

/* ---- Adding and removing mods ----
 *
 * A mod is added from a folder (with a mod.toml) or from a .zpk pack (with an entry mod.toml). It is
 * copied into the game's mods folder, a folder as <id>/ and a pack as <id>.zpk, where <id> is the
 * id of its manifest whatever the source was called. */

/* What mods_add_check found. */
enum {
    MODS_ADD_OK = 0,       /* it can be added */
    MODS_ADD_REPLACE,      /* a mod with this id is installed: ask whether to replace it */
    MODS_ADD_NOT_FOUND,    /* nothing is at the source */
    MODS_ADD_NOT_A_MOD,    /* no sound mod.toml: detail says why */
    MODS_ADD_OTHER_GAME,   /* the mod is made for the game that manifest.game names */
    MODS_ADD_ALREADY_HERE, /* the source is the installed mod itself */
    MODS_ADD_INSIDE,       /* the mods folder lies inside the source folder: copying would not end */
    MODS_ADD_NAME_TAKEN    /* the place of the mod holds something that is not the mod with this id */
};

struct ModsAddPlan {
    int status = MODS_ADD_NOT_FOUND;
    std::string source;
    bool pack = false;
    std::string target;  /* where the mod goes: <mods folder>/<id>/ or <mods folder>/<id>.zpk */
    std::string detail;  /* MODS_ADD_NOT_A_MOD: the reason, as zmod_read says it */
    ZmodManifest manifest = {};
    ZmodInfo installed = {}; /* MODS_ADD_REPLACE: the mod that is replaced, with its path */
};

/* Reads and checks the mod at source (a folder or a pack) for the game with game_id, whose mods
 * folder is folder and whose installed mods are found. */
ModsAddPlan mods_add_check(const std::string &folder, const char *game_id, const ModsFound &found,
                           const std::string &source);
/* Compares two versions as the numbers between the dots, then as text: negative when a is older
 * than b, zero when equal, positive when newer. */
int mods_compare_versions(const char *a, const char *b);

/* How far a copy has come, read by the page while a thread of its own copies. */
struct ModsCopyState {
    std::atomic<uint64_t> done{0}, total{0}; /* bytes */
    std::atomic<bool> cancel{false};
};
enum { MODS_COPY_OK = 0, MODS_COPY_CANCELLED, MODS_COPY_FAILED };
/* Copies the mod of a plan into the mods folder: into a temporary place beside the folder first,
 * then renamed to the target, so that a failed or cancelled copy leaves nothing half-written. A
 * mod it replaces is set aside while the new one is moved in and deleted at the end (put back when
 * the move fails). error holds the reason for MODS_COPY_FAILED. */
int mods_add_copy(const ModsAddPlan &plan, const std::string &folder, ModsCopyState &state, std::string &error);

/* A copy on a thread of its own. The destructor stops it and waits. */
class ModsAddJob {
public:
    ModsAddJob(const ModsAddPlan &plan, const std::string &folder);
    ModsAddJob(const ModsAddJob &) = delete;
    ModsAddJob &operator=(const ModsAddJob &) = delete;
    ~ModsAddJob();
    bool finished() const { return finished_.load(); }
    void stop() { state.cancel.store(true); }
    /* After finished(): the thread is joined and result and error are read. */
    void wait();
    ModsCopyState state;
    ModsAddPlan plan;
    int result = MODS_COPY_FAILED;
    std::string error;

private:
    std::string folder_;
    std::atomic<bool> finished_{false};
    std::thread thread_;
};

/* Deletes an installed mod (a folder or a pack) of the game's mods folder. Refuses a path that is
 * not directly inside the folder. */
bool mods_remove(const std::string &folder, const std::string &mod_path, std::string &error);

/* Where the user keeps a game's mods: mods/<id>/ in the user folder. */
std::string mods_folder(const ZGameModule *game);
/* Where the generated layers of a game are kept: <id>/modcache/ in the user's data folder. */
std::string mods_cache_folder(const ZGameModule *game);

/* The mods a session mounts, in order: those the active list names, found in the game's mods
 * folder, then those of the command line (--mod), each above the one before. Every mod that is
 * left out is logged with the reason. The caller destroys the list. */
ZmodList *mods_active(const ZGameModule *game, const char *active, const std::vector<std::string> &command_line,
                      int log_channel);
/* Logs the conflicts of the mods, one warning each. */
void mods_log_conflicts(const ZGameModule *game, const ZmodList *mods, ZfsSystem *files, int log_channel);

/* Finds or builds the generated layer of the mods (zmod_layer_prepare) for the game's main pack.
 * progress and stop may be empty. */
int mods_prepare_layer(const ZGameModule *game, const ZmodList *mods, const std::string &main_pack, ZmodLayerJob &job,
                       const std::function<void(const ZGameConvertProgress &)> &progress,
                       const std::function<bool()> &stop);

/* For a session: mounts the mods above the game's packs and the generated layer above them,
 * building the layer when it is not in the cache folder (with its progress on the log). When
 * font_shadow_out is given, writes the effective font_shadow flag from the mounted mods' manifests
 * (true unless the highest mod specifying font_shadow sets it to false). When font_margin_out is
 * given, writes the effective font_margin (0..4) from the mounted mods' manifests (0 when none
 * specifies it). When caption_background_out is given, writes the effective caption_background
 * opacity (0..100, 0 when none specifies it). Returns the number of mods mounted. */
int mods_mount_session(ZfsSystem *files, const ZGameModule *game, const char *active,
                       const std::vector<std::string> &command_line, const std::string &main_pack, int log_channel,
                       bool *font_shadow_out = nullptr, int *font_margin_out = nullptr,
                       int *caption_background_out = nullptr);

#endif
