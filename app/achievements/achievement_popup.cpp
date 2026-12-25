#include "achievement_popup.h"

#include "zohar/za.h"
#include "zohar/za_dev.h"
#include "zohar/zp.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <vector>

namespace {

const uint64_t kShownNs = 6000000000ull; /* how long a popup stays */
const uint64_t kSoundCooldownNs = 400000000ull; /* simultaneous unlocks share one chime */
const float kFadeInNs = 250e6f, kFadeOutNs = 500e6f;
const size_t kAtOnce = 3;

struct Shown {
    AchievementPopup popup;
    bool sound_on = false;
    uint64_t since = 0; /* 0 while it waits for room */
};

struct CachedWav {
    bool tried = false;
    SDL_AudioSpec spec = {};
    Uint8 *data = nullptr;
    Uint32 size = 0;
};

std::deque<Shown> g_popups;
SDL_AudioStream *g_sound = nullptr;
uint64_t g_sound_ns = 0;
CachedWav g_unlock_wav;
ZdbgOverlay *g_popup_fonts_overlay = nullptr;

void stop_sound(void) {
    if (g_sound)
        SDL_DestroyAudioStream(g_sound);
    g_sound = nullptr;
}

void free_wav(void) {
    if (g_unlock_wav.data)
        SDL_free(g_unlock_wav.data);
    g_unlock_wav = {};
}

/* The folder of the program's own files. Not the one SDL names, which is another on Android. */
std::string program_folder(void) {
    char folder[1024];
    return zp_path(ZP_PATH_EXECUTABLE, folder, sizeof(folder)) == Z_OK ? folder : "";
}

bool load_unlock_wav(void) {
    if (g_unlock_wav.tried)
        return g_unlock_wav.data != nullptr;
    g_unlock_wav.tried = true;
    const std::string path = program_folder() + "ui/sounds/achievement_unlock.wav";
    if (!SDL_LoadWAV(path.c_str(), &g_unlock_wav.spec, &g_unlock_wav.data, &g_unlock_wav.size)) {
        g_unlock_wav.data = nullptr;
        g_unlock_wav.size = 0;
        return false;
    }
    return true;
}

/* Follows the playback device the game's audio output is on (audio.device), or the system default. */
SDL_AudioDeviceID target_device(void) {
    char active[ZA_DEV_NAME_MAX] = "";
    za_dev_active_output(active, static_cast<int>(sizeof(active)));
    if (!active[0])
        return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    int count = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&count);
    SDL_AudioDeviceID found = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    for (int i = 0; ids && i < count; i++) {
        const char *name = SDL_GetAudioDeviceName(ids[i]);
        if (name && std::strcmp(active, name) == 0) {
            found = ids[i];
            break;
        }
    }
    SDL_free(ids);
    return found;
}

/* A sound of ui/sounds/ on a stream of its own, beside the game's: at the volume of the whole game. */
void play(int which, uint64_t now_ns) {
    if (which != ACHIEVEMENT_SOUND_UNLOCK)
        return;
    if (g_sound_ns && now_ns >= g_sound_ns && now_ns - g_sound_ns < kSoundCooldownNs)
        return;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return;
    if (!load_unlock_wav())
        return;
    stop_sound();
    const SDL_AudioDeviceID device = target_device();
    g_sound = SDL_OpenAudioDeviceStream(device, &g_unlock_wav.spec, nullptr, nullptr);
    if (!g_sound && device != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
        g_sound = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &g_unlock_wav.spec, nullptr, nullptr);
    if (g_sound) {
        SDL_SetAudioStreamGain(g_sound, za_mix_master_level());
        SDL_PutAudioStreamData(g_sound, g_unlock_wav.data, static_cast<int>(g_unlock_wav.size));
        SDL_FlushAudioStream(g_sound);
        SDL_ResumeAudioStreamDevice(g_sound);
        g_sound_ns = now_ns;
    }
}

} // namespace

void achievement_popup_add(const AchievementPopup &popup, bool sound_on) {
    g_popups.push_back({popup, sound_on, 0});
}

void achievement_popup_turn(ZdbgOverlay *overlay, uint64_t now_ns, int place,
                            const AchievementIndicators &indicators) {
    if (g_sound && SDL_GetAudioStreamQueued(g_sound) <= 0 && SDL_GetAudioStreamAvailable(g_sound) <= 0)
        stop_sound();
    while (!g_popups.empty() && g_popups.front().since && now_ns - g_popups.front().since >= kShownNs)
        g_popups.pop_front();
    std::vector<ZdbgPopup> shown;
    bool played = false;
    for (size_t i = 0; i < g_popups.size() && i < kAtOnce; i++) {
        Shown &s = g_popups[i];
        if (!s.since) {
            s.since = now_ns;
            if (!played && s.sound_on && s.popup.sound != ACHIEVEMENT_SILENT) {
                play(s.popup.sound, now_ns);
                played = true;
            }
        }
        const float age = static_cast<float>(now_ns - s.since);
        const float left = static_cast<float>(kShownNs) - age;
        const float alpha = std::max(0.0f, std::min({1.0f, age / kFadeInNs, left / kFadeOutNs}));
        shown.push_back({s.popup.title.c_str(), s.popup.text.c_str(), alpha, s.popup.icon.c_str()});
    }
    if (overlay && overlay != g_popup_fonts_overlay && (!shown.empty() || indicators.progress)) {
        g_popup_fonts_overlay = overlay;
        /* The launcher's fonts, loaded once when the first popup shows. */
        const std::string base = program_folder();
        zdbg_overlay_set_popup_fonts(overlay, (base + "ui/fonts/Orbitron-Bold.ttf").c_str(),
                                     (base + "ui/fonts/SairaSemiCondensed-SemiBold.ttf").c_str());
    }
    if (overlay)
        zdbg_overlay_set_popups(overlay, shown.data(), static_cast<int>(shown.size()), place);
    if (overlay) {
        std::vector<const char *> icons;
        for (const std::string &icon : indicators.challenges)
            icons.push_back(icon.c_str());
        const ZdbgPopup progress = {indicators.progress_title.c_str(), indicators.progress_text.c_str(), 1.0f, nullptr};
        zdbg_overlay_set_indicators(overlay, icons.data(), static_cast<int>(icons.size()),
                                    indicators.progress ? &progress : nullptr, indicators.progress_icon.c_str(),
                                    indicators.indicator_place, indicators.progress_place);
    }
}

void achievement_popup_clear(void) {
    g_popups.clear();
    stop_sound();
    g_sound_ns = 0;
    g_popup_fonts_overlay = nullptr;
    free_wav();
}
