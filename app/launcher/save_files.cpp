#include "save_files.h"

#include "ui_strings.h"

#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>

namespace {

/* The date and time of a save in the computer's own time zone: the card's times run in the console's. A card can
 * hold a date beyond what the system's calendar has: it is left out. */
std::string time_text(uint64_t write_time) {
    const std::time_t seconds = static_cast<std::time_t>(write_time);
    std::tm local = {};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) != 0)
        return "—";
#else
    if (!localtime_r(&seconds, &local))
        return "—";
#endif
    char when[32];
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &local);
    return when;
}

std::string state_text(const ZsvSlotInfo &info) {
    switch (info.state) {
    case ZSV_SLOT_CORRUPT: return ui_text("launcher.saves.state_damaged");
    case ZSV_SLOT_OTHER_DATA_SET: return ui_text("launcher.saves.state_other");
    default:
        return info.from_backup ? ui_format("launcher.saves.backup", {time_text(info.write_time)})
                                : time_text(info.write_time);
    }
}

ZsvStore *open_store(const ZsvTransfer *t, const std::string &program) {
    return t->store_open(program.empty() ? nullptr : program.c_str());
}

bool ends_with(const std::string &text, const char *tail) {
    const size_t n = std::strlen(tail);
    return text.size() >= n && text.compare(text.size() - n, n, tail) == 0;
}

/* The name with the extension. The system's dialog asked about the name as it was typed, so a file that has the
 * longer name is kept and a number is added. */
std::string free_name(const std::string &name, const char *extension) {
    std::string path = name + extension;
    std::error_code ec;
    for (int n = 2; std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())), ec); n++)
        path = name + " (" + std::to_string(n) + ")" + extension;
    return path;
}

/* The file that an export writes. Its name decides between a card image and a .psu file, else card does, the kind
 * the player chose. A name without the extension of its kind gets it, except that of a file that is there: a card
 * image may be named anything. */
std::string export_target(const std::string &name, bool card, bool *image) {
    std::string lower = name;
    for (char &c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool psu_name = ends_with(lower, ".psu");
    *image = true;
    if (ends_with(lower, ".ps2") || ends_with(lower, ".mcd") || ends_with(lower, ".mc2") || ends_with(lower, ".bin"))
        return name;
    *image = card;
    if (!card)
        return psu_name ? name : free_name(name, ".psu");
    if (psu_name)
        return free_name(name.substr(0, name.size() - 4), ".ps2");
    std::error_code ec;
    const bool there = std::filesystem::exists(std::filesystem::path(std::u8string(name.begin(), name.end())), ec);
    return there ? name : free_name(name, ".ps2");
}

const char *export_error(int result) {
    return result == Z_ERROR_NOT_FOUND ? ui_text("launcher.saves.no_icons")
           : result == Z_ERROR_RANGE   ? ui_text("launcher.saves.card_full")
           : result == Z_ERROR_FORMAT  ? ui_text("launcher.saves.not_a_card")
           : result == Z_ERROR_CORRUPT ? ui_text("launcher.saves.damaged")
                                       : ui_text("launcher.saves.not_written");
}

} // namespace

bool save_files_list(const ZsvTransfer *t, const std::string &program, std::vector<SaveFilesSlot> *out) {
    out->clear();
    ZsvStore *store = open_store(t, program);
    if (!store)
        return false;
    ZsvSlotInfo info = {};
    if (zsv_slot_info(store, ZSV_SLOT_AUTOSAVE, &info) == Z_OK && info.state != ZSV_SLOT_ABSENT)
        out->push_back({ZSV_SLOT_AUTOSAVE, ui_text("launcher.saves.autosave_name"), state_text(info), false});
    for (int slot = t->slot_first; slot < t->slot_first + t->slot_count; slot++) {
        info = {};
        if (zsv_slot_info(store, slot, &info) == Z_OK && info.state != ZSV_SLOT_ABSENT)
            out->push_back({slot, ui_format("launcher.saves.slot_name", {std::to_string(slot - t->slot_first + 1)}),
                            state_text(info), info.state == ZSV_SLOT_VALID});
    }
    zsv_store_close(store);
    return true;
}

SaveFilesResult save_files_import(const ZsvTransfer *t, const std::string &program, const std::string &source,
                                  bool replace) {
    SaveFilesResult r;
    ZsvStore *store = open_store(t, program);
    if (!store) {
        r.message = ui_text("launcher.saves.no_folder");
        return r;
    }
    const std::unique_ptr<ZsvTransferReport> report(new ZsvTransferReport());
    const int result = zsv_transfer_import(t, store, source.c_str(), replace ? 1 : 0, report.get());
    zsv_store_close(store);
    if (result != Z_OK) {
        r.message = ui_format("launcher.saves.import_unreadable", {report->message});
    } else {
        int damaged = 0;
        for (int i = 0; i < report->entry_count; i++) {
            r.in_use += report->entries[i].result == Z_ERROR_BUSY;
            damaged += report->entries[i].result != Z_OK && report->entries[i].result != Z_ERROR_BUSY;
        }
        if (report->entry_count == 0) {
            r.message = ui_text("launcher.saves.import_none");
        } else {
            r.message = ui_format("launcher.saves.imported",
                                  {std::to_string(report->imported), std::to_string(report->entry_count)});
            if (r.in_use)
                r.message += " " + ui_format("launcher.saves.import_busy", {std::to_string(r.in_use)});
            if (damaged)
                r.message += " " + ui_format("launcher.saves.import_damaged", {std::to_string(damaged)});
            r.good = r.in_use == 0 && damaged == 0;
        }
    }
    if (result == Z_OK && report->checksum < 0)
        r.message += std::string(" ") + ui_text("launcher.saves.checksum_mismatch");
    return r;
}

SaveFilesResult save_files_export(const ZsvTransfer *t, const std::string &program, int slot, const std::string &target,
                                  bool card_image, const std::string &main_pack) {
    SaveFilesResult r;
    ZsvStore *store = open_store(t, program);
    if (!store) {
        r.message = ui_text("launcher.saves.no_folder");
        return r;
    }
    bool image = false;
    const std::string path = export_target(target, card_image, &image);
    const int result = zsv_transfer_export(t, store, slot, path.c_str(), image ? ZSV_TRANSFER_IMAGE : ZSV_TRANSFER_PSU,
                                           main_pack.c_str());
    zsv_store_close(store);
    r.good = result == Z_OK;
    r.message = r.good ? ui_format("launcher.saves.exported", {path}) : export_error(result);
    return r;
}

SaveFilesResult save_files_export_all(const ZsvTransfer *t, const std::string &program, const std::string &target,
                                      const std::string &main_pack) {
    SaveFilesResult r;
    ZsvStore *store = open_store(t, program);
    if (!store) {
        r.message = ui_text("launcher.saves.no_folder");
        return r;
    }
    bool image = true;
    const std::string path = export_target(target, true, &image);
    int saves = 0, exported = 0, error = Z_OK;
    for (int slot = t->slot_first; slot < t->slot_first + t->slot_count; slot++) {
        ZsvSlotInfo info = {};
        if (zsv_slot_info(store, slot, &info) != Z_OK || info.state == ZSV_SLOT_ABSENT ||
            info.state == ZSV_SLOT_OTHER_DATA_SET)
            continue;
        saves++;
        if (error == Z_ERROR_RANGE)
            continue; /* the card is full: the rest is only counted */
        const int result = zsv_transfer_export(t, store, slot, path.c_str(), ZSV_TRANSFER_IMAGE, main_pack.c_str());
        exported += result == Z_OK;
        if (result != Z_OK)
            error = result;
    }
    zsv_store_close(store);
    r.good = exported > 0 && exported == saves;
    if (exported > 0)
        r.message = ui_format("launcher.saves.exported_all", {std::to_string(exported), std::to_string(saves), path});
    if (!r.good)
        r.message += (exported > 0 ? " " : "") + std::string(exported > 0 && error == Z_ERROR_RANGE
                                                                 ? ui_text("launcher.saves.card_full_rest")
                                                                 : export_error(error));
    return r;
}
