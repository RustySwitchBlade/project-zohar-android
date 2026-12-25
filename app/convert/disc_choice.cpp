#include "disc_choice.h"

#include "zohar/zp.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>

namespace {

/* The program's paths are UTF-8 on every system. */
std::filesystem::path to_path(const std::string &text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::filesystem::path choices_file(const std::string &folder) {
    return to_path(folder) / "discs.txt";
}

/* Where each character of a UTF-8 text starts. */
std::vector<size_t> character_starts(const std::string &text) {
    std::vector<size_t> starts;
    for (size_t i = 0; i < text.size(); i++)
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
            starts.push_back(i);
    return starts;
}

} // namespace

std::vector<std::string> disc_choices_read(const std::string &folder, int disc_count) {
    std::vector<std::string> paths(static_cast<size_t>(disc_count));
    std::ifstream in(choices_file(folder), std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t equals = line.find('=');
        if (equals == std::string::npos)
            continue;
        const int disc = std::atoi(line.substr(0, equals).c_str());
        if (disc >= 1 && disc <= disc_count)
            paths[static_cast<size_t>(disc - 1)] = line.substr(equals + 1);
    }
    return paths;
}

bool disc_choices_write(const std::string &folder, const std::vector<std::string> &paths) {
    std::error_code ec;
    std::filesystem::create_directories(to_path(folder), ec);
    std::ofstream out(choices_file(folder), std::ios::binary | std::ios::trunc);
    for (size_t disc = 0; disc < paths.size(); disc++) {
        /* A name with a line break in it would not be read back. */
        if (!paths[disc].empty() && paths[disc].find_first_of("\r\n") == std::string::npos)
            out << disc + 1 << '=' << paths[disc] << '\n';
    }
    out.close();
    return !out.fail();
}

bool disc_choice_present(const std::string &path) {
    if (zp_is_document(path.c_str())) {
        std::FILE *file = zp_open_document(path.c_str());
        if (file)
            std::fclose(file);
        return file != nullptr;
    }
    std::error_code ec;
    return !path.empty() && std::filesystem::exists(to_path(path), ec);
}

/* Tracks at most one in-flight filesystem probe per path across switches so hung drives never
 * accumulate duplicate detached threads. */
struct InFlightDiscs {
    std::mutex mutex;
    std::unordered_map<std::string, std::shared_ptr<std::atomic<int>>> active;
};

InFlightDiscs &in_flight_discs() {
    static InFlightDiscs *state = new InFlightDiscs();
    return *state;
}

void DiscLook::ask(const std::string &chosen, bool (*present)(const std::string &)) {
    if (chosen != path) {
        path = chosen;
        answer = nullptr;
        last = path.empty() ? DISC_ABSENT : DISC_CHECKING;
    }
    state();
    if (path.empty() || answer)
        return;
    asked = std::chrono::steady_clock::now();
    InFlightDiscs &flight = in_flight_discs();
    std::shared_ptr<std::atomic<int>> slot;
    bool spawn = false;
    {
        std::lock_guard<std::mutex> lock(flight.mutex);
        auto it = flight.active.find(chosen);
        if (it != flight.active.end() && it->second->load() == DISC_CHECKING) {
            slot = it->second;
        } else {
            slot = std::make_shared<std::atomic<int>>(DISC_CHECKING);
            flight.active[chosen] = slot;
            spawn = true;
        }
    }
    answer = slot;
    if (spawn) {
        std::thread([to = slot, chosen, present]() {
            const int res = present(chosen) ? DISC_THERE : DISC_ABSENT;
            to->store(res);
            InFlightDiscs &f = in_flight_discs();
            std::lock_guard<std::mutex> lock(f.mutex);
            auto it = f.active.find(chosen);
            if (it != f.active.end() && it->second == to)
                f.active.erase(it);
        }).detach();
    }
}

void DiscLook::found(const std::string &chosen) {
    path = chosen;
    answer = nullptr;
    last = DISC_THERE;
}

DiscPresence DiscLook::state() {
    if (!answer)
        return last;
    const int now = answer->load();
    if (now != DISC_CHECKING) {
        last = static_cast<DiscPresence>(now);
        answer = nullptr;
    } else if (last == DISC_THERE && std::chrono::steady_clock::now() - asked > std::chrono::seconds(1)) {
        last = DISC_CHECKING;
    }
    return last;
}

std::string disc_choice_name(const std::string &path, size_t characters) {
    std::string trimmed = path;
    while (trimmed.size() > 1 && (trimmed.back() == '/' || trimmed.back() == '\\'))
        trimmed.pop_back();
    if (zp_is_document(path.c_str()) && zp_document_name(path.c_str())[0])
        trimmed = zp_document_name(path.c_str());
    const std::u8string file = to_path(trimmed).filename().u8string();
    const std::string name = file.empty() ? trimmed : std::string(file.begin(), file.end());
    const std::vector<size_t> starts = character_starts(name);
    if (starts.size() <= characters || characters < 3)
        return name;
    const size_t tail = characters / 2, head = characters - tail - 1;
    return name.substr(0, starts[head]) + "\xE2\x80\xA6" + name.substr(starts[starts.size() - tail]);
}
