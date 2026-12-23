/* Per-game converted data folder: the settings files.data.<id>. */
#ifndef ZOHAR_APP_DATA_FOLDER_H
#define ZOHAR_APP_DATA_FOLDER_H

#include "zohar/zcfg.h"
#include "zohar/zgame.h"

#include <string>
#include <vector>

/* Registers files.data.<id> for each game: a custom folder where its converted packs live,
 * empty for the default <user data>/<id>. */
std::vector<ZcfgOption *> data_folder_register_options(ZcfgRegistry *settings, const std::vector<std::string> &game_ids);
ZcfgOption *data_folder_option(const ZcfgRegistry *settings, const char *game_id);

/* The default data folder for a game: <user data>/<id>, without a trailing separator. */
std::string data_folder_default(const char *game_id);

/* The data folder beside the program executable: <executable>/data/<id>, without a trailing separator. */
std::string data_folder_program(const char *game_id);

/* Whether two folder paths refer to the same location (normalizing separators, and case on Windows). */
bool data_folder_same(const std::string &a, const std::string &b);

/* Whether the program's own folder can be written to (false for read-only installs like /usr/bin). */
bool data_folder_program_writable();

/* Whether portable.txt currently exists beside the program executable. */
bool portable_mode_marker_exists();

/* Creates or removes portable.txt beside the program executable (takes effect on next launch).
 * Returns true on success. */
bool portable_mode_set(bool enabled);

/* The active data folder for a game: files.data.<id> when set, else the default folder. */
std::string data_folder_resolve(const ZGameModule *game, const ZcfgRegistry *settings);

/* The game's main pack path inside its active data folder. */
std::string data_folder_pack_path(const ZGameModule *game, const ZcfgRegistry *settings);

/* Normalizes a folder picked by the user for a game into the value to store in files.data.<id>
 * (empty when it matches the default folder). Appends /<id> unless the picked folder already ends
 * with <id> or already contains this game's own converted main pack without colliding with another
 * game's folder. */
std::string data_folder_choose_path(const ZGameModule *game, const std::string &picked,
                                    const std::vector<std::string> &other_folders);

/* Shortens a folder path in the middle to fit in the dialog while keeping its drive/root and end. */
std::string data_folder_display(const std::string &folder, size_t max_chars = 52);

#endif
