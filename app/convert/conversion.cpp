#include "conversion.h"

#include "game_files.h"

#include "zohar/zfs.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>

namespace {

/* Whether the name of the boot program lies behind what a quick look reads, and is not just missing. */
bool boot_name_out_of_reach(ZdDisc *disc) {
    ZdExtent file;
    const int found = zd_find_file(disc, "SYSTEM.CNF", &file);
    char first;
    return found == Z_ERROR_RANGE ||
           (found == Z_OK && file.size > 0 && zd_read(disc, &file, 0, &first, 1) == Z_ERROR_RANGE);
}

} // namespace

DiscMatch::~DiscMatch() {
    if (disc)
        zd_close(disc);
}

void match_disc(const std::string &path, const std::vector<const ZGameConverter *> &games, DiscMatch &out, bool quick,
                DiscWatch watch) {
    out.watch = std::move(watch);
    const ZdWatch ask = [](void *user, uint64_t done, uint64_t total) {
        return (*static_cast<const DiscWatch *>(user))(done, total);
    };
    out.disc = zd_open_watched(path.c_str(), quick, out.watch ? ask : nullptr, &out.watch, &out.open_error);
    if (!out.disc) {
        out.packed = zd_is_packed_file(path.c_str());
        return;
    }
    ZdDiscInfo info;
    zd_info(out.disc, &info);
    if (info.partial && !info.boot_file[0] && boot_name_out_of_reach(out.disc)) { /* the long way */
        zd_close(out.disc);
        out.disc = nullptr;
        match_disc(path, games, out, false, std::move(out.watch));
        return;
    }
    out.partial = info.partial;
    for (size_t i = 0; i < games.size(); i++) {
        ZGameDiscIdentity identity;
        if (games[i]->identify(out.disc, &identity) == Z_OK && identity.disc >= 0) {
            out.game = static_cast<int>(i);
            out.identity = identity;
            return;
        }
    }
}

namespace {

void job_progress(void *user, const ZGameConvertProgress *progress) {
    const ConvertControl *control = static_cast<const ConvertControl *>(user);
    if (control->progress)
        control->progress(*progress);
}

bool job_stop_requested(void *user) {
    const ConvertControl *control = static_cast<const ConvertControl *>(user);
    return control->stop_requested && control->stop_requested();
}

void job_start(ZGameConvertJob &job, const std::string &folder, const ConvertControl &control) {
    job = ZGameConvertJob{};
    job.folder = folder.c_str();
    job.skip_checks = control.skip_checks;
    job.compression_level = control.compression_level;
    job.progress = job_progress;
    job.stop_requested = job_stop_requested;
    job.user = const_cast<ConvertControl *>(&control);
}

/* The render pack step of a conversion. */
void render_step(const ZGameConverter *game, const std::string &folder, const ConvertControl &control,
                 ConvertResult &result) {
    ZGameConvertJob job;
    job_start(job, folder, control);
    int status = game->build_render_pack(&job);
    if (status == Z_OK) {
        result.outcome = ConvertOutcome::Ready;
        result.render_built = true;
    } else if (status == Z_ERROR_BUSY) {
        result.outcome = ConvertOutcome::RenderStopped;
    } else {
        result.outcome = ConvertOutcome::RenderFailed;
        result.detail = job.error;
    }
}

} // namespace

/* The packs of the game that no conversion has checked to the end, when there are any: the render pack is only built
 * after that. */
static std::vector<std::string> unchecked_packs(const std::string &folder) {
    const std::filesystem::path path(std::u8string(folder.begin(), folder.end()));
    std::vector<std::string> packs;
    std::error_code ec;
    if (std::filesystem::exists(path / "render.zpk", ec))
        return packs;
    for (const char *name : {"main.zpk", "disc1.zpk", "disc2.zpk"})
        if (std::filesystem::exists(path / name, ec))
            packs.push_back(folder + "/" + name);
    return packs;
}

/* Checks the packs one after the other. */
static int verify_packs(const std::vector<std::string> &packs, const ConvertControl &control, ConvertResult &result) {
    for (size_t i = 0; i < packs.size(); i++) {
        std::string error;
        const int status = verify_pack(packs[i], control, error);
        if (status != Z_OK) {
            /* Do not leave damaged packs at their final names where pack_present() would treat them as valid
             * converted data. A stop is no reason to convert everything again: the packs stay, and are checked before
             * the render pack is built. */
            std::error_code ec;
            for (size_t j = i; status != Z_ERROR_BUSY && j < packs.size(); j++)
                std::filesystem::remove(std::filesystem::path(std::u8string(packs[j].begin(), packs[j].end())), ec);
            result.outcome = status == Z_ERROR_BUSY ? ConvertOutcome::RenderStopped : ConvertOutcome::NotVerified;
            result.detail = error;
            return status;
        }
        result.packs.push_back(packs[i]);
    }
    return Z_OK;
}

ConvertResult convert_game_disc(const DiscMatch &match, const ZGameConverter *game, const std::string &folder,
                                const ConvertControl &control) {
    ConvertResult result;
    if (!match.identity.complete && !control.skip_checks) {
        result.outcome = ConvertOutcome::Incomplete;
        result.detail = match.identity.notes;
        while (!result.detail.empty() && result.detail.back() == '\n')
            result.detail.pop_back();
        return result;
    }
    /* Whether the data fit, before anything is written. A drive that does not say is tried. */
    uint64_t free_bytes = static_cast<uint64_t>(control.test_free_bytes);
    if (control.test_free_bytes >= 0 || folder_bytes_free(folder, free_bytes)) {
        const uint64_t needed = disc_bytes_needed(match.disc);
        const uint64_t done = game->bytes_done ? game->bytes_done(match.disc, folder.c_str()) : 0;
        if (needed > done && needed - done > free_bytes) {
            result.outcome = ConvertOutcome::NoSpace;
            result.bytes_needed = needed - done;
            result.bytes_free = free_bytes;
            return result;
        }
    }
    ZGameConvertJob job;
    job_start(job, folder, control);
    int status = game->convert_disc(match.disc, &job);
    result.files_written = job.files_written;
    result.files_resumed = job.files_resumed;
    if (status != Z_OK) {
        result.outcome = status == Z_ERROR_BUSY      ? ConvertOutcome::Stopped
                         : status == Z_ERROR_CORRUPT ? ConvertOutcome::Damaged
                                                     : ConvertOutcome::Failed;
        result.detail = job.error;
        return result;
    }
    zd_rest(match.disc); /* the rest does not need it */
    std::vector<std::string> packs(job.packs, job.packs + job.pack_count);
    for (const std::string &pack : unchecked_packs(folder))
        if (std::find(packs.begin(), packs.end(), pack) == packs.end())
            packs.push_back(pack);
    if (verify_packs(packs, control, result) != Z_OK)
        return result;
    /* The render pack is built from some of the game's packs. A disc whose conversion left
     * those as they were leaves the render pack current. */
    if (game->render_pack_current(folder.c_str())) {
        result.outcome = ConvertOutcome::Ready;
        return result;
    }
    render_step(game, folder, control, result);
    return result;
}

ConvertResult build_game_render_pack(const ZGameConverter *game, const std::string &folder,
                                     const ConvertControl &control) {
    ConvertResult result;
    if (verify_packs(unchecked_packs(folder), control, result) == Z_OK)
        render_step(game, folder, control, result);
    return result;
}

int verify_pack(const std::string &pack_path, const ConvertControl &control, std::string &error) {
    int open_error = 0;
    ZpkPack *pack = zpk_open(pack_path.c_str(), &open_error);
    if (!pack) {
        error = "cannot open " + pack_path;
        return open_error ? open_error : Z_ERROR_IO;
    }
    uint64_t count = zpk_entry_count(pack), total_bytes = 0, bytes_done = 0, files_done = 0;
    for (uint64_t i = 0; i < count; i++) {
        ZpkEntryInfo info;
        zpk_entry_info(pack, i, &info);
        total_bytes += info.size;
    }
    int result = Z_OK;
    if (count > 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        const size_t thread_count =
            std::min<size_t>(std::min<size_t>(hw ? hw : 4u, 16u), static_cast<size_t>(count));
        std::atomic<uint64_t> next_index{0};
        std::atomic<bool> stop_flag{false};
        std::mutex state_mutex;
        auto worker = [&]() {
            for (;;) {
                if (stop_flag.load(std::memory_order_relaxed))
                    return;
                if (control.stop_requested && control.stop_requested()) {
                    std::lock_guard<std::mutex> lock(state_mutex);
                    if (result == Z_OK)
                        result = Z_ERROR_BUSY;
                    stop_flag.store(true, std::memory_order_relaxed);
                    return;
                }
                const uint64_t i = next_index.fetch_add(1, std::memory_order_relaxed);
                if (i >= count)
                    return;
                ZpkEntryInfo info;
                zpk_entry_info(pack, i, &info);
                const int r = zpk_verify_entry(pack, i);
                std::lock_guard<std::mutex> lock(state_mutex);
                if (r != Z_OK) {
                    if (result == Z_OK) {
                        result = r;
                        error = std::string("damaged entry: ") + info.key;
                    }
                    stop_flag.store(true, std::memory_order_relaxed);
                    return;
                }
                files_done++;
                bytes_done += info.size;
                if (control.progress && !stop_flag.load(std::memory_order_relaxed))
                    control.progress({"verify", info.key, files_done, count, bytes_done, total_bytes});
            }
        };
        std::vector<std::thread> threads;
        threads.reserve(thread_count > 1 ? thread_count - 1 : 0);
        for (size_t t = 1; t < thread_count; t++)
            threads.emplace_back(worker);
        worker();
        for (std::thread &t : threads)
            t.join();
    }
    if (result == Z_OK) {
        /* The manifest's entry count against the pack: every file plus the manifest itself. */
        int64_t index = zpk_find(pack, ".manifest", 0);
        if (index < 0) {
            error = "the pack has no manifest";
            result = Z_ERROR_CORRUPT;
        } else {
            ZpkEntryInfo info;
            zpk_entry_info(pack, static_cast<uint64_t>(index), &info);
            std::string text(info.size, '\0');
            zpk_read(pack, static_cast<uint64_t>(index), 0, text.data(), text.size());
            size_t at = text.find("entry_count = ");
            uint64_t expected = at == std::string::npos ? 0 : std::strtoull(text.c_str() + at + 14, nullptr, 10);
            /* Earlier Episode III disc render packs wrote .twins1/.twins2 without counting it in
             * entry_count; accept both the fixed count and those existing packs. */
            const bool has_twins_mark =
                zpk_kind(pack) == ZPK_KIND_RENDER &&
                (zpk_find(pack, ".twins1", 1) >= 0 || zpk_find(pack, ".twins2", 2) >= 0);
            if (expected + 1 != count && !(has_twins_mark && expected + 2 == count)) {
                error = "the manifest lists " + std::to_string(expected) + " files, the pack holds " +
                        std::to_string(count - 1);
                result = Z_ERROR_CORRUPT;
            }
        }
    }
    zpk_close(pack);
    return result;
}

bool GameDataState::any_disc() const {
    for (bool present : discs)
        if (present)
            return true;
    return false;
}

bool GameDataState::every_disc() const {
    for (bool present : discs)
        if (!present)
            return false;
    return true;
}

bool GameDataState::can_start() const {
    return main && render_current && any_disc();
}

/* A pack is written beside its final name and renamed to it by the last call (zpk_writer_open_resumable),
 * so a pack that opens at its name is a whole one. */
bool pack_present(const std::string &path, uint32_t kind, uint64_t *entries) {
    int error = 0;
    ZpkPack *pack = zpk_open(path.c_str(), &error);
    if (!pack)
        return false;
    bool ok = zpk_kind(pack) == kind;
    if (ok && entries)
        *entries += zpk_entry_count(pack);
    zpk_close(pack);
    return ok;
}

GameDataState game_data_state(const ZGameModule *game, const std::string &folder) {
    GameDataState state;
    state.main = pack_present(folder + "/" + game->main_pack, ZPK_KIND_MAIN, &state.entries);
    for (int i = 0; i < game->disc_count; i++) {
        /* A disc without a pack of its own has its data in the main pack. A disc with its own
         * render pack counts as present only when both packs are there (app/disc_packs.cpp). */
        const char *pack = game->discs[i].pack;
        const char *render_pack = game->discs[i].render_pack;
        bool present = pack ? pack_present(folder + "/" + pack, ZPK_KIND_MAIN, &state.entries) : state.main;
        if (present && render_pack)
            present = pack_present(folder + "/" + render_pack, ZPK_KIND_RENDER, nullptr);
        state.discs.push_back(present);
    }
    state.render = pack_present(folder + "/render.zpk", ZPK_KIND_RENDER, nullptr);
    state.render_current = state.render && state.main && game->converter &&
                           game->converter->render_pack_current(folder.c_str());
    state.identified = state.main && game->converter && game->converter->data_identity &&
                       game->converter->data_identity(folder.c_str(), &state.identity) == Z_OK &&
                       state.identity.program[0] != '\0';
    return state;
}
