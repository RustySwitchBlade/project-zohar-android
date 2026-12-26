/* Converting a disc into a game's data, as the launcher and zconv run it, and what of a game's
 * data is in its folder.
 *
 * The steps that know a game's discs are the game's converter (ZGameConverter, zgame.h). This
 * part runs them in their order for any game: it finds the game a disc belongs to, converts it,
 * checks every pack that was written by reading each entry back, and builds the render pack
 * when the one in the folder is missing or was built from other packs. */
#ifndef ZOHAR_APP_CONVERSION_H
#define ZOHAR_APP_CONVERSION_H

#include "zohar/zgame.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct ConvertControl {
    std::function<void(const ZGameConvertProgress &)> progress; /* may be empty */
    std::function<bool()> stop_requested;                       /* may be empty */
    /* Converts a disc that is not complete (ZGameDiscIdentity.complete) as far as its archives can
     * be read, for an expert's study of a damaged or reworked disc. */
    bool skip_checks = false;
    /* The zstd level of the packs, 0 for the converter's own. */
    int compression_level = 0;
    /* A test only: the room taken as left on the drive, less than 0 to ask the system. */
    int64_t test_free_bytes = -1;
};

/* Asked while a packed disc image is unpacked on the way to what is read (ZdWatch, zd.h): how far that is, of what.
 * Both are 0 while there is nothing worth showing. Returns false to stop. */
using DiscWatch = std::function<bool(uint64_t bytes_done, uint64_t bytes_total)>;

/* A disc and the game it belongs to. The disc stays open until the match is destroyed. */
struct DiscMatch {
    ZdDisc *disc = nullptr; /* null when the path is not a disc image or folder the program reads */
    int open_error = Z_OK;
    bool packed = false;  /* no disc: a packed file whose image cannot be read in it, or a damaged one (open_error) */
    bool partial = false; /* only the beginning of a packed image was read: identity.complete and variant say nothing */
    int game = -1;        /* the index in the list of the game whose disc it is, -1 for none */
    ZGameDiscIdentity identity = {};
    DiscWatch watch; /* in use as long as the disc is open */
    DiscMatch() = default;
    DiscMatch(const DiscMatch &) = delete;
    DiscMatch &operator=(const DiscMatch &) = delete;
    ~DiscMatch();
};

/* Opens a disc and asks the converter of each game of the list whose disc it is. For an image in a packed file that
 * takes minutes, which the watch can follow and end, or a moment with quick, for all but whether it is complete. */
void match_disc(const std::string &path, const std::vector<const ZGameConverter *> &games, DiscMatch &out,
                bool quick = false, DiscWatch watch = {});

enum class ConvertOutcome {
    Ready,         /* the disc's packs are written and checked, and the render pack is current */
    Incomplete,    /* a disc of the game that is not complete: nothing was written */
    Stopped,       /* stopped while the disc was read: a new run continues */
    Failed,        /* the disc could not be converted */
    NotVerified,   /* a written pack did not pass the check */
    RenderStopped, /* stopped while a pack was checked or the render pack built: no render pack is left */
    RenderFailed,  /* the render pack could not be built */
    NoSpace,       /* the folder's drive has too little room for the disc's data: nothing was written */
    Damaged,       /* the disc image is damaged, or the packed file that holds it: nothing is left of this run */
};

struct ConvertResult {
    ConvertOutcome outcome = ConvertOutcome::Failed;
    std::vector<std::string> packs; /* the packs written and checked in this run */
    bool render_built = false;      /* the render pack was built in this run */
    uint64_t files_written = 0, files_resumed = 0;
    uint64_t bytes_needed = 0, bytes_free = 0; /* of NoSpace: the room still needed, and what is left */
    std::string detail; /* the converter's words for a failure, or what a disc that is not complete misses */
};

/* Converts a disc that match_disc found to be one of this game's into the game's data folder:
 * the disc's packs, a check of each pack written, then the render pack when the one in the
 * folder is not current. */
ConvertResult convert_game_disc(const DiscMatch &match, const ZGameConverter *game, const std::string &folder,
                                const ConvertControl &control);
/* Builds the render pack of the game from the packs in its data folder, whether or not the one
 * there is current. */
ConvertResult build_game_render_pack(const ZGameConverter *game, const std::string &folder,
                                     const ConvertControl &control);
/* Reads every entry of a pack back and checks its content hash, and the manifest's entry count
 * against the pack. Z_ERROR_BUSY when stopped. */
int verify_pack(const std::string &pack_path, const ConvertControl &control, std::string &error);

/* Whether the pack at the path opens and is of the kind (ZPK_KIND_*): the rule that tells a finished
 * pack from one that is missing, partial or of another kind. A pack is written beside its name
 * and renamed to it as the last step, so a pack still being written does not open at its name.
 * Adds the pack's entry count to *entries when given. */
bool pack_present(const std::string &path, uint32_t kind, uint64_t *entries);

/* What of a game's data is in its data folder. */
struct GameDataState {
    bool main = false;           /* the main pack opens */
    bool render = false;         /* a render pack opens */
    bool render_current = false; /* and it was built from the packs that are there */
    std::vector<bool> discs;     /* for each disc of the game: its data are there */
    uint64_t entries = 0;        /* the files of the main pack and of the discs' packs */
    /* What the packs were converted from (ZGameConverter.data_identity), when the converter could
     * tell: the program decides whether the game starts from them (supported). */
    bool identified = false;
    ZGameDataIdentity identity = {};
    /* The data to start the game are there: the main pack, a current render pack and the data of
     * at least one disc. The game asks for a disc that is missing when the play reaches it. */
    bool can_start() const;
    /* The data are of a program the module's code does not follow: they are not started unless
     * the user forces it (--start-unsupported). */
    bool unsupported() const { return identified && !identity.supported; }
    bool any_disc() const;
    bool every_disc() const;
};
GameDataState game_data_state(const ZGameModule *game, const std::string &folder);

#endif
