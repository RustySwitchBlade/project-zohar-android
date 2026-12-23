/* The speed of the game that the player asks for (speed_control.h). */
#include "speed_control.h"

#include "zohar/za_dev.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zr.h"
#include "zohar/zrt.h"
#include "zohar/zstep.h"
#include "zohar/zstr.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

/* The choices of the factor, by name in the settings file. */
const char *const kFactorNames[] = {"1.5", "2", "3", "4"};
const int kFactorPercent[] = {150, 200, 300, 400};
const int kFactorCount = static_cast<int>(sizeof(kFactorNames) / sizeof(kFactorNames[0]));
const char *const kBattleNames[] = {"off", "1.5", "2", "3", "4"};
const char *const kModeNames[] = {"hold", "toggle"};
const char *const kAudioNames[] = {"cutscenes", "fast_forward", "always"};

struct State {
    SpeedStart start;
    bool held = false;          /* the program control is down (hold mode) */
    bool latched = false;       /* switched on: by the toggle mode, or by the command */
    int debug_percent = 0;      /* the debug layer */
    bool in_battle = false;
    bool in_cutscene = false;
    double audio_speed = 1.0;
    bool sync_active = false;
    bool sync_converging = false;
    bool sync_release_window = false; /* brief window after returning to 1x for in-flight FFW audio batch to drain */
    uint64_t sync_converge_start_wall = 0;
    uint64_t sync_normal_settled_wall = 0;
    uint64_t sync_logic_start = 0;
    uint64_t sync_audio_start = 0;
    uint64_t sync_wall_prev = 0;
    uint64_t sync_logic_prev = 0;
    uint64_t sync_audio_prev = 0;
    uint64_t sync_turn_wall = 0;
    uint64_t sync_turn_logic = 0;
    uint64_t sync_turn_audio = 0;
    uint64_t sync_frame_seen = 0;
    uint64_t sync_frame_logic = 0;
    uint64_t sync_progress_logic = 0;
    uint64_t sync_progress_wall = 0;
    uint64_t sync_progress_audio = 0;
    double ema_logic_rate = 1.0;
    int sync_last_speed = ZRT_SPEED_NORMAL;
    ZrtClockMode sync_audio_clock_mode = ZRT_CLOCK_TIMER;
    int last_mode = SPEED_MODE_HOLD;
    SpeedSource source = SPEED_SOURCE_NONE;
    uint64_t present_interval = ~0ull; /* the present interval last set */
    int present_speed = 0;
    uint32_t present_picture_mhz = 0;
    uint64_t present_field_period_ns = 0;
    int present_display_mhz = 0;
    bool display_refresh_dirty = true;
    bool started = false;
};
State g;

int option_int(const ZcfgOption *o, int fallback) {
    return o ? zcfg_get_int(o) : fallback;
}

bool fast_forward_on() {
    return g.start.player_layers && (g.held || g.latched);
}

void log_change(SpeedSource before, int percent_before, int percent) {
    if (before == g.source && percent_before == percent)
        return;
    static const char *const kNames[] = {"none", "the debug layer", "the fast forward", "the battle speed"};
    zlog_write(g.start.log, ZLOG_INFO, "game speed %d%% (was %d%%), set by %s, at logic frame %llu", percent,
               percent_before, kNames[g.source], static_cast<unsigned long long>(zrt_clock_frame_count()));
}

/* The present interval at the speed: faster than normal, the game makes more pictures than the
 * display shows. Those that come within three quarters of the period of the pictures at the
 * normal speed (at most of a field) after the last one shown are drawn but not shown, so that the
 * game does not wait for the display, and a display of 240 hertz at double speed still shows 240
 * pictures a second. */
void set_present_interval(int percent) {
    if (!g.start.render)
        return;
    const uint32_t pic_mhz = zstep_active() && !zstep_measured() ? zstep_picture_millihertz() : 0;
    const uint64_t field_period_ns = zrt_clock_field_period_ns();
    const bool fast = percent > ZRT_SPEED_NORMAL;
    const bool was_fast = g.present_speed > ZRT_SPEED_NORMAL;
    int display_mhz = g.present_display_mhz;
    if (fast && g.start.window && (g.display_refresh_dirty || !was_fast)) {
        display_mhz = 0;
        ZpDisplayInfo displays[16];
        const int count = zp_display_list(displays, 16);
        const int idx = zp_window_display(g.start.window);
        if (idx >= 0 && idx < count && displays[idx].refresh_millihertz > 0)
            display_mhz = displays[idx].refresh_millihertz;
        g.display_refresh_dirty = false;
    }
    if (g.present_interval != ~0ull && fast == was_fast && pic_mhz == g.present_picture_mhz &&
        field_period_ns == g.present_field_period_ns && (!fast || display_mhz == g.present_display_mhz))
        return;
    g.present_speed = percent;
    g.present_picture_mhz = pic_mhz;
    g.present_field_period_ns = field_period_ns;
    g.present_display_mhz = display_mhz;
    uint64_t interval = 0;
    if (fast) {
        interval = field_period_ns;
        if (pic_mhz > 0)
            interval = std::min<uint64_t>(interval, 1000000000000ull / pic_mhz);
        /* Do not present faster than the window's display refresh during fast-forward: on FIFO
         * swapchains (VSync ON), presenting faster than VSync (e.g. 240 FPS on a 60/144 Hz display)
         * queues multiple frames a few ms apart and then stalls, causing visible stutter. */
        if (display_mhz > 0) {
            const uint64_t display_period = 1000000000000ull / static_cast<uint64_t>(display_mhz);
            interval = std::max(interval, display_period);
        }
        interval = interval * 3 / 4;
    }
    if (interval == g.present_interval)
        return;
    g.present_interval = interval;
    zr_context_set_present_min_interval(g.start.render, interval);
}

void update_audio_speed(int current) {
    const ZrtClockMode clock_mode = zrt_clock_mode();
    const bool audio_clock = clock_mode == ZRT_CLOCK_AUDIO;
    const int audio_mode = option_int(g.start.options.audio, SPEED_AUDIO_CUTSCENES);
    const bool scale_audio = audio_clock || g.in_cutscene || audio_mode == SPEED_AUDIO_ALWAYS ||
                             (audio_mode == SPEED_AUDIO_FAST_FORWARD && g.source != SPEED_SOURCE_BATTLE);
    const double target_speed = static_cast<double>(current) / static_cast<double>(ZRT_SPEED_NORMAL);
    const double clamped_target = std::clamp(target_speed, 0.25, 4.0);
    const uint64_t audio_now = za_dev_rendered_ns();

    double audio_speed = 1.0;
    auto reset_sync_inactive = [&]() {
        g.sync_active = false;
        g.sync_converging = false;
        g.sync_release_window = false;
        g.sync_converge_start_wall = 0;
        g.sync_normal_settled_wall = 0;
        g.sync_last_speed = current;
    };
    if (audio_now == 0) {
        reset_sync_inactive();
        audio_speed = (scale_audio && current != ZRT_SPEED_NORMAL) ? clamped_target : 1.0;
    } else if (!scale_audio) {
        reset_sync_inactive();
        audio_speed = 1.0;
    } else if (audio_clock) {
        /* FMV (audio clock mode): audio is master. Normally run at target speed, throttling down
         * only if video falls more than 120 ms behind audio. */
        g.sync_converging = false;
        g.sync_release_window = false;
        g.sync_converge_start_wall = 0;
        g.sync_normal_settled_wall = 0;
        if (current == ZRT_SPEED_NORMAL) {
            reset_sync_inactive();
            audio_speed = 1.0;
        } else {
            const uint64_t logic_now = zrt_clock_logic_ns();
            const uint64_t frames_now = zrt_clock_frame_count();
            const uint64_t wall_now = zp_time_ns();
            const bool audio_paused_gap = g.sync_active && wall_now > g.sync_wall_prev &&
                                          wall_now - g.sync_wall_prev > 250000000ull &&
                                          audio_now >= g.sync_audio_prev &&
                                          audio_now - g.sync_audio_prev < 50000000ull;
            const bool not_started =
                g.sync_active && audio_now == g.sync_audio_start && logic_now == g.sync_logic_start;
            const bool reset_anchor = !g.sync_active || g.sync_audio_clock_mode != clock_mode || audio_paused_gap ||
                                      not_started || audio_now < g.sync_audio_start || logic_now < g.sync_logic_start;
            if (reset_anchor) {
                g.sync_active = true;
                g.sync_logic_start = logic_now;
                g.sync_audio_start = audio_now;
                g.sync_wall_prev = wall_now;
                g.sync_logic_prev = logic_now;
                g.sync_audio_prev = audio_now;
                g.sync_turn_wall = wall_now;
                g.sync_turn_logic = logic_now;
                g.sync_turn_audio = audio_now;
                g.sync_frame_seen = frames_now;
                g.sync_frame_logic = logic_now;
                g.sync_progress_logic = logic_now;
                g.sync_progress_wall = wall_now;
                g.sync_progress_audio = audio_now;
                g.ema_logic_rate = clamped_target;
                g.sync_last_speed = current;
                g.sync_audio_clock_mode = clock_mode;
                audio_speed = clamped_target;
            } else {
                const uint64_t wall_dt = wall_now > g.sync_wall_prev ? wall_now - g.sync_wall_prev : 0;
                if (wall_dt >= 50000000ull) {
                    const double inst_rate =
                        static_cast<double>(logic_now - g.sync_logic_prev) / static_cast<double>(wall_dt);
                    const double clamped_rate = std::clamp(inst_rate, 0.25, std::max(clamped_target, 1.0) * 1.2);
                    g.ema_logic_rate = 0.30 * clamped_rate + 0.70 * g.ema_logic_rate;
                    g.sync_wall_prev = wall_now;
                    g.sync_logic_prev = logic_now;
                    g.sync_audio_prev = audio_now;
                }
                g.sync_last_speed = current;
                const double dev_rate = za_dev_rate();
                const double expected_audio_ns = static_cast<double>(logic_now - g.sync_logic_start) * dev_rate;
                const double actual_audio_ns = static_cast<double>(audio_now - g.sync_audio_start);
                const double drift_s = (expected_audio_ns - actual_audio_ns) / 1e9;
                const double min_rate = current > ZRT_SPEED_NORMAL ? 0.5 : 0.25;
                /* Allow up to 120 ms of momentary lead (e.g. a single 16.7 ms 60 Hz FIFO present
                 * at 4x = 66.7 ms) before throttling audio down so normal VSync presents do not
                 * cause 4x audio stutter. */
                audio_speed = drift_s < -0.12
                                  ? std::clamp(clamped_target + 2.5 * (drift_s + 0.12), min_rate, clamped_target)
                                  : clamped_target;
            }
        }
    } else {
        /* Timer/display clock mode across all game states (field, battle, menus, cutscenes):
         * logic is master.
         * - Evaluate drift at true logic-frame boundaries (zrt_clock_frame_count, or 2-field
         *   spans of logic_ns on uncounted 60 Hz screens like Ep II X2_RENDER_PACE_FIELD) so
         *   60/120/240 FPS sub-frame cadence never causes pitch chatter.
         * - Maintain the anchor across rapid FFW toggles, but disengage after settling at 1x normal
         *   speed (or on a loading stall) so subsequent scenes never carry stale drift or warp
         *   audio during normal-speed playback. */
        const uint64_t logic_now = zrt_clock_logic_ns();
        const uint64_t frames_now = zrt_clock_frame_count();
        const uint64_t wall_now = zp_time_ns();
        const double dev_rate = za_dev_rate();
        const bool speed_changed = current != g.sync_last_speed;
        const bool clock_reset =
            !g.sync_active || g.sync_audio_clock_mode != clock_mode || audio_now < g.sync_audio_start ||
            logic_now < g.sync_logic_start || audio_now < g.sync_turn_audio;
        auto anchor_now = [&]() {
            g.sync_active = true;
            g.sync_converging = false;
            g.sync_release_window = false;
            g.sync_converge_start_wall = 0;
            g.sync_normal_settled_wall = 0;
            g.sync_logic_start = logic_now;
            g.sync_audio_start = audio_now;
            g.sync_wall_prev = wall_now;
            g.sync_logic_prev = logic_now;
            g.sync_audio_prev = audio_now;
            g.sync_turn_wall = wall_now;
            g.sync_turn_logic = logic_now;
            g.sync_turn_audio = audio_now;
            g.sync_frame_seen = frames_now;
            g.sync_frame_logic = logic_now;
            g.sync_progress_logic = logic_now;
            g.sync_progress_wall = wall_now;
            g.sync_progress_audio = audio_now;
            g.ema_logic_rate = clamped_target;
            g.sync_last_speed = current;
            g.sync_audio_clock_mode = clock_mode;
        };

        if (clock_reset) {
            if (current != ZRT_SPEED_NORMAL) {
                anchor_now();
                audio_speed = clamped_target;
            } else {
                reset_sync_inactive();
                audio_speed = 1.0;
            }
        } else {
            const uint64_t turn_wall_dt = wall_now > g.sync_turn_wall ? wall_now - g.sync_turn_wall : 0;
            const uint64_t turn_logic_dt = logic_now > g.sync_turn_logic ? logic_now - g.sync_turn_logic : 0;
            const uint64_t turn_audio_dt = audio_now > g.sync_turn_audio ? audio_now - g.sync_turn_audio : 0;
            g.sync_turn_wall = wall_now;
            g.sync_turn_logic = logic_now;
            g.sync_turn_audio = audio_now;

            const uint64_t logic_frame_ns = std::max<uint64_t>(1, zrt_clock_field_period_ns() * 2);
            const bool frame_advanced =
                frames_now != g.sync_frame_seen ||
                (logic_now > g.sync_frame_logic && logic_now - g.sync_frame_logic >= logic_frame_ns);
            const bool progress_advanced =
                frames_now != g.sync_frame_seen || logic_now != g.sync_progress_logic;
            const bool audio_paused_gap = turn_wall_dt > 250000000ull && turn_audio_dt < 50000000ull;
            /* Detect both synchronous blocking loads (a single turn spanning >250 ms where audio
             * kept playing >120 ms past logic) and asynchronous freezes (>300 ms without any logic
             * frame or logic_ns progress while audio advanced >150 ms). */
            const bool sync_turn_stall =
                turn_wall_dt > 250000000ull && turn_audio_dt > 150000000ull &&
                static_cast<double>(turn_audio_dt) > static_cast<double>(turn_logic_dt) * dev_rate + 120000000.0;
            const bool async_logic_freeze =
                !progress_advanced && wall_now > g.sync_progress_wall &&
                wall_now - g.sync_progress_wall > 300000000ull && audio_now > g.sync_progress_audio &&
                audio_now - g.sync_progress_audio > 150000000ull;
            const bool logic_freeze = !audio_paused_gap && (sync_turn_stall || async_logic_freeze);

            if (logic_freeze) {
                if (current == ZRT_SPEED_NORMAL) {
                    reset_sync_inactive();
                    audio_speed = 1.0;
                } else {
                    const double min_rate = current > ZRT_SPEED_NORMAL ? 0.5 : 0.25;
                    const double kept_rate = std::clamp(g.audio_speed, min_rate, std::min(clamped_target, 1.0));
                    anchor_now();
                    g.ema_logic_rate = kept_rate;
                    audio_speed = kept_rate;
                }
            } else {
                if (audio_paused_gap) {
                    /* Both audio and logic paused together (e.g. focus loss): keep the anchor
                     * unless logic ran while audio was frozen, and reset the EMA window. */
                    if (turn_logic_dt > 100000000ull) {
                        g.sync_logic_start = logic_now;
                        g.sync_audio_start = audio_now;
                    }
                    g.sync_wall_prev = wall_now;
                    g.sync_logic_prev = logic_now;
                    g.sync_audio_prev = audio_now;
                    g.sync_frame_seen = frames_now;
                    g.sync_frame_logic = logic_now;
                    g.sync_progress_logic = logic_now;
                    g.sync_progress_wall = wall_now;
                    g.sync_progress_audio = audio_now;
                    g.ema_logic_rate = clamped_target;
                }

                if (frame_advanced) {
                    g.sync_frame_seen = frames_now;
                    g.sync_frame_logic = logic_now;
                }
                if (progress_advanced) {
                    g.sync_progress_logic = logic_now;
                    g.sync_progress_wall = wall_now;
                    g.sync_progress_audio = audio_now;
                }
                const bool logic_stalled =
                    !progress_advanced && wall_now > g.sync_progress_wall &&
                    wall_now - g.sync_progress_wall > 80000000ull;

                const double expected_audio_ns = static_cast<double>(logic_now - g.sync_logic_start) * dev_rate;
                const double actual_audio_ns = static_cast<double>(audio_now - g.sync_audio_start);
                const double drift_s = (expected_audio_ns - actual_audio_ns) / 1e9;

                if (speed_changed) {
                    g.sync_wall_prev = wall_now;
                    g.sync_logic_prev = logic_now;
                    g.sync_audio_prev = audio_now;
                    g.ema_logic_rate = clamped_target;
                    g.sync_last_speed = current;
                    if (current == ZRT_SPEED_NORMAL) {
                        /* Only enter gentle convergence right when returning from non-normal speed
                         * if residual drift is noticeable (>20 ms), with a brief release window for
                         * any in-flight FFW audio batch / stretcher grain to finish draining. */
                        if (std::fabs(drift_s) > 0.020) {
                            g.sync_converging = true;
                            g.sync_release_window = false;
                            g.sync_converge_start_wall = wall_now;
                            g.sync_normal_settled_wall = 0;
                        } else {
                            g.sync_converging = false;
                            g.sync_release_window = true;
                            g.sync_converge_start_wall = 0;
                            g.sync_normal_settled_wall = wall_now;
                        }
                    } else {
                        g.sync_converging = false;
                        g.sync_release_window = false;
                        g.sync_converge_start_wall = 0;
                        g.sync_normal_settled_wall = 0;
                    }
                } else if (frame_advanced || logic_stalled) {
                    const uint64_t wall_dt = wall_now > g.sync_wall_prev ? wall_now - g.sync_wall_prev : 0;
                    if (wall_dt >= 50000000ull) {
                        const double inst_rate =
                            static_cast<double>(logic_now - g.sync_logic_prev) / static_cast<double>(wall_dt);
                        const double min_ema = current > ZRT_SPEED_NORMAL ? 0.5 : 0.25;
                        const double clamped_rate =
                            std::clamp(inst_rate, min_ema, std::max(clamped_target, 1.0) * 1.15);
                        const double alpha = clamped_rate < g.ema_logic_rate ? 0.55 : 0.30;
                        g.ema_logic_rate = alpha * clamped_rate + (1.0 - alpha) * g.ema_logic_rate;
                        g.sync_wall_prev = wall_now;
                        g.sync_logic_prev = logic_now;
                        g.sync_audio_prev = audio_now;
                    }
                }

                if (!speed_changed && !frame_advanced && !logic_stalled) {
                    audio_speed = g.audio_speed;
                } else if (current != ZRT_SPEED_NORMAL) {
                    /* Non-normal speed: apply a 15 ms deadband and snap base_rate to clamped_target
                     * when logic is keeping up (>=95% of target) so steady fast-forward stays rock
                     * solid without pitch warble, while still throttling smoothly when GPU-bound. */
                    double drift_corr = 0.0;
                    if (drift_s > 0.015)
                        drift_corr = 3.0 * (drift_s - 0.015);
                    else if (drift_s < -0.015)
                        drift_corr = 3.0 * (drift_s + 0.015);
                    const double base_rate =
                        g.ema_logic_rate >= clamped_target * 0.95 ? clamped_target : g.ema_logic_rate;
                    const double min_rate = current > ZRT_SPEED_NORMAL ? 0.5 : 0.25;
                    const double max_rate = std::min(4.0, std::max(clamped_target * 1.12, 1.25));
                    const double desired = std::clamp(base_rate + drift_corr, min_rate, max_rate);
                    if (speed_changed || (desired == clamped_target && std::fabs(g.audio_speed - desired) < 0.04))
                        audio_speed = desired;
                    else if (logic_stalled)
                        audio_speed = 0.50 * desired + 0.50 * g.audio_speed;
                    else
                        audio_speed = 0.55 * desired + 0.45 * g.audio_speed;
                } else if (g.sync_converging) {
                    /* Returning to 1x after FFW: gently converge residual drift (capped to +-14%,
                     * never warping to 0.70x/1.35x) down to <=15 ms, with a 2 s safety cap. */
                    const bool timed_out =
                        g.sync_converge_start_wall != 0 && wall_now > g.sync_converge_start_wall &&
                        wall_now - g.sync_converge_start_wall > 2000000000ull;
                    if (timed_out) {
                        reset_sync_inactive();
                        audio_speed = 1.0;
                    } else if (std::fabs(drift_s) <= 0.015) {
                        g.sync_converging = false;
                        g.sync_converge_start_wall = 0;
                        g.sync_normal_settled_wall = wall_now;
                        audio_speed = 1.0;
                    } else {
                        const double mag = std::clamp(2.5 * std::fabs(drift_s), 0.06, 0.14);
                        const double desired = drift_s >= 0.0 ? 1.0 + mag : 1.0 - mag;
                        audio_speed = speed_changed ? desired : (0.50 * desired + 0.50 * g.audio_speed);
                    }
                } else {
                    /* Settled at 1x normal speed: hold 1.0 strictly (zero pitch modulation),
                     * except during the brief 120 ms post-FFW release window if an in-flight
                     * FFW audio batch / stretcher drain just pushed residual drift above 20 ms.
                     * Disengage the anchor after 1.5 s of normal playback so subsequent cutscenes
                     * start completely fresh. */
                    if (g.sync_release_window) {
                        if (wall_now > g.sync_normal_settled_wall &&
                            wall_now - g.sync_normal_settled_wall > 120000000ull) {
                            g.sync_release_window = false;
                        } else if (std::fabs(drift_s) > 0.020) {
                            g.sync_converging = true;
                            g.sync_release_window = false;
                            g.sync_converge_start_wall = wall_now;
                            g.sync_normal_settled_wall = 0;
                        }
                    }
                    if (g.sync_converging) {
                        const double mag = std::clamp(2.5 * std::fabs(drift_s), 0.06, 0.14);
                        audio_speed = drift_s >= 0.0 ? 1.0 + mag : 1.0 - mag;
                    } else {
                        audio_speed = 1.0;
                        if (g.sync_normal_settled_wall == 0)
                            g.sync_normal_settled_wall = wall_now;
                        else if (wall_now > g.sync_normal_settled_wall &&
                                 wall_now - g.sync_normal_settled_wall > 1500000000ull)
                            reset_sync_inactive();
                    }
                }
            }
        }
    }

    const bool snap = (audio_speed == 1.0 || audio_speed == clamped_target);
    const double min_delta = (current == ZRT_SPEED_NORMAL) ? 0.01 : 0.015;
    if (audio_speed != g.audio_speed && (snap || std::fabs(audio_speed - g.audio_speed) >= min_delta)) {
        g.audio_speed = audio_speed;
        za_dev_set_speed_scale(audio_speed);
    }
}

void apply() {
    SpeedLayers layers;
    layers.debug_percent = g.debug_percent;
    if (g.start.player_layers) {
        layers.fast_forward = fast_forward_on();
        layers.fast_forward_percent = speed_factor_percent(option_int(g.start.options.factor, 1));
        layers.in_battle = g.in_battle;
        layers.battle_percent = speed_battle_percent(option_int(g.start.options.battle, 0));
    }
    SpeedSource source = SPEED_SOURCE_NONE;
    const int percent = speed_resolve(layers, &source);
    const int before = zrt_clock_speed();
    const SpeedSource source_before = g.source;
    g.source = source;
    if (before != percent)
        zrt_clock_set_speed(percent);
    const int current = zrt_clock_speed();
    set_present_interval(current);
    update_audio_speed(current);
    log_change(source_before, before, current);
}

} // namespace

int speed_factor_percent(int choice) {
    return kFactorPercent[std::clamp(choice, 0, kFactorCount - 1)];
}

int speed_battle_percent(int choice) {
    return choice <= 0 ? 0 : speed_factor_percent(choice - 1);
}

void speed_register_options(ZcfgRegistry *r, SpeedOptions *out) {
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    now.description_key = "settings.speed.fast_forward.factor";
    out->factor = zcfg_register_enum(r, "speed.fast_forward.factor", 1, kFactorNames, kFactorCount, &now);
    now.description_key = "settings.speed.fast_forward.mode";
    out->mode = zcfg_register_enum(r, "speed.fast_forward.mode", SPEED_MODE_HOLD, kModeNames, 2, &now);
    now.description_key = "settings.speed.fast_forward.indicator";
    out->indicator = zcfg_register_bool(r, "speed.fast_forward.indicator", true, &now);
    now.description_key = "settings.speed.battle";
    out->battle = zcfg_register_enum(r, "speed.battle", 0, kBattleNames, kFactorCount + 1, &now);
    now.description_key = "settings.speed.audio";
    out->audio = zcfg_register_enum(r, "speed.audio", SPEED_AUDIO_CUTSCENES, kAudioNames, 3, &now);
}

int speed_resolve(const SpeedLayers &l, SpeedSource *source) {
    int percent = ZRT_SPEED_NORMAL;
    SpeedSource by = SPEED_SOURCE_NONE;
    if (l.debug_percent != 0 && l.debug_percent != ZRT_SPEED_NORMAL) {
        percent = l.debug_percent;
        by = SPEED_SOURCE_DEBUG;
    } else {
        if (l.in_battle && l.battle_percent > percent) {
            percent = l.battle_percent;
            by = SPEED_SOURCE_BATTLE;
        }
        if (l.fast_forward && l.fast_forward_percent > percent) {
            percent = l.fast_forward_percent;
            by = SPEED_SOURCE_FAST_FORWARD;
        }
        /* Both ask for the same speed: the key is the one the player is using. */
        if (l.fast_forward && l.fast_forward_percent == percent)
            by = SPEED_SOURCE_FAST_FORWARD;
    }
    if (source)
        *source = by;
    return percent;
}

/* ---- The session's layer ---- */

void speed_start(const SpeedStart &start) {
    g = State();
    g.start = start;
    g.started = true;
    g.last_mode = option_int(start.options.mode, SPEED_MODE_HOLD);
}

void speed_stop() {
    if (!g.started)
        return;
    g.debug_percent = 0;
    g.latched = false;
    g.held = false;
    g.in_battle = false;
    g.in_cutscene = false;
    apply();
    g = State();
}

void speed_control_turn() {
    if (!g.started)
        return;
    /* A change of the mode ends what the old one had on. */
    const int mode = option_int(g.start.options.mode, SPEED_MODE_HOLD);
    if (mode != g.last_mode) {
        g.last_mode = mode;
        g.held = false;
        g.latched = false;
    }
    g.in_battle = g.start.player_layers && g.start.game && g.start.game->in_battle && g.start.game->in_battle();
    g.in_cutscene = g.start.game && g.start.game->in_cutscene && g.start.game->in_cutscene();
    apply();
}

void speed_on_display_changed() {
    g.display_refresh_dirty = true;
}

void speed_fast_forward_control(bool down) {
    if (!g.started || !g.start.player_layers)
        return;
    if (option_int(g.start.options.mode, SPEED_MODE_HOLD) == SPEED_MODE_TOGGLE) {
        if (down)
            g.latched = !g.latched;
    } else {
        g.held = down;
    }
}

void speed_set_debug(int percent) {
    if (percent == ZRT_SPEED_NORMAL)
        percent = 0;
    g.debug_percent = percent == 0 ? 0 : std::clamp(percent, 10, 1000);
    if (g.started)
        apply();
}

bool speed_debug_set() {
    return g.debug_percent != 0;
}

void speed_fast_forward_command(int state) {
    g.latched = state < 0 ? !g.latched : state != 0;
    if (g.started)
        apply();
}

SpeedSource speed_source() {
    return g.source;
}

std::string speed_indicator_text() {
    if (g.source != SPEED_SOURCE_FAST_FORWARD && g.source != SPEED_SOURCE_BATTLE)
        return std::string();
    if (!g.start.options.indicator || !zcfg_get_bool(g.start.options.indicator))
        return std::string();
    if (zrt_clock_speed() == ZRT_SPEED_NORMAL)
        return std::string();
    char factor[32];
    std::snprintf(factor, sizeof(factor), "%g", zrt_clock_speed() / 100.0);
    const char *args[] = {factor};
    char text[128];
    zstr_format(text, sizeof(text), g.source == SPEED_SOURCE_BATTLE ? "speed.indicator.battle" : "speed.indicator.fast",
                args, 1);
    return text;
}
