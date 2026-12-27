// app20/session/switch/sdl_io_switch.cpp — Switch replacement for app20/session/sdl_io.cpp.
// [v3-switch-voice] the audio callback calls the voice mix hook as the desktop's does (session/voice_mix_hook.h, PLAN 8.1
// ruling 71): voice is added after the game's samples, the gain and the queue's bookkeeping; nothing registered (no voice
// in the build, the "novoice" token) = exactly as before.
// Identical to app20/session/sdl_io.cpp except sdl_controller_bit() uses Switch physical face
// mapping by default (SDL_CONTROLLER_BUTTON_B -> DS A, SDL_CONTROLLER_BUTTON_A -> DS B,
// SDL_CONTROLLER_BUTTON_Y -> DS X, SDL_CONTROLLER_BUTTON_X -> DS Y) and honours BLT2_P1_PAD_MAP
// exported by the Switch host when P1 customises controller bindings in the Controls screen.
#include "../sdl_io.h"
#include "../voice_mix_hook.h"   // [v3-switch-voice]
#include "../../sfx/menu_sfx.h"   // [B1] the menu sounds are added after the voice

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// [v3 app polish, VP-3] the CLI window's title (`blt2 --cli`, a developer path). session/ cannot see app/'s names (layering),
// so the channel's compile definitions choose it (CMake links blt2_channel into the session): a v3 build never shows the
// game's name; a 2.x build keeps its title.
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define BLT2_CLI_WINDOW_TITLE "Octoblast (CLI)"
#else
#define BLT2_CLI_WINDOW_TITLE "Octoblast TEST (CLI)"
#endif
#else
#define BLT2_CLI_WINDOW_TITLE "Bomberman Land Touch! 2 (2.0 TEST)"
#endif

// ── audio ──────────────────────────────────────────────────────────────────
namespace {
// [3.7 X-AKIS] the numbers of the host's pace line, and late sound out of the queue (sfx/game_audio.h; off in rooms)
void audio_after_pull(AudioQueue& q, uint32_t asked) {
    auto& ga = blt2::sfx::g_game_audio;
    ga.block.store(asked, std::memory_order_relaxed);
    if (!q.started.load(std::memory_order_relaxed) || !ga.cut_late.load(std::memory_order_relaxed)) {
        q.late.reset();
    } else if (const uint32_t cut = q.late.after_pull(q.count, asked, kAudioQueueFrames); cut > 0) {
        for (uint32_t i = 0; i < blt2::sfx::LateCut::kFade; ++i) {   // cut >= half the target: they are all there
            const uint32_t at = (q.read + i) % kAudioCapacityFrames;
            q.fade[i * 2u] = q.samples[at * 2u];
            q.fade[i * 2u + 1u] = q.samples[at * 2u + 1u];
        }
        q.fade_n = blt2::sfx::LateCut::kFade;
        q.read = (q.read + cut) % kAudioCapacityFrames;
        q.count -= cut;
        ga.cuts.fetch_add(1, std::memory_order_relaxed);
        ga.cut_frames.fetch_add(cut, std::memory_order_relaxed);
    }
    ga.queued.store(q.count, std::memory_order_relaxed);
}

void SDLCALL audio_callback(void* userdata, Uint8* stream, int len) {
    auto* queue = static_cast<AudioQueue*>(userdata);
    std::memset(stream, 0, static_cast<size_t>(len));
    if (!queue || len <= 0) return;
    if (queue->test_dead.load(std::memory_order_relaxed)) return;   // [mac-ses] simulated dead device
    queue->cb_count.fetch_add(1, std::memory_order_relaxed);
    const uint32_t requested = static_cast<uint32_t>(len) / kAudioFrameBytes;
    const uint32_t take = std::min(requested, queue->count);
    auto* output = reinterpret_cast<int16_t*>(stream);
    if (!queue->mute) {
        const uint32_t first = std::min(take, kAudioCapacityFrames - queue->read);
        std::memcpy(output, queue->samples.data() + queue->read * 2u, first * kAudioFrameBytes);
        if (first < take)
            std::memcpy(output + first * 2u, queue->samples.data(), (take - first) * kAudioFrameBytes);
        for (uint32_t i = 0; i < take && i < queue->fade_n; ++i)   // [3.7 X-AKIS] over a cut: from the sound that was skipped to the new
            for (uint32_t c = 0; c < 2; ++c)
                output[i * 2u + c] = int16_t((int32_t(queue->fade[i * 2u + c]) * int32_t(queue->fade_n - i) +
                                              int32_t(output[i * 2u + c]) * int32_t(i)) / int32_t(queue->fade_n));
        blt2::session::apply_gain_q15(output, size_t(take) * 2u, queue->gain_q15.load(std::memory_order_relaxed));
    }
    queue->read = (queue->read + take) % kAudioCapacityFrames;
    queue->count -= take;
    if (take < requested && queue->started.load(std::memory_order_relaxed))
        queue->underruns.fetch_add(1, std::memory_order_relaxed);
    queue->fade_n = 0;
    audio_after_pull(*queue, requested);   // [3.7 X-AKIS]
    // [v3-switch-voice] voice chat on top of the game's samples, after the queue and its stats are done (voice_mix_hook.h)
    auto& vh = blt2::session::g_voice_mix;
    if (const blt2::session::VoiceMixFn fn = vh.fn.load(std::memory_order_acquire)) {
        fn(vh.user.load(std::memory_order_acquire), output, requested, kAudioFrequency, !queue->mute);
        vh.calls.fetch_add(1, std::memory_order_relaxed);
        vh.last_call_us.store(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch()).count()),
                              std::memory_order_relaxed);
    }
    // [B1] the menu sounds on top (sfx/menu_sfx.h): lock-free, adds nothing unless a sound plays; the queue, its stats and the
    // game's samples were done before. Not while the game itself is muted by BLT2_AUDIO_MUTE.
    if (!queue->mute)
        blt2::sfx::g_menu_sfx().mix(output, requested, kAudioFrequency, blt2::sfx::Sink::Game, blt2::sfx::MenuSfx::now_ms());
}
}  // namespace

bool sdl_audio_open(AudioOut& out, AudioQueue& q) {
    SDL_AudioSpec want{}, got{};
    want.freq = kAudioFrequency;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_callback;
    want.userdata = &q;
    out.dev = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
    if (out.dev && (got.freq != want.freq || got.format != want.format || got.channels != want.channels)) {
        std::fprintf(stderr, "[sdl] refusing mismatched audio format: want=%d/%u/%u got=%d/%u/%u\n",
                     want.freq, want.format, want.channels, got.freq, got.format, got.channels);
        SDL_CloseAudioDevice(out.dev);
        out.dev = 0;
    }
    const char* drv = SDL_GetCurrentAudioDriver();
    out.driver = drv ? drv : "?";
    return out.dev != 0;
}

void sdl_audio_close(AudioOut& out) {
    if (!out) return;
    SDL_CloseAudioDevice(out.dev);
    out.dev = 0;
}

uint32_t sdl_audio_count(const AudioOut& out, AudioQueue& q) {
    if (!out) return 0;
    SDL_LockAudioDevice(out.dev);
    const uint32_t count = q.count;
    SDL_UnlockAudioDevice(out.dev);
    return count;
}

bool sdl_audio_try_push(const AudioOut& out, AudioQueue& q, const int16_t* s, uint32_t frames) {
    bool pushed = false;
    SDL_LockAudioDevice(out.dev);
    if (kAudioCapacityFrames - q.count >= frames) {
        const uint32_t first = std::min(frames, kAudioCapacityFrames - q.write);
        std::memcpy(q.samples.data() + q.write * 2u, s, first * kAudioFrameBytes);
        if (first < frames)
            std::memcpy(q.samples.data(), s + first * 2u, (frames - first) * kAudioFrameBytes);
        q.write = (q.write + frames) % kAudioCapacityFrames;
        q.count += frames;
        blt2::sfx::g_game_audio.queued.store(q.count, std::memory_order_relaxed);   // [3.7 X-AKIS]
        pushed = true;
    }
    SDL_UnlockAudioDevice(out.dev);
    return pushed;
}

void sdl_audio_clear(const AudioOut& out, AudioQueue& q) {
    if (!out) return;
    SDL_LockAudioDevice(out.dev);
    q.read = q.write = q.count = 0;
    q.late.reset();   // [3.7 X-AKIS]
    q.fade_n = 0;
    SDL_UnlockAudioDevice(out.dev);
}

void sdl_audio_pause(const AudioOut& out, bool paused) {
    if (out) SDL_PauseAudioDevice(out.dev, paused ? 1 : 0);
}

// ── presentation ──────────────────────────────────────────────────────────
FullscreenMode parse_fullscreen(const std::string& s, bool* ok) {
    *ok = true;
    if (s == "off" || s == "0" || s == "no") return FullscreenMode::Off;
    if (s == "borderless" || s == "on" || s == "1" || s == "desktop") return FullscreenMode::Borderless;
    if (s == "exclusive") return FullscreenMode::Exclusive;
    *ok = false;
    return FullscreenMode::Off;
}

const char* fullscreen_name(FullscreenMode m) {
    switch (m) {
        case FullscreenMode::Borderless: return "borderless";
        case FullscreenMode::Exclusive: return "exclusive";
        default: return "off";
    }
}

namespace {
uint32_t fullscreen_flags(FullscreenMode m) {
    switch (m) {
        case FullscreenMode::Borderless: return SDL_WINDOW_FULLSCREEN_DESKTOP;
        case FullscreenMode::Exclusive: return static_cast<uint32_t>(SDL_WINDOW_FULLSCREEN);
        default: return 0;
    }
}
}  // namespace

bool sdl_present_create(Presenter& p, int instance, FullscreenMode fs) {
    SDL_SetHintWithPriority(SDL_HINT_RENDER_SCALE_QUALITY, "0", SDL_HINT_OVERRIDE);
    int x = SDL_WINDOWPOS_CENTERED, y = SDL_WINDOWPOS_CENTERED;
    if (const char* t = std::getenv("BLT2_WINDOW_TILE"); t && *t == '1') {
        x = 20 + (instance % 4) * (kScreenWidth * kWindowScale + 16);
        y = 40 + (instance / 4) * 60;
    }
    p.window = SDL_CreateWindow(BLT2_CLI_WINDOW_TITLE, x, y, kScreenWidth * kWindowScale,
                                kScreenHeight * 2 * kWindowScale,
                                SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!p.window) {
        std::fprintf(stderr, "[sdl] window failed: %s\n", SDL_GetError());
        return false;
    }
    p.renderer = SDL_CreateRenderer(p.window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE);
    if (!p.renderer) p.renderer = SDL_CreateRenderer(p.window, -1, SDL_RENDERER_SOFTWARE);
    if (!p.renderer) {
        std::fprintf(stderr, "[sdl] renderer failed: %s\n", SDL_GetError());
        sdl_present_destroy(p);
        return false;
    }
    SDL_RendererInfo info{};
    if (SDL_GetRendererInfo(p.renderer, &info) == 0)
        std::fprintf(stderr, "[sdl] render driver: %s\n", info.name ? info.name : "?");
    SDL_RenderSetLogicalSize(p.renderer, kScreenWidth, kScreenHeight * 2);
    SDL_RenderSetIntegerScale(p.renderer, SDL_TRUE);
    for (auto& t : p.tex) {
        t = SDL_CreateTexture(p.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kScreenWidth,
                              kScreenHeight);
        if (!t) {
            std::fprintf(stderr, "[sdl] texture failed: %s\n", SDL_GetError());
            sdl_present_destroy(p);
            return false;
        }
        SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    }
    p.window_id = SDL_GetWindowID(p.window);
    p.fullscreen = fs;
    if (fs != FullscreenMode::Off && SDL_SetWindowFullscreen(p.window, fullscreen_flags(fs)) != 0) {
        std::fprintf(stderr, "[sdl] fullscreen (%s) failed: %s\n", fullscreen_name(fs), SDL_GetError());
        sdl_present_destroy(p);
        return false;
    }
    return true;
}

void sdl_present_destroy(Presenter& p) {
    for (auto& t : p.tex) {
        if (t) SDL_DestroyTexture(t);
        t = nullptr;
    }
    if (p.renderer) SDL_DestroyRenderer(p.renderer);
    p.renderer = nullptr;
    if (p.window) SDL_DestroyWindow(p.window);
    p.window = nullptr;
}

void sdl_present_frame(Presenter& p, const uint32_t* top, const uint32_t* bottom) {
    if (!p) return;
    if (top) SDL_UpdateTexture(p.tex[0], nullptr, top, kScreenWidth * sizeof(uint32_t));
    if (bottom) SDL_UpdateTexture(p.tex[1], nullptr, bottom, kScreenWidth * sizeof(uint32_t));
    SDL_SetRenderDrawColor(p.renderer, 20, 20, 20, 255);
    SDL_RenderClear(p.renderer);
    const SDL_Rect top_rect{0, 0, kScreenWidth, kScreenHeight};
    const SDL_Rect bottom_rect{0, kScreenHeight, kScreenWidth, kScreenHeight};
    SDL_RenderCopy(p.renderer, p.tex[0], nullptr, &top_rect);
    SDL_RenderCopy(p.renderer, p.tex[1], nullptr, &bottom_rect);
    SDL_RenderPresent(p.renderer);
}

bool sdl_present_toggle_fullscreen(Presenter& p) {
    if (!p) return false;
    const FullscreenMode next = p.fullscreen == FullscreenMode::Off ? FullscreenMode::Borderless : FullscreenMode::Off;
    if (SDL_SetWindowFullscreen(p.window, fullscreen_flags(next)) != 0) {
        std::fprintf(stderr, "[sdl] fullscreen toggle failed: %s\n", SDL_GetError());
        return false;
    }
    p.fullscreen = next;
    std::fprintf(stderr, "[sdl] fullscreen %s\n", fullscreen_name(next));
    return true;
}

// ── input maps ───────────────────────────────────────────────────────────
namespace {
struct KeyMapEntry {
    const char* action;
    SDL_Scancode scancode;
    uint16_t bit;
};
bool s_keymap_initialized = false;

struct P1PadConfig {
    std::array<int, 12> btn{{
        SDL_CONTROLLER_BUTTON_B,             // DS A  (Switch east A)
        SDL_CONTROLLER_BUTTON_A,             // DS B  (Switch south B)
        SDL_CONTROLLER_BUTTON_BACK,          // DS Select (-)
        SDL_CONTROLLER_BUTTON_START,         // DS Start (+)
        SDL_CONTROLLER_BUTTON_DPAD_RIGHT,    // DS Right
        SDL_CONTROLLER_BUTTON_DPAD_LEFT,     // DS Left
        SDL_CONTROLLER_BUTTON_DPAD_UP,       // DS Up
        SDL_CONTROLLER_BUTTON_DPAD_DOWN,     // DS Down
        SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, // DS R
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER,  // DS L
        SDL_CONTROLLER_BUTTON_Y,             // DS X  (Switch north X)
        SDL_CONTROLLER_BUTTON_X,             // DS Y  (Switch west Y)
    }};
    int move_mode = 0; // 0:Both, 1:DpadOnly, 2:StickOnly
};

P1PadConfig load_p1_pad_config() {
    P1PadConfig cfg{};
    const char* env = std::getenv("BLT2_P1_PAD_MAP");
    if (!env || !*env) {
        return cfg;
    }
    int vals[13]{};
    const int n = std::sscanf(
        env, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
        &vals[0], &vals[1], &vals[2], &vals[3],
        &vals[4], &vals[5], &vals[6], &vals[7],
        &vals[8], &vals[9], &vals[10], &vals[11], &vals[12]);
    if (n >= 12) {
        for (int i = 0; i < 12; ++i) {
            cfg.btn[static_cast<size_t>(i)] = vals[i];
        }
        if (n >= 13) {
            cfg.move_mode = vals[12];
        }
    }
    return cfg;
}
}  // namespace

void sdl_keymap_reload() { s_keymap_initialized = false; }

void sdl_audio_queue_reset(AudioQueue& q) {
    q.read = q.write = q.count = 0;
    q.late.reset();   // [3.7 X-AKIS]
    q.fade_n = 0;
    blt2::sfx::g_game_audio.queued.store(0);
    q.underruns.store(0);
    q.started.store(false);
    q.mute = false;
    q.gain_q15.store(blt2::session::kGainUnity);
    q.cb_count.store(0);   // [mac-ses]
    q.test_dead.store(false);
}

uint16_t sdl_key_bit(SDL_Scancode key) {
    static const KeyMapEntry s_default[] = {
        {"A", SDL_SCANCODE_Z, 1u << 0},          {"B", SDL_SCANCODE_X, 1u << 1},
        {"SELECT", SDL_SCANCODE_BACKSPACE, 1u << 2}, {"START", SDL_SCANCODE_RETURN, 1u << 3},
        {"RIGHT", SDL_SCANCODE_RIGHT, 1u << 4},  {"LEFT", SDL_SCANCODE_LEFT, 1u << 5},
        {"UP", SDL_SCANCODE_UP, 1u << 6},        {"DOWN", SDL_SCANCODE_DOWN, 1u << 7},
        {"R", SDL_SCANCODE_W, 1u << 8},          {"L", SDL_SCANCODE_Q, 1u << 9},
        {"X", SDL_SCANCODE_S, 1u << 10},         {"Y", SDL_SCANCODE_A, 1u << 11},
    };
    static KeyMapEntry s_map[12];
    if (!s_keymap_initialized) {
        s_keymap_initialized = true;
        for (int i = 0; i < 12; ++i) s_map[i] = s_default[i];
        if (const char* env_map = std::getenv("NDS_KEYMAP")) {
            std::string raw(env_map);
            std::size_t pos = 0;
            while (pos < raw.size()) {
                std::size_t comma = raw.find(',', pos);
                if (comma == std::string::npos) comma = raw.size();
                const std::string pair = raw.substr(pos, comma - pos);
                const std::size_t eq = pair.find('=');
                if (eq != std::string::npos) {
                    const std::string act = pair.substr(0, eq);
                    const std::string kname = pair.substr(eq + 1);
                    const SDL_Scancode sc = SDL_GetScancodeFromName(kname.c_str());
                    if (sc != SDL_SCANCODE_UNKNOWN) {
                        for (auto& entry : s_map) {
                            if (act == entry.action) {
                                entry.scancode = sc;
                                break;
                            }
                        }
                    }
                }
                pos = comma + 1;
            }
        }
    }
    uint16_t mask = 0;
    for (const auto& entry : s_map)
        if (entry.scancode == key) mask |= entry.bit;
    return mask;
}

uint16_t sdl_controller_bit(SDL_GameControllerButton button) {
    const P1PadConfig cfg = load_p1_pad_config();
    uint16_t mask = 0u;
    for (size_t bit = 0; bit < cfg.btn.size(); ++bit) {
        // Movement bits are 4..7 (Right, Left, Up, Down). Skip D-pad if StickOnly (2).
        if (bit >= 4 && bit <= 7 && cfg.move_mode == 2) {
            continue;
        }
        if (cfg.btn[bit] >= 0 && static_cast<SDL_GameControllerButton>(cfg.btn[bit]) == button) {
            mask |= static_cast<uint16_t>(1u << bit);
        }
    }
    return mask;
}

// [PARTY-MOB] as session/sdl_io.cpp (CORE-35: the NRO did not link without it); the Switch has no on-screen touch
// controller, so this is false for every pad it opens
bool sdl_is_touch_pad(SDL_GameController* c) {
    const char* n = c ? SDL_JoystickName(SDL_GameControllerGetJoystick(c)) : nullptr;
    return n && std::strcmp(n, kTouchPadName) == 0;
}

SDL_GameController* sdl_open_first_controller() {
    for (int index = 0; index < SDL_NumJoysticks(); ++index) {
        if (!SDL_IsGameController(index)) continue;
        if (SDL_GameController* c = SDL_GameControllerOpen(index)) {
            std::fprintf(stderr, "[sdl] Player 1 controller: %s\n", SDL_GameControllerName(c));
            return c;
        }
    }
    return nullptr;
}
