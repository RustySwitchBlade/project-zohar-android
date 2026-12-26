/* What a game module gives the program: one descriptor per game.
 *
 * A session is one run of a game in a process of its own. The program sets up memory,
 * files, the window, rendering and input, then calls the module's run function on the
 * main thread. The function returns an exit reason when the game ends. */
#ifndef ZOHAR_ZGAME_H
#define ZOHAR_ZGAME_H

#include "zohar/zbase.h"
#include "zohar/zcfg.h"
#include "zohar/zd.h"
#include "zohar/zdbg.h"
#include "zohar/zfs.h"
#include "zohar/zi.h"
#include "zohar/zr.h"

ZOHAR_EXTERN_C_BEGIN

enum { Z_EXIT_QUIT = 0, Z_EXIT_TO_LAUNCHER = 1, Z_EXIT_ERROR = 2, Z_EXIT_TO_DESKTOP = 3 };

typedef struct ZGameDiscSpec {
    const char *label;         /* neutral label, for example "disc 1" */
    const char *boot_file;     /* name of the boot program on the disc of the release the code follows */
    const char *product_code;  /* that release's product code, for example "SLUS-20469" */
    int field_rate_millihertz; /* 59940 for 60 Hz data */
    /* For a game whose discs are converted one by one: the file name of the pack that holds what
     * only this disc has, beside the main pack. Its entries carry the disc's number as their tag
     * (1 for the first disc of the list), and the game selects the disc in play with
     * zfs_set_disc. Null when the main pack holds everything. */
    const char *pack;
    /* For such a disc whose own files get twins: the file name of the render pack built from the
     * disc's pack, beside it. The program mounts it with the disc's pack and counts the disc as there
     * only when both are mounted. Null when the main render pack holds every twin. */
    const char *render_pack;
    /* Product code of the Japanese release's matching disc when the game's code plays it too
     * (for example "SLPS-29002"), or null. */
    const char *jp_product_code;
} ZGameDiscSpec;

/* ---- Conversion ----
 *
 * A game's discs are converted one by one, in any order, into the packs of the game's data
 * folder: the main pack, the pack of each disc that has one (ZGameDiscSpec.pack) and the render
 * pack, which the converter builds from the packs it reads its twins from. A game's converter
 * gives the steps that know the game's discs. The program runs them in order (app/conversion.h,
 * for the launcher and zconv alike): it identifies a disc with the converter of every game,
 * converts it with its own game's, checks each pack that was written, and builds the render pack
 * when the one in the folder is missing or was built from other data.
 *
 * A disc is identified by its structure, not by hashes. It is a disc of the game when its boot
 * program is one of the game's releases in any region, and it can be converted when the game's
 * archives on it open and parse and, for the program the module's code follows, the files that
 * code cannot start without are there. The converter's catalog of known variants (hashes of the
 * boot program and of the archive directories) only names the data; data that no entry names
 * are converted all the same, as untested. */

typedef struct ZGameDiscIdentity {
    /* The disc of the game's list (0 for the first) that the disc is, or -1 for a disc that is
     * not one of the game's. */
    int disc;
    char release[32]; /* the product code of the disc's release, for example "SLUS-21133"; empty for -1 */
    /* The label of the program that release runs, the product code of the release's first disc
     * ("SLUS-20892" for both discs of that release). Data of one program share their saves. */
    char program[32];
    bool supported; /* the module's code follows that program: the game starts from these data */
    bool complete;  /* the archives open and parse, and the files the game needs are there */
    /* The catalog's name of the data on the disc, for example "SLUS-20469" or "Undub v1.0b";
     * empty for data that no entry of the catalog names (untested). */
    char variant[64];
    /* In the converter's words: what is missing when not complete, and otherwise, for data
     * without a variant, what tells them from the catalog's. */
    char notes[1024];
} ZGameDiscIdentity;

/* What the packs of a game's data folder were converted from. */
typedef struct ZGameDataIdentity {
    char program[32]; /* the label of the program, as in ZGameDiscIdentity */
    char variant[64]; /* the catalog's names of the data, "" for untested data */
    bool supported;   /* the module's code follows that program */
} ZGameDataIdentity;

typedef struct ZGameConvertProgress {
    /* "convert" while the disc is read into packs, "verify" while a written pack is checked,
     * "render" while the render pack is built. */
    const char *stage;
    const char *current; /* the file worked on, "" for none */
    uint64_t files_done, files_total;
    uint64_t bytes_done, bytes_total;
} ZGameConvertProgress;

enum { ZGAME_CONVERT_MAX_PACKS = 4 };

typedef struct ZGameConvertJob {
    const char *folder; /* the game's data folder: the packs are read and written there */
    /* Converts a disc of the game that is not complete (ZGameDiscIdentity.complete) as far as its
     * archives can be read: for an expert's study of a damaged or reworked disc. */
    bool skip_checks;
    /* The zstd level of the packs written, 0 for the converter's own (3). Higher levels make smaller
     * packs at the same reading speed and a slower conversion. */
    int compression_level;
    /* Called on the converting thread, between files. Both may be null. A stop request leaves
     * what was written for the next run to continue from. */
    void (*progress)(void *user, const ZGameConvertProgress *progress);
    bool (*stop_requested)(void *user);
    void *user;
    /* Filled by the converter: the packs this run wrote (a pack that was complete and kept as
     * it was is not listed), the files written and those kept from an interrupted run, and the
     * converter's words for a failure. */
    char packs[ZGAME_CONVERT_MAX_PACKS][1024];
    int pack_count;
    uint64_t files_written, files_resumed;
    char error[1024];
} ZGameConvertJob;

typedef struct ZGameConverter {
    /* Fills out for a disc. Z_OK when the disc could be looked at, out->disc -1 for a disc of
     * another game; another ZError when the disc cannot be read. */
    int (*identify)(ZdDisc *disc, ZGameDiscIdentity *out);
    /* Writes the packs of one disc into job->folder. Z_ERROR_BUSY when stopped (the next call
     * continues), Z_ERROR_NOT_FOUND for a disc of another game, Z_ERROR_UNSUPPORTED for a disc
     * that is not complete when job->skip_checks is false. */
    int (*convert_disc)(ZdDisc *disc, ZGameConvertJob *job);
    /* Writes the render pack into job->folder from the packs there. A stopped build leaves no
     * file and returns Z_ERROR_BUSY. */
    int (*build_render_pack)(ZGameConvertJob *job);
    /* True when the render pack in the folder was built by this converter from the packs that
     * are there now. */
    bool (*render_pack_current)(const char *folder);
    /* Fills out with what the packs in the folder were converted from, read from their manifests.
     * Z_ERROR_NOT_FOUND when the folder holds no main pack of the game. */
    int (*data_identity)(const char *folder, ZGameDataIdentity *out);
    /* The bytes in the folder that convert_disc would not take again from the drive for this disc: what a
     * stopped conversion left of the packs it writes, and a finished pack that it keeps. May be null. */
    uint64_t (*bytes_done)(ZdDisc *disc, const char *folder);
} ZGameConverter;

/* ---- Modding ----
 *
 * The parts of mod support that know a game's files (the mod module, zmod.h, holds the rest).
 * A mod mirrors the game's file system: a file of a mod replaces the game file of the same path,
 * and a file "<container>#<n>" replaces member n (from 0) of a container file, a file that the
 * game reads as a list of members by their places. The program recomposes such a container from
 * the members of every mod and the game's own, and builds the twins of every file that a mod
 * changes (ZGameConverter's render pack holds those of the game's own files) into the generated
 * layer of the mods (docs/base/mods.md). */

/* A piece of memory: a member of a container. */
typedef struct ZGameBytes {
    const void *data;
    size_t size;
} ZGameBytes;

/* A file of the editable forms of a game path: its name below the folder "<path>.edit/" ('/' between
 * folders) and its bytes. */
typedef struct ZGameFormFile {
    const char *name;
    const void *data;
    size_t size;
} ZGameFormFile;

/* A row of a game's text: one text the game shows, as ZGameModding.text_export gives it and
 * text_import takes it back (docs/base/text-forms.md). */
typedef struct ZGameTextRow {
    /* The table of text the row belongs to, below text/ of a mod with '/' between folders:
     * "scenes/ST0210.csv" for the dialogue of a scene, "items.csv" for a group of the game. */
    const char *file;
    const char *id;      /* unique inside its table, the same for the same text of every version of the data */
    const char *context; /* the speaker when the game makes it knowable, else where the text comes from */
    /* UTF-8 by the game's font encoding, the game's control codes written as tags. */
    const char *text;
    /* The game path the text lies in (a script, a library, a plain-text file) or the key of a text
     * table of the program (text\main.en.txt): what an extraction of chosen paths compares. */
    const char *source;
} ZGameTextRow;

/* A table of a game's data, as ZGameModding.table_export gives it (docs/base/table-forms.md): the
 * records of a data file the game reads for its rules and content, a row per record and a column
 * per field. */
typedef struct ZGameTable {
    /* The table below tables/ of a mod, '/' between folders: "items.csv", "battle/enemies.csv". */
    const char *name;
    /* The game paths the records lie in, ';' between paths when there are several: what an
     * extraction of chosen paths compares. */
    const char *source;
    /* The names of the columns; the first is "id", which names a record, unique in the table and
     * the same for the same record of every version of the data. */
    const char *const *columns;
    int column_count;
    /* The cells, row by row: row_count * column_count strings, UTF-8, the game's text by the
     * game's font encoding with its control codes as tags (zgc_game_text.h). */
    const char *const *cells;
    int row_count;
} ZGameTable;

/* One cell a mod changes: the value of a column of a record. */
typedef struct ZGameTableCell {
    const char *table; /* as ZGameTable.name */
    const char *id;
    const char *column;
    const char *value;
} ZGameTableCell;

typedef struct ZGameTwinJob {
    /* The game's files as the mods make them: the game's packs (every disc visible), the mods
     * above them and the recomposed containers above those, without the twins of the mods. Read
     * only, from any thread. */
    ZfsSystem *files;
    /* The path of the main pack mounted in files: its entries list the game's files. */
    const char *main_pack;
    /* The game paths whose bytes the mods changed: whole files and recomposed containers. */
    const char *const *changed;
    int changed_count;
    /* Receives the twins and their path entries, as the render pack holds them. */
    ZpkWriter *writer;
    /* As in ZGameConvertJob. note receives one line for each file that was left without a twin,
     * with the reason. Each may be null. */
    void (*progress)(void *user, const ZGameConvertProgress *progress);
    bool (*stop_requested)(void *user);
    void (*note)(void *user, const char *text);
    void *user;
    /* Filled by the hook. */
    uint64_t twins_written, paths_written;
    char error[1024];
} ZGameTwinJob;

typedef struct ZGameModding {
    /* Bumped when the hooks give other bytes for the same input: it names the generated layers
     * built with them. */
    uint32_t version;
    /* Whether a game path names a container whose members a mod may replace one by one. */
    bool (*is_container)(const char *path);
    /* Splits a container into its members, in order, each as the game takes it (a packed member
     * expanded): member is called once per member. Returns the number of members, or a negative
     * ZError with the reason in error. */
    int (*split)(const char *path, const void *data, size_t size,
                 void (*member)(void *user, int index, const void *data, size_t size), void *user, char *error,
                 size_t error_size);
    /* Writes the container that holds members in place of those of original, which split gave
     * count members. A member equal to the one split gives keeps its stored form, so the members
     * of split join back into original byte for byte. out is called with the bytes in pieces.
     * Returns Z_OK, or a ZError with the reason in error (a count that differs, a member the
     * container cannot hold). */
    int (*join)(const char *path, const void *original, size_t size, const ZGameBytes *members, int count,
                void (*out)(void *user, const void *data, size_t size), void *user, char *error, size_t error_size);
    /* Whether the twins depend on the bytes of a game path: a file that has a twin or that the
     * builder reads for the twin of another. */
    bool (*feeds_twins)(const char *path);
    /* Writes the twins of job->changed and of the files whose twins depend on them, and the path
     * entries that lead to them, found by the lookups the game makes while it runs. Twins whose
     * inputs did not change are not built. Z_ERROR_BUSY when stopped. */
    int (*build_twins)(ZGameTwinJob *job);

    /* ---- Editable forms ----
     *
     * A game path (a file, a container member "<container>#<n>", an embedded set "<model>#set")
     * may have editable forms: files below the folder "<path>.edit/" of an extracted tree or of a mod,
     * such as a model as glTF or a sound as WAV. The extraction writes them with
     * export_forms; the generated layer of the mods calls import_forms for every path whose form
     * folder a mod has files in. The pictures of a path's twin, "<path>.edit/NN.png" (image NN, from 00),
     * are none of this: the renderer reads them by their path while the game runs. Both may be null
     * for a game without editable forms, and each kind of form can be added without changing the
     * callers. */

    /* Writes the editable forms of path. data and size are its bytes as the game reads them (a
     * member split out of its container); files is the game's files, for forms that need others.
     * form is called once per file. Returns the number of files, 0 when the path has no editable
     * form, or a negative ZError with the reason in error. */
    int (*export_forms)(ZfsSystem *files, const char *path, const void *data, size_t size,
                        void (*form)(void *user, const char *name, const void *data, size_t size), void *user,
                        char *error, size_t error_size);
    /* Builds from edited forms. forms holds every file that the mods have below "<path>.edit/" (for each
     * name the highest mod's), the pictures left out; data and size are the bytes of path as the
     * mods below the layer give them. replace, called at most once, gives new bytes for the path,
     * which then count as a file (or a member) of the highest mod that has forms of it: a mod above
     * that holds the path itself wins over them, and the twin builder builds their twins. entry gives
     * entries of the generated layer, such as a twin and its twin: path entry, which take the place
     * of those the twin builder writes under the same keys. Returns Z_OK, Z_ERROR_UNSUPPORTED when
     * the hook knows none of the forms (they are left out with a note), or another ZError with the
     * reason in error. Called on the thread of the layer's build. */
    int (*import_forms)(ZfsSystem *files, const char *path, const void *data, size_t size, const ZGameFormFile *forms,
                        int count, void (*replace)(void *user, const void *data, size_t size),
                        void (*entry)(void *user, const char *key, const void *data, size_t size), void *user,
                        char *error, size_t error_size);

    /* ---- Text ----
     *
     * The text a player reads, as tables of rows (ZGameTextRow): one table per scene for its
     * dialogue, one per group of the game's other text (names, items, menus...). A mod holds the
     * tables it edits at text/<file> (the keys "text\<file>"), with only the rows it changes; the
     * generated layer merges the rows of every mod and gives them to text_import. Both may be null
     * for a game without text tables. */

    /* Gives every row of the game's text, the files as files gives them (the mods mounted in it
     * included). paths lists the game's files (the entries of its packs). row is called once per
     * row, the rows of one table together and in the order a player meets them where the game
     * makes it knowable. Returns the number of rows, or a negative ZError with the reason in
     * error. */
    int (*text_export)(ZfsSystem *files, const char *const *paths, int path_count,
                       void (*row)(void *user, const ZGameTextRow *row), void *user, char *error, size_t error_size);
    /* Writes the game's files with the texts of rows in place of theirs (file, id and text of each
     * row; the others may be null). file is called once for each entry the layer holds: a game file
     * rewritten whole (a script, a library, a plain-text file) or a table of the program with the
     * entries the rows change. A row the game refuses (an id its table does not have, a character
     * its font cannot draw, a text longer than the game's room for it) is left out and named by
     * problem with its index in rows and the reason; the other rows still apply. A text equal to
     * the game's changes nothing. Returns Z_OK, or a ZError with the reason in error when the
     * files cannot be read or written. Called on the thread of the layer's build. */
    int (*text_import)(ZfsSystem *files, const ZGameTextRow *rows, int count,
                       void (*file)(void *user, const char *key, const void *data, size_t size),
                       void (*problem)(void *user, int row, const char *text), void *user, char *error,
                       size_t error_size);
    /* Applies a glyph patch, a text file that names a font file of the game and the glyphs it draws
     * (pictures it names lie beside it), to the font as files gives it. file is called for each
     * entry a mod needs: the font file at its game path, and its twin with the twin's path entry
     * when the game finds fonts so. note (may be null) receives a line per glyph drawn. Z_OK, or a
     * ZError with the reason in error (the patch's file and line for a fault in it). */
    int (*glyph_patch)(ZfsSystem *files, const char *patch_path,
                       void (*file)(void *user, const char *key, const void *data, size_t size),
                       void (*note)(void *user, const char *text), void *user, char *error, size_t error_size);
    /* ---- Data tables ----
     *
     * The records of the data files the game reads for its rules and content (items, characters,
     * enemies, techniques, shops...), as tables (ZGameTable). A mod holds the tables it edits at
     * tables/<name> (the keys "tables\<name>"), with only the rows it changes; the generated layer
     * compares each cell with the game's and gives the cells that change a value, the highest mod's
     * for each cell, to table_import. Both may be null for a game without data tables. */

    /* Gives every table of the game's data, the files as files gives them (the mods mounted in it
     * included). table is called once per table, its strings valid during the call. Returns the
     * number of tables, or a negative ZError with the reason in error. */
    int (*table_export)(ZfsSystem *files, void (*table)(void *user, const ZGameTable *table), void *user, char *error,
                        size_t error_size);
    /* Writes the game's files with the values of cells in place of theirs. file is called once for
     * each game file (or container member, "<container>#<n>") the cells rewrite, with its whole new
     * bytes. A cell the game refuses (a table, id or column the game does not have, a value that is
     * no value of the field's type, outside the range the game's code relies on, an id that names
     * no record, a text longer than its room) is left out and named by problem with its index in
     * cells and the reason; the other cells still apply. Returns Z_OK, or a ZError with the reason
     * in error when the files cannot be read. Called on the thread of the layer's build. */
    int (*table_import)(ZfsSystem *files, const ZGameTableCell *cells, int count,
                        void (*file)(void *user, const char *key, const void *data, size_t size),
                        void (*problem)(void *user, int cell, const char *text), void *user, char *error,
                        size_t error_size);
    /* Optional companion files that the game probes at runtime even when absent from the base
     * packs (e.g. Episode I movie captions data\movie\mpeg2\<name>.cap beside <name>.pss).
     * Returns true when path is a valid game file location given the mounted base files. May be null. */
    bool (*accept_file)(ZfsSystem *files, const char *path);
    /* Optional content validator for raw whole files in a mod (called by zmod check on accepted
     * files). When the validator normalizes the content (e.g. raw UTF-8 converted to the game's
     * font encoding), it writes the converted bytes through replace (if non-null) and puts a
     * warning message in note (if non-null). Returns Z_OK when valid, or a negative ZError with a
     * reason in error. May be null. */
    int (*check_file)(ZfsSystem *files, const char *path, const void *data, size_t size,
                      void (*replace)(void *user, const void *data, size_t size), void *user, char *note,
                      size_t note_size, char *error, size_t error_size);
} ZGameModding;

/* The outcome of a field quick heal (ZGameRunArgs.quick_heal_notice). */
enum {
    ZGAME_QUICK_HEAL_ALREADY_FULL = 0,
    ZGAME_QUICK_HEAL_FULL = 1,
    ZGAME_QUICK_HEAL_PARTIAL = 2,
    ZGAME_QUICK_HEAL_UNAVAILABLE = 3,
};

/* Which resource a field quick heal tries first (ZGameRunArgs.quick_heal_priority). */
enum {
    ZGAME_QUICK_HEAL_ITEMS_FIRST = 0,
    ZGAME_QUICK_HEAL_SKILLS_FIRST = 1,
};

enum {
    ZGAME_QUICK_HEAL_PREVIEW_MAX_ITEMS = 16,
    ZGAME_QUICK_HEAL_PREVIEW_MAX_SKILLS = 16,
    ZGAME_QUICK_HEAL_PREVIEW_MAX_MEMBERS = 16,
    ZGAME_QUICK_HEAL_NAME_SIZE = 64,
};

typedef struct ZGameQuickHealItemPreview {
    char name[ZGAME_QUICK_HEAL_NAME_SIZE];
    int used;
    int stock_before;
    int stock_after;
} ZGameQuickHealItemPreview;

typedef struct ZGameQuickHealSkillPreview {
    char caster[ZGAME_QUICK_HEAL_NAME_SIZE];
    char name[ZGAME_QUICK_HEAL_NAME_SIZE];
    int casts;
    int ep_cost;
    int caster_ep_before;
    int caster_ep_after;
} ZGameQuickHealSkillPreview;

typedef struct ZGameQuickHealMemberPreview {
    char name[ZGAME_QUICK_HEAL_NAME_SIZE];
    int hp_before;
    int hp_after;
    int max_hp;
} ZGameQuickHealMemberPreview;

/* Dry-run preview of a field quick heal, with game-localized item, skill, and character names. */
typedef struct ZGameQuickHealPreview {
    int outcome;  /* ZGAME_QUICK_HEAL_* */
    int priority; /* ZGAME_QUICK_HEAL_ITEMS_FIRST or ZGAME_QUICK_HEAL_SKILLS_FIRST */
    int items_used;
    int skills_used;
    int ep_spent;
    int hp_restored;
    int item_count;
    ZGameQuickHealItemPreview items[ZGAME_QUICK_HEAL_PREVIEW_MAX_ITEMS];
    int skill_count;
    ZGameQuickHealSkillPreview skills[ZGAME_QUICK_HEAL_PREVIEW_MAX_SKILLS];
    int member_count;
    ZGameQuickHealMemberPreview members[ZGAME_QUICK_HEAL_PREVIEW_MAX_MEMBERS];
} ZGameQuickHealPreview;

typedef struct ZGameRunArgs {
    ZfsSystem *files; /* the game's packs are mounted */
    ZcfgRegistry *config;
    ZrContext *render;
    ZdbgOverlay *overlay; /* null in a session without a window */
    /* Called by the game once per round of its threads, on the main thread: the program
     * handles window events, input and the overlay there. Returns false when the user
     * asked to quit. */
    bool (*service)(void *user);
    void *service_user;
    /* For a game that keeps one pack per disc (ZGameDiscSpec.pack): looks again in the data folder
     * for the packs of the discs that were not there, mounts each one that is complete now (a pack
     * that is still being written is never mounted), and returns the discs that are mounted:
     * bit n for disc n of the game's list, set for a disc without a pack of its own too. The program
     * looks at most about once a second, whatever the game's call rate, and in a deterministic run
     * counts that second in the frames that have run; between looks it returns the last answer. The
     * game calls it only where the original polled the drive for a disc that is not there, from
     * the game's threads. Called with service_user. Null when the game has no disc packs. */
    unsigned (*look_for_discs)(void *user);
    /* While the game waits for a disc, it tells the program which one (1 for the first disc of the
     * list), and the program shows a line over the game's screen in the interface language: the
     * disc is converted in the launcher and the game goes on by itself. 0 takes the line away.
     * Called with service_user, from the game's threads; may be called every frame. */
    void (*wait_for_disc)(void *user, int disc);
    /* A break request for the game's own debugger, for example the name of a script method
     * (--script-break). Null for none. */
    const char *debug_break;
    int frame_limit; /* for automated runs: stop after this many frames, 0 for none */
    /* The game's own arguments (--game-arg): argv[0] is the game's id, then one KEY=VALUE
     * per option, in the order given. */
    int argc;
    const char *const *argv;
    /* For automated runs: a file where the game writes at exit what the run met (faults,
     * missing parts, what was drawn), as one JSON object. Null for none. */
    const char *report_path;
    /* Whether the automatic save is on now (ZGameModule.autosave_write): a game's save and load
     * screens show the autosave entry while it is on or while an autosave exists. Called with
     * service_user, from the game's threads. Null when the program has no automatic save. */
    bool (*autosave_on)(void *user);
    /* Whether the player may save away from the game's save points (the setting saves.save_anywhere):
     * the game's menu then offers its save screen wherever the menu opens. Called with service_user, from
     * the game's threads. Null when the program has no such setting. */
    bool (*save_anywhere_on)(void *user);
    /* Whether pressing R3 in the field heals the party with medicinal items and healing skills
     * (the setting field.quick_heal). Called with service_user, from the game's threads. Null when
     * the program has no such setting. */
    bool (*quick_heal_on)(void *user);
    /* Which resource quick heal uses first (the setting field.quick_heal_priority):
     * ZGAME_QUICK_HEAL_ITEMS_FIRST or ZGAME_QUICK_HEAL_SKILLS_FIRST. Null defaults to items first. */
    int (*quick_heal_priority)(void *user);
    /* Reports the outcome of a field quick heal (ZGAME_QUICK_HEAL_*) so the program can show a brief
     * notice over the picture. Called with service_user, from the game's threads. May be null. */
    void (*quick_heal_notice)(void *user, int outcome, int items_used, int ep_spent);
    /* The label of the program the mounted data were converted from (ZGameDataIdentity.program),
     * which keys the game's saves, or null when the program could not tell (the game then takes
     * the program its code follows). */
    const char *program;
    /* Whether quick heal should show a native in-game confirmation dialog before spending items/EP
     * (the setting field.quick_heal_confirm). Null defaults to false. */
    bool (*quick_heal_confirm_on)(void *user);
    /* Reports a detailed quick-heal outcome (including item and skill names) for the top-right
     * notice when field.quick_heal_notice is on. May be null (falls back to quick_heal_notice). */
    void (*quick_heal_notice_detail)(void *user, const ZGameQuickHealPreview *preview);
    /* Whether pressing Confirm while dialogue text is revealing immediately finishes the current
     * page (the setting field.fast_text). Called with service_user, from the game's threads. Null
     * defaults to false. */
    bool (*fast_text_on)(void *user);
    /* Whether an active mod disabled the games' built-in font shadow and outline passes
     * (mod.toml: font_shadow = false). False keeps the original shadow and outline passes. */
    bool disable_font_shadow;
    /* Extra horizontal margin in console pixels (0..4) added on each side of proportional glyph
     * quads (clamped to the glyph's cell) without changing cursor advance (mod.toml: font_margin). */
    int font_margin;
    /* Opacity percentage (0..100, 0 = off) for a soft-edged dark background band behind Episode I
     * cutscene .cap captions, centered over the NTSC-U burnt-in subtitle area (mod.toml: caption_background). */
    int caption_background;
} ZGameRunArgs;

/* The picture additions of ZGameModule.picture_additions. */
enum {
    ZGAME_PICTURE_REFLECTIONS = 1u << 0, /* zr_frame_reflections: video.reflections */
    ZGAME_PICTURE_GLOW = 1u << 1,        /* zr_frame_glow: video.glow */
};

/* An original disc that RetroAchievements knows: the variant of the game's catalog
 * (ZGameDataIdentity.variant), the disc's place among the game's discs from 0, and the fingerprint
 * RetroAchievements gives a PlayStation 2 disc (the MD5 of the boot program's name and contents), in
 * lower-case hex. */
typedef struct ZGameAchievementDisc {
    const char *variant;
    int disc;
    const char *hash;
} ZGameAchievementDisc;

/* What the achievements of RetroAchievements need of a game (app/achievements). Their sets were made
 * for the original console and test values at its addresses, so the game answers for them. */
typedef struct ZGameAchievements {
    const ZGameAchievementDisc *discs;
    int disc_count;
    /* Copies size bytes from the original console's memory at address, as the original would hold
     * them there now, and returns how many it copied: fewer than size, or 0, where the game keeps no
     * such value, which turns off every achievement that reads it. Main thread, at the program's turn,
     * while the game's threads wait. */
    uint32_t (*read)(uint32_t address, uint8_t *buffer, uint32_t size);
    /* The frames so far that the clock counts no logic frame for, or NULL: a screen that runs at
     * the field rate, which the sets still have to see (Episode II's battle results). */
    uint64_t (*screen_frames)(void);
    /* Called before the set reads for a frame, or NULL: for a value that holds for one whole frame. */
    void (*new_frame)(void);
    /* Whether the title screen is up, or NULL. Each time it comes up the sets are reset, as with a
     * reset of the console: what an ended play left in memory earns nothing. */
    int (*at_title)(void);
} ZGameAchievements;

typedef struct ZGameModule {
    const char *id;    /* "x1" */
    const char *label; /* neutral label shown before any data is converted */
    const ZGameDiscSpec *discs;
    int disc_count;
    const char *main_pack; /* file name of the main pack inside the game's data folder */
    int (*run)(const ZGameRunArgs *args);
    void (*register_options)(ZcfgRegistry *registry);
    /* The lines of --help that describe the game's arguments (--game-arg), null for none. */
    const char *argument_help;
    /* The game's controls with the names and labels of its remapping screen and settings file,
     * null for the console pad's table of the input module. */
    const ZiAction *input_actions;
    int input_action_count;
    /* Writes a short line of the game's own counters (tasks, memory) for the program's periodic
     * statistics (--stats-every), on the main thread. Null for none. The text before a '|', when
     * there is one, names the game's state (a mode, a scene): with the statistics on, the
     * program asks for the line every frame and logs each change of that state with its time,
     * which is how load and transition times are measured. */
    void (*stats_text)(char *buffer, int size);
    /* Declares the game's debug content (zdbg_content.h): panels, actions, watch values and
     * detectors. The program calls it once per session, before run, after the overlay exists and
     * also in a session without a window. Null for none. */
    void (*register_debug)(void);
    /* Writes where the play is, in one sentence for a problem report or a tester's note: "field
     * place cf2130 (Kukai Foundation), the player in control", "battle 12.3, turn 4". Main
     * thread. Null for none. */
    void (*where_text)(char *buffer, int size);
    /* Writes the game's state in one sentence for the Performance panel (detail 1) or as a short
     * label for the statistics line's state changes (detail 0): "field cf2130". Main thread.
     * Null for none. */
    void (*state_text)(char *buffer, int size, int detail);
    /* Display fields per logic frame of the game: 2 for a game that advances once every second
     * field. 0 is taken as 2. */
    int fields_per_frame;
    /* How the game's discs become its data. The order of its discs is that of discs above. */
    const ZGameConverter *converter;
    /* True while a battle runs, from its start to its end, the fight and its result screens: the
     * program's battle speed (app/speed_control.h) applies while it is. Main thread, at the
     * program's turn between two rounds of the game's threads, which wait meanwhile. Null for a
     * game without battles. */
    bool (*in_battle)(void);
    /* True while an in-game cutscene runs (not a pre-rendered movie, field exploration, menu, or
     * battle): audio playback rate follows fast-forward speed while it is so voice and scene
     * timing stay in sync. Main thread. Null for a game without in-game cutscenes. */
    bool (*in_cutscene)(void);
    /* The automatic save. The program counts the play time and, when a save is due, asks the game at
     * its main turn, while the game's threads wait. autosave_wait_reason returns null when the game is
     * at a moment its own save screen could save from and the save would load back cleanly (a field
     * with the player in control: no battle, event, movie, menu or place change), otherwise the key of
     * the reason in the interface strings; the program then asks again at the next turns.
     * autosave_write writes the save data that the game's save screen would write into the autosave
     * slot of the game's store (zsv.h, ZSV_SLOT_AUTOSAVE) and leaves the game's state as it was: Z_OK
     * or the error. Main thread. Both null for a game without the automatic save. */
    const char *(*autosave_wait_reason)(void);
    int (*autosave_write)(void);
    /* What the mod support needs of the game's files. Null for a game without mods. */
    const ZGameModding *modding;
    /* The game's saves on the console's memory cards, for the program's Saves page: import from a
     * card and export of a slot (zohar/zsv_transfer.h). Null for a game without it. */
    const struct ZsvTransfer *save_transfer;
    /* The program's picture additions that need calls of the game's own (ZGAME_PICTURE_). While the
     * game runs, the settings lists leave out the options of the others, which would do nothing. */
    unsigned picture_additions;
    /* RetroAchievements. Null for a game without them. */
    const ZGameAchievements *achievements;
    /* True while an in-engine cutscene is on screen (not field dialogue, battle, menu, or
     * pre-rendered movie): video.cutscene_aspect applies while it is. Main thread. Null for a
     * game without in-engine cutscenes. */
    bool (*in_cutscene_view)(void);
} ZGameModule;

ZOHAR_EXTERN_C_END

#endif
