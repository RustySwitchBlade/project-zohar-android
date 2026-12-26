/* Episode II converter: disc identification and the data packs.
 *
 * The game came on two discs. Both hold the same programs and the same common archive group
 * (number 0). Disc 1 adds group 1, the first half of the story, and disc 2 adds group 2, the
 * second half. The converter writes one pack per group, so that each disc is converted on its
 * own and in any order:
 *
 *   main.zpk    group 0, from whichever disc is converted first. Its entries have tag 0.
 *   disc1.zpk   group 1, from disc 1. Its entries have tag 1.
 *   disc2.zpk   group 2, from disc 2. Its entries have tag 2.
 *
 * The tag is the disc number the file system selects (zfs_set_disc), so the files of the
 * other half of the story are not found until the game changes the disc, as on the console. */
#ifndef ZOHAR_X2_CONVERT_H
#define ZOHAR_X2_CONVERT_H

#include "engine/zgc_archive.h"
#include "engine/zgc_font_twin.h"
#include "engine/zgc_release.h"
#include "zohar/zd.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace x2 {

/* Bumped when the converter's output changes for the same disc. */
const int kConverterVersion = 2;

/* The label of the program the module's code was made from. */
extern const char kProgram[];
/* The labels of the programs the module's code plays: kProgram and the Japanese program
 * SLPS-25368, whose differences the code takes when its data are mounted (x2_release.h). A
 * program of another label is converted and not started. */
extern const char *const kPlayedPrograms[];
extern const size_t kPlayedProgramCount;
/* True when the code plays the program of this label. */
bool program_played(const std::string &program);

/* What a disc is (zgame.h describes the rules). */
struct DiscIdentity {
    std::string boot_file; /* the product code as the disc spells it */
    uint8_t boot_hash[16] = {};
    int story_group = 0;                /* 1 or 2: the story group this disc holds, which is its disc number */
    uint8_t directory_hash[2][16] = {}; /* of group 0 and of the story group */
    size_t file_count[2] = {};
    const zgc::Release *release = nullptr; /* the game's release the boot program names, null for none */
    bool supported = false;                /* the release runs the program the module's code follows */
    bool complete = false;  /* a release of the game whose archives open and parse, with the files the game needs */
    std::string missing;    /* when not complete: what is missing, one line each */
    std::string variant;    /* the catalog's name of the data, empty for untested data */
    std::string difference; /* for data without a variant: which hashes differ from the catalog's */
};

struct ConvertProgress {
    const char *stage;   /* "convert" or "verify" */
    const char *current; /* path being worked on */
    uint64_t files_done, files_total;
    uint64_t bytes_done, bytes_total;
};

struct ConvertOptions {
    std::string output_dir;
    int compression_level = 3;
    std::function<void(const ConvertProgress &)> progress; /* may be empty */
    std::function<bool()> stop_requested;                  /* may be empty: asked between files */
    uint64_t stop_after_files = 0;                         /* for tests: stop as if interrupted */
    bool skip_checks = false; /* convert a disc that is not complete, as far as its archives can be read */
    unsigned threads = 0;     /* decoding threads of the render pack builder, 0 for one per processor */
};

struct ConvertReport {
    uint64_t files_written = 0;  /* in this run */
    uint64_t files_resumed = 0;  /* kept from an interrupted run */
    uint64_t files_expanded = 0; /* packed files that were expanded */
    uint64_t bytes_in = 0, bytes_out = 0;
    /* What the conversion met that a disc of the catalog does not have, one line each: a packed
     * file whose data end early (zgc::arx_expand) is expanded with zeros past its end. */
    std::vector<std::string> notes;
    bool common_kept = false;    /* main.zpk was there already and was left as it is */
    bool story_kept = false;     /* and the pack of this disc */
    std::string common_pack_path, story_pack_path;
    std::string error;
};

/* An entry of the catalog of known variants: the hashes of the boot program and of the archive
 * directories of the data a disc holds. The catalog names data and decides nothing else. */
struct Variant {
    const char *name;
    const char *boot_file;
    const char *boot_hash;
    int story_group;
    const char *directory_hash[2];
    size_t file_count[2];
};

std::string hash_text(const uint8_t hash[16]);
/* Opens archive group 0, 1 or 2 of a disc. Z_ERROR_NOT_FOUND when the disc does not hold it. */
int open_group(ZdDisc *disc, int group, zgc::ArchiveGroup &out);
/* Reads the boot program and the archive groups of a disc and fills out. Z_OK whenever the disc's
 * boot program could be read: a disc that is not complete says so in out. */
int identify(ZdDisc *disc, DiscIdentity &out);
/* The same against another catalog than the converter's own, for tests. */
int identify(ZdDisc *disc, DiscIdentity &out, const Variant *catalog, size_t count);
/* The file name of the pack of a group inside the game's data folder. */
const char *pack_name(int group);
/* Writes the packs of one disc into the output folder: the common pack unless a complete one
 * is there, and the pack of the disc's story group. Returns Z_ERROR_BUSY when cancelled or
 * stopped: the next call continues where this one stopped. */
int convert_disc(ZdDisc *disc, const ConvertOptions &options, ConvertReport &report);

/* ---- The render pack ----
 *
 * render.zpk holds the twins: what the converter decodes offline from the files whose pixels
 * or geometry are arranged for the console's hardware. It is built from the common pack alone,
 * so a change of a twin format rebuilds it without reading a disc again. Its entries:
 *
 *   <32 hexadecimal digits>   a twin, named by its content key in lowercase (XXH3-128 of the
 *                             file's bytes as the pack stores them). The font files font0.us
 *                             and font1.us get a font twin (engine/zgc_font_twin.h), every
 *                             texture set file (.xtx) a texture set twin with the default
 *                             windows (engine/zgc_texture_twin.h), every set of a texture
 *                             file of the models (.txy, x2_txy.h) a texture set twin with a
 *                             window per texture, under the key of the set (txy_set_key),
 *                             every model (.pxy, a second model inside one, and the models
 *                             inside container files) a model twin (x2_model_twin.h) under
 *                             the content key of the model's bytes
 *   twin:<game path>          the 16 bytes of the content key of the twin of that file, for
 *                             code that knows a path before it has the file's bytes. A set
 *                             of a texture file is <game path>#<set index>
 *   .manifest                 what the pack was built from
 */

/* The layout of this game's font files: the proportional glyphs from cell row 18 and the strips
 * of small glyphs in cell rows 30 and 31 of the first sheet; 384 pairs in the width table for
 * North American font files (font0.us, font1.us), 256 pairs for Japanese ones (font0.tex,
 * font1.tex). */
const zgc::FontFileLayout kFontLayout = {384, 18 * 32, 30 * 32};
const zgc::FontFileLayout kFontLayoutJapanese = {256, 18 * 32, 30 * 32};

/* The font layout that matches a font file of this size, or null for another size. */
inline const zgc::FontFileLayout *font_layout(size_t size) {
    if (size == kFontLayout.file_size())
        return &kFontLayout;
    if (size == kFontLayoutJapanese.file_size())
        return &kFontLayoutJapanese;
    return nullptr;
}

struct RenderPackReport {
    uint64_t twins_written = 0;
    uint64_t texture_sets = 0; /* of them, the twins of texture set files */
    uint64_t texture_files = 0, texture_file_sets = 0, texture_file_images = 0; /* texture files of models */
    uint64_t texture_file_mipmapped = 0,
             texture_file_levels = 0; /* of their images, those with smaller levels, and the levels */
    uint64_t mipmap_conflicts = 0;    /* mipmapped materials that ask other levels of a texture than one before them */
    uint64_t models = 0, model_bytes = 0;                     /* model twins and their size */
    uint64_t embedded_models = 0, embedded_texture_files = 0; /* found inside container files */
    uint64_t effect_files = 0, effect_twins = 0;              /* effect files, and the twins written for them */
    uint64_t effect_images = 0, effect_palettes = 0;          /* image and palette chunks of the files */
    uint64_t effect_pictures = 0, effect_bytes = 0;           /* pictures of the twins, and their size */
    uint64_t effect_images_from_scripts = 0, effect_images_from_names = 0, effect_images_guessed = 0;
    uint64_t effect_images_failed = 0, effect_pairs_refused = 0, effect_unreachable = 0;
    uint64_t paths_written = 0;
    uint64_t sources_missing = 0;
    std::vector<std::string> notes; /* files that got no twin, with the reason */
    std::string pack_path;
    std::string error;
};

/* The identity of the render pack built from a common pack of this identity by this converter: a
 * render pack whose identity differs was built from other data or by other formats. */
void render_pack_identity(const uint8_t main_identity[16], uint8_t out[16]);
/* Writes render.zpk into the output folder from the common pack. */
int build_render_pack(const std::string &main_pack_path, const ConvertOptions &options, RenderPackReport &report);

/* The twins of the files that mods changed (zgame.h, ZGameModding.build_twins). files holds the
 * game's files as the mods make them, the render pack included, and main_pack_path is the common
 * pack mounted in it, whose entries list the game's files. Writes into writer the twins whose
 * inputs include a changed path and their path entries, as build_render_pack would write them
 * from those files, and no manifest. The run time finds most twins by the content key of the bytes
 * it holds, so a changed file needs no more than its own twins. */
int build_mod_twins(ZfsSystem *files, const std::string &main_pack_path, const std::vector<std::string> &changed,
                    ZpkWriter *writer, const ConvertOptions &options, RenderPackReport &report);

/* The editable form of a movie (ZGameModding.export_forms): "movie.mkv", the Matroska file the game
 * plays in place of the movie at path (zohar/zv.h, ZV_MOVIE_FORM). data and size are the movie's
 * bytes. Returns 1 after giving the file to form, 0 for a path that is no movie, or a negative
 * ZError with the reason in why. */
int export_movie_form(ZfsSystem *files, const char *path, const void *data, size_t size,
                      void (*form)(void *user, const char *name, const void *data, size_t size), void *user,
                      std::string &why);
/* The import side of the movie form (ZGameModding.import_forms): the game plays "movie.mkv" itself,
 * so nothing is built from it; the call checks that the file is a movie the program plays. Z_OK,
 * Z_ERROR_UNSUPPORTED when the path is no movie or the forms hold no movie.mkv, or another ZError
 * with the reason in why. */
int import_movie_form(const char *path, const void *data, size_t size, const ZGameFormFile *forms, int count,
                      std::string &why);

} // namespace x2

/* The game's converter for the program (zgame.h): identification, conversion and the render pack
 * through the functions above. */
struct ZGameConverter;
extern "C" const ZGameConverter x2_game_converter;
/* The game's hooks for mods (zgame.h): its containers and the twins of the files mods change
 * (x2_modding.cpp). */
struct ZGameModding;
extern "C" const ZGameModding x2_game_modding;

#endif
