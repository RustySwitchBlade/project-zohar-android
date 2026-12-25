/* The interface strings of the program (zstr.h): the English texts of the launcher, the settings
 * page and the remapping screen, the options' labels, descriptions and choices by their keys, the
 * interface options (ui.*) and the choice of the language file.
 *
 * Language files are found in the folder "lang" of the user's settings folder, then in the
 * folder "lang" beside the program, as CODE.toml (es.toml for Spanish). The user's file of a
 * code wins over the program's. */
#ifndef ZOHAR_APP_UI_STRINGS_H
#define ZOHAR_APP_UI_STRINGS_H

#include "zohar/zcfg.h"
#include "zohar/zdbg.h"

#include <initializer_list>
#include <string>
#include <vector>

/* The program's name, as the player sees it: the Android version, which other people make, has its own. */
#ifdef __ANDROID__
inline constexpr char kProgramName[] = "Zohardroid";
#else
inline constexpr char kProgramName[] = "Project Zohar";
#endif

/* Adds the program's English texts (once). */
void ui_strings_register();
/* The text of a key in the chosen language. */
const char *ui_text(const char *key);
/* The text of a key with {1}, {2} and on replaced by the arguments. */
std::string ui_format(const char *key, const std::vector<std::string> &args);
std::string ui_format(const char *key, std::initializer_list<std::string> args);
/* The message for a machine whose graphics cannot run the renderer, from the reason zr_gpu_create
 * gave (zr_gpu_last_failure): in the interface language, or in English for the log and the error
 * stream. */
std::string ui_gpu_failure_text(bool english);
/* A label for the interface library: the text of the key, then "###" and id, so that the item
 * keeps its state when the language changes. */
std::string ui_label(const char *key, const char *id);

/* ---- The options' words, by the option's description key ----
 *
 * The description key is the one the option was registered with, or "settings." and the option's
 * key when it has none. The label is the key and ".label", a choice of an enum the key and
 * ".choice." and the choice's name. Without a text of its own, the label is the option's key,
 * a choice its name and the description the one the option was registered with. */
std::string ui_option_text_key(const ZcfgOption *o);
std::string ui_option_label(const ZcfgOption *o);
std::string ui_option_description(const ZcfgOption *o); /* empty when there is none */
std::string ui_option_choice(const ZcfgOption *o, int value);
/* Adds the name of each choice of the registry's options as its text, for a choice that the
 * English file gives no text of its own. */
void ui_register_option_strings(ZcfgRegistry *r);

/* ---- The interface options ---- */

/* How the launcher's own window is shown. The game's has video.window_mode. */
enum { UI_LAUNCHER_WINDOWED = 0, UI_LAUNCHER_FULLSCREEN = 1 };

struct UiOptions {
    ZcfgOption *language = nullptr;  /* "auto", "en" or the code of a language file */
    ZcfgOption *font = nullptr;      /* a font file for the overlay, "" for the built-in font */
    ZcfgOption *font_size = nullptr; /* pixels above the built-in size */
    ZcfgOption *launcher_window = nullptr; /* UI_LAUNCHER_ */
};
void ui_register_options(ZcfgRegistry *r, UiOptions *out);

struct UiLanguage {
    std::string code; /* "en" for the built-in English */
    std::string name; /* language.name of the file, or the code */
    std::string path; /* empty for English */
};
/* English, then each language file found, by code. */
std::vector<UiLanguage> ui_languages();
/* The language that a value of ui.language means: "auto" the first of the system's languages
 * (zp_preferred_languages) that has a file, or English. A code without a file is English. */
UiLanguage ui_resolve_language(const char *setting, const char *system_languages);
/* Loads the language of the setting. Returns the code in use. */
std::string ui_apply_language(const char *setting, int log);

/* Loads the language that the settings file asks for, without the rest of the settings: for
 * the texts of a failure that comes before the settings are read. Returns the code in use. */
std::string ui_apply_language_from_settings(int log);

/* Applies the language and the overlay's font now and follows their changes. overlay may be null.
 * The returned state stays allocated: the registry's change callbacks keep its address. */
struct UiRuntime;
UiRuntime *ui_start(const UiOptions &o, ZdbgOverlay *overlay, int log);

/* Prints every key with its English text as a language file to start a translation from. */
void ui_print_template();
/* Prints the problems of a language file against the keys. Returns the number of problems. */
int ui_check_language_file(const char *path);

#endif
