/* Episode III's hooks for mods (zgame.h, ZGameModding): the twins of the files that mods change and
 * the editable forms of the game's files.
 *
 *   sound   the samples of the DTPK banks and the ADX streams as WAV files (x3_sound_forms.h)
 *   models  the models of a loose model file and of the section "pxy" of a container as glTF
 *           (x3_model_forms.h)
 *   movies  the movies as MKV files (x3_movie_form.h)
 *   text    the texts of the scripts, the menus, the Database, the narrations, the captions and the
 *           puzzle game as text tables (x3_text_forms.h)
 *   tables  the records of the battle data and of the shops as data tables (x3_tables.h)
 *   glyphs  the glyphs a text mod adds to the font (x3_glyph_patch.h)
 *
 * The pictures of a twin (<path>.edit/NN.png) are read by the renderer itself and are no form here.
 * Effect files (*.esd, *.esp) are split as chunk lists (engine/zgc_container.h). The Xc containers
 * are packed, and a mod replaces one whole. */
#include "x3_convert.h"
#include "x3_glyph_patch.h"
#include "x3_model_forms.h"
#include "x3_movie_form.h"
#include "x3_sound_forms.h"
#include "x3_tables.h"
#include "x3_text_forms.h"

#include "engine/zgc_container.h"
#include "zohar/zgame.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace x3 {

namespace {

std::string lower_text(const std::string &text) {
    std::string lower = text;
    for (char &c : lower)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return lower;
}

bool ends_with(const std::string &text, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}

bool is_effect_path(const std::string &path) {
    const std::string lower = lower_text(path);
    return ends_with(lower, ".esd") || ends_with(lower, ".esp");
}

void copy_error(char *out, size_t size, const std::string &text) {
    if (out && size)
        std::snprintf(out, size, "%s", text.c_str());
}

bool hook_is_container(const char *path) {
    return path && is_effect_path(path);
}

int hook_split(const char *path, const void *data, size_t size,
               void (*member)(void *user, int index, const void *data, size_t size), void *user, char *error,
               size_t error_size) {
    if (!hook_is_container(path) || !data) {
        copy_error(error, error_size, "not a container");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    std::vector<std::vector<uint8_t>> members;
    std::string why;
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    if (!zgc::chunk_list_split(bytes, size, members, why)) {
        copy_error(error, error_size, why);
        return Z_ERROR_FORMAT;
    }
    for (size_t k = 0; k < members.size(); k++)
        member(user, static_cast<int>(k), members[k].data(), members[k].size());
    return static_cast<int>(members.size());
}

int hook_join(const char *path, const void *original, size_t size, const ZGameBytes *members, int count,
              void (*out)(void *user, const void *data, size_t size), void *user, char *error, size_t error_size) {
    if (!hook_is_container(path) || !original || count < 0 || (count > 0 && !members)) {
        copy_error(error, error_size, "not a container");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    std::vector<zgc::MemberBytes> list;
    for (int k = 0; k < count; k++)
        list.push_back({static_cast<const uint8_t *>(members[k].data), members[k].size});
    std::vector<uint8_t> bytes;
    std::string why;
    const uint8_t *from = static_cast<const uint8_t *>(original);
    if (!zgc::chunk_list_join(from, size, list, bytes, why)) {
        copy_error(error, error_size, why);
        return Z_ERROR_FORMAT;
    }
    out(user, bytes.data(), bytes.size());
    return Z_OK;
}

bool hook_feeds_twins(const char *path) {
    return path && feeds_twins(path);
}

int hook_build_twins(ZGameTwinJob *job) {
    if (!job || !job->files || !job->main_pack || !job->writer)
        return Z_ERROR_INVALID_ARGUMENT;
    ConvertOptions options;
    if (job->progress)
        options.progress = [job](const ConvertProgress &p) {
            ZGameConvertProgress out = {p.stage, p.current, p.files_done, p.files_total, p.bytes_done, p.bytes_total};
            job->progress(job->user, &out);
        };
    if (job->stop_requested)
        options.stop_requested = [job]() { return job->stop_requested(job->user); };
    std::vector<std::string> changed;
    for (int i = 0; i < job->changed_count; i++)
        changed.push_back(job->changed[i]);
    RenderPackReport report;
    int result = build_mod_twins(job->files, job->main_pack, changed, job->writer, options, report);
    job->twins_written = report.twins_written;
    job->paths_written = report.paths_written;
    if (job->note)
        for (const std::string &note : report.notes)
            job->note(job->user, note.c_str());
    copy_error(job->error, sizeof(job->error), report.error);
    return result;
}

/* The editable forms: a movie's, else sound and then the models. */
int hook_export_forms(ZfsSystem *files, const char *path, const void *data, size_t size,
                      void (*form)(void *user, const char *name, const void *data, size_t size), void *user,
                      char *error, size_t error_size) {
    if (!path || !form)
        return Z_ERROR_INVALID_ARGUMENT;
    std::string why;
    const int movie = export_movie_form(files, path, data, size, form, user, why);
    if (movie != 0) {
        if (movie < 0)
            copy_error(error, error_size, why);
        return movie;
    }
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    const int count = sound_export_forms(
        path, bytes, size,
        [&](const std::string &name, const std::vector<uint8_t> &file) {
            form(user, name.c_str(), file.data(), file.size());
        },
        why);
    if (count < 0) {
        copy_error(error, error_size, why);
        return count;
    }
    if (hook_is_container(path))
        return count;
    std::vector<zgc::FormFile> models;
    const int result = export_model_forms(files, path, bytes, size, models, why);
    if (result < 0) {
        copy_error(error, error_size, why);
        return result;
    }
    for (const zgc::FormFile &f : models)
        form(user, f.name.c_str(), f.data.data(), f.data.size());
    return count + static_cast<int>(models.size());
}

int hook_import_forms(ZfsSystem *files, const char *path, const void *data, size_t size, const ZGameFormFile *forms,
                      int count, void (*replace)(void *user, const void *data, size_t size),
                      void (*entry)(void *user, const char *key, const void *data, size_t size), void *user,
                      char *error, size_t error_size) {
    if (!path || count < 0 || (count > 0 && !forms) || !replace)
        return Z_ERROR_INVALID_ARGUMENT;
    /* A movie's form is played by the game itself: the import only checks that it plays. */
    {
        std::string why;
        const int movie = import_movie_form(path, data, size, forms, count, why);
        if (movie != Z_ERROR_UNSUPPORTED) {
            if (movie != Z_OK)
                copy_error(error, error_size, why);
            return movie;
        }
    }
    /* The models first: a path whose forms hold no model file goes on to sound. */
    std::vector<zgc::FormFile> list;
    for (int i = 0; i < count; i++) {
        zgc::FormFile f;
        f.name = forms[i].name ? forms[i].name : "";
        const uint8_t *p = static_cast<const uint8_t *>(forms[i].data);
        f.data.assign(p, p + forms[i].size);
        list.push_back(std::move(f));
    }
    ModelFormsImport imported;
    std::string why;
    int result = import_model_forms(files, path, static_cast<const uint8_t *>(data), size, list, imported, why);
    if (result == Z_OK) {
        for (const auto &e : imported.entries)
            if (entry)
                entry(user, e.first.c_str(), e.second.data(), e.second.size());
        return Z_OK;
    }
    if (result != Z_ERROR_UNSUPPORTED) {
        copy_error(error, error_size, why);
        return result;
    }
    std::vector<uint8_t> bytes;
    result = sound_import_forms(path, static_cast<const uint8_t *>(data), size, forms, count, bytes, why);
    if (result == Z_OK)
        replace(user, bytes.data(), bytes.size());
    else
        copy_error(error, error_size, why);
    return result;
}

} // namespace

} // namespace x3

extern "C" const ZGameModding x3_game_modding = {
    3,
    x3::hook_is_container,
    x3::hook_split,
    x3::hook_join,
    x3::hook_feeds_twins,
    x3::hook_build_twins,
    x3::hook_export_forms,
    x3::hook_import_forms,
    x3::text_export,
    x3::text_import,
    x3::glyph_patch,
    x3::table_export,
    x3::table_import,
    nullptr,
    nullptr,
};
