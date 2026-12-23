/* Mods: the folders and packs that change a game's files, as the player has them.
 *
 * A mod is a folder or a pack (.zpk) with a manifest mod.toml at its top (an entry "mod.toml" of a
 * pack). A folder holds one folder per kind of file, the game path inside it (the layout below,
 * zmod_key_of_path); a pack holds the keys the file system finds them by. Inside the program a file
 * of a mod is a key: a game path replaces the game file of that path; "<container>#<n>" replaces
 * member n of a container (zgame.h, ZGameModding); "<path>.edit\<form>" is an editable form of a
 * path: "<path>.edit\NN.png" replaces picture NN of the path's twin, "<path>.edit\movie.mkv" plays in
 * place of the movie at path (zv.h, ZV_MOVIE_FORM), and other forms (a model, a sound, a script in a
 * form a person edits) are imported by the game's hooks. The mods of a game live in the
 * user's folder mods/<game id>/ (zp.h, ZP_PATH_MODS), and the player chooses which are active and
 * in which order. A session mounts the active ones above the game's packs, the first lowest, and
 * above them the generated layer: the containers recomposed from the members of every mod, the
 * files and entries imported from editable forms and the twins of the files the mods change, built once per set of mods
 * and kept in a cache folder. docs/base/mods.md describes the whole.
 *
 * These functions are for the program and the tools alike. A list is used from one thread at a
 * time; zmod_layer_prepare may run on a thread of its own while nothing else changes the list. */
#ifndef ZOHAR_ZMOD_H
#define ZOHAR_ZMOD_H

#include "zohar/zbase.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"

ZOHAR_EXTERN_C_BEGIN

/* What the key of the forms of a path adds to the path: "<path>.edit\<form>". */
#define ZMOD_FORMS_SUFFIX ".edit"

/* ---- The layout of a mod folder ----
 *
 * A mod folder, and a tree that zmod extract writes, holds one folder per kind of file, with the
 * game path inside it ('/' between the parts on disk where the key has '\'):
 *
 *   textures/<game path>/NN.png, index.txt      "<game path>.edit\NN.png", the pictures of its twin
 *   models/<game path>/model.gltf, .bin, .glb   "<game path>.edit\model.gltf" ...
 *   sounds/<game path>/NN.wav, sound.wav, ...   "<game path>.edit\NN.wav" ...
 *   movies/<game path>/movie.mkv                "<game path>.edit\movie.mkv"
 *   text/<name>                                 "text\<name>": the text of the games, a namespace of
 *                                               its own beside the game paths (no game has a top
 *                                               folder text), named as the text is, not by a file
 *   tables/<name>                               "tables\<name>": the data tables of the games (items,
 *                                               characters, enemies...), a namespace of its own as
 *                                               text/ is
 *   files/twin/<path>                           "twin:<path>", a twin path entry
 *   files/<game path>                           "<game path>": a whole file, a member "<file>#<n>", a
 *                                               twin by its content key, and a form whose name
 *                                               says no kind ("<game path>.edit/<form>")
 *
 * The game path of a form is its parts up to the first that holds a '.', the rest the form's name
 * (which may hold folders: sounds/data/yamamoto/snd/sed/guno003.bin/bank1/00.wav is the form
 * "bank1\00.wav" of data\yamamoto\snd\sed\guno003.bin),
 * since no folder of the games has a '.' in its name and every file has one. The kind of a form is
 * the one its name says: .png textures, .gltf .bin .glb models, .wav sounds, .mkv movies; index.txt
 * goes with the files beside it. Every key has one place and every place one key: a path whose key
 * would have another place (a picture below files/) is no file of the layout. */
enum {
    ZMOD_KIND_NONE = 0, /* no file of the layout */
    ZMOD_KIND_TEXTURES,
    ZMOD_KIND_MODELS,
    ZMOD_KIND_SOUNDS,
    ZMOD_KIND_TEXT,
    ZMOD_KIND_MOVIES,
    ZMOD_KIND_FILES,
    ZMOD_KIND_TABLES,
    ZMOD_KIND_COUNT
};

/* The key of the text of the games: "text\<name>". */
#define ZMOD_TEXT_PREFIX "text\\"
/* The key of the data tables of the games: "tables\<name>". */
#define ZMOD_TABLES_PREFIX "tables\\"

/* The folder of a kind ("textures"), null for ZMOD_KIND_NONE and an unknown kind. */
const char *zmod_kind_folder(int kind);
/* The kind of a form by its name below the forms of its path ('/' or '\' between folders):
 * ZMOD_KIND_NONE for index.txt, which goes with the files beside it, ZMOD_KIND_FILES for a name of
 * no kind. */
int zmod_form_kind(const char *name);
/* The key of a file of a mod folder, by its path below the folder with '/' or '\' between the
 * parts. Returns its kind, or ZMOD_KIND_NONE (key empty) for a path that is no file of the layout:
 * outside the kind folders, a form without a game path, or a key whose place is another. */
int zmod_key_of_path(const char *path, char *key, size_t size);
/* The path below a mod folder of a key, '/' between the parts. kind gives the kind of a form whose
 * name says none (index.txt: the kind of the files beside it, ZMOD_KIND_TEXTURES when 0). Returns
 * the kind, or ZMOD_KIND_NONE (path empty) for an empty key or one that does not fit in size. */
int zmod_path_of_key(const char *key, int kind, char *path, size_t size);

/* ---- Text tables ----
 *
 * The text of a game lies in a mod as tables: CSV files below text/ (keys "text\<file>.csv"), UTF-8,
 * RFC 4180, with the header id,context,original,text (ZMOD_TEXT_HEADER). A row names a text of the
 * game by its id; context says who speaks it or where it comes from, original is the game's text
 * and text the text the mod gives it. A row whose text equals its original changes nothing, so a
 * mod holds whole tables or only the rows it changes, and the rows of several mods merge, the
 * higher mod's row winning on the same id. The game's hooks give and take the rows
 * (ZGameModding.text_export, text_import); docs/base/text-forms.md describes the form. Glyph
 * patches of a translation lie below text/glyphs/ (keys "text\glyphs\<name>.txt", the pictures they
 * name beside them): the generated layer applies them to the game's fonts. */

#define ZMOD_TEXT_HEADER "id,context,original,text"
#define ZMOD_GLYPHS_PREFIX "text\\glyphs\\"

typedef struct ZmodTextRow {
    const char *id;
    const char *context;
    const char *original;
    const char *text;
    int line; /* the line of the file the row starts on, from 1 */
} ZmodTextRow;

/* Whether a key is a text table (text\...\<name>.csv) or a glyph patch (text\glyphs\<name>.txt). */
bool zmod_is_text_table(const char *key);
bool zmod_is_glyph_patch(const char *key);
/* Reads a text table: row is called for each row after the header, with its strings valid during
 * the call. A byte order mark at the start is skipped, records may end with CRLF or LF, and a line
 * break inside a quoted field is read as LF. Returns the number of rows, or Z_ERROR_FORMAT with the
 * line and the reason in error (not UTF-8, a header that is not ZMOD_TEXT_HEADER, a record of fewer
 * than four fields, a quote not closed, an id empty or repeated). */
int zmod_text_parse(const void *data, size_t size, void (*row)(void *user, const ZmodTextRow *row), void *user,
                    char *error, size_t error_size);
/* Writes one record of a text table (the header when row is null, preceded by the UTF-8 byte order
 * mark that spreadsheet programs need to read the file as UTF-8), each field quoted when it holds a
 * comma, a quote, a line break or a space at an end, ended by CRLF. out receives the bytes. */
void zmod_text_format(const ZmodTextRow *row, void (*out)(void *user, const char *data, size_t size), void *user);

/* ---- Data tables ----
 *
 * The records of a game's data files lie in a mod as tables: CSV files below tables/ (keys
 * "tables\<name>.csv"), UTF-8, RFC 4180, a row per record and a column per field, the first column
 * "id". A mod's table may hold only some of the rows and only some of the columns (id always): a
 * cell that equals the game's value changes nothing, so the cells of several mods merge, the
 * higher mod's cell winning on the same id and column. The game's hooks give the tables and take
 * the changed cells (ZGameModding.table_export, table_import); docs/base/table-forms.md describes
 * the form. */

/* Whether a key is a data table (tables\...\<name>.csv). */
bool zmod_is_data_table(const char *key);
/* Whether a column of a data table is information only, which a mod's cell never changes: its
 * name stands in square brackets ("[name]", the name of a record the game takes from its text
 * tables). */
bool zmod_table_column_is_info(const char *column);
/* The value of a cell without the name a game writes beside a reference to another record: a
 * cell "12 (Med Kit)" is the value "12". A cell of another form is its own value. */
void zmod_table_cell_value(const char *cell, char *value, size_t size);
/* Whether a mod's cell gives the value the game's cell holds: the same text, or the same value of
 * a reference ("12", or "12 (Medkit)", where the game writes "12 (Med Kit)"). */
bool zmod_table_cells_equal(const char *mod, const char *game);
/* Reads a data table: header is called once with the names of the columns, row once for each row
 * after it, with its cells (as many as the columns) and the line it starts on, the strings valid
 * during the call. A byte order mark at the start is skipped, records may end with CRLF or LF, a
 * line break inside a quoted field is read as LF, and an empty line is no row. Returns the number
 * of rows, or Z_ERROR_FORMAT with the line and the reason in error (not UTF-8, a first column that
 * is not id, a column name empty or repeated, a row with another number of cells than the header,
 * a quote not closed, an id empty or repeated). Either callback may be null. */
int zmod_table_parse(const void *data, size_t size, void (*header)(void *user, const char *const *names, int count),
                     void (*row)(void *user, const char *const *cells, int count, int line), void *user, char *error,
                     size_t error_size);
/* Writes one record of a data table, each cell quoted when it holds a comma, a quote, a line break
 * or a space at an end, ended by CRLF; the header (header true) is preceded by the UTF-8 byte order
 * mark, as for text tables. out receives the bytes. */
void zmod_table_format(const char *const *cells, int count, bool header,
                       void (*out)(void *user, const char *data, size_t size), void *user);

/* ---- A mod and its manifest ---- */

/* The fields of mod.toml. id, name, version and game are required strings; id holds lowercase
 * letters, digits and the characters - _ . only, since the active list names mods by it.
 * font_shadow is an optional boolean: 0 = unspecified (keep game default), 1 = true, -1 = false
 * (disable the games' built-in font shadow/outline passes so high-res font mods can bake their
 * own clean outline into the PNG).
 * font_margin is an optional integer (0..4): -1 = unspecified (keep game default), 0..4 = extra
 * horizontal margin in console pixels added on each side of proportional glyph quads (clamped to
 * the glyph's cell) without changing cursor advance.
 * caption_background is an optional boolean or integer (0..100): -1 = unspecified (default 0/off),
 * 0 = false/off, 1..100 = opacity percentage for a soft-edged dark band behind Episode I cutscene
 * .cap captions over the NTSC-U burnt-in subtitle area (true maps to 85). */
typedef struct ZmodManifest {
    char id[64];
    char name[128];
    char version[32];
    char game[16];
    char author[128];
    char description[1024];
    int font_shadow;
    int font_margin;
    int caption_background;
} ZmodManifest;

typedef struct ZmodInfo {
    char path[1024]; /* the folder or the pack */
    bool pack;       /* a pack, else a folder */
    bool valid;      /* the manifest was read, is sound and names the game */
    char error[512]; /* why the mod is not valid, empty when it is */
    ZmodManifest manifest;
} ZmodInfo;

/* Parses the text of a manifest. Z_OK, or Z_ERROR_FORMAT with the reason in error. */
int zmod_parse_manifest(const char *text, size_t size, ZmodManifest *out, char *error, size_t error_size);
/* Looks at the mod at path and reads its manifest. game_id, when not null, is the game the mod must
 * name. info->valid and info->error say what was found; the return is Z_OK when the path is a
 * folder or a pack that could be read, Z_ERROR_NOT_FOUND or the pack's error otherwise. */
int zmod_read(const char *path, const char *game_id, ZmodInfo *info);
/* Calls file once for each file of a mod, the manifest left out, with its key (the game path or
 * form the file system finds it by), its path in the layout of a mod folder and its size. A file of
 * a folder that is no file of the layout comes with an empty key; the mount leaves it out. Returns
 * the number of files or a negative ZError. */
int zmod_files(const ZmodInfo *mod, void (*file)(void *user, const char *key, const char *path, uint64_t size),
               void *user);

/* Writes the files of a mod folder, its mod.toml included, into one pack of the override kind at
 * out, each under its key (zmod_key_of_path), so that the pack mounts as the folder does. A file
 * that is no file of the layout is left out. The pack is written beside out and renamed when it is
 * complete. entry (may be null) is called for each file with its path below the folder and its
 * key, null for one left out. Returns the number of files packed, or a negative ZError with the
 * reason in error. */
int zmod_pack_folder(const char *folder, const char *out, void (*entry)(void *user, const char *path, const char *key),
                     void *user, char *error, size_t error_size);

/* ---- Lists of mods ---- */

typedef struct ZmodList ZmodList;
ZmodList *zmod_list_create(void);
void zmod_list_destroy(ZmodList *list);
int zmod_list_count(const ZmodList *list);
const ZmodInfo *zmod_list_at(const ZmodList *list, int index);
/* Effective font_shadow setting across an ordered list of active mods (lowest to highest
 * priority): returns false when the highest valid mod that specifies font_shadow sets it to
 * false, and true otherwise. */
bool zmod_list_font_shadow(const ZmodList *list);
/* Effective font_margin setting across an ordered list of active mods (lowest to highest
 * priority): returns the value (0..4) of the highest valid mod that specifies font_margin, and 0
 * when none specifies it. */
int zmod_list_font_margin(const ZmodList *list);
/* Effective caption_background opacity (0..100) across an ordered list of active mods (lowest to
 * highest priority): returns the value of the highest valid mod that specifies caption_background
 * (true = 85, false = 0), and 0 when none specifies it. */
int zmod_list_caption_background(const ZmodList *list);
/* Reads the mod at path (zmod_read) and adds it at the end, valid or not. Returns zmod_read's result. */
int zmod_list_add(ZmodList *list, const char *path, const char *game_id);
/* Adds every folder and every .zpk directly inside folder, in the order of their names: the mods of
 * a game in the user's folder. A folder that does not exist adds none. Returns the number added. */
int zmod_discover(ZmodList *list, const char *folder, const char *game_id);
/* The active mods: the valid mods of found that the list names, ids separated by ',', in that
 * order, added to out (the first lowest). problem gets one line for each id that names no mod or
 * names one that is not valid, and for each id named twice (the first place counts). Returns the
 * number added. problem may be null. */
int zmod_activate(const ZmodList *found, const char *active, ZmodList *out,
                  void (*problem)(void *user, const char *text), void *user);

/* ---- Mounting ---- */

/* The generated layer's place: above every mod. */
#define ZMOD_LAYER_PRIORITY (ZFS_OVERRIDE_PRIORITY + 1000)
/* Mounts the valid mods of list, mod i at ZFS_OVERRIDE_PRIORITY + i, each logged with its number of
 * files on log_channel, a mod that cannot be mounted logged as an error and left out. A folder is
 * mounted by the keys of its files (zmod_key_of_path), a pack as it is, its entries being keys.
 * Returns the number mounted. */
int zmod_mount(ZfsSystem *files, const ZmodList *list, int log_channel);

/* ---- Conflicts ---- */

enum {
    ZMOD_CONFLICT_FILE = 0,            /* two mods hold the same file */
    ZMOD_CONFLICT_MEMBER = 1,          /* two mods replace the same member of a container */
    ZMOD_CONFLICT_IMAGE = 2,           /* two mods replace the same picture of a twin (<path>\NN.png) */
    ZMOD_CONFLICT_FILE_AND_MEMBER = 3, /* one mod holds a whole container, another a member of it */
    ZMOD_CONFLICT_TEXT = 4,            /* two mods change the same row of a text table */
    ZMOD_CONFLICT_TABLE = 5            /* two mods change the same cell of a data table */
};

typedef struct ZmodConflict {
    int kind;           /* ZMOD_CONFLICT_ */
    const char *path;   /* the file, the member or the picture in the layout of a mod folder (files/data/x.a#2) */
    const char *key;    /* its key: the game path, "<container>#<n>", "<path>.edit\NN.png", "text\<file>.csv" */
    const char *id;     /* of a row of a text table or a data table, null for the other kinds */
    const char *column; /* of a cell of a data table, null for the other kinds */
    /* Places in the list: the mod whose file the game sees and the one whose file it hides. For a
     * whole container and a member, the member of a mod above the container's wins, and a container
     * above the member's hides it. */
    int winner, loser;
} ZmodConflict;

/* Calls conflict for each conflict between the valid mods of list, in the order of their keys; the
 * strings of a conflict are valid during the call. The index.txt files, which the program does not
 * read, are none. Text tables are compared by their rows: two mods that change different rows of a
 * table do not conflict, and each row that two change is a conflict of its own. Data tables are
 * compared by their cells in the same way; files, the game's files (null for none), gives the
 * game's values through modding's table_export, so that a cell equal to the game's is no change.
 * Without them a cell is a conflict when two mods give it different values.
 * modding (null for none) says which paths are containers. Returns the number of conflicts. */
int zmod_conflicts(const ZmodList *list, const ZGameModding *modding, ZfsSystem *files,
                   void (*conflict)(void *user, const ZmodConflict *c), void *user);

/* ---- The generated layer ---- */

typedef struct ZmodLayerJob {
    const ZGameModule *game;
    const ZmodList *mods;     /* the active mods, in order */
    const char *main_pack;    /* the game's main pack: the pack of each disc and render.zpk are beside it */
    const char *project_pack; /* the program's data pack of the game (its text tables), null for none */
    const char *cache_folder; /* the folder of the generated layers, <data>/<game id>/modcache/ */
    int keep;                 /* the layers the folder keeps, the newest first: 0 for 4 */
    /* As in ZGameConvertJob, and a line for each file that was left without its twin or member. Each
     * may be null. Called on the thread that runs zmod_layer_prepare. */
    void (*progress)(void *user, const ZGameConvertProgress *progress);
    bool (*stop_requested)(void *user);
    void (*note)(void *user, const char *text);
    void *user;
    /* Filled by zmod_layer_prepare. */
    bool needed;     /* the mods change containers, forms, text, tables or files with twins: the layer is mounted */
    bool built;      /* built by this call, not found in the cache folder */
    char path[1024]; /* the layer, when needed */
    uint8_t identity[16]; /* what the layer was built from: the mods and the game's packs */
    uint64_t containers;  /* containers recomposed from members */
    uint64_t forms;       /* paths whose editable forms were imported (ZGameModding.import_forms) */
    uint64_t texts;       /* rows of text tables that change a text of the game */
    uint64_t text_files;  /* the files and tables the rows rewrote */
    uint64_t glyph_patches;
    uint64_t cells;        /* cells of data tables that change a value of the game */
    uint64_t table_files;  /* the files and members the cells rewrote */
    uint64_t twins, paths; /* twins and twin path entries written */
    double seconds;        /* the time the build took */
    char error[1024];
} ZmodLayerJob;

/* Finds the generated layer of job->mods in the cache folder, or builds it there when it is missing,
 * and deletes the oldest layers past job->keep. Z_OK with job->needed false when the mods change
 * nothing the layer would hold; Z_ERROR_BUSY when stopped (nothing is left behind); another ZError
 * with job->error. The layer is a pack to mount at ZMOD_LAYER_PRIORITY. */
int zmod_layer_prepare(ZmodLayerJob *job);

ZOHAR_EXTERN_C_END

#endif
