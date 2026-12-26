/* The files of a game's converted data in its data folder: how much room they take, how much a
 * conversion needs, and deleting them. The saves, the list of the chosen discs and whatever else the
 * folder holds are not among them. */
#ifndef ZOHAR_APP_GAME_FILES_H
#define ZOHAR_APP_GAME_FILES_H

#include "zohar/zd.h"
#include "zohar/zgame.h"

#include <cstdint>
#include <string>
#include <vector>

/* The packs the game's converter writes, by name: the main pack first, the discs', each with
 * its own render pack where it has one, and the render pack. */
std::vector<std::string> game_pack_names(const ZGameModule *game);
/* The bytes of the packs in the folder, with what a stopped conversion left of them (NAME.part and
 * NAME.journal). 0 when there are none. */
uint64_t game_files_bytes(const ZGameModule *game, const std::string &folder);
/* What of them a conversion of the disc does not write again: what a stopped one left, and for a game of several
 * discs, when the data there are of the disc's program, the packs that are finished. */
uint64_t game_files_reused(const ZGameModule *game, const std::string &folder, int disc, bool same_program);
/* Deletes those files and nothing else. It ends at the first one that cannot be deleted, as while a
 * game plays from it, and names it in failed. */
bool game_files_remove(const ZGameModule *game, const std::string &folder, std::string &failed);

/* The room a conversion of the disc takes, about: the files of the disc, which the packs store
 * compressed or as they are, and a twentieth more for the render pack. */
uint64_t disc_bytes_needed(ZdDisc *disc);
/* The room left for a folder that may not be there yet. False when the system does not say. */
bool folder_bytes_free(const std::string &folder, uint64_t &bytes);

#endif
