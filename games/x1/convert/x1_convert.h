/* Episode I converter: disc identification, the main pack and the render pack. */
#ifndef ZOHAR_X1_CONVERT_H
#define ZOHAR_X1_CONVERT_H

#include "engine/zgc_release.h"
#include "zohar/zd.h"
#include "zohar/zfs.h"
#include "zohar/zgame.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace x1 {

/* Bumped when the converter's output changes for the same disc. */
const int kConverterVersion = 1;
/* Bumped when the render pack's twins change for the same main pack without changing the
 * binary twin format versions, so existing render packs rebuild automatically. */
const int kRenderPackVersion = 2;

/* The label of the program the module's code was made from. */
extern const char kProgram[];
/* The labels of the programs the module's code plays: kProgram and the Japanese program
 * SLPS-29002, whose differences the code takes when its data are mounted (x1_release.h). A
 * program of another label is converted and not started. */
extern const char *const kPlayedPrograms[];
extern const size_t kPlayedProgramCount;
/* True when the code plays the program of this label. */
bool program_played(const std::string &program);

/* What a disc is (zgame.h describes the rules). */
struct DiscIdentity {
    std::string boot_file; /* the product code as the disc spells it */
    uint8_t boot_hash[16] = {};
    uint8_t directory_hash[3][16] = {};
    size_t file_count[3] = {};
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
    std::string pack_path;
    std::string error;
};

/* An entry of the catalog of known variants: the hashes of the boot program and of the archive
 * directories of the data a disc holds. The catalog names data and decides nothing else. */
struct Variant {
    const char *name;
    const char *boot_file;
    const char *boot_hash;
    const char *directory_hash[3];
    size_t file_count[3];
};

std::string hash_text(const uint8_t hash[16]);
/* Reads the boot program and the archive groups of a disc and fills out. Z_OK whenever the disc's
 * boot program could be read: a disc that is not complete says so in out. The second form names
 * the data after another catalog than the converter's own, for tests. */
int identify(ZdDisc *disc, DiscIdentity &out);
int identify(ZdDisc *disc, DiscIdentity &out, const Variant *catalog, size_t count);
/* Writes main.zpk into the output folder. Returns Z_ERROR_BUSY when cancelled or stopped:
 * the next call continues where this one stopped. */
int convert_main_pack(ZdDisc *disc, const ConvertOptions &options, ConvertReport &report);

/* ---- The render pack ----
 *
 * render.zpk holds the twins: what the converter decodes offline from the files whose pixels
 * or geometry are arranged for the console's hardware. It is built from the main pack alone,
 * so a change of a twin format rebuilds it without reading the disc again. Its entries:
 *
 *   <32 hexadecimal digits>   a twin, named by its content key in lowercase. Font files get
 *                             a font twin (x1_font_twin.h), every texture set a texture set
 *                             twin (x1_texture_twin.h), every model file a model twin
 *                             (x1_model_twin.h). The key of a font or a texture set file is
 *                             XXH3-128 of the file's bytes as the main pack stores them
 *                             (expanded). The key of a model is the one x1_model_twin.h
 *                             defines. The key of a texture set embedded in a model file is
 *                             XXH3-128 of the bytes of the set inside the file
 *                             (embedded_set_span)
 *   twin:<game path>          the 16 bytes of the content key of the twin of that file, for
 *                             code that knows a path before it has the file's bytes
 *   twin:<model path>#set     the same for the texture set embedded in that model file.
 *                             Embedded sets without images have no twin
 *   twin:<archive>#<n>        the same for member n (from 0) of a scene archive
 *                             (data\scene\*.a), which the game reads by its place in the
 *                             archive: a model gets the key of its model twin, any other
 *                             member the key of the twin of its bytes when there is one (a
 *                             texture set file, whose member is cut back to the length its
 *                             header states: the archive pads every member with zeros to a
 *                             64-byte boundary). twin:<archive>#<n>#set names the set
 *                             embedded in a model member
 *   twin:<stage>#<n>          the same for member n of a battle stage file
 *                             (data\yamamoto\map\mapNNN.bin, see stage_member_span): #0 the
 *                             stage model, #1 its texture set. twin:<stage>#0#set would name
 *                             a set embedded in the model, which no retail stage has
 *   twin:<background>#<n>     the same for entry n of a background container of the
 *                             shooting game (data\nisimori\*.rbg, see link_entries): a .lex
 *                             entry gets its model twin, an .xtx entry its set twin
 *   twin:effect:<16 digits>   the same for an effect file (.esd, .esp), by the lookup key of
 *                             its bytes (effect_lookup_key of x1_texture_twin.h). An effect
 *                             file with images gets a texture set twin keyed like a texture
 *                             set file, and a twin:<game path> entry too
 *   .manifest                 text: what built the pack and from which main pack
 *
 * Every entry has tag 0, because the file system reads the tag as the disc an entry belongs
 * to. Two files with the same content key share one twin.
 *
 * Which texture set a model is drawn with (pair_model_with_set). The first rule that finds
 * a set wins:
 *
 *   0. the two models of a card face, "data\carddata\name.lex" (the picture) and
 *      "data\carddata\cardgrap.lex" (the frame), use the sets of the card picture chain
 *      CARDGRAP.BIN, set k for card k (kPairingCardPicture, card_picture_sets). The game
 *      draws both with the picture of the card it shows (ov10 card_fread.c, x1_CardDisp and
 *      CardDispCard: CARD_MODEL_FACE and CARD_MODEL_FRAME with CARD_TEXTURE(cardId)) and
 *      never loads name.xtx, whose single upload holds neither the 4-bit window nor the
 *      palette of name.lex. Set 0 is binding 0, the others follow in member order
 *   1. a model file with an embedded texture set uses it, whatever set files exist
 *   2. the set file of the same name in the same directory ("kosmos.lex", "kosmos.xtx")
 *   3. a face model "<body>_face.lex" uses the set of its body, "<body>.xtx"
 *   2b. the model of a battle stage file ("<stage>#0") uses the set of the same file
 *      ("<stage>#1")
 *   4. the set file of the same directory whose name is the longest proper prefix of the
 *      model's name. In the retail data these are 24 card models that share a sheet
 *      ("cur2D_01.lex" with "cur2D.xtx") and four head models "<name>_h_face.lex" that are
 *      drawn with "<name>.xtx"
 *   5. a model chunk of an effect file without an embedded set uses the set chunks that the
 *      effect scripts pair it with: an image animation record or a missile block holds the
 *      reference of the model and of its set, found through the image mapper's lists like
 *      the image references (kPairingEffectRecord). The names need not agree: etem45.esd
 *      draws swkake02.lex and swkake03.lex with swkake01.xtx, etjr03.esd draws etjr06's
 *      moji02.lex with moji03.xtx. A model chunk that no script names keeps the set chunk of
 *      its own name, as rule 2
 *
 * A face is a separate model that the game draws with the texture set of the body it is
 * attached to, and one face serves several costumes ("shion_h_face.lex" is drawn with
 * "shion_h.xtx" and with "shion1_h.xtx" to "shion6_h.xtx", "commi4.xtx" has a face of its
 * own). Which face goes with which body is in the game's resource tables, and the builder
 * keeps a copy of the pairs they give (face_body_sets). A face model is also bound to those
 * sets, and they get the face's windows as images. A costume set that covers none of the
 * face's windows is left out of its bindings and listed in the report instead
 * (face_sets_dropped): "andrew7.xtx" and "andrew8.xtx" are uploads of 256 and 192 pixels
 * that end before the face sheet at x 384 of "andrew.xtx", and their bodies carry face
 * blocks of their own ("andrew7_face", "andrew8_face"). Drawing that face with such a set
 * would read memory the set never wrote, so the binding would only state windows without
 * an image; without it the run time searches the set by window values and finds none, as
 * before.
 *
 * A 32-bit window that the paired set file does not cover with its stated buffer width,
 * but covers with the buffer width of the set's upload and the same rectangle, gets the
 * image read that way (kTextureImageSheetWidth of x1_texture_twin.h). The blocks that
 * state such a window are true-color blocks with a buffer width of 1 and texel sizes of 1
 * x 1, whose clamp rectangle and texture coordinates name a place in the sheet as the
 * converter's tools laid it out (in the sheet's own buffer width): block gun01_r of
 * enemy\utma\utma_001, a 32 x 32 strip at (64, 96) of its single 256 x 128 upload. With a
 * buffer width of 1 the console reads page 4 of the texture area there, which the set does
 * not write, so the original drew whatever another upload had left. The image is what the
 * sheet holds at that rectangle, and the run time reaches it through the binding's index
 * (the window values of the image and of the material differ in the buffer width only).
 * The rule only applies where the stated window finds no image; a covered window is always
 * read as stated.
 *
 * A model without a set by these rules is one whose drawing code loads its sheets by
 * itself. Its twin has no binding and its materials keep their windows unresolved.
 *
 * The builder makes three passes. It reads every model once to learn the content keys and
 * the texture windows of the materials. It then builds the twin of every texture set from
 * the windows of the models paired with it (see x1_texture_twin.h for the rules), and last
 * the model twins with their image indices resolved against those twins. The second and
 * third pass decode on several threads and write the entries in a fixed order, so the pack
 * is the same whatever the number of threads. */
const char *const kTwinPathPrefix = "twin:";
const char *const kEmbeddedSetSuffix = "#set";

/* A battle stage file, data\yamamoto\map\mapNNN.bin, which the battle reads whole and draws
 * from (src/ov01/map_disp.c, data_unit_org_get.c). It starts with a header of eight 32-bit
 * words: the number of parts (3), the file size, the offsets of the stage model (a .lex,
 * 0x20 in every file), of its texture set (a .xtx) and of the camera block, then zeros. The
 * converter treats the model and the set as members 0 and 1 of the file, the camera block
 * (think bytecode, kept as it is) as member 2. */
const char *const kStageDirectory = "data\\yamamoto\\map\\";
enum StageMember : int { kStageModel = 0, kStageTextures = 1, kStageCamera = 2 };
/* Whether a pack path names a battle stage file (any case). */
bool is_stage_file(const std::string &path);
/* The bytes of a member of a stage file. False when the header does not describe a model
 * followed by a texture set and a camera block inside the file. */
bool stage_member_span(const uint8_t *data, size_t size, int member, size_t &offset, size_t &length);
/* The pack path of a member: "<stage>#<member>". */
std::string stage_member_path(const std::string &stage_path, int member);

/* The .bin files of the card game (data\carddata\, src/ov10) are chains of texture sets:
 * each set starts with "XTX" and holds its own size at +4, the next one follows it. Most hold
 * one set, CARDGRAP.BIN the 148 card pictures and the effect strips one set per frame. The
 * game picks a set by its place in the file and draws the card models with it, so the
 * converter treats set k as member k of the file: "<path>#k". A member number at or above
 * kCardChainMemberFirst names member (number - kCardChainMemberFirst) of such a file. */
const char *const kCardDirectory = "data\\carddata\\";
const int kCardChainMemberFirst = 1 << 28;
/* Whether a pack path names a file of the card game (any case). */
bool is_card_path(const std::string &path);
/* Whether a pack path names a set chain of the card game: a .bin file of data\carddata\. */
bool is_card_chain_file(const std::string &path);
/* The span of set `member` of a chain, false when the chain has fewer sets. */
bool card_chain_member_span(const uint8_t *data, size_t size, int member, size_t &offset, size_t &length);
/* The number of sets of a chain. */
int card_chain_member_count(const uint8_t *data, size_t size);

/* The backgrounds of the shooting game (data\nisimori\*.rbg, src/ov12) are link containers
 * (magic "NBGL", the layout of rg_linkdata.c): a header of 0x20 bytes with the offset of a
 * table of 0x20-byte names at +4, the offset of a table of 32-bit entry offsets at +8, the
 * version at +0x10 and the number of entries at +0x14. Version 1 stores no end offset: an
 * entry ends where the next one in the file begins, the last one at the end of the file.
 * The entries are .lex models and .xtx texture sets, and the game draws a model "NAME" with
 * the entry "NAME.xtx", or with the first .xtx entry when there is none
 * (xrg_dispmodel_impl.c). The converter treats entry k as member k of the file,
 * "<path>#k", the same naming as the scene archives. A member number at or above
 * kLinkMemberFirst names entry (number - kLinkMemberFirst). */
const int kLinkMemberFirst = 1 << 27;
/* Whether a pack path names a background container of the shooting game (any case). */
bool is_link_model_file(const std::string &path);
/* An entry of such a container. */
struct LinkEntry {
    std::string name;
    size_t offset = 0, length = 0;
};
/* The entries of a container, false when its tables do not lie in the file. */
bool link_entries(const uint8_t *data, size_t size, std::vector<LinkEntry> &entries);

/* The texture set of a model, by the rules above. sets maps the lowercase path of every
 * texture set file to the path as the pack spells it. */
struct ModelSetPairing {
    uint32_t kind = 0;    /* ModelTwinPairing of x1_model_twin.h */
    std::string set_path; /* a set file, or the model path with kEmbeddedSetSuffix */
};
ModelSetPairing pair_model_with_set(const std::string &model_path, bool has_embedded_set,
                                    const std::map<std::string, std::string> &sets);
/* The costume sets a face model is also drawn with by the game's resource tables, besides
 * the set of its own name: those of the sets that exist, in the pack's spelling and sorted.
 * Empty for any other model. */
std::vector<std::string> face_body_sets(const std::string &model_path, const std::map<std::string, std::string> &sets);
/* The sets of the card picture chain a model of a card face is drawn with (rule 0 above): the
 * members "<chain>#k" that exist, in the pack's spelling and in member order. Empty for any
 * other model. */
std::vector<std::string> card_picture_sets(const std::string &model_path,
                                           const std::map<std::string, std::string> &sets);

/* A texture window of a model that its texture set does not cover. */
struct UncoveredWindow {
    std::string model_path, set_path;
    uint32_t material = 0;
    bool reflection = false;
    std::string block;  /* the first block drawn with the material */
    std::string window; /* its values as text */
};

struct RenderPackReport {
    uint64_t twins_written = 0;        /* twin entries */
    uint64_t paths_written = 0;        /* twin:<path> entries */
    uint64_t sources_missing = 0;      /* font files the main pack does not have */
    uint64_t texture_sets_missing = 0; /* texture sets of the window table that the main pack does not have */
    /* Texture sets: files and embedded sets with images, their twins and the images in them. */
    uint64_t texture_sets = 0, texture_set_twins = 0, texture_images = 0;
    uint64_t texture_sets_from_models = 0, texture_sets_from_table = 0, texture_sets_default = 0;
    uint64_t texture_bytes = 0; /* of the texture set twins before compression */
    /* Models: files, twins, and how the files were paired with a set. */
    uint64_t models = 0, model_twins = 0, model_bytes = 0;
    uint64_t models_by_pairing[7] = {}; /* by ModelTwinPairing */
    uint64_t models_untextured = 0;     /* of those without a set: no textured material */
    uint64_t materials = 0, windows = 0, windows_resolved = 0, windows_unbound = 0;
    /* Effect files: files with a chunk list, their image and palette chunks, the twins and
     * the images in them (one per pair of an image and a palette), and by which rule of
     * x1_texture_twin.h an image chunk got its palette. A failed image has a note. */
    uint64_t effect_files = 0, effect_images = 0, effect_palettes = 0;
    uint64_t effect_twins = 0, effect_twin_images = 0, effect_bytes = 0;
    uint64_t effect_images_from_scripts = 0, effect_images_from_names = 0, effect_images_guessed = 0;
    uint64_t effect_images_failed = 0;
    uint64_t effect_pairs_refused = 0; /* script pairs that do not name an image and a palette of one list */
    /* Scene archives: the archives read, their members, the model members among them and the
     * twin:<archive>#<index> entries written for them. */
    uint64_t scene_archives = 0, archive_members = 0, archive_models = 0, archive_member_paths = 0;
    /* Card set chains and the sets taken from them as members. */
    uint64_t card_chain_files = 0;
    uint64_t card_chain_sets = 0;
    /* Battle stage files: those whose model and texture set were taken as members. */
    uint64_t stage_files = 0;
    /* Model chunks of effect files (with distinct bytes) taken as models, those that a script
     * pairs with a set chunk, the pairs found, and the model references of the scripts whose
     * second reference finds no set chunk (each with a note). */
    uint64_t effect_models = 0, effect_models_by_record = 0, effect_record_pairs = 0;
    uint64_t effect_record_refused = 0;
    /* Picture archives of the shooting game (.bxx, and those inside .npr): the archives read,
     * the texture sets with a twin and the pictures in them. */
    uint64_t bxx_archives = 0, bxx_set_twins = 0, bxx_images = 0;
    /* Background containers of the shooting game (.rbg) and the models and texture sets
     * taken from them as members. */
    uint64_t link_files = 0, link_models = 0, link_sets = 0;
    /* Windows that found their image by the buffer width of the set's upload (the 32-bit
     * windows of the rules above), and the costume sets left out of a face's bindings because
     * they hold none of its windows, each as "<face> with <set>". */
    uint64_t windows_sheet_width = 0;
    std::vector<std::string> face_sets_dropped;
    std::vector<UncoveredWindow> uncovered; /* windows the paired set does not cover */
    std::vector<std::string> unpaired;      /* models with textured materials and no set */
    std::vector<std::string> notes;         /* files that were skipped, each with its reason */
    std::string pack_path;
    std::string error;
};

/* The identity of the render pack built from a main pack of this identity by this converter: a
 * render pack whose identity differs was built from other data or by other formats. */
void render_pack_identity(const uint8_t main_identity[16], uint8_t out[16]);
/* The lowercase hexadecimal name of a twin. */
std::string twin_entry_name(const uint8_t key[16]);
/* Writes render.zpk into the output folder from the entries of a main pack ("rebuild twins").
 * A file that should have a twin and cannot be decoded is noted and skipped. */
int build_render_pack(const std::string &main_pack_path, const ConvertOptions &options, RenderPackReport &report);

/* The twins of the files that mods changed (zgame.h, ZGameModding.build_twins). files holds the
 * game's files as the mods make them, the render pack included, and main_pack_path is the main
 * pack mounted in it, whose entries list the game's files. Writes into writer the twins whose
 * inputs include a changed path and the path entries that lead to them, as build_render_pack
 * would write them from those files, and no manifest. A scene archive member that copies no file
 * of the game gets its twin from the twin of the member it replaced (add_archive_member_paths). */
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

} // namespace x1

/* The game's converter for the program (zgame.h): identification, conversion and the render pack
 * through the functions above. */
struct ZGameConverter;
extern "C" const ZGameConverter x1_game_converter;
/* The game's hooks for mods (zgame.h): its containers and the twins of the files mods change
 * (x1_modding.cpp). */
struct ZGameModding;
extern "C" const ZGameModding x1_game_modding;

#endif
