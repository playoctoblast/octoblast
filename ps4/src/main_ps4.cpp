// ps4/src/main_ps4.cpp -- PS4-8: the PS4 main program of the real app (replaces PS4-6's stub main; docs/v35/PS4-8.md).
//
// Adapted from the Switch host (app20/host/switch/main_switch.cpp, its soft-renderer SDL_Renderer path) without libnx and
// without the Switch-only features (clock and GPU policy, LDN, inline keyboard). [3.6 UC-ANA-PROGRAM] What every main
// program does the same way (the AppConfig identity fill, the session requests, settings and events) is host/common/. What it does:
//   * the real U3 UI (app20/ui), AppMachine (app20/app) and EngineSession (app20/session) in ONE main loop, as the Switch:
//     events -> session step -> app tick -> draw (two DS screens + the ImGui UI) -> present -> after_present;
//   * drawing through the path PS4-5 chose on the console (docs/v35/PS4-5.md addendum: GL path GO at 1080p): PacBrew SDL
//     2.0.18's opengles2 renderer on the system Piglet, configuration "sample-1080" (a real 1920x1080 surface), swap interval
//     0 (interval 1 blocks forever on this console, KONSOL-PS4-S5), ImGui through imgui_impl_sdlrenderer2;
//   * pacing: never the display. The session paces itself (audio-led for one device, the frame timer in rooms: the same
//     code as every platform, session/emu_session.cpp drain_audio / net_pace_frame), BLT2_LATE_CATCHUP = 1.25 as the Switch
//     (plan V31_PS4_PLAN.md 5.1); round 8: our SDL copy's audio meter (ps4/src/sdl_ps4_meter.c: its own resampler, ticks
//     on the session's queue polls) makes the audio-led starts even, and the present pacer (ps4/src/pace_rules.h) presents
//     each frame of a single-player or party match on a smoothed 16.7 ms lattice (present_hold);
//   * audio: the session's SDL audio device = SDL's PS4 audio driver (sceAudioOut MAIN port, SYSTEM user); our SDL copy
//     carries ps4/patches/sdl_ps4audio_patch.py (no NULL-buffer wait, 0 dB volume set at open: the console runs of
//     KONSOL-PS4-S7 heard the direct MAIN port but not SDL's own path);
//   * threads: the emulation (this main thread) and the two soft-2D workers float over the process's cores as in the
//     PS4-JIT GO bench (OCTT00021/22: placement off) and the PS4-5 probe; nothing is pinned (docs/v35/PS4-8.md 2.3);
//   * input (3.5 PS4-9, docs/v35/PS4-9.md): the DualShock 4 as an SDL game controller with OUR mapping (ps4/src/ps4_pad.h; always
//     added before a pad opens): D-pad / left stick move, circle = SDL "b" = CONFIRM and cross = SDL "a" = BACK in every menu (owner ruling 268, 1 Dec 2026; the DS keys by position: A = circle, B = cross), OPTIONS = START, the touch-pad CLICK
//     (a button; its surface is not used) = the Switch's "-": held 0.6 s it opens the Tab menu in a match and the quit card on Ana
//     ekran; the right stick moves the stylus point on the lower DS screen and R2 touches there (the Switch's docked stylus, ZR there),
//     with its cursor; on the Parti board, in a room with local players and in a Parti Modu match only pad 1 drives the menus;
//   * data folder: BLT2_CONFIG_DIR = the channel's folder (ps4/pkg/channels.txt); the Kurulum's fixed files are mapped into
//     it by ps4/src/path_map.c (the console never reads "sdmc:"); stderr goes to <data>/app20.log;
//   * the TEST-only unattended measurement of ps4_auto.h when <data>/ps4_auto.cfg exists.
// The system keyboard (3.5 PS4-KLAVYE): libSceImeDialog on every text field, polled per frame (ps4/src/ps4_ime.h).
// Rooms (3.5 PS4-10, docs/v35/PS4-10.md): the lobby client, LAN discovery and the relay link are the shared code (no PS4 socket code
// is new: the OpenOrbis headers carry FreeBSD's numbers, ps4/include/ps4_compat.h the rest); the PS4 HOSTS LAN rooms with the in-process
// LAN server (ps4/src/ps4_net_host.h: app20/lansrv through the Switch's lan_host_switch) and creates internet rooms on the relay
// (console_inet_host), both on by default as on the Switch. Voice chat (3.5 PS4-11): the Switch's voice host over ps4_voice_dev.
// PS4-9 added: the crash log (ps4/src/ps4_crash.h: crash.log, the run marker, its pick-up at the next start), the flush before every
// temporary-file rename and the timing of each write (ps4/src/ps4_safe_io.h, through path_map.c), the save-time log line, the pad (above),
// the guest MAC line, and an orderly, watched exit (K1).
// [3.7 Y-PS4IZLE] (docs/v37/Y-PS4IZLE.md) the spectate family: the app gets the spectator link (session::spectator_link_start, the
// desktop's and the Switch's shared path) through the Switch's memory guard (host/switch/spect_switch.h), so "İzle", "Oyuna dön",
// "Katıl" / "Yerine geç" (the round-start state, durum_join) and Tekrarlar > Sunucu work as on the Switch. The menu sounds: the shared
// feed (host/common/menu_sfx_feed.h) every frame; outside a session the host's own small SDL device (sfx/menu_sfx_sdl.h, opened on the
// first sound) carries them, closed before a session opens the game's device (whose callback then carries them, session/sdl_io.cpp);
// it asks the game device's grain, so the patched SDL driver hands it the ONE kept console port (ps4/src/ps4_menu_sfx.h).
// [3.7 Y-PS4FILTRE2] (docs/v37/Y-PS4FILTRE2.md) Ayarlar > Ekran "Görüntü filtresi": Standart, xBRZ (the CPU on 2 worker threads in parallel
// with the next game step: one frame of display latency) and CRT (a multiply texture), with the 3 s check and the 59.5 FPS watchdog
// of the other platforms (ps4/src/ps4_filter_host.h, ps4_filter.h); HQx after its console measurement.
// The same file builds for the Mac (host desk check, PS4_HOST_CHECK): SDL's own Mac drivers, the data folder from
// BLT2_PS4_HOST_DATA; the console-only calls are behind __ORBIS__.
#include <SDL.h>

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"

#include "GPU_Soft.h"   // melonDS::SetDefaultSoft2DThreads (core patch wp2 0005)

#include "app/app_api.h"
#include "app/net_sock.h"   // [3.7 Q-CILA1 PS4-MASKE] LanIf
#include "host/common/app_config_fill.h"   // [3.6 UC-ANA-PROGRAM] the main programs' shared layer
#include "host/common/analysis_runner.h"   // [3.7 P-ANALIZ]
#include "host/common/session_starter.h"   // [3.7 X-KONSOL H-128]
#include "session/emu_thread_prio.h"
#include "host/common/pace_meter.h"   // [3.7 X-AKIS]
#include "host/common/p1_pad_map.h"   // [3.7 T-CILASON 1]
#include "host/common/session_control.h"
#include "host/common/turbo_input.h"   // [3.6 TURBO-BOMBA]
#include "app/matris_keys.h"   // [3.5 KUCUK-2]
#include "app/sonan_keys.h"    // [3.6 D-SAHIP-CEVAP DAR-2]
#include "session/net_late.h"   // [3.5 KUCUK-2] cushion_max_setting
#include "blt2_static_identity.h"
#include "ps4_auto.h"
#include "ps4_channel.h"
#include "ps4_ime.h"   // [3.5 PS4-KLAVYE]
#include "evt_zone_ps4.h"   // [3.5 EVT-2] the console's time zone for the event calendar
#include "device_lang_ps4.h"   // [3.7 S-DIL] the console's language for the first start
#include "host/common/device_language.h"   // [3.7 S-DIL] the desk twin's (SDL)
#include "session/session_api.h"
#include "ui/stick_nav.h"
#include "ui/ui.h"
#include "ui/widgets.h"   // [3.5 PS4-KLAVYE] text_field_max_chars
#include "host/switch/docked_stylus.h"   // [3.5 PS4-9] the right-stick stylus (the Switch's: portable, no libnx)
#include "host/switch/host_small.h"      // [3.5 PS4-9] chord_counts (a "-" hold counts on the screen it started on)
#include "host/switch/stylus_cursor.h"   // [3.5 PS4-9] the stylus cursor's look
#include "host/switch/swparty.h"         // [3.5 PS4-9] "only P1 drives the menus" (MenuPads, nav_pads, pad_drives_menus)
#include "session/save_file.h"           // [3.5 PS4-9] blt2_save_pending / blt2_save_writes for the save-time log line
#include "app/perf_line.h"           // [3.6 DURUM-CIHAZ] the [perf] lines' memory reader
#include "host/common/mem_probe.h"       // [3.6 DURUM-CIHAZ] the desk twin's reader (the console has its own below)
#include "ps4_crash.h"                   // [3.5 PS4-9]
#include "ps4_pad.h"                     // [3.5 PS4-9]
#include "ps4_padwatch.h"                // [3.5 PS4-KOL] controllers that come, go and return; the login list watch
#include "ps4_safe_io.h"                 // [3.5 PS4-9]
#include "ps4_net_host.h"                // [3.5 PS4-10] LAN / internet hosting
#include "ps4_room_meter.h"              // [3.5 PS4-10] the DUR-4 numbers of every room match (ps4_host.log)
#include "host/switch/switch_buttons.h"   // [3.5 PS4-11] button roles (what a push-to-talk button may be)
#include "host/switch/voice_host_switch.h"   // [3.5 PS4-11] the Switch's voice host, compiled unchanged (devices: ps4_voice_dev.h)
#include "host/switch/spect_switch.h"        // [3.7 Y-PS4IZLE] the spectator link through the Switch's backlog guard (SEY-10)
#include "host/common/menu_sfx_feed.h"       // [3.7 Y-PS4IZLE] the menu sounds' shared feed (B1, UC-ANA-PROGRAM)
#include "sfx/menu_sfx_sdl.h"                // [3.7 Y-PS4IZLE] the menu sounds' own device outside a session
#include "ps4_menu_sfx.h"                    // [3.7 Y-PS4IZLE] when the PS4 opens that device, and its grain (the kept port)
#include "ps4_voice_dev.h"               // [3.5 PS4-11] sceAudioIn / sceAudioOut adapters
#include "session/voice_mix_hook.h"         // [3.5 PS4-11] g_voice_mix.calls (the desk twin's `voice` verb)
#include "ps4_voice_knobs.h"             // [3.5 PS4-11] TEST-channel words, controller labels
#include "ps4_draw.h"                    // [3.5 PS4-CIZIM] the ImGui draw (flush per 256 KiB, errors counted) and its log line
#include "ps4_filter_host.h"             // [3.7 Y-PS4FILTRE2] the display filters (xBRZ on the CPU, CRT overlay, the 59.5 FPS rule)
#ifndef __ORBIS__
#include "app/json.h"                     // [3.5 PS4-10] quote (the desk port's event lines)
#include "ps4_desk_port.h"               // [3.5 PS4-10] the desk twin's automation port (room gates; never in the eboot)
#include "ps4_voice_fake.h"              // [3.5 PS4-11] a fake sceAudioIn / sceAudioOut for the desk twin (never in the eboot)
#endif

#include <signal.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <cxxabi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <exception>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <sstream>
#include <thread>
#include <vector>

#ifdef __ORBIS__
#include <orbis/ImeDialog.h>   // [3.5 PS4-KLAVYE] only to check ps4_ime.h's layout (the calls are taken by name)
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>
#include <fcntl.h>
#include <cerrno>
// own prototype under the real symbol name (the toolchain header declares it as void f()); console-proven by SDL and PS4-5
extern "C" int32_t ps4m_sysmod_load_internal(uint32_t id) __asm__("sceSysmoduleLoadModuleInternal");
extern "C" void ps4_dns_set_net_ready(int ready);   // ps4/src/libc_dns.c: names resolve only after the NET module is up
extern "C" int ps4_thread_name_self(char* out, size_t n);   // ps4/src/ps4_threads.c: "oct<n>@<start routine>"
// round 8: our SDL copy's audio meter counters (ps4/src/sdl_ps4_meter.c SDL_PS4_AudioMeterRead); returns 1 = the meter ran
extern "C" int SDL_PS4_AudioMeterRead(Uint64* v, int n);
#ifdef __ORBIS__
// [3.5 PS4-SES-PORT] our SDL copy's game-device port counters (ps4/src/sdl_ps4_portkeep.c): opens, refused, closes, re-uses, keeps,
// the kept port, the last refusal's code
extern "C" int SDL_PS4_AudioPortStats(int32_t* v, int n);
#endif
#else
static int ps4_thread_name_self(char* out, size_t n) {
    std::snprintf(out, n, "host");
    return 0;
}
#endif

// [3.5 PS4-10] ps4_app.cmake passes both (CMake PS4_LAN_HOST / PS4_INET_HOST); a build without them hosts, as the Switch's default
#ifndef BLT2_PS4_LAN_HOST
#define BLT2_PS4_LAN_HOST 1
#endif
#ifndef BLT2_PS4_INET_HOST
#define BLT2_PS4_INET_HOST 1
#endif

using namespace blt2;

namespace {

int kWidth = 1920, kHeight = 1080;   // the console's 1080p surface (Piglet "sample-1080"); the host desk check may shrink it
constexpr float kMenuChordHoldSec = 0.60f;
constexpr double kBehindWaitS = 0.0005;          // round 8: a frame whose pacing wait was shorter is "behind" (pace_rules.h)

std::string g_data;            // the channel's data folder (console: BLT2_PS4_DATA_DIR)
ps4net::Knobs g_net;           // [3.5 PS4-10] who may host (main(), before the app and the UI exist)
ps4voice::Knobs g_voice;       // [3.5 PS4-11] voice chat knobs (main(), before the app exists)
#ifndef __ORBIS__
ps4voice::FakeSce g_fake_sce;  // [3.5 PS4-11] the desk twin's devices (output always, the microphone with the fakemic knob)
#endif
std::FILE* g_hostlog = nullptr;

double mono_now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// host log: <data>/ps4_host.log, and klog for the few lines that matter (never per frame: one klog line ~7 ms, PS4-1e)
void hlog(bool klog, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void hlog(bool klog, const char* fmt, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
#ifdef __ORBIS__
    if (klog) {
        sceKernelDebugOutText(0, "[octoblast] ");
        sceKernelDebugOutText(0, b);
        sceKernelDebugOutText(0, "\n");
    }
#else
    if (klog) std::fprintf(stdout, "%s\n", b);
#endif
    if (g_hostlog) {
        std::fprintf(g_hostlog, "%.3f %s\n", mono_now_s(), b);
        std::fflush(g_hostlog);
    }
}

// one line before and after each startup stage, to klog AND ps4_host.log, so a crash names its stage (PS4-8 round 1)
void stage(const char* name, const char* what) {
    blt2::ps4crash::set_stage(name);   // [3.5 PS4-9] crash.log names the last stage (the stage names are literals)
    hlog(true, "stage %s: %s", name, what);
}

// PS4-8 round 3 (docs/v35/PS4-8.md section 0c): the 0103 console run had no sound. The session (session/emu_session.cpp,
// MAC-SES) declared its device lost on an SDL_AUDIODEVICEREMOVED 545 times, about once a second, and reopened it a second
// later; every reopen cost one late frame (the pacing FAIL). SDL's PS4 audio driver has ONE fixed output port and no
// hot-plug (OnlyHasDefaultOutputDevice): in the 0103 ELF the only poster of that event, SDL_OpenedAudioDeviceDisconnected,
// is called only by the capture thread, the disk driver and SDL_RemoveAudioDevice (no caller). On this console a removed
// OUTPUT device is therefore never a real event, so this filter (it runs before every event watch, the session's included)
// drops it. It also logs the first 8 audio device events with the address that pushed them (ELF address = address -
// 0x400000), and the counts go to ps4_host.log when a session stops: the next console run says where the event came from.
// Platform code only (ps4/): the shared session is not edited (room identity input).
// Round 4: 0104 named the pusher: SDL_CaptureAudio, i.e. SDL had started its CAPTURE thread on the output device because
// SDL_CreateMutex damaged a register of open_audio_device (musl/libkernel pthread_mutexattr_t size; fixed in ps4_threads.c).
// The filter and its log lines stay as a guard: with the fix the next run must show no "audio event" line at all.
std::atomic<uint32_t> g_aev_removed{0}, g_aev_added{0}, g_aev_logged{0};

__attribute__((noinline)) uintptr_t pusher_of_event() {
    // called by the filter, which SDL_PushEvent calls: two saved-rbp links up is SDL_PushEvent's frame; its return slot is
    // the address in the function that pushed the event
    void** fp = static_cast<void**>(__builtin_frame_address(0));   // this function
    for (int up = 0; up < 2; ++up) {                                // -> the filter -> SDL_PushEvent
        if (!fp) return 0;
        void** next = static_cast<void**>(fp[0]);
        if (!next || next <= fp || reinterpret_cast<uintptr_t>(next) - reinterpret_cast<uintptr_t>(fp) > (1u << 20)) return 0;
        fp = next;
    }
    return reinterpret_cast<uintptr_t>(fp[1]);
}

__attribute__((noinline)) int SDLCALL ps4_event_filter(void*, SDL_Event* e) {
    if (e->type != SDL_AUDIODEVICEREMOVED && e->type != SDL_AUDIODEVICEADDED) return 1;
    const bool removed = e->type == SDL_AUDIODEVICEREMOVED;
    const bool output = e->adevice.iscapture == 0;
    (removed ? g_aev_removed : g_aev_added).fetch_add(1);
    if (g_aev_logged.fetch_add(1) < 8)
        hlog(true, "audio event %s which=%u capture=%d (pushed from %p, filter called from %p)%s", removed ? "REMOVED" : "ADDED",
             unsigned(e->adevice.which), int(e->adevice.iscapture), reinterpret_cast<void*>(pusher_of_event()),
             __builtin_return_address(0), removed && output ? ": dropped (one fixed output port, no hot-plug)" : "");
    return removed && output ? 0 : 1;
}

// PS4-8 round 4/5, TEST-only UI self-checks (K-FONT: the owner's TV picture of 0104 showed every glyph as a solid block).
// Cause: PacBrew's precompiled GLES2 shader for ABGR8888 textures is the solid shader; ImGui's font atlas is RGBA32 =
// ABGR8888 (ps4/patches/sdl_gles2_abgr_patch.py; ps4/tools/check_sdl_gles2.py decodes every binary on each build).
//  * texture_selfcheck: once at start, on the WINDOW back buffer (the path ImGui draws on): a 16x16 RGBA32 texture (left
//    half alpha 0, right half alpha 255, white: what the font atlas is made of) and the same pattern as ARGB8888 with
//    SDL_RenderCopy, and the RGBA32 one again with SDL_RenderGeometry and an orange vertex colour (ImGui's draw call: per
//    pixel alpha AND vertex colour). Read back, then the back buffer is cleared again. Correct: per case 128 coloured and 128
//    black pixels, wrong 0.
//    Round 5: the 0105 check drew into an ARGB8888 TARGET texture instead. SDL 2.0.18's SetCopyState then picks the
//    "formats match" shader TEXTURE_ABGR (= the solid binary) for an ARGB8888 source, so it reported FAIL for both formats
//    whatever the screen did. That variant stays as INFORMATION ("target variant"; expected "solid" on the console without
//    the shader compiler, sampled on the desktop); it is not part of the verdict (the app draws no render targets).
//  * screenshot_stats: once on Ana ekran, the whole frame is read back before the present and saved as home.bmp; the line
//    gives its distinct colours (anti-aliased text has many, solid blocks few) and the share of light pixels.
std::string renderer_formats(SDL_Renderer* r) {
    SDL_RendererInfo ri{};
    if (SDL_GetRendererInfo(r, &ri) != 0) return "?";
    std::string s;
    for (Uint32 i = 0; i < ri.num_texture_formats; ++i) {
        const char* n = SDL_GetPixelFormatName(ri.texture_formats[i]);
        s += (i ? "," : "") + std::string(n ? n + (std::strncmp(n, "SDL_PIXELFORMAT_", 16) == 0 ? 16 : 0) : "?");
    }
    char b[64];
    std::snprintf(b, sizeof b, "; max texture %dx%d", ri.max_texture_width, ri.max_texture_height);
    return s + b;
}

namespace selfcheck {
constexpr int N = 16;
struct Count { int col = 0, black = 0, wrong = 0; };
// one 16x16 cell of a read-back ARGB8888 image: left half must be black, right half the wanted colour (each channel +-0x30)
Count count_cell(const std::vector<uint32_t>& px, int stride, int cx, int cy, uint32_t want) {
    Count c;
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x) {
            const uint32_t v = px[size_t(cy + y) * stride + cx + x];
            bool is_col = true, is_black = true;
            for (int sh = 0; sh <= 16; sh += 8) {
                const int g = int((v >> sh) & 255), w = int((want >> sh) & 255);
                is_col = is_col && std::abs(g - w) <= 0x30;
                is_black = is_black && g <= 0x30;
            }
            c.col += is_col;
            c.black += is_black;
            c.wrong += x >= N / 2 ? !is_col : !is_black;
        }
    return c;
}
std::string fmt(const char* what, const Count& c) {
    char b[96];
    std::snprintf(b, sizeof b, "%s: coloured %d black %d wrong %d", what, c.col, c.black, c.wrong);
    return b;
}
}  // namespace selfcheck

std::string texture_selfcheck(SDL_Renderer* r) {
    using namespace selfcheck;
    std::vector<uint8_t> rgba(size_t(N) * N * 4);
    std::vector<uint32_t> argb(size_t(N) * N);
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x) {
            const uint8_t a = x < N / 2 ? 0 : 255;
            uint8_t* p = &rgba[(size_t(y) * N + x) * 4];
            p[0] = p[1] = p[2] = 255;   // SDL_PIXELFORMAT_RGBA32: bytes R, G, B, A (ImGui's atlas: white, coverage in A)
            p[3] = a;
            argb[size_t(y) * N + x] = (uint32_t(a) << 24) | 0xFFFFFFu;
        }
    SDL_Texture* ta = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    SDL_Texture* tb = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, N, N);
    if (!ta || !tb) {
        const std::string out = std::string("uicheck texture: SKIP (source texture: ") + SDL_GetError() + ")";
        if (ta) SDL_DestroyTexture(ta);
        if (tb) SDL_DestroyTexture(tb);
        return out + "; renderer formats " + renderer_formats(r);
    }
    SDL_UpdateTexture(ta, nullptr, rgba.data(), N * 4);
    SDL_UpdateTexture(tb, nullptr, argb.data(), N * 4);
    SDL_SetTextureBlendMode(ta, SDL_BLENDMODE_BLEND);
    SDL_SetTextureBlendMode(tb, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(ta, SDL_ScaleModeLinear);   // the call that crashed 0105 (wrapper texture), as ImGui makes it
    SDL_SetTextureScaleMode(tb, SDL_ScaleModeNearest);
    const SDL_Rect da{0, 0, N, N}, db{N, 0, N, N};
    constexpr uint32_t kOrange = 0xFF8000u;
    auto draw = [&](void) {
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        SDL_RenderCopy(r, ta, nullptr, &da);
        SDL_RenderCopy(r, tb, nullptr, &db);
        // ImGui's path: SDL_RenderGeometry(Raw) with per-vertex colour over the RGBA32 texture, at (0, N)
        const SDL_Color oc{255, 128, 0, 255};
        const float x0 = 0, y0 = float(N), x1 = float(N), y1 = float(2 * N);
        const SDL_Vertex v[4] = {{{x0, y0}, oc, {0, 0}}, {{x1, y0}, oc, {1, 0}}, {{x1, y1}, oc, {1, 1}}, {{x0, y1}, oc, {0, 1}}};
        const int idx[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(r, ta, v, 4, idx, 6);
    };
    // 1. the verdict: the window back buffer
    std::string out;
    SDL_Texture* prev = SDL_GetRenderTarget(r);
    SDL_SetRenderTarget(r, nullptr);
    draw();
    std::vector<uint32_t> px(size_t(2 * N) * 2 * N, 0x12345678u);
    const SDL_Rect rd{0, 0, 2 * N, 2 * N};
    const int rr = SDL_RenderReadPixels(r, &rd, SDL_PIXELFORMAT_ARGB8888, px.data(), 2 * N * 4);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);   // the check is never presented
    if (rr != 0) {
        out = std::string("uicheck texture: SKIP (window read back: ") + SDL_GetError() + ")";
    } else {
        const Count c0 = count_cell(px, 2 * N, 0, 0, 0xFFFFFFu), c1 = count_cell(px, 2 * N, N, 0, 0xFFFFFFu),
                    c2 = count_cell(px, 2 * N, 0, N, kOrange);
        const bool ok = c0.wrong == 0 && c1.wrong == 0 && c2.wrong == 0;
        out = std::string("uicheck texture: ") +
              (ok ? "OK" : c0.wrong || c2.wrong ? "FAIL (RGBA32 alpha not sampled on the window: K-FONT)" : "FAIL") +
              "; window: " + fmt("RGBA32 copy", c0) + "; " + fmt("ARGB8888 copy", c1) + "; " +
              fmt("RGBA32 geometry, orange vertex colour", c2) + " (want coloured 128 black 128 wrong 0 each)";
    }
    // 2. information only: the 0105 variant (into an ARGB8888 target texture; "formats match" picks TEXTURE_ABGR)
    if (SDL_Texture* tgt = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 2 * N, 2 * N)) {
        if (SDL_SetRenderTarget(r, tgt) == 0) {
            draw();
            std::vector<uint32_t> tp(size_t(2 * N) * 2 * N, 0x12345678u);
            const int tr = SDL_RenderReadPixels(r, nullptr, SDL_PIXELFORMAT_ARGB8888, tp.data(), 2 * N * 4);
            if (tr == 0) {
                const Count t1 = count_cell(tp, 2 * N, N, 0, 0xFFFFFFu);
                out += std::string("; target variant (info, not the verdict): ARGB8888 into an ARGB8888 target ") +
                       (t1.wrong == 0 ? "sampled" : t1.col == N * N ? "solid (TEXTURE_ABGR binary)" : "other") + " (" +
                       fmt("ARGB8888 copy", t1) + ")";
            } else {
                out += std::string("; target variant: read back failed: ") + SDL_GetError();
            }
        }
        SDL_SetRenderTarget(r, prev);
        SDL_DestroyTexture(tgt);
    } else {
        SDL_SetRenderTarget(r, prev);
    }
    SDL_DestroyTexture(ta);
    SDL_DestroyTexture(tb);
    return out + "; renderer formats " + renderer_formats(r);
}

// the ImGui textures (1.92 creates and grows them through the backend): size and whether the backend got a texture
std::string imgui_texture_list() {
    std::string s;
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {
        char b[96];
        std::snprintf(b, sizeof b, "%s#%d %dx%d %s", s.empty() ? "" : ", ", t->UniqueID, t->Width, t->Height,
                      t->Status == ImTextureStatus_OK ? (t->GetTexID() != ImTextureID_Invalid ? "ok" : "ok but NO texture") :
                      t->Status == ImTextureStatus_Destroyed ? "destroyed" : "pending");
        s += b;
    }
    return s.empty() ? "none" : s;
}

std::string screenshot_stats(SDL_Renderer* r, const std::string& bmp_path) {
    int w = 0, h = 0;
    if (SDL_GetRendererOutputSize(r, &w, &h) != 0 || w <= 0 || h <= 0) return std::string("uicheck screen: SKIP (") + SDL_GetError() + ")";
    std::vector<uint32_t> px(size_t(w) * h);
    const double t0 = mono_now_s();
    if (SDL_RenderReadPixels(r, nullptr, SDL_PIXELFORMAT_ARGB8888, px.data(), w * 4) != 0)
        return std::string("uicheck screen: SKIP (read back: ") + SDL_GetError() + ")";
    const double t1 = mono_now_s();
    std::vector<uint32_t> sorted(px.size());
    size_t light = 0;
    for (size_t i = 0; i < px.size(); ++i) {
        const uint32_t v = px[i] & 0xFFFFFFu;
        sorted[i] = v;
        if (std::min({(v >> 16) & 255u, (v >> 8) & 255u, v & 255u}) >= 200u) ++light;
    }
    std::sort(sorted.begin(), sorted.end());
    const size_t distinct = size_t(std::unique(sorted.begin(), sorted.end()) - sorted.begin());
    std::string saved = "not saved";
    if (SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(px.data(), w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888)) {
        // a plain 24-bit BMP (a 32-bit one gets SDL's V4 header with alpha, which some viewers refuse)
        if (SDL_Surface* s24 = SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_BGR24, 0)) {
            saved = SDL_SaveBMP(s24, bmp_path.c_str()) == 0 ? "saved " + bmp_path : std::string("save failed: ") + SDL_GetError();
            SDL_FreeSurface(s24);
        }
        SDL_FreeSurface(s);
    }
    char b[256];
    std::snprintf(b, sizeof b, "uicheck screen (Ana ekran, %dx%d, read back %.1f ms): distinct colours %zu, light pixels %.3f %%; ",
                  w, h, (t1 - t0) * 1e3, distinct, 100.0 * double(light) / double(px.size()));
    return b + saved + "; imgui textures " + imgui_texture_list();
}

// [3.5 PS4-9] the crash log's place and this run's marker (ps4/src/ps4_crash.h); set in main()
blt2::ps4crash::Names g_crash_names;
bool g_run_marker_on = false;
std::atomic<bool> g_exit_done{false};

// Fatal-error hooks (PS4-8 round 2: the 0102 abort was an uncaught exception on an unnamed thread; only app20.log had the
// text). Both write the thread name, and the terminate hook the exception's type and what(), to klog AND ps4_host.log (and
// stderr = app20.log) before the process dies the same way as before (abort -> SIGABRT -> the kernel's crash report).
[[noreturn]] void on_terminate() {
    char tn[32];
    ps4_thread_name_self(tn, sizeof tn);
    std::string type = "none (std::terminate without an active exception)", what = "-";
    if (std::exception_ptr ep = std::current_exception()) {
        if (const std::type_info* ti = abi::__cxa_current_exception_type()) {
            int st = -1;
            char* dm = abi::__cxa_demangle(ti->name(), nullptr, nullptr, &st);
            type = st == 0 && dm ? dm : ti->name();
            std::free(dm);
        }
        try {
            std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            what = e.what();
        } catch (...) {
            what = "(not a std::exception)";
        }
    }
    hlog(true, "FATAL std::terminate on thread '%s': uncaught exception of type %s: %s", tn, type.c_str(), what.c_str());
    {   // [3.5 PS4-9] one line in crash.log too (the first record of a dying process wins: the abort below adds none)
        const std::string d = type + ": " + what;
        blt2::ps4crash::Record r;
        r.kind = "terminate";
        r.detail = d.c_str();
        r.thread = tn;
        blt2::ps4crash::write_now(r);
    }
    std::fprintf(stderr, "[blt2][ps4] FATAL std::terminate on thread '%s': %s: %s\n", tn, type.c_str(), what.c_str());
    std::fflush(stderr);
    std::abort();
}

// SIGABRT (abort(): a failed assert, std::terminate, or a library): one line, then the default action, so the kernel's
// report (exception 0xa002031a, the thread's name) follows as before. The signal is blocked inside its handler, so the
// raise() below is delivered with SIG_DFL right after the return.
extern "C" void on_sigabrt(int) {
    char tn[32], b[192];
    ps4_thread_name_self(tn, sizeof tn);
    const int n = std::snprintf(b, sizeof b, "FATAL SIGABRT on thread '%s' (a std::terminate line above names the exception; "
                                             "an assert writes to app20.log)\n", tn);
    const size_t len = n > 0 ? std::min(size_t(n), sizeof b - 1) : 0;
#ifdef __ORBIS__
    sceKernelDebugOutText(0, "[octoblast] ");
    sceKernelDebugOutText(0, b);
#endif
    if (g_hostlog) (void)!::write(fileno(g_hostlog), b, len);
    (void)!::write(2, b, len);
    {   // [3.5 PS4-9] crash.log (async-signal-safe; dropped when std::terminate has written its record already)
        blt2::ps4crash::Record r;
        r.kind = "sigabrt";
        r.sig = 6;
        r.thread = tn;
        blt2::ps4crash::write_now(r);
    }
    signal(SIGABRT, SIG_DFL);
    raise(SIGABRT);
}

bool g_sdl_up = false;   // SDL_Init passed: SDL's PS4_LoadModules loaded SYSTEM_SERVICE, USER_SERVICE, PAD, AUDIOOUT

#ifdef __ORBIS__
// The process starts with libkernel, libkernel_sys, libSceLibcInternal and libSceSysmodule only (the module list of the
// 15 Nov crash report). Every other library in the eboot's NEEDED list must be loaded before its first call, or the call
// traps (PRX_NOT_RESOLVED_FUNCTION): the 0101 package called sceNetInit with libSceNet not loaded. SDL loads its own four
// (above) and Piglet; this file loads NET. Functions are taken with sceKernelDlsym from the loaded module (the PS4-1e/1f
// method, console-proven), so startup never calls through an import whose module is missing.
constexpr uint32_t kSysmodNet = 0x8000001Cu;             // ORBIS_SYSMODULE_INTERNAL_NET (libSceNet)
constexpr uint32_t kSysmodSystemService = 0x80000010u;   // ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE

// handle of the loaded module whose name is <base> followed by '.' or the end ("libSceNet" never matches libSceNetCtl)
int32_t mod_handle(const char* base, std::string* found) {
    OrbisKernelModule h[256];
    size_t cnt = 0;
    std::memset(h, 0, sizeof h);
    if (sceKernelGetModuleList(h, 256, &cnt) != 0) return -1;
    const size_t bl = std::strlen(base);
    for (size_t i = 0; i < cnt && i < 256; ++i) {
        OrbisKernelModuleInfo mi;
        std::memset(&mi, 0, sizeof mi);
        mi.size = sizeof mi;
        if (sceKernelGetModuleInfo(h[i], &mi) != 0) continue;
        if (std::strncmp(mi.name, base, bl) == 0 && (mi.name[bl] == '.' || mi.name[bl] == 0)) {
            if (found) *found = mi.name;
            return int32_t(h[i]);
        }
    }
    return -1;
}

void* mod_sym(int32_t mod, const char* name) {
    void* p = nullptr;
    if (mod < 0 || sceKernelDlsym(mod, name, &p) != 0) return nullptr;
    return p;
}

// [3.6 DURUM-CIHAZ] the [perf] lines' memory (app/perf_line.h): the process's peak resident set from libkernel's
// getrusage, taken by name from the loaded module (no new import, the dup2 method; not proven on 9.00 yet: a console
// without it logs "peak_mb=?"). FreeBSD's struct rusage: two struct timeval (16 bytes each), then long ru_maxrss in KiB.
// The current resident size has no cheap source here: rss_mb stays "?".
bool ps4_mem_read(uint64_t* now_bytes, uint64_t* peak_bytes) {
    *now_bytes = 0;
    *peak_bytes = 0;
    using GetRusage = int (*)(int who, void* usage);
    static std::atomic<GetRusage> fn{nullptr};
    static std::atomic<int> tried{0};
    GetRusage f = fn.load();
    if (f == nullptr && tried.exchange(1) == 0) {
        for (const char* m : {"libkernel", "libkernel_sys"}) {
            if ((f = reinterpret_cast<GetRusage>(mod_sym(mod_handle(m, nullptr), "getrusage"))) != nullptr) break;
        }
        fn.store(f);
    }
    if (f == nullptr) return false;
    alignas(8) unsigned char ru[512];   // larger than FreeBSD's struct rusage (144 bytes)
    std::memset(ru, 0, sizeof ru);
    if (f(0 /* RUSAGE_SELF */, ru) != 0) return false;
    long maxrss_kb = 0;
    std::memcpy(&maxrss_kb, ru + 32, sizeof maxrss_kb);
    if (maxrss_kb <= 0) return false;
    *peak_bytes = uint64_t(maxrss_kb) * 1024u;
    return true;
}

// [3.5 EVT-2] the console's time zone for the event calendar: the two system parameters (TIME_ZONE 4, SUMMERTIME 5) by name from the
// loaded libSceSystemService, no new import (src/evt_zone_ps4.h says what they mean and what is still unproven). false = no zone: the
// calendar's screens then read UTC and say so, as before.
bool read_system_zone(app::evt::OffsetFn* out, std::string* line) {
    using ParamGetInt = int32_t (*)(int32_t id, int32_t* value);
    const int32_t h = mod_handle("libSceSystemService", nullptr);
    ParamGetInt f = reinterpret_cast<ParamGetInt>(mod_sym(h, "sceSystemServiceParamGetInt"));
    if (f == nullptr) {
        if (line) *line = "[blt2][ps4] evt zone: sceSystemServiceParamGetInt not found in libSceSystemService: times read UTC and say so";
        return false;
    }
    int32_t tz = 0, sm = 0;
    const int32_t rtz = f(4 /* ORBIS_SYSTEM_SERVICE_PARAM_ID_TIME_ZONE */, &tz);
    const int32_t rsm = f(5 /* ORBIS_SYSTEM_SERVICE_PARAM_ID_SUMMERTIME */, &sm);
    if (!ps4evt::zone_from_params(rtz, tz, rsm, sm, nullptr, line)) return false;   // the log line says what the first read gave
    // the zone itself asks again every minute (a changed console setting shows without a restart)
    if (out) *out = app::evt::cached_zone(ps4evt::raw_from_get([f](int32_t id, int32_t* v) { return f(id, v) == 0; }));
    return true;
}

// [3.7 S-DIL] the console's language for the very first start (src/device_lang_ps4.h), read the same way. "" = no answer (English).
std::string read_system_language(std::string* line) {
    static_assert(ps4lang::kParamLang == ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG && ps4lang::kLangTurkish == ORBIS_SYSTEM_PARAM_LANG_TURKISH);
    using ParamGetInt = int32_t (*)(int32_t id, int32_t* value);
    ParamGetInt f = reinterpret_cast<ParamGetInt>(mod_sym(mod_handle("libSceSystemService", nullptr), "sceSystemServiceParamGetInt"));
    int32_t v = -1;
    const int32_t rc = f != nullptr ? f(ps4lang::kParamLang, &v) : -1;
    *line = "[blt2][ps4] system language: value " + std::to_string(v) + ", rc " + std::to_string(rc) + (f ? "" : " (function not found)");
    return ps4lang::tag(rc, v);
}

// stderr -> <data>/app20.log. Not freopen(): the toolchain's musl freopen() ends in __dup3(), which is an ENOSYS stub in
// its libc.a (dup3.lo: errno 78, return -1), so freopen(path, "w", stderr) always failed after creating the empty file
// (the 0101 klog: "stderr -> ... failed"). dup2() of libkernel is taken by name from the loaded module instead (no new
// import); if it is missing the log says so and stderr stays where it was.
bool redirect_stderr(const std::string& path) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        hlog(true, "stderr -> %s: open failed (errno %d)", path.c_str(), errno);
        return false;
    }
    using Dup2 = int (*)(int, int);
    Dup2 d2 = nullptr;
    std::string mn;
    const char* via = "?";
    for (const char* m : {"libkernel", "libkernel_sys"}) {
        const int32_t h = mod_handle(m, &mn);
        if ((d2 = reinterpret_cast<Dup2>(mod_sym(h, "dup2"))) != nullptr) { via = "dup2"; break; }
        if ((d2 = reinterpret_cast<Dup2>(mod_sym(h, "_dup2"))) != nullptr) { via = "_dup2"; break; }
    }
    if (!d2) {
        ::close(fd);
        hlog(true, "stderr -> %s: no dup2 in libkernel (stderr not redirected)", path.c_str());
        return false;
    }
    std::fflush(stderr);
    const int r = d2(fd, 2);
    const int e = errno;
    ::close(fd);
    if (r != 2) {
        hlog(true, "stderr -> %s: %s(%d, 2) -> %d (errno %d)", path.c_str(), via, fd, r, e);
        return false;
    }
    hlog(true, "stderr -> %s ok (%s of %s)", path.c_str(), via, mn.c_str());
    std::fprintf(stderr, "[blt2][ps4] app20.log open\n");
    return true;
}

// the NET module and sceNetInit (resolver of ps4/src/libc_dns.c; rooms are PS4-10). Sockets themselves are libkernel's.
void load_net() {
    const int32_t r = ps4m_sysmod_load_internal(kSysmodNet);
    std::string mn;
    const int32_t h = mod_handle("libSceNet", &mn);
    using NetInit = int (*)();
    NetInit ni = reinterpret_cast<NetInit>(mod_sym(h, "sceNetInit"));
    const int rn = ni ? ni() : -1;
    const bool ok = ni != nullptr && rn >= 0;
    ps4_dns_set_net_ready(ok ? 1 : 0);
    hlog(true, "net: sysmodule NET -> 0x%x, module '%s' handle 0x%x, sceNetInit %s -> 0x%x; host names %s", unsigned(r),
         mn.empty() ? "-" : mn.c_str(), unsigned(h), ni ? "found" : "MISSING", unsigned(rn),
         ok ? "resolve" : "off (numeric addresses only)");
}

// [3.5 PS4-KLAVYE] the system keyboard: sysmodule IME_DIALOG (0x0096) by sceSysmoduleLoadModule, the five calls by name from the
// loaded libSceImeDialog (no new import: the load_net method). Any of them missing = no keyboard (the PS4 keeps no text entry).
static_assert(sizeof(blt2::ps4ime::ImeDialogParam) == sizeof(OrbisImeDialogSetting), "ps4_ime.h vs the toolchain's struct");
static_assert(offsetof(blt2::ps4ime::ImeDialogParam, max_text_length) == offsetof(OrbisImeDialogSetting, maxTextLength) &&
                  offsetof(blt2::ps4ime::ImeDialogParam, input_text_buffer) == offsetof(OrbisImeDialogSetting, inputTextBuffer) &&
                  offsetof(blt2::ps4ime::ImeDialogParam, posx) == offsetof(OrbisImeDialogSetting, posx) &&
                  offsetof(blt2::ps4ime::ImeDialogParam, placeholder) == offsetof(OrbisImeDialogSetting, placeholder) &&
                  offsetof(blt2::ps4ime::ImeDialogParam, title) == offsetof(OrbisImeDialogSetting, title),
              "ps4_ime.h vs the toolchain's field offsets");
static_assert(sizeof(blt2::ps4ime::ImeDialogResult) == sizeof(OrbisDialogResult), "ps4_ime.h vs the toolchain's result");
constexpr uint32_t kSysmodImeDialog = 0x0096u;   // ORBIS_SYSMODULE_IME_DIALOG (libSceImeDialog.sprx)

blt2::ps4ime::ImeDialogApi load_ime() {
    blt2::ps4ime::ImeDialogApi api;
    std::string sm;
    using LoadModule = int32_t (*)(uint32_t);
    const LoadModule lm = reinterpret_cast<LoadModule>(mod_sym(mod_handle("libSceSysmodule", &sm), "sceSysmoduleLoadModule"));
    const int32_t r = lm ? lm(kSysmodImeDialog) : -1;
    std::string mn;
    const int32_t h = mod_handle("libSceImeDialog", &mn);
    api.init = reinterpret_cast<decltype(api.init)>(mod_sym(h, "sceImeDialogInit"));
    api.status = reinterpret_cast<decltype(api.status)>(mod_sym(h, "sceImeDialogGetStatus"));
    api.result = reinterpret_cast<decltype(api.result)>(mod_sym(h, "sceImeDialogGetResult"));
    api.term = reinterpret_cast<decltype(api.term)>(mod_sym(h, "sceImeDialogTerm"));
    api.abort = reinterpret_cast<decltype(api.abort)>(mod_sym(h, "sceImeDialogAbort"));
    hlog(true, "ime: sceSysmoduleLoadModule %s, IME_DIALOG -> 0x%x, module '%s' handle 0x%x; init %s status %s result %s term %s "
               "abort %s: system keyboard %s", lm ? "found" : "MISSING", unsigned(r), mn.empty() ? "-" : mn.c_str(), unsigned(h),
         api.init ? "ok" : "MISSING", api.status ? "ok" : "MISSING", api.result ? "ok" : "MISSING", api.term ? "ok" : "MISSING",
         api.abort ? "ok" : "MISSING", api.ok() ? "ON" : "OFF (no text entry)");
    return api;
}

// [3.7 Q-CILA1 PS4-MASKE] the LAN's real netmask for the search of LAN rooms on a network wider than a /24 (net::LanIf, as the Switch's
// nifm answer): libSceNetCtl (internal sysmodule NETCTL, OpenOrbis' orbis/NetCtl.h numbers) loaded and its two calls taken by name, the
// load_net / load_ime method (no import is called, a missing module or function = "not known", the /24 guess of before). Asked at most
// once in 10 s. Not run on a console yet.
constexpr uint32_t kSysmodNetCtl = 0x80000009u;   // ORBIS_SYSMODULE_INTERNAL_NETCTL (libSceNetCtl)
constexpr int kNetCtlInfoIp = 14, kNetCtlInfoNetmask = 15;   // ORBIS_NET_CTL_INFO_IP_ADDRESS, _NETMASK
app::net::LanIf ps4_lan_if() {
    using CtlInit = int (*)();
    using CtlGetInfo = int (*)(int, void*);
    static std::mutex mu;
    static app::net::LanIf cached;
    static std::chrono::steady_clock::time_point at;
    static bool have = false;
    static int ready = 0;   // 0 not tried, 1 found, -1 missing
    static CtlGetInfo get = nullptr;
    std::lock_guard<std::mutex> lock(mu);
    const auto now = std::chrono::steady_clock::now();
    if (have && now - at < std::chrono::seconds(10)) return cached;
    if (ready == 0) {
        const int32_t r = ps4m_sysmod_load_internal(kSysmodNetCtl);
        std::string mn;
        const int32_t h = mod_handle("libSceNetCtl", &mn);
        const CtlInit init = reinterpret_cast<CtlInit>(mod_sym(h, "sceNetCtlInit"));
        get = reinterpret_cast<CtlGetInfo>(mod_sym(h, "sceNetCtlGetInfo"));
        const int ri = init ? init() : -1;
        ready = init != nullptr && get != nullptr ? 1 : -1;
        hlog(true, "netctl: sysmodule NETCTL -> 0x%x, module '%s' handle 0x%x, sceNetCtlInit %s -> 0x%x, sceNetCtlGetInfo %s: the LAN's "
                   "netmask %s", unsigned(r), mn.empty() ? "-" : mn.c_str(), unsigned(h), init ? "found" : "MISSING", unsigned(ri),
             get ? "found" : "MISSING", ready > 0 ? "read" : "not known (a /24 is guessed)");
    }
    app::net::LanIf i;
    if (ready > 0) {
        alignas(8) char info[512];   // OrbisNetCtlInfo is a union of at most 256 bytes; the address fields are strings at its start
        uint32_t ip = 0, mask = 0;
        std::memset(info, 0, sizeof info);
        const int ra = get(kNetCtlInfoIp, info);
        info[sizeof info - 1] = 0;
        const bool ip_ok = ra == 0 && app::net::parse_ipv4(std::string(info, strnlen(info, 16)), ip);
        std::memset(info, 0, sizeof info);
        const int rm = get(kNetCtlInfoNetmask, info);
        const bool mask_ok = rm == 0 && app::net::parse_ipv4(std::string(info, strnlen(info, 16)), mask);
        if (ip_ok && ip != 0) {
            i.ip = ip;
            i.mask = mask_ok && mask != 0 && (~mask & (~mask + 1)) == 0 ? mask : 0;   // a contiguous mask only
        }
        if (!have || i.ip != cached.ip || i.mask != cached.mask)
            hlog(true, "netctl: address %s, netmask %s", ip_ok ? "known" : "not known", i.mask ? "known" : "not known");
    }
    cached = i;
    at = now;
    have = true;
    return i;
}
#endif

int32_t user_of_pad(int jid);   // below

#ifdef __ORBIS__
// [3.5 PS4-11] voice chat's devices: sysmodule AUDIOIN (0x80000002, libSceAudioIn) by sceSysmoduleLoadModuleInternal (the call SDL
// makes for AUDIOOUT), the calls by name from the loaded modules with sceKernelDlsym (the load_net / load_ime method): the program
// has NO new import for the microphone, and a console without the module or a function simply has no microphone (listen only).
// UNPROVEN on the console until the PS4-11 session: the module id, the names, every signature (ps4/audit/imports_fw900.txt says so).
constexpr uint32_t kSysmodAudioIn = 0x80000002u;   // ORBIS_SYSMODULE_INTERNAL_AUDIOIN (libSceAudioIn)
int32_t voice_user_id() { return user_of_pad(-1); }
int voice_login_users(int32_t* out, int max) {   // [PS4-MIK-1] the login users in list order (the probe's candidates)
    OrbisUserServiceLoginUserIdList list;
    std::memset(&list, 0xFF, sizeof list);
    if (sceUserServiceGetLoginUserIdList(&list) != 0) return 0;
    int n = 0;
    for (int i = 0; i < ORBIS_USER_SERVICE_MAX_LOGIN_USERS && n < max; ++i)
        if (list.userId[i] != -1) out[n++] = list.userId[i];
    return n;
}

ps4voice::SceFns load_voice_devices() {
    ps4voice::SceFns f;
    const int32_t r = ps4m_sysmod_load_internal(kSysmodAudioIn);
    std::string mi, mo;
    const int32_t hi = mod_handle("libSceAudioIn", &mi);
    const int32_t ho = mod_handle("libSceAudioOut", &mo);
    f.in_init = reinterpret_cast<decltype(f.in_init)>(mod_sym(hi, "sceAudioInInit"));
    f.in_open = reinterpret_cast<decltype(f.in_open)>(mod_sym(hi, "sceAudioInOpen"));
    f.in_input = reinterpret_cast<decltype(f.in_input)>(mod_sym(hi, "sceAudioInInput"));
    f.in_close = reinterpret_cast<decltype(f.in_close)>(mod_sym(hi, "sceAudioInClose"));
    f.out_init = reinterpret_cast<decltype(f.out_init)>(mod_sym(ho, "sceAudioOutInit"));
    f.out_open = reinterpret_cast<decltype(f.out_open)>(mod_sym(ho, "sceAudioOutOpen"));
    f.out_output = reinterpret_cast<decltype(f.out_output)>(mod_sym(ho, "sceAudioOutOutput"));
    f.out_close = reinterpret_cast<decltype(f.out_close)>(mod_sym(ho, "sceAudioOutClose"));
    f.out_set_volume = reinterpret_cast<decltype(f.out_set_volume)>(mod_sym(ho, "sceAudioOutSetVolume"));
    f.user_id = &voice_user_id;
    f.in_silent_state = reinterpret_cast<decltype(f.in_silent_state)>(mod_sym(hi, "sceAudioInGetSilentState"));   // [PS4-MIK-1] optional
    f.login_users = &voice_login_users;   // [PS4-MIK-1] the probe tries every login user
    hlog(true, "voice devices (PS4-11): sysmodule AUDIOIN -> 0x%x; libSceAudioIn '%s' handle 0x%x: Init %s Open %s Input %s Close %s "
               "=> microphone %s; libSceAudioOut '%s' handle 0x%x: Init %s Open %s Output %s Close %s SetVolume %s => room output %s",
         unsigned(r), mi.empty() ? "-" : mi.c_str(), unsigned(hi), f.in_init ? "ok" : "MISSING", f.in_open ? "ok" : "MISSING",
         f.in_input ? "ok" : "MISSING", f.in_close ? "ok" : "MISSING", f.in_ok() ? "can be tried" : "OFF (listen only)",
         mo.empty() ? "-" : mo.c_str(), unsigned(ho), f.out_init ? "ok" : "MISSING", f.out_open ? "ok" : "MISSING",
         f.out_output ? "ok" : "MISSING", f.out_close ? "ok" : "MISSING", f.out_set_volume ? "ok" : "MISSING",
         f.out_ok() ? "can be tried" : "OFF (voice plays in games only)");
    return f;
}
#endif

#ifdef __ORBIS__
// [3.5 PS4-KOL] the patched console driver (ps4/patches/sdl_ps4_joystick.c) tells which login user a pad belongs to, which place that user
// has in the login list and whether the pad is away (not answering). 0 = found.
extern "C" int PS4_PadInfo(int instance_id, int* user, int* place, int* away);
#endif

// [3.5 PS4-KLAVYE] the user of a pad. [3.5 PS4-KOL] The driver now numbers pads by a fresh instance id (not by the place in the login
// list: a user without a pad no longer shifts the others), so the driver itself names the user (PS4_PadInfo). -1 = unknown; jid < 0 =
// the first user in the list (the microphone's fallback).
int32_t user_of_pad(int jid) {
#ifdef __ORBIS__
    if (jid >= 0) {
        int user = -1;
        if (PS4_PadInfo(jid, &user, nullptr, nullptr) == 0) return user;
    }
    OrbisUserServiceLoginUserIdList list;
    std::memset(&list, 0xFF, sizeof list);
    if (sceUserServiceGetLoginUserIdList(&list) != 0) return -1;
    for (int i = 0; i < ORBIS_USER_SERVICE_MAX_LOGIN_USERS; ++i)
        if (list.userId[i] != -1) return list.userId[i];
#else
    (void)jid;
#endif
    return -1;
}
std::vector<int32_t> g_probe_users;   // [3.5 PS4-KOL] the login users the last microphone probe tried (console only)
// [PS4-MIK-1] [3.5 PS4-KOL] the one place that starts the microphone probe; it remembers which login users it knew
void start_mic_probe(const char* why) {
#ifdef __ORBIS__
    int32_t ids[8];
    const int n = voice_login_users(ids, 8);
    g_probe_users.assign(ids, ids + n);
#endif
    ps4voice::probe_start(ps4voice::fns(), why, [](const std::string& l) { hlog(true, "%s", l.c_str()); });
}
blt2::ps4ime::ImeDialogApi g_ime;   // console: load_ime(); the host desk check: none (no keyboard, as before)

class Ps4Platform final : public app::PlatformServices {
public:
    app::Os os() const override { return app::Os::Ps4; }
    double now_s() const override { return mono_now_s(); }
    std::string local_ip() const override { return app::detect_local_ip(); }
    void open_folder(const std::string&) override {}
    void open_fix(FixKind) override {}
    void set_clipboard(const std::string& text) override { SDL_SetClipboardText(text.c_str()); }
    // [3.5 PS4-KURULUMYOL] Kurulum's rows show the console's real place: app/ hands out the fixed "sdmc:/switch/octoblast/<x>"
    // (the link-time path map in path_map.c turns it into <data folder>/<x> at open time), so the screen shows that same mapping
    // (/data/octoblast/blt2.nds ...). Every other path is shown unchanged.
    std::string display_path(const std::string& path) const override {
        static const char kFixed[] = "sdmc:/switch/octoblast/";
        const size_t n = sizeof(kFixed) - 1;
        if (path.compare(0, n, kFixed) != 0) return path;
        return std::string(BLT2_PS4_DATA_DIR) + "/" + path.substr(n);
    }
};

struct OpenPad {
    SDL_GameController* gc = nullptr;
    app::PadInfo info;
    uint32_t mute = 0;   // [3.5 PS4-KLAVYE] buttons (bit = SDL button) the keyboard had: ignored until they are let go
    bool away = false;   // [3.5 PS4-KOL] the pad does not answer (switched off): the menus are driven by the next pad that does
};

// [3.5 PS4-9] The pad mapping (ps4/src/ps4_pad.h has the table and says why): PacBrew SDL's console driver brings its OWN game-controller
// mapping (OPTIONS = back, touch-pad click = start), which the console runs of PS4-8 used without a word in the log. Ours is added before
// the first pad of its GUID opens (every pad is "Sony DualShock 4 V2": one GUID, added once) and wins over the automatic one: OPTIONS =
// start, touch-pad click = back. The line says what SDL knew before.
std::vector<std::string> g_mapped_guids;
void ensure_pad_mapping(int device_index) {
    char guid[64] = {};
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(device_index), guid, sizeof guid);
    for (const auto& g : g_mapped_guids)
        if (g == guid) return;
    g_mapped_guids.push_back(guid);
    const bool before = SDL_IsGameController(device_index) == SDL_TRUE;
    const int rc = SDL_GameControllerAddMapping(ps4pad::mapping_string(guid).c_str());
    hlog(true, "pad %d '%s' guid %s: Octoblast mapping added (rc %d; SDL already had a mapping: %s); OPTIONS = start, touch-pad click = back",
         device_index, SDL_JoystickNameForIndex(device_index) ? SDL_JoystickNameForIndex(device_index) : "?", guid, rc, before ? "yes" : "no");
}

#ifndef __ORBIS__
std::vector<SDL_Joystick*> g_vpads;   // [3.5 PS4-ARAYUZ] the desk twin's virtual pads (BLT2_PS4_HOST_VPADS); [3.5 PS4-KOL] nullptr = switched off
std::vector<char> g_vpad_away;        // [3.5 PS4-KOL] twin only: 1 = the pad does not answer (the console driver's "away"): its presses are dropped
std::vector<int> g_vpad_inst;         // [3.5 PS4-KOL] twin only: the SDL instance id of each virtual pad (-1 while switched off)
struct VPadEvt { int pad, btn, at_frame; bool down; };
std::vector<VPadEvt> g_vpad_q;

// [3.5 PS4-KOL] virtual pad n (0-based) with its OWN GUID (the product id carries n), as the console driver's per-user tag gives every
// DualShock its own: the session's input config can then tell two pads apart and give a returning pad back to its own player
bool vpad_attach(int n) {
    SDL_VirtualJoystickDesc d;
    SDL_zero(d);
    d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    d.naxes = Uint16(ps4pad::kAxisCount);
    d.nbuttons = Uint16(ps4pad::kButtonCount);
    d.nhats = Uint16(ps4pad::kHatCount);
    d.vendor_id = 0x054C;   // SDL builds the GUID from vendor + product only when both are set (else from the name: all pads alike)
    d.product_id = Uint16(0x0100 + n);
    d.name = "Sony DualShock 4 V2";
    const int di = SDL_JoystickAttachVirtualEx(&d);
    if (di < 0) return false;
    g_vpads[size_t(n)] = SDL_JoystickOpen(di);
    g_vpad_inst[size_t(n)] = g_vpads[size_t(n)] ? int(SDL_JoystickInstanceID(g_vpads[size_t(n)])) : -1;
    return g_vpads[size_t(n)] != nullptr;
}
// `vpad attach|detach|away|back <n>`: switch a virtual pad on / off (SDL posts the added / removed events, as the console driver now does),
// or make it stop answering / answer again (the driver's "away")
std::string vpad_ctl(const std::string& what, int n) {
    if (n < 0 || n >= int(g_vpads.size())) return "{\"ok\":false,\"error\":\"no such pad\"}";
    const size_t i = size_t(n);
    if (what == "attach") {
        if (g_vpads[i]) return "{\"ok\":false,\"error\":\"already on\"}";
        g_vpad_away[i] = 0;
        const bool ok = vpad_attach(n);
        hlog(true, "desk twin: virtual pad %d switched on (instance %d)", n + 1, g_vpad_inst[i]);
        return ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"attach failed\"}";
    }
    if (what == "detach") {
        if (!g_vpads[i]) return "{\"ok\":false,\"error\":\"already off\"}";
        const int inst = g_vpad_inst[i];
        for (int di = 0; di < SDL_NumJoysticks(); ++di)
            if (int(SDL_JoystickGetDeviceInstanceID(di)) == inst) {
                SDL_JoystickDetachVirtual(di);
                break;
            }
        SDL_JoystickClose(g_vpads[i]);
        g_vpads[i] = nullptr;
        g_vpad_inst[i] = -1;
        g_vpad_away[i] = 0;
        hlog(true, "desk twin: virtual pad %d switched off (instance %d)", n + 1, inst);
        return "{\"ok\":true}";
    }
    if (!g_vpads[i]) return "{\"ok\":false,\"error\":\"pad is off\"}";
    g_vpad_away[i] = what == "away" ? 1 : 0;
    hlog(true, "desk twin: virtual pad %d %s (instance %d)", n + 1, what == "away" ? "stops answering" : "answers again", g_vpad_inst[i]);
    if (what == "back") {   // the console driver announces a pad again when it answers after the host let it go (its slot was freed): the same event
        for (int di = 0; di < SDL_NumJoysticks(); ++di)
            if (int(SDL_JoystickGetDeviceInstanceID(di)) == g_vpad_inst[i]) {
                SDL_Event e{};
                e.type = SDL_JOYDEVICEADDED;
                e.jdevice.which = di;
                SDL_PushEvent(&e);
                break;
            }
    }
    return "{\"ok\":true}";
}
bool vpad_is_away(int instance) {
    for (size_t i = 0; i < g_vpad_inst.size(); ++i)
        if (g_vpad_inst[i] == instance) return g_vpad_away[i] != 0;
    return false;
}
#endif

class Ps4HostApp {
public:
    Ps4HostApp(SDL_Window* win, SDL_Renderer* ren, ps4::AutoRun* autorun)
        : renderer_(ren), auto_(autorun),
          ime_(g_ime, [](const std::string& l) { hlog(true, "%s", l.c_str()); }, [](unsigned int id) { return ui::text_field_max_chars(id); }) {
        (void)win;   // the window never changes ([3.7 Y-PS4FILTRE2] the display filters draw into the same renderer)
        platform_ = std::make_unique<Ps4Platform>();
        lobby_client_ = app::make_tcp_lobby_client();
        lobby_ = app::make_lobby_service(*lobby_client_, *platform_);
#ifdef __ORBIS__
        app::net::g_console_lan_if = ps4_lan_if;   // [3.7 Q-CILA1 PS4-MASKE] before the search starts
#endif
        lan_ = app::make_lan_discovery(*lobby_client_, *platform_);
        // [3.5 PS4-10] the in-process LAN server (the Switch's lan_host_switch; LAN "Oda Kur" when it is there), else the null object
        relay_ = ps4net::make_relay(g_net, std::string("PS4 ") + BLT2_PS4_CHANNEL + ", " + BLT2_PS4_ROOM_CLASS);

        app::AppConfig cfg;
        cfg.os = app::Os::Ps4;
        cfg.base_dir = g_data;
        cfg.assets_dir = assets_dir();
        cfg.rom_path = "";
        // [E-FREEBIOS] the built-in FreeBIOS and the generated firmware: one class, probed once by the app at start
        cfg.identity_probe = host::common::identity_probe_fn("[blt2][ps4]");
        cfg.setup_fixed_paths = true;
        cfg.console_inet_host = g_net.inet_host;   // [3.5 PS4-10] the internet screen's "Oda Kur" (ruling 69 F3, as the Switch)
        cfg.console_online_party = true;   // [3.5 PS4-12] Parti Modu players go into a room, as the Switch since ruling 153 (parity, ruling 161)
        {   // [3.5 PS4-11] ruling 71's engine and its threads first (no audio device or service is opened here); the devices open on demand
            switch_host::VoiceKnobs vk;
            vk.novoice = g_voice.novoice;
            vk.tone = g_voice.tone;
            vk.loop = g_voice.loop;
            vk.talkers = g_voice.talkers;
            cfg.voice_available = voice_.init(vk);
            hlog(true, "voice (PS4-11): %s; %s", cfg.voice_available ? "ON (engine up: Opus + SpeexDSP; push-to-talk L2, L2 + R2 held 0.5 s = Hep acik)" : "OFF",
                 g_voice.why.c_str());
        }
        cfg.ps4_text_entry = ime_.available();   // [3.5 PS4-KLAVYE] the fields, the guests' pencil and Y: with the system keyboard
        hlog(true, "text entry: %s", cfg.ps4_text_entry ? "system keyboard (IME dialog)" : "none (pickers, no pencil)");
#ifdef __ORBIS__
        {   // [3.5 EVT-2] the event calendar writes times in the console's own zone, not UTC (EVT-UI KI-2)
            app::evt::OffsetFn zone;
            std::string zline;
            const bool zok = read_system_zone(&zone, &zline);
            hlog(true, "%s", zline.c_str());
            if (zok) cfg.evt_zone = zone;
            cfg.device_language = read_system_language(&zline);   // [3.7 S-DIL]
            hlog(true, "%s", zline.c_str());
        }
#else
        cfg.device_language = host::common::device_language();   // [3.7 S-DIL] the desk twin: this Mac's, or SDL_PREFERRED_LOCALES
#endif
        {   // [3.6 UC-ANA-PROGRAM] the common AppConfig fill (host/common/app_config_fill.h): identity, replays, spectator link
            host::common::CommonFill cf;
            cf.identity = host::common::probe_once();
            // [3.5 REJOIN-SW] the watch identity (SEY-8; the desktop's and the Switch's text rule): a room this PS4 hosts or creates
            // sends it with its engine, so its relay makes return keys and a dropped player of ANOTHER device can come back.
            // [3.6 DURUM-CIHAZ H-332] fill_common gives it the state transfer's link: a room this PS4 hosts sends its round-start
            // state (the uploader) and its in-process LAN server keeps the seed with the return.
            // [3.7 Y-PS4IZLE] (ruling 272's deferral ended with the 3.6 state transfer; rulings 289 / feature parity) the spectator link,
            // as on the Switch: the shared session path through the guard that remembers the link so the loop can end a watch whose
            // backlog grew too big (spect_switch.h, spect_guard_tick below). With it fill_common also turns durum_join on: "İzle",
            // the return after a drop ("Oyuna dön"), "Katıl" / "Yerine geç" into a running match (the round-start state) and
            // Tekrarlar > Sunucu. The link's thread is a std::thread (the pthread_create wrap), its writes go through the stdio
            // wraps, the downloaded recordings into the data folder. No `now` mode here (the app asks `next` outside Apple
            // Silicon: ruling 140); BLT2_SPECTATE=0 in the environment still turns the whole family off (app_state.cpp spect_flag).
            cf.spectator_link = [this](const session::SpectatorConfig& c, std::string* e) { return spect_guard_.start(c, e); };
            host::common::fill_common(cfg, cf);
            cfg.replay_analysis = cfg.replay_playback;   // [3.7 P-ANALIZ] «Analiz» in Tekrarlar (analysis_start below)
#ifdef __ORBIS__
            blt2::perf::set_mem_reader(&ps4_mem_read);   // [3.6 DURUM-CIHAZ] the [perf] lines' memory
#else
            blt2::perf::set_mem_reader(&host::common::mem_read);   // the desk twin: a process of this Mac
#endif
            const session::IdentityProbe& p = cf.identity.probe;
            if (cf.identity.ok) {
                // PS4-7: the room identity (built-in FreeBIOS + generated firmware) and its canonical text, line by line as
                // `blt2 --print-identity` prints it (app20/host/switch/tools/check_room_identity.sh --ps4-log compares them)
                hlog(true, "identity: room %s static %s jit %d; %s", p.id.c_str(), p.static_id.c_str(), p.room_jit ? 1 : 0,
                     BLT2_PS4_ROOM_MEMBER ? "room-class member (desktop static)" : "NOT a room-class member (own strict identity)");
                for (size_t a = 0, b; a < p.text.size(); a = b + 1) {
                    b = p.text.find('\n', a);
                    if (b == std::string::npos) b = p.text.size();
                    hlog(true, "identity text: %s", p.text.substr(a, b - a).c_str());
                }
                hlog(true, "identity text: identity=%s", p.id.c_str());
            } else {
                hlog(true, "identity probe failed: %s", cf.identity.error.c_str());
            }
        }

        app::AppServices svc;
        svc.platform = platform_.get();
        svc.lobby_client = lobby_client_.get();
        svc.lobby = lobby_.get();
        svc.lan = lan_.get();
        svc.relay = relay_.get();
        const std::string mac_before = saved_net_mac();   // [3.5 PS4-9] what the settings file held before this start
        app_ = std::make_unique<app::AppMachine>(std::move(cfg), svc);
        {   // [3.5 PS4-9] the guest MAC: one per install, kept in launcher_settings.json like every host's; a new one when the file
            // is missing or holds none (a fresh install, a wiped folder). The random source is the console's kernel (libc_sys.c).
            const std::string mac = app_->settings().net_mac;
            hlog(true, "guest MAC %s (%s)", mac.c_str(),
                 mac_before.empty() ? "new at this start: the settings file had none"
                 : mac_before == mac ? "kept from launcher_settings.json" : "replaced: the saved value was not usable");
        }

#ifndef __ORBIS__
        {   // [3.5 PS4-10] the desk twin's automation port (BLT2_APP_DEBUG_PORT; the room gates), never on the console
            std::string dl;
            desk_ = ps4desk::DeskPort::from_env(&dl);
            hlog(true, "%s", dl.c_str());
        }
#endif
        for (int i = 0; i < SDL_NumJoysticks(); ++i) open_pad(i);
        ensure_ds_textures(false);
        last_time_s_ = mono_now_s();
        // [3.7 Y-PS4FILTRE2] the display filters: the saved choice (Standart when the PS4 does not offer it); results go to the app
        fhost_.init(renderer_, app_->display_filter(), last_time_s_,
                    [this](app::DisplayFilterReport::Kind k, DisplayFilter f, double fps, const std::string& detail) {
                        app::DisplayFilterReport r;
                        r.kind = k;
                        r.filter = f;
                        r.fps = static_cast<float>(fps);
                        r.detail = detail;
                        app_->on_display_filter(r);
                    },
                    [](bool flush, const std::string& l) { hlog(flush, "%s", l.c_str()); });
    }

    // the net_mac line of the settings file (launcher_settings.json in the data folder), "" when there is none or it is not a MAC
    static std::string saved_net_mac() {
        std::string t, err;   // [3.7 Q-IOS6] the shared reader: at most app::kSettingsFileMax bytes
        if (app::read_settings_text(g_data + "/launcher_settings.json", &t, &err) <= 0) return std::string();
        const size_t k = t.find("\"net_mac\"");
        if (k == std::string::npos) return std::string();
        const size_t q1 = t.find('"', t.find(':', k) + 1);
        const size_t q2 = q1 == std::string::npos ? q1 : t.find('"', q1 + 1);
        if (q2 == std::string::npos) return std::string();
        const std::string m = t.substr(q1 + 1, q2 - q1 - 1);
        return app::valid_mac(m) ? m : std::string();
    }

    static std::string assets_dir() {
#ifdef __ORBIS__
        return "/app0/assets";
#else
        const char* a = std::getenv("BLT2_PS4_HOST_ASSETS");
        return a ? a : "assets";
#endif
    }

    void shutdown() {
        if (app_) analysis_.stop(*app_, "ps4");   // [3.7 P-ANALIZ] no result file from a cancelled job
        if ((session_ || starter_.wanted()) && app_) {   // a quit during a session is a clean end (the crash marker goes), as the Switch's N1
            starter_.shutdown();   // [3.7 X-KONSOL] a session still being built: the thread is waited for, what it built goes
            stop_session();
            host::common::session_ended_by_exit(*app_);
            app_->take_requests();
        }
        starter_.shutdown();
        stop_session();
        voice_.shutdown();   // [3.5 PS4-11] BYE while the room and the sockets still exist; the owners stop and close their devices
        sfx_dev_.close();    // [3.7 Y-PS4IZLE]
        app_.reset();
        lan_.reset();
        lobby_.reset();
        lobby_client_.reset();
        relay_.reset();
        platform_.reset();
        for (auto& p : pads_)
            if (p.gc) SDL_GameControllerClose(p.gc);
        pads_.clear();
        fhost_.shutdown();   // [3.7 Y-PS4FILTRE2] joins the filter workers, frees their textures
        destroy_ds_textures();
    }

    // [3.5 PS4-9] the save-time log line. The game writes its save in a burst of small pieces (about 300 when a room opens); the app
    // holds the image until the burst has been quiet for kBlt2SaveQuietMs, then writes it once on the writer thread (ruling 128). This
    // polls "an image is waiting" once per frame and logs how long it took from the first piece to the file being in place, which is
    // what the player's game start costs in saves (the writer thread never stalls the frame; the number is the time the file was
    // not yet safe). The disk's own share (create to rename, flush apart) is the "disk write:" line of ps4_safe_io on the console.
    void watch_save(double now) {
        const bool pending = blt2_save_pending();
        const uint64_t writes = blt2_save_writes(), errors = blt2_save_errors();
        if (pending && !save_pending_) {
            save_pending_ = true;
            save_t0_ = now;
            save_w0_ = writes;
            save_e0_ = errors;
        } else if (!pending && save_pending_) {
            save_pending_ = false;
            const double ms = (now - save_t0_) * 1e3;
            ++save_bursts_;
            if (save_bursts_ <= 24 || ms > 1500.0 || errors != save_e0_) {
                hlog(true, "save: image not yet on disk for %.0f ms (first piece to the file in place; the quiet wait is %llu ms), writes +%llu, "
                     "errors +%llu, DS frame %llu", ms, (unsigned long long)kBlt2SaveQuietMs, (unsigned long long)(writes - save_w0_),
                     (unsigned long long)(errors - save_e0_), session_ ? (unsigned long long)session_->stats().frames : 0ull);
            }
        }
    }

    // [3.7 Y-PS4IZLE] once a second while a session runs: the spectator link's backlog (sets received, not yet taken by the emulation)
    // against spect_switch.h's cap (a no-op unless a link of a watch, a return or a server recording is alive). Over it the watch ends
    // through the app's own "stop watching" action, as on the Switch (SEY-10; value 1 = the guard: the app shows "İzleme durdu.").
    // A line every 10 s while a guarded link lives or a view runs on the state-transfer link: the backlog, the session's speed
    // while it catches up, the process memory (perf_line.h: the console's getrusage peak) for the owner's trial.
    void spect_guard_tick(double now) {
        if (now - spect_guard_t_ < 1.0) return;
        spect_guard_t_ = now;
        const bool tripped = spect_guard_.poll();
        // the memory line also for a view the guard does not see: a seed spectator, a returning player or a newcomer takes the
        // state-transfer link (cfg.durum_link), not spectator_link; the line then says "link durum" and its backlog is 0
        const bool guarded = spect_guard_.alive();
        if ((guarded || last_in_.match.spect.active) && session_ && now - spect_log_t_ >= 10.0) {
            spect_log_t_ = now;
            const session::SessionStats& ss = session_->stats();
            char mem[96];
            blt2::perf::mem_fields(mem, sizeof mem);
            hlog(false, "spect: backlog %llu sets (peak %llu, cap %llu), link %s, DS frame %llu, emu ms avg %.2f p99 %.2f, catching up %d, %s",
                 (unsigned long long)spect_guard_.last_buffered(), (unsigned long long)spect_guard_.peak_buffered(),
                 (unsigned long long)switch_host::spect::kBufferedMax, guarded ? "guarded" : "durum", (unsigned long long)ss.frames,
                 ss.emu_ms_avg, ss.emu_ms_p99, last_in_.match.spect.catching_up ? 1 : 0, mem);
        }
        if (!tripped) return;
        hlog(true, "spect: backlog %llu sets over the cap %llu (the emulation is far behind the stream): the watch ends to protect the "
             "console's memory", (unsigned long long)spect_guard_.last_buffered(), (unsigned long long)switch_host::spect::kBufferedMax);
        app_->apply(make_action(UiActionKind::SpectateStop, {}, 1));
    }

    // [3.7 Y-PS4IZLE] the menu sounds of one frame (the Switch's sfx_play): the player's settings and the events into the mixer
    // (host/common/menu_sfx_feed.h). Outside a session the own device carries them: opened on the first sound (ps4_menu_sfx.h says
    // when it may be opened at all), a failed open tried again after 0.5, 1, 2, then 5 s (the Switch's SfxReopen), paused after
    // ~2 s idle. While a session runs the game's SDL callback carries them (session/sdl_io.cpp, Sink::Game) and the own device is
    // closed (start_session): the PS4's SDL driver allows one output device, and both use the one kept console port.
    void sfx_play(int n) {
        sfx::MenuSfx& m = sfx::g_menu_sfx();
        const uint32_t now = sfx::MenuSfx::now_ms();
        host::common::menu_sfx_feed(m, app_->settings(), false, sfx_ev_, n, now);
        if (sfx_off_ == ps4sfx::Off::Unset) {
            sfx_off_ = ps4sfx::device_policy(
#ifdef __ORBIS__
                true,
#else
                false,
#endif
                auto_ && auto_->active(), SDL_GetHint("SDL_PS4_AUDIO_KEEPPORT"), std::getenv("BLT2_APP_DEBUG_PORT"), std::getenv("BLT2_MENU_SFX"));
            hlog(true, "menu sounds: %s", ps4sfx::policy_text(sfx_off_));
        }
        if (sfx_off_ == ps4sfx::Off::None && !session_ && !starter_.busy() && !sfx_dev_.is_open() && m.enabled() && m.active() && sfx_reopen_.may_try(now)) {
            if (sfx_dev_.open(&m, ps4sfx::kDeviceSamples)) {
                sfx_reopen_.opened();
                ++sfx_opens_;
                hlog(false, "menu sounds: own output device open (%d-frame grain, the game device's: the kept port)", ps4sfx::kDeviceSamples);
            } else if (sfx_reopen_.failed(now)) {
                hlog(true, "menu sounds: no output device: %s (try %d)", SDL_GetError(), sfx_reopen_.fails());
            }
        }
        sfx_dev_.tick(now);
    }

    // [3.7 Y-PS4IZLE] the desk twin's `state` block (the desktop host's sfx_json fields, plus the device's opens and the policy)
    std::string sfx_json() const {
        const sfx::MenuSfx& m = sfx::g_menu_sfx();
        return "{\"enabled\":" + std::string(m.enabled() ? "true" : "false") + ",\"set\":" + std::to_string(m.set_index()) +
               ",\"gain_q15\":" + std::to_string(m.gain_q15()) + ",\"device\":" + (sfx_dev_.is_open() ? "true" : "false") +
               ",\"opens\":" + std::to_string(sfx_opens_) + ",\"policy\":\"" + ps4sfx::policy_word(sfx_off_) + "\"" +
               ",\"triggered\":" + std::to_string(m.triggered()) + ",\"refused\":" + std::to_string(m.refused()) +
               ",\"started\":" + std::to_string(m.started()) + "}";
    }

    bool tick_frame() {
        const double now = mono_now_s();
        const double raw_gap = now - last_time_s_;
        const float dt = static_cast<float>(std::clamp(raw_gap, 0.0001, 0.25));
        last_time_s_ = now;
        blt2::ps4crash::set_frame(frame_no_);
        // [3.5 PS4-11] the Switch's resume rule: a loop gap of a second or more that no keyboard and no session start explains is a
        // suspension (the console's rest mode): the capture stops and drops what it held, push-to-talk goes up, the link is made again
        if (voice_gap_skip_) {
            voice_gap_skip_ = false;
        } else if (frame_no_ > 0 && raw_gap >= 1.0 && voice_.available()) {
            voice_.on_resume(raw_gap, now);
        }   // [3.5 PS4-9] the crash record's frame number (one atomic store)
        if (!pump_events(dt)) return false;
        poll_pads(now);   // [3.5 PS4-KOL]

        session_poll();   // [3.7 X-KONSOL H-128]
        double t0 = mono_now_s(), t1 = t0;
        if (session_ && is_session_state(app_->state())) {
            t0 = mono_now_s();
            if (meter_pending_ && session_->phase() == session::SessionPhase::InGame) {   // [3.5 PS4-10]
                meter_pending_ = false;
                meter_.begin(t0, session_->stats().frames, session_->stats().audio_underruns);
                hlog(false, "room meter: on (the game's own screens; DS frame %llu)", (unsigned long long)session_->stats().frames);
            }
            if (meter_.on()) {   // [3.5 PS4-10] a room match: the PREVIOUS step's time over the DS frames it emulated (the session's
                // frame count is updated in after_present, so it is read here, before this step), a line every 10 s
                const session::SessionStats& ss = session_->stats();
                if (meter_frames_ != UINT64_MAX)
                    meter_.step(meter_step_ms_, ss.frames - meter_frames_, ss.emu_ms_avg, ss.emu_ms_p99);
                meter_frames_ = ss.frames;
                if (meter_.due(t0)) hlog(false, "%s", meter_.window_line(t0, ss.frames, ss.audio_underruns, meter_stats()).c_str());
            }
            host::common::start_gate().before_step(*session_);   // [3.7 X-GIRIS] the host's START waits for the members on their way
            session_->step();
            t1 = mono_now_s();
            meter_step_ms_ = (t1 - t0) * 1e3;
            if (auto_) auto_->on_step(t0, t1, session_.get());
            host::common::drain_session_events(*session_, *app_, [&](const session::SessionEvent& ev) {
#ifndef __ORBIS__
                if (desk_) desk_->event("session_event", ps4desk::DeskPort::session_event_detail(ev));   // [3.5 PS4-10]
#else
                (void)ev;
#endif
            });
            watch_save(now);   // [3.5 PS4-9]
            spect_guard_tick(now);   // [3.7 Y-PS4IZLE] a watch whose backlog grew too big ends (memory guard, as the Switch's SEY-10)
        }
        analysis_.poll(*app_, "ps4");   // [3.7 P-ANALIZ]
        app_->tick(now);
#ifndef __ORBIS__
        host_pause_check(now);   // desk check only (BLT2_PS4_HOST_PAUSE): the 0107 pause, on purpose
        for (size_t i = 0; i < g_vpad_q.size();) {   // [3.5 PS4-ARAYUZ] the fake pads' queued presses and releases
            if (g_vpad_q[i].at_frame <= int(frame_no_)) {
                const size_t vp = size_t(g_vpad_q[i].pad);
                // [3.5 PS4-KOL] a switched-off or away pad takes no press; a release always goes through (nothing may stay held)
                if (vp < g_vpads.size() && g_vpads[vp] && (!g_vpad_away[vp] || !g_vpad_q[i].down))
                    SDL_JoystickSetVirtualButton(g_vpads[vp], g_vpad_q[i].btn, g_vpad_q[i].down ? 1 : 0);
                g_vpad_q.erase(g_vpad_q.begin() + long(i));
            } else {
                ++i;
            }
        }
        if (desk_) {   // [3.5 PS4-10] desk twin only: the room gates' automation port (last frame's UI input, as the desktop host)
            ps4desk::Ctx c;
            c.app = app_.get();
            c.last_in = &last_in_;
            c.session = session_.get();
            c.frame = frame_no_;
            c.fb_w = kWidth;
            c.fb_h = kHeight;
            c.focus = ui::focus_name();   // [3.5 PS4-ARAYUZ]
            c.menu_sfx_json = sfx_json();   // [3.7 Y-PS4IZLE] the menu sounds' counters (the desktop's `menu_sfx` block)
            c.vpad_cmd = [this](const std::vector<std::string>& w) {   // [3.5 PS4-ARAYUZ] vpad <pad 1..> <button> [frames]
                if (w.size() < 3 || g_vpads.empty()) return std::string("{\"ok\":false,\"error\":\"vpad <n> <button> [frames] (BLT2_PS4_HOST_VPADS)\"}");
                if (w[1] == "attach" || w[1] == "detach" || w[1] == "away" || w[1] == "back") return vpad_ctl(w[1], std::atoi(w[2].c_str()) - 1);   // [3.5 PS4-KOL]
                const int n = std::atoi(w[1].c_str()) - 1;
                struct Nm { const char* n; int b; };
                static const Nm names[] = {{"cross", ps4pad::kCross}, {"circle", ps4pad::kCircle}, {"square", ps4pad::kSquare}, {"triangle", ps4pad::kTriangle},
                                           {"options", ps4pad::kOptions}, {"touchpad", ps4pad::kTouchpadClick}, {"l3", ps4pad::kL3}, {"r3", ps4pad::kR3},
                                           {"l1", ps4pad::kL1}, {"r1", ps4pad::kR1}, {"up", ps4pad::kUp}, {"down", ps4pad::kDown}, {"left", ps4pad::kLeft},
                                           {"right", ps4pad::kRight}};
                int b = -1;
                for (const Nm& m : names) if (w[2] == m.n) b = m.b;
                if (n < 0 || n >= int(g_vpads.size()) || !g_vpads[size_t(n)] || b < 0) return std::string("{\"ok\":false,\"error\":\"no such pad or button\"}");
                const int hold = w.size() > 3 ? std::max(1, std::atoi(w[3].c_str())) : 4;
                g_vpad_q.push_back({n, b, int(frame_no_) + 1, true});
                g_vpad_q.push_back({n, b, int(frame_no_) + 1 + hold, false});
                return std::string("{\"ok\":true}");
            };
            c.voice_cmd = [this](const std::vector<std::string>& w) {   // [3.5 PS4-11] the `voice` verb: the engine's counters + the game mix's
                std::string j = voice_.command(w);
                const size_t k = j.rfind("}}");
                if (k != std::string::npos)
                    j.insert(k, ",\"game_mix_calls\":" + std::to_string((unsigned long long)session::g_voice_mix.calls.load()));
                return j;
            };
            if (desk_->serve(c) && !quit_requested_) {
                quit_requested_ = true;
                app_->apply(make_action(UiActionKind::Quit));
            }
        }
#endif

        if (auto_ && auto_->active()) {   // TEST only: the unattended measurement's next step
            const std::string verb = auto_->on_frame(now, int(app_->state()), session_ != nullptr,
                                                     auto_->want_quit() ? std::string() : app_->state_json());
            if (!verb.empty()) app_->post_command(verb);
            if (auto_->want_quit() && !quit_requested_) {
                quit_requested_ = true;
                hlog(true, "measurement finished: closing the app");
                app_->apply(make_action(UiActionKind::Quit));
            }
        }

        UiFrameInput in = build_frame_input(now, dt);
        send_host_notices();
        const double t_draw0 = mono_now_s();
        SDL_SetRenderDrawColor(renderer_, 13, 12, 20, 255);
        SDL_RenderClear(renderer_);
        const bool ds_visible = session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu);
        if (ds_visible) {
            const session::FrameView fv = session_->frame();
            // [3.5 SONAN-35] Son An (default on, every platform): the CPU pixels for the round-end board; a no-op while Ayarlar "Son An" is off
            ui::sonan_feed(fv.kind == session::FrameView::Kind::CpuPixels ? fv.top : nullptr,
                           fv.kind == session::FrameView::Kind::CpuPixels ? fv.bottom : nullptr, session_->stats().frames);
        }
        {   // [3.7 Y-PS4FILTRE2] the DS picture through the display filter (ps4_filter_host.h; Standart: the two textures as before).
            // A check with no match on screen draws its picture behind the menu (the session's frame or the check's own)
            ps4filter::FilterHost::DrawIn di;
            di.rect = in.match.ds_rect;
            di.ds_visible = ds_visible;
            di.stepping = session_live_now(in);
            if (session_ && (ds_visible || fhost_.checking())) {
                const session::FrameView fv = session_->frame();
                if (fv.kind == session::FrameView::Kind::CpuPixels && fv.top && fv.bottom) {
                    di.session = session_.get();
                    di.top = fv.top;
                    di.bottom = fv.bottom;
                    di.frames = session_->stats().frames;
                }
            }
            di.std_top = ds_top_tex_;
            di.std_bot = ds_bot_tex_;
            // [3.5 PS4-CIZIM] upload the two DS screens only when the session made a new frame (a paused game under the Tab menu or
            // the quit card does not): 384 KiB less per frame through the driver while a menu is up. [3.7 Y-PS4GPU2] REV-PS4FLT-7:
            // and only when they are drawn (Standart, the CPU route's CRT and first frame); never while the GPU path draws a filter
            di.upload_std = [this] {
                if (!session_) return;
                const session::FrameView fv = session_->frame();
                const uint64_t ds_frames = session_->stats().frames;
                const bool ds_new = session_.get() != ds_up_session_ || ds_frames != ds_up_frames_ || !ds_up_valid_;
                if (!ds_new) return;
                if (fv.top && ds_top_tex_) SDL_UpdateTexture(ds_top_tex_, nullptr, fv.top, 256 * 4);
                if (fv.bottom && ds_bot_tex_) SDL_UpdateTexture(ds_bot_tex_, nullptr, fv.bottom, 256 * 4);
                ds_up_session_ = session_.get();
                ds_up_frames_ = ds_frames;
                ds_up_valid_ = fv.top != nullptr && fv.bottom != nullptr;
            };
            fhost_.draw(di);
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGuiIO& io = ImGui::GetIO();
        (void)ime_.before_frame(io);   // [3.5 PS4-KLAVYE] a closed keyboard's text goes into its field before ImGui's frame
        const bool in_match_play = in.state == AppState::Match && !in.match.leave_guard.asking && in.match.kind != MatchKind::Replay;
        feed_pads_to_imgui(io, !in_match_play && !in.controls.listening.active && !(auto_ && auto_->active()) && !ime_.running());
        io.DisplaySize = ImVec2(float(in.window.fb_w), float(in.window.fb_h));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        ImGui::NewFrame();
        std::vector<UiAction> actions = std::move(pending_actions_);
        pending_actions_.clear();
        ui::draw(in, actions);
        const bool mic_mark = ui::last_open_mic_mark().kind != 0;   // [3.5 PS4-11] the heartbeat gate: this frame showed "Mikrofon acik"
        draw_stylus_cursor(in);   // [3.5 PS4-9] where R2 touches (the Switch's KS-ZR cursor), over the DS screens
        ime_.after_draw(frame_no_, in.state == AppState::Match || in.state == AppState::MatchMenu || session_ || starter_.busy(), [] { return user_of_pad(-1); });   // [3.5 PS4-KLAVYE]
        if (ime_.running() != ime_was_running_) {   // [3.5 PS4-11] RV-E7: no open microphone behind the system keyboard
            ime_was_running_ = ime_.running();
            voice_gap_skip_ = true;   // the loop is busy while it is up, not suspended
            if (ime_was_running_) voice_.before_system_keyboard();
        }
        if (auto_) draw_test_overlay(auto_->overlay());   // TEST measurement only (round 8)
        // [3.7 Y-PS4IZLE] the menu sounds (B1): this frame's events, played after the frame's actions below (sfx_play), so a press on
        // "Menü sesleri" or on a candidate set already sees the new choice (the desktop's and the Switch's order). Ruling 289: on,
        // although the console has not been heard yet (the owner's trial in docs/v37/Y-PS4IZLE.md).
        const int sfx_n = ui::take_menu_sfx(sfx_ev_, 4);
        ImGui::Render();
        ps4draw::render(ImGui::GetDrawData(), renderer_, &draw_rep_);   // [3.5 PS4-CIZIM] in place of ImGui_ImplSDLRenderer2_RenderDrawData
        draw_log(now, in);
        if (auto_ && auto_->want_screenshot(now)) {   // TEST only, once on Ana ekran (before the session): K-FONT self-check
            auto_->screenshot_done();
            const std::string l = screenshot_stats(renderer_, auto_->out_dir() + "/home.bmp");
            hlog(true, "%s", l.c_str());
            auto_->add_check_line(l);
        }
        fhost_.burn_check_load(&mono_now_s);   // [3.7 Y-PS4FILTRE2] a check with no stepping session: the emulation's share (else nothing)
        const double hold_s = present_hold(now, in);
        // [3.5 PS4-CIZIM-2] a frame whose UI upload failed twice is not shown: the previous good frame stays on screen (at
        // most 2 frames in a row, then it is shown anyway); the frame time is kept by a short sleep instead of the vsync
        if (draw_rep_.frame_failed && draw_kept_run_ < 2) {
            ++draw_kept_run_;
            ++draw_kept_total_;
            const double left_ms = 16.6 - (mono_now_s() - t_draw0) * 1e3;
            if (left_ms > 1.0) SDL_Delay(Uint32(left_ms));
        } else {
            draw_kept_run_ = 0;
            SDL_RenderPresent(renderer_);
        }
        voice_.after_frame_drawn(mic_mark);   // [3.5 PS4-11] the heartbeat gate (voice/ui_heartbeat.h): this frame is on screen
        const double t_present = mono_now_s();
        filter_after_present(in, now, t_present, hold_s);   // [3.7 Y-PS4FILTRE2]
        if (session_) host::common::pace_presented(pace_, t_present, *session_, host::common::pace_plays(in, *session_),
                                                       draw_kept_run_ == 0);   // [3.7 X-AKIS], [X-ODA H-121] a kept frame is not a new picture
        if (t_present - port_line_s_ >= 10.0) {   // [3.5 PS4-SES-PORT] the three audio ports, one app20.log line every 10 s
            port_line_s_ = t_present;
            log_port_line();
        }
        if (auto_) auto_->on_present(t_draw0, t_present, hold_s);
        if (frame_no_ == 0) {
            hlog(true, "first frame drawn: UI + present %.1f ms", (t_present - t_draw0) * 1e3);
            hlog(true, "imgui textures after the first frame: %s", imgui_texture_list().c_str());
        }

        last_in_ = in;
        ++frame_no_;
        for (const auto& a : actions) app_->apply(a);
        sfx_play(sfx_n);   // [3.7 Y-PS4IZLE]
        app::AppRequests req = app_->take_requests();
        if (session_) {
            const double ta = mono_now_s();
            session_->after_present();
            const double tb = mono_now_s();
            last_pace_wait_s_ = tb - ta;
            if (auto_) auto_->on_after_present(tb, session_.get());
        } else {
            last_pace_wait_s_ = 0.0;
        }
        exec_requests(req, in);
        return !quit_;
    }

    // The PRESENT HOLD. Round 7 held the present to 14 ms after the frame start; round 8 (docs/v35/PS4-8.md 0g) uses the
    // present pacer of ps4/src/pace_rules.h: the target follows start + 14 ms through a slow phase lock, so the presents keep
    // the DS period although the console's 2 ms sleep grid moves the frame starts by up to 2 ms. Single-player and party
    // matches only (audio-paced kinds: rooms keep presenting at once, PS4-10; replays too). Nothing the session computes
    // depends on it (the present is not an input of the emulation). Sleeps only where the console's sleep cannot overshoot
    // (SDL_Delay(n) returns up to 2 ms after n: it sleeps n = left - 2.5 ms), spins the rest. Returns the seconds held
    // (TEST: frames.csv hold_us).
    // [3.5 PS4-CIZIM] TEST builds: once per second while a menu, board or card is up (not during play), one "draw:" line in
    // ps4_host.log (ps4/src/ps4_draw.h: ImDrawData totals, display size, framebuffer scale, the last clip rect, the vertex bytes,
    // flushes and every failed SDL render call with the first error text); a frame with an SDL error is logged at once.
    void draw_log(double now, const UiFrameInput& in) {
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
        draw_err_total_ += draw_rep_.sdl_errors;
        draw_retries_total_ += draw_rep_.retries;   // [3.5 PS4-CIZIM-2]
        draw_retries_ok_total_ += draw_rep_.retries_ok;
        if ((draw_prev_state_ == AppState::Match || draw_prev_state_ == AppState::MatchMenu) && in.state != AppState::Match && in.state != AppState::MatchMenu) {   // [3.5 PS4-CIZIM-2] after a game: the session's totals
            const ps4draw::Ring g = ps4draw::ring_stats();
            hlog(false, "draw: after game: errors_total %llu retries %llu retries_ok %llu kept_frames %llu ring %d x %u held %u uploads %u oversize %u max_upload %u",
                 (unsigned long long)draw_err_total_, (unsigned long long)draw_retries_total_, (unsigned long long)draw_retries_ok_total_,
                 (unsigned long long)draw_kept_total_, g.ring, g.slot, g.held, g.uploads, g.oversize, g.max_upload);
        }
        draw_prev_state_ = in.state;
        const bool menu_up = in.state != AppState::Match || ui::last_quit_card().open;
        const bool err_now = draw_rep_.sdl_errors > 0 && draw_err_lines_ < 20;
        if ((menu_up && now - draw_log_at_ >= 1.0) || err_now) {
            draw_log_at_ = now;
            if (err_now) ++draw_err_lines_;
            // [3.5 PS4-KOL] the card state is part of the line: which problem card the app asks for (the crash card of PS4-COKME-KART) and
            // whether the quit card is open, so a frame with a card that is "up" but not drawn shows in the numbers next to its size
            // [3.5 PS4-CIZIM-2] plus the frames kept on screen after a failed upload (kept_frames)
            hlog(false, "%s errors_total %llu kept_frames %llu state %d problem %s quit_card %s", ps4draw::line(ImGui::GetDrawData(), draw_rep_, (long long)frame_no_).c_str(),
                 (unsigned long long)draw_err_total_, (unsigned long long)draw_kept_total_, int(in.state),
                 in.problem ? app::problem_code(in.problem->code) : "none", ui::last_quit_card().open ? "open" : "no");
        }
#else
        (void)now;
        (void)in;
#endif
    }

    // [3.7 Y-PS4FILTRE2] a session plays and its frames count for the filter watchdog (the Switch's session_live_now): in game, not
    // paused, the relay not stalled or connecting
    bool session_live_now(const UiFrameInput& in) const {
        if (!session_ || !(in.state == AppState::Match || in.state == AppState::MatchMenu)) return false;
        const session::SessionStats& st = session_->stats();
        return session_->phase() == session::SessionPhase::InGame && !in.match.paused && st.relay_state != "stalled" &&
               st.relay_state != "connecting";
    }
    // [3.7 Y-PS4FILTRE2] once per presented frame: the display filter's check / watchdog sample (present/filter_guard.h). local_ms = this
    // console's own cost of the frame: from the frame's start to the end of its present, without the present pacer's hold (the session's
    // own pacing wait comes after the present, in after_present). The frames that are not normal play are marked as on the desktop.
    void filter_after_present(const UiFrameInput& in, double frame_start, double t_present, double hold_s) {
        present::FrameSample fs;
        fs.now_s = t_present;
        fs.visible = true;   // the console shows the app whenever it runs (a suspended app does not run its loop)
        fs.session_live = session_live_now(in);
        fs.session = session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu);   // [3.7 Y-OYUNFILTRE] a check measures its played frames only
        if (fs.session) fs.session_frames = session_->stats().frames;
        present::PlayPhase ph;
        ph.round_decided = in.match.ram.valid && in.match.ram.decided;
        ph.round_end_screen = in.match.ok_wait.active;
        const UiReplayPlayer& pl = in.replay.player;
        ph.fast = in.match.spect.catching_up ||
                  (in.match.kind == MatchKind::Replay && (pl.speed > 1 || pl.seeking || pl.paused || pl.ended));
        fs.not_play = present::not_play_of(ph);
        fs.local_ms = std::max(0.0, (t_present - frame_start - hold_s) * 1e3);
        if (fs.session_live && fs.not_play == 0 && in.match.kind != MatchKind::Replay) fhost_.play_step(meter_step_ms_);
        fhost_.after_present(fs);
    }

    host::common::PaceMeter pace_;   // [3.7 X-AKIS] how even the pictures are, one log line a minute (docs/v37/X-AKIS.md)
    double present_hold(double frame_start, const UiFrameInput& in) {
        const bool match = in.state == AppState::Match || in.state == AppState::MatchMenu;
        const bool audio_paced = in.match.kind == MatchKind::Single || in.match.kind == MatchKind::Party;
        if (!session_ || !match || !audio_paced) {
            pacer_.reset();
            return 0.0;
        }
        const double deadline = pacer_.target(frame_start, last_pace_wait_s_ < kBehindWaitS);
        const double t0 = mono_now_s();
        if (t0 >= deadline) return 0.0;
        if (!hold_logged_) {
            hold_logged_ = true;
            hlog(false, "present pacer: on (target start + %.1f ms, phase-locked, clamp %.1f..%.1f ms; behind: %.1f ms; docs/v35/PS4-8.md 0g)",
                 ps4::PresentPacer::kHoldS * 1e3, ps4::PresentPacer::kMinS * 1e3, ps4::PresentPacer::kMaxS * 1e3,
                 ps4::PresentPacer::kCatchUpS * 1e3);
        }
        for (;;) {
            const double left = deadline - mono_now_s();
            if (left <= 0.0) break;
            if (left > 0.0035) SDL_Delay(Uint32((left - 0.0025) * 1e3));
        }
        ++held_frames_;
        return mono_now_s() - t0;
    }

#ifndef __ORBIS__
    // Desk check only (round 8, the ruling-133 test of the frame-11640 fix): BLT2_PS4_HOST_PAUSE=<DS frame>,<seconds> opens
    // the Tab menu (the single-player match pauses, as in the 0107 console run) once the session has run that many frames,
    // and closes it after that many seconds. The digests of such a run must equal a run without the pause.
    void host_pause_check(double now) {
        static long long at = -2;
        static double secs = 0;
        if (at == -2) {
            at = -1;
            if (const char* e = std::getenv("BLT2_PS4_HOST_PAUSE")) {
                double d = 0;
                if (std::sscanf(e, "%lld,%lf", &at, &d) == 2 && at > 0 && d > 0) secs = d;
                else at = -1;
            }
        }
        if (at < 0 || !session_) return;
        if (host_pause_t_ < 0 && last_in_.state == AppState::Match && session_->stats().frames >= uint64_t(at)) {
            host_pause_t_ = now;
            pending_actions_.push_back(make_action(UiActionKind::MenuOpen));
            hlog(true, "host desk check: Tab menu opened at DS frame %llu (pause %.1f s)", (unsigned long long)session_->stats().frames, secs);
        } else if (host_pause_t_ >= 0 && !host_pause_done_ && now - host_pause_t_ >= secs) {
            host_pause_done_ = true;
            pending_actions_.push_back(make_action(UiActionKind::MenuClose));
            hlog(true, "host desk check: Tab menu closed at DS frame %llu", (unsigned long long)session_->stats().frames);
        }
    }
    double host_pause_t_ = -1;
    bool host_pause_done_ = false;
#endif

    // Round 8, TEST measurement only: the SPEED readout in large digits in the top-left corner (the DS screens are centred),
    // so the owner can compare it with the game's own match clock at a glance: real seconds since the battle round started
    // (from the RTC, not from the frame counter), the game's own battle clock since then (its RAM, 1/60 s), DS frames since
    // then, and DS frames per real second.
    void draw_test_overlay(const ps4::OverlayInfo& o) {
        if (!o.show) return;
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const float big = 84.0f, small = 40.0f;
        const ImU32 fg = IM_COL32(255, 230, 60, 255), sh = IM_COL32(0, 0, 0, 255), lab = IM_COL32(230, 230, 230, 255);
        char l1[64], l2[64], l3[64], l4[64];
        std::snprintf(l1, sizeof l1, "%.1f", o.round_rtc_s);
        if (o.game_clock_s >= 0) std::snprintf(l2, sizeof l2, "%.1f", o.game_clock_s);
        else std::snprintf(l2, sizeof l2, "-");
        std::snprintf(l3, sizeof l3, "%llu", (unsigned long long)o.round_frames);
        std::snprintf(l4, sizeof l4, "%.2f", o.fps_rtc);
        const struct { const char* label; const char* value; } rows[4] = {
            {"GERÇEK SANİYE (tur başından)", l1}, {"OYUNUN SAATİ (tur başından)", l2}, {"DS KARESİ (tur başından)", l3},
            {"KARE / GERÇEK SANİYE", l4}};
        float y = 36.0f;
        dl->AddRectFilled(ImVec2(24, 24), ImVec2(600, 24 + 4 * (small + big + 18) + 12), IM_COL32(0, 0, 0, 170), 12.0f);
        for (const auto& r : rows) {
            dl->AddText(nullptr, small, ImVec2(40, y), lab, r.label);
            y += small + 2;
            dl->AddText(nullptr, big, ImVec2(43, y + 3), sh, r.value);
            dl->AddText(nullptr, big, ImVec2(40, y), fg, r.value);
            y += big + 16;
        }
    }

private:
    UiWindow window_metrics() const {
        int dw = kWidth, dh = kHeight;
        SDL_GetRendererOutputSize(renderer_, &dw, &dh);
        UiWindow m;
        m.fb_w = dw > 0 ? dw : kWidth;
        m.fb_h = dh > 0 ? dh : kHeight;
        m.dpi_scale = 1.0f;
        m.fullscreen = true;
        return m;
    }

    void ensure_ds_textures(bool linear) {
        if (ds_top_tex_ && ds_bot_tex_) return;
        ds_up_valid_ = false;   // [3.5 PS4-CIZIM] new textures hold nothing yet
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, linear ? "linear" : "nearest");
        ds_top_tex_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 256, 192);
        ds_bot_tex_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 256, 192);
        // the core's alpha byte is not 0xFF: copy, never blend (PS4-5)
        if (ds_top_tex_) SDL_SetTextureBlendMode(ds_top_tex_, SDL_BLENDMODE_NONE);
        if (ds_bot_tex_) SDL_SetTextureBlendMode(ds_bot_tex_, SDL_BLENDMODE_NONE);
    }
    void destroy_ds_textures() {
        if (ds_top_tex_) SDL_DestroyTexture(ds_top_tex_);
        if (ds_bot_tex_) SDL_DestroyTexture(ds_bot_tex_);
        ds_top_tex_ = ds_bot_tex_ = nullptr;
        ds_up_valid_ = false;
    }

    // [3.6 PS4-MIK-YOK-YAZI] one warning toast each, once per run: the console refused the microphone (the owner's text: the others cannot hear
    // you), and the game's sound device could not be opened (until now a log line only). Texts live in app_state.cpp (UiActionKind::HostNotice).
    void send_host_notices() {
        if (!notice_mic_ && voice_.available() && ps4voice::mic_unavailable()) {
            notice_mic_ = true;
            app_->apply(make_action(UiActionKind::HostNotice, {}, 1));
        }
        if (!notice_audio_ && session_ && session_->stats().audio_open_fails > 0 && session_->stats().audio_device_missing) {
            notice_audio_ = true;
            hlog(true, "game sound could not be opened (%u failed tries)", unsigned(session_->stats().audio_open_fails));
            app_->apply(make_action(UiActionKind::HostNotice, {}, 2));
        }
    }

    UiFrameInput build_frame_input(double now, float dt) {
        UiFrameInput in = app_->snapshot();
        voice_.fill(in);   // [3.5 PS4-11] link, who speaks, own talking, the microphone, the gesture
        app_->voice_activity(in.voice);   // [3.6 G-ONE-CIKAN] who talks now, for the match recording's markers
        // [3.5 PS4-SES-PORT] the console refused the microphone (in backoff) or the run used its opens: the voice screens and the Tab
        // menu say so for as long as it lasts (the shared owner clears its own "failed" when push-to-talk is let go)
        if (voice_.available() && ps4voice::mic_unavailable()) in.voice.mic_failed = in.voice.mic_refused = true;   // [3.6 PS4-MIK-YOK-YAZI] mic_refused: the console says no
        if (voice_.available()) in.voice.ptt_pad_label = ps4voice::ptt_label(voice_.ptt_button());   // L2, not the Switch's ZL
        in.timing.time_s = now;
        in.timing.dt_s = dt;
        in.timing.frame = frame_no_;
        in.window = window_metrics();
        in.input.last_device = InputDevice::Pad;
        in.input.pads_connected = int(pads_.size());
        in.input.menu_chord_progress =
            (in.state == AppState::Match && chord_held_) ? std::clamp(chord_hold_sec_ / kMenuChordHoldSec, 0.0f, 1.0f) : 0.0f;
        in.input.quit_chord = quit_chord_pulse_;
        quit_chord_pulse_ = false;
        in.input.sonan_hide_shortcut = sonan_hide_pulse_;   // [3.6 D-SAHIP-CEVAP DAR-2] one frame
        sonan_hide_pulse_ = false;
        in.input.matris_shortcut = matris_pulse_;   // [3.5 KUCUK-2] one frame
        matris_pulse_ = false;
        in.match.ds_rect = default_ds_rect(in.window.fb_w, in.window.fb_h);
        in.match.ds_texture_top = uint64_t(reinterpret_cast<uintptr_t>(ds_top_tex_));
        in.match.ds_texture_bottom = uint64_t(reinterpret_cast<uintptr_t>(ds_bot_tex_));
        if (session_) {
            const session::SessionStats& st = session_->stats();
            in.match.fps = pace_.shown.fps();   // [3.7 X-ODA H-121] pictures shown
            in.match.emu_ms = st.emu_ms_avg;
            in.match.input_delay_L = st.input_delay_L;
            in.match.own_rtt_ms = st.own_rtt_ms;
            in.match.net_late = st.net_late;
            in.room.input_delay_L = st.input_delay_L;
            in.match.paused = in.state == AppState::MatchMenu && in.match.kind != MatchKind::Room && !in.match.menu_runs;   // [3.7 M-DONUS]
            if (in.state == AppState::Match || in.state == AppState::MatchMenu) {
                session::ram_view::read(session_->main_ram(), session_->main_ram_size(), session_->rom_known(), in.match.ram);
                session_->read_ok_wait(in.match.ok_wait);
                session_->read_leave_guard(in.match.leave_guard);
                session_->read_karne(in.match.karne);
                app_->match_karne(in.match.karne);   // [3.6 G-ONE-CIKAN-2]
                session_->read_local_keys(in.match.local_keys);
            }
        }
        // [3.5 PS4-KOL] the crash card (PS4-COKME-KART): its "Ayrıntı" row is the card's default focus, so circle (confirm) opened a technical line
        // and only cross (back) or a walk to the close mark dismissed it. Without that row (the line is in app20.log anyway: "[problem] crashed")
        // the close mark is the default focus: circle dismisses the card, cross too
        if (in.problem && in.problem->code == ProblemCode::Crashed) in.problem->detail.clear();
        fhost_.fill(in.display, now);   // [3.7 Y-PS4FILTRE2] what the PS4 offers, the check, what the screen shows
        return in;
    }

    void open_pad(int index) {
#ifndef __ORBIS__
        if (!g_vpads.empty() && !SDL_JoystickIsVirtual(index)) return;   // [3.5 PS4-ARAYUZ] the twin with fake pads reads no real pad of this Mac
#endif
        ensure_pad_mapping(index);   // [3.5 PS4-9] always ours, before the pad opens
        if (!SDL_IsGameController(index)) {
            hlog(true, "pad %d: not a game controller even with the mapping", index);
            return;
        }
        SDL_GameController* gc = SDL_GameControllerOpen(index);
        if (!gc) return;
        SDL_Joystick* joy = SDL_GameControllerGetJoystick(gc);
        const SDL_JoystickID jid = joy ? SDL_JoystickInstanceID(joy) : -1;
        for (const auto& p : pads_)
            if (p.info.id == jid) {
                SDL_GameControllerClose(gc);
                return;
            }
        OpenPad p;
        p.gc = gc;
        p.info.id = jid;
        p.info.index = index;
        const char* nm = SDL_GameControllerName(gc);
        p.info.name = nm ? nm : "";
        char guid[64] = {};
        SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(joy), guid, sizeof guid);
        p.info.guid = guid;
        pads_.push_back(p);
        app::RawInput raw;
        raw.kind = app::RawInput::Kind::PadAdded;
        raw.pad = p.info;
        app_->on_raw_input(raw);
        hlog(true, "pad open: id %d '%s'%s; %d pads now", int(jid), p.info.name.c_str(), pad_place_text(int(jid)).c_str(), int(pads_.size()));
    }
    // [3.5 PS4-KOL] " (login place P)" on the console (the driver knows it); never the user's id
    static std::string pad_place_text(int jid) {
#ifdef __ORBIS__
        int place = -1;
        if (PS4_PadInfo(jid, nullptr, &place, nullptr) == 0) return std::string(" (login place ") + std::to_string(place) + ")";
#else
        (void)jid;
#endif
        return std::string();
    }
    void close_pad(SDL_JoystickID jid, const char* why = "removed") {
        for (auto it = pads_.begin(); it != pads_.end(); ++it) {
            if (it->info.id != jid) continue;
            app::RawInput raw;
            raw.kind = app::RawInput::Kind::PadRemoved;
            raw.pad = it->info;
            app_->on_raw_input(raw);
            if (it->gc) SDL_GameControllerClose(it->gc);
            pads_.erase(it);
            hlog(true, "pad closed: id %d (%s); %d pads left", int(jid), why, int(pads_.size()));
            return;
        }
    }
    // [3.5 PS4-KOL] twice a second: which open pads answer (a pad that was switched off stands neutral in the driver; outside a game it is let
    // go after 3 s, ps4_padwatch.h) and who is signed in (places, never ids). One log line per change.
    void poll_pads(double now) {
        if (now - pad_poll_s_ < 0.5) return;
        pad_poll_s_ = now;
        std::vector<ps4pad::PadSnap> snaps;
        for (const auto& p : pads_) {
            ps4pad::PadSnap sn;
            sn.id = int(p.info.id);
#ifdef __ORBIS__
            int place = -1, away = 0;
            if (PS4_PadInfo(sn.id, nullptr, &place, &away) == 0) {
                sn.place = place;
                sn.away = away != 0;
            }
#else
            sn.away = vpad_is_away(sn.id);
#endif
            snaps.push_back(sn);
        }
        for (auto& p : pads_)
            for (const auto& sn : snaps)
                if (sn.id == int(p.info.id)) p.away = sn.away;
        const bool in_game = session_ && is_session_state(app_->state());
        for (const ps4pad::WatchAction& a : away_watch_.update(now, snaps, in_game)) {
            hlog(true, "pad: %s", a.line().c_str());
            if (a.kind != ps4pad::WatchAction::Kind::Drop) continue;
            close_pad(SDL_JoystickID(a.id), "away outside a game");
            if (session_) {   // the game's own pad table hears of it as the Switch host's resync does
                SDL_Event e{};
                e.type = SDL_CONTROLLERDEVICEREMOVED;
                e.cdevice.which = SDL_JoystickID(a.id);
                pad_to_session(e);
            }
        }
#ifdef __ORBIS__
        OrbisUserServiceLoginUserIdList list;
        std::memset(&list, 0xFF, sizeof list);
        if (sceUserServiceGetLoginUserIdList(&list) == 0) {
            const std::string t = login_watch_.update(ps4pad::LoginWatch::mask_of(reinterpret_cast<const int32_t*>(list.userId), ORBIS_USER_SERVICE_MAX_LOGIN_USERS));
            if (!t.empty()) {
                hlog(true, "%s", t.c_str());
                mic_reprobe_check();
            }
        }
#endif
    }
#ifdef __ORBIS__
    // [3.5 PS4-KOL] the login list changed: the microphone probe tried the users that were signed in when it ran. A user who signs in later
    // is only tried when nothing worked so far; when the user of the working combination signed out, the capture would be refused, so
    // the probe runs again (the capture opens only once it is done)
    void mic_reprobe_check() {
        if (g_voice.novoice || !ps4voice::fns().in_ok()) return;
        const ps4voice::ProbeState ps = ps4voice::probe_state();
        int32_t ids[8];
        const int n = voice_login_users(ids, 8);
        const std::vector<int32_t> now_users(ids, ids + n);
        if (ps4pad::mic_reprobe_wanted(ps.done, ps.running, ps.have_best, ps.best.user, ps.best.user == ps4voice::kUserSystem, g_probe_users, now_users)) {
            hlog(true, "mic probe: the login users changed since it ran; it runs again");
            start_mic_probe("login users changed");
        }
    }
#endif
    OpenPad* pad_of(SDL_JoystickID jid) {
        for (auto& p : pads_)
            if (p.info.id == jid) return &p;
        return nullptr;
    }
    static uint32_t held_buttons(SDL_GameController* gc) {
        uint32_t m = 0;
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX && b < 32; ++b)
            if (gc && SDL_GameControllerGetButton(gc, static_cast<SDL_GameControllerButton>(b))) m |= 1u << b;
        return m;
    }
    app::PadInfo pad_info_for(SDL_JoystickID jid) const {
        for (const auto& p : pads_)
            if (p.info.id == jid) return p.info;
        app::PadInfo none;
        none.id = jid;
        return none;
    }

    bool pump_events(float dt) {
        const AppState state = last_in_.state;
        const bool session_live = session_ && is_session_state(state);
        const bool in_listen = last_in_.controls.listening.active;
        host::common::bomb_turbo_frame(*app_);   // [3.6 TURBO-BOMBA, TURBO-AYAR] the turbo in force (setting and room), every frame
        // [3.5 PS4-KLAVYE] while the system keyboard is open every button is its own; afterwards a button it had (the circle that
        // confirmed it) counts again only once let go, so neither the sheet nor ImGui sees that press a second time
        for (auto& p : pads_) p.mute = ime_.running() ? ~0u : (p.mute & held_buttons(p.gc));
        SDL_Event ev{};
        while (SDL_PollEvent(&ev)) {
            const bool in_match_play = state == AppState::Match && !last_in_.match.leave_guard.asking &&
                                       last_in_.match.kind != MatchKind::Replay;
            if (ev.type == SDL_QUIT) {
                hlog(true, "SDL_QUIT: clean shutdown");
                app_->apply(make_action(UiActionKind::Quit));
                quit_ = true;
                return false;
            }
            if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_JOYDEVICEADDED) {
                if (ev.type == SDL_JOYDEVICEADDED) open_pad(ev.jdevice.which);
                if (session_) session_->handle_sdl_event(ev);
                continue;
            }
            if (ev.type == SDL_CONTROLLERDEVICEREMOVED) {
                close_pad(ev.cdevice.which);
                if (session_) pad_to_session(ev);
                continue;
            }
            // round 8, TEST measurement only: the run is unattended; a touched pad must not open the Tab menu (0107: an
            // 18.7 s pause in the window) or reach the UI. Counted (SPEED line: pad events ignored).
            if (auto_ && auto_->active() && (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP ||
                                            ev.type == SDL_CONTROLLERAXISMOTION || ev.type == SDL_JOYBUTTONDOWN ||
                                            ev.type == SDL_JOYBUTTONUP || ev.type == SDL_JOYAXISMOTION ||
                                            ev.type == SDL_JOYHATMOTION)) {
                if (ev.type != SDL_CONTROLLERAXISMOTION && ev.type != SDL_JOYAXISMOTION) auto_->note_pad_event_ignored();
                continue;
            }
            if (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP) {   // [3.5 PS4-KLAVYE]
                OpenPad* op = pad_of(ev.cbutton.which);
                const uint32_t bit = ev.cbutton.button < 32 ? (1u << ev.cbutton.button) : 0u;
                if (op && ev.type == SDL_CONTROLLERBUTTONUP && !ime_.running()) op->mute &= ~bit;
                if (op && ev.type == SDL_CONTROLLERBUTTONDOWN && (op->mute & bit)) continue;
                if (ev.type == SDL_CONTROLLERBUTTONDOWN && !in_match_play) ime_.note_press(frame_no_, user_of_pad(ev.cbutton.which));
            }
            // the touch-pad click (SDL "back") held 0.6 s: the Tab menu in a match, the quit card on Ana ekran (the Switch's "-" hold).
            // [3.5 PS4-9] With local players (the Parti board, a room carrying them, a Parti Modu match) only pad 1's click does this; another
            // pad's click in a match reaches the game as its DS Select (the Switch's rule, swparty.h)
            const bool back_btn = (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP) &&
                                  ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK;
            const bool menu_pad = !back_btn || switch_host::swparty::pad_drives_menus(menu_pads(), is_p1_pad(ev.cbutton.which));
            if (back_btn && !menu_pad && ev.type == SDL_CONTROLLERBUTTONDOWN && (in_match_play || state == AppState::Home || state == AppState::MatchMenu))
                hlog(false, "[swparty][menu] touch-pad click of pad id=%d ignored (screen=%s): only P1 drives the menus", int(ev.cbutton.which), to_string(state));
            if (back_btn && menu_pad && ev.type == SDL_CONTROLLERBUTTONDOWN) {
                if (in_match_play || state == AppState::Home) {
                    chord_held_ = true;
                    chord_hold_sec_ = 0.0f;
                    chord_fired_ = false;
                    chord_origin_ = in_match_play ? switch_host::small::ChordWhere::Match : switch_host::small::ChordWhere::Home;
                } else if (state == AppState::MatchMenu) {
                    pending_actions_.push_back(make_action(UiActionKind::MenuClose));
                    continue;
                }
            } else if (back_btn && menu_pad) {
                chord_held_ = false;
                chord_hold_sec_ = 0.0f;
                chord_fired_ = false;
            }
            // [3.5 KUCUK-2, ruling 239] L3 opens "Patlatma skorları" in every kind of game (a replay too): taken by the host, never the game's; the UI
            // decides whether it may (only while dead, between rounds, for a watcher). A player who bound L3 keeps that binding.
            if (state == AppState::Match && ev.type == SDL_CONTROLLERBUTTONDOWN && ev.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSTICK &&
                app::matris_shortcut(app_->settings()).pad && switch_host::swparty::pad_drives_menus(menu_pads(), is_p1_pad(ev.cbutton.which))) {
                matris_pulse_ = true;
                continue;
            }
            // [3.6 D-SAHIP-CEVAP DAR-2] R3 (the right stick's click; or the button the player chose on Kontroller) hides and shows the Son An board: taken by the
            // host, never the game's. A player who bound it to a DS key, push-to-talk or L3 keeps that binding (sonan_hide_shortcut().pad is empty).
            if (state == AppState::Match && ev.type == SDL_CONTROLLERBUTTONDOWN) {
                const std::string sonan_btn = app::sonan_hide_shortcut(app_->settings()).pad;
                if (!sonan_btn.empty() && ev.cbutton.button == SDL_GameControllerGetButtonFromString(sonan_btn.c_str()) &&
                    switch_host::swparty::pad_drives_menus(menu_pads(), is_p1_pad(ev.cbutton.which))) {
                    sonan_hide_pulse_ = true;
                    continue;
                }
            }
            if (in_match_play) {
                // [3.5 PS4-11] ruling 75: a trigger the "Hep acik" gesture holds (L2 + R2) reaches the game no more
                if (session_ && (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP ||
                                 ev.type == SDL_CONTROLLERAXISMOTION) && !voice_.swallow_trigger(ev))
                    pad_to_session(ev);
                continue;
            }
            if (session_live && (ev.type == SDL_CONTROLLERBUTTONUP || p1_map_.trigger_up(ev))) pad_to_session(ev);   // releases reach the game
            // [3.5 PS4-11] the voice push-to-talk binding (Sesli sohbet, the Tab menu): only a button nothing else uses reaches the app
            // (switch_buttons.h: never R2 (the stylus), the touch-pad click, a game key); L2 comes as a trigger axis; cross cancels
            if (last_in_.voice.binding_pad && (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERAXISMOTION)) {
                voice_binding_event(ev);
                continue;
            }
            if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                const char* bname = SDL_GameControllerGetStringForButton(static_cast<SDL_GameControllerButton>(ev.cbutton.button));
                app::RawInput raw;
                raw.kind = app::RawInput::Kind::PadButtonDown;
                raw.button_name = bname ? bname : "";
                // [3.5 PS4-ARAYUZ] ruling 268: the app reads a guest's name sheet with "a" = confirm and "b" = cancel (app_state.cpp
                // guest_entry_pad); on the PS4 circle confirms and cross cancels, so while the sheet is
                // open the two names trade places. Anywhere else the names stay the physical buttons (the rebinding board stores them).
                if (last_in_.guest_entry.open && (raw.button_name == "a" || raw.button_name == "b")) raw.button_name = raw.button_name == "a" ? "b" : "a";
                raw.pad = pad_info_for(ev.cbutton.which);
                app_->on_raw_input(raw);
                if (in_listen) continue;
            }
            ImGui_ImplSDL2_ProcessEvent(&ev);
        }
        const bool match_owns_input = state == AppState::Match && !last_in_.match.leave_guard.asking;
        // [3.5 PS4-9] (the Switch's W9 V2 rule) a "-" hold counts on the kind of screen where it was pressed: one still held when a game
        // ends must not go on counting on Ana ekran and open the quit card by itself
        if (chord_held_) {
            const switch_host::small::ChordWhere now_where =
                match_owns_input ? switch_host::small::ChordWhere::Match
                : state == AppState::Home ? switch_host::small::ChordWhere::Home : switch_host::small::ChordWhere::Other;
            if (!switch_host::small::chord_counts(chord_origin_, now_where) && now_where != switch_host::small::ChordWhere::Other) {
                chord_held_ = false;
                chord_hold_sec_ = 0.0f;
                chord_fired_ = false;
            }
        }
        if (match_owns_input && chord_held_) {
            chord_hold_sec_ += dt;
            if (!chord_fired_ && chord_hold_sec_ >= kMenuChordHoldSec) {
                chord_fired_ = true;
                chord_held_ = false;
                pending_actions_.push_back(make_action(UiActionKind::MenuOpen));
            }
        } else if (state == AppState::Home && chord_held_) {
            chord_hold_sec_ += dt;
            if (!chord_fired_ && chord_hold_sec_ >= kMenuChordHoldSec) {
                chord_fired_ = true;
                chord_held_ = false;
                quit_chord_pulse_ = true;
            }
        } else if (!match_owns_input) {
            chord_held_ = false;
            chord_hold_sec_ = 0.0f;
        }
        // [3.5 PS4-11] push-to-talk, the "Hep acik" gesture and the voice devices, before the stylus reads R2 (the gesture's press
        // cancels the R2 touch in the same frame)
        update_voice(state);
        // [3.5 PS4-9] the right-stick stylus while the game owns the input (not over the Tab menu, the leave card, a replay bar or the keyboard)
        const bool stylus_ctx = match_owns_input && last_in_.match.kind != MatchKind::Replay && !ime_.running();
        if (stylus_ctx && session_) update_stylus(dt);
        else release_match_pointers();
        return true;
    }

    // [3.5 PS4-11] once per frame (voice_host_switch.h; the Switch's update_voice): push-to-talk, the gesture, the devices' wishes
    void update_voice(AppState state) {
        if (!voice_.available() || !app_) return;
        std::vector<switch_host::VoicePad> vp;
        vp.reserve(pads_.size());
        for (const auto& p : pads_)
            if (p.gc && SDL_GameControllerGetAttached(p.gc)) vp.push_back({p.info.id, p.gc});
        const bool keyboard = ime_.running();
        const bool binding = last_in_.controls.listening.active;
        const bool board = state == AppState::Voice || state == AppState::MatchMenu;
        // [PS4-MIK-1] Sesli sohbet opened while no probe ever heard signal: probe again (the owner talks while it runs)
        if (state == AppState::Voice && voice_board_prev_ != AppState::Voice) {
            const ps4voice::ProbeState ps = ps4voice::probe_state();
            if (ps.done && !ps.have_best && !ps.running)
                start_mic_probe("Sesli sohbet opened");
        }
        voice_board_prev_ = state;
        voice_.update(*app_, vp, true, keyboard, binding, board, session_ != nullptr || starter_.busy(), mono_now_s());
        if (const int t = voice_.take_toggle(); t >= 0) {   // ruling 75: this run only (RV-E3), a toast (VoiceToggleOpenMic)
            hlog(false, "[blt2][ps4][voice] Hep acik %s (L2 + R2)", t ? "on" : "off");
            app_->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, t));
        }
        SDL_JoystickID rel_pad = -1;
        if (voice_.take_trigger_release(&rel_pad) && session_ && is_session_state(state)) {
            // the frame the gesture took the triggers: what they held for the game (a DS key a player bound to one) lets go
            for (const SDL_GameControllerAxis ax : {SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_CONTROLLER_AXIS_TRIGGERRIGHT}) {
                SDL_Event rel{};
                rel.type = SDL_CONTROLLERAXISMOTION;
                rel.caxis.timestamp = SDL_GetTicks();
                rel.caxis.which = rel_pad;
                rel.caxis.axis = Uint8(ax);
                rel.caxis.value = 0;
                pad_to_session(rel);
            }
        }
    }

    // [3.5 PS4-11] the voice push-to-talk binding: a free button (voice_ptt_for_switch accepts it) or L2 goes to the app as the
    // binding; cross (SDL "a", the south button) cancels; R2, the touch-pad click, game keys and the stylus are swallowed
    void voice_binding_event(const SDL_Event& ev) {
        std::string name;
        if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
            if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
                pending_actions_.push_back(make_action(UiActionKind::ControlsCancelListen));
                return;
            }
            const char* bname = SDL_GameControllerGetStringForButton(static_cast<SDL_GameControllerButton>(ev.cbutton.button));
            name = bname ? bname : "";
        } else if (ev.caxis.value > 16384 && ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
            name = "lefttrigger";
        } else if (ev.caxis.value > 16384 && ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
            name = "righttrigger";
        } else {
            return;
        }
        namespace buttons = switch_host::buttons;
        const app::Settings& s = app_->settings();
        const app::PadBindings pb = s.pads.pads.empty() ? app::PadBindings{} : s.pads.pads[0];
        if (buttons::role_of(name, buttons::game_map_of(pb)) != buttons::Role::Free) {
            hlog(false, "[blt2][ps4][voice] binding: %s is used (%s), not taken", ps4voice::ptt_label(name).c_str(),
                 buttons::role_name(buttons::role_of(name, buttons::game_map_of(pb))));
            return;
        }
        app::RawInput raw;
        raw.kind = app::RawInput::Kind::PadButtonDown;
        raw.button_name = name;
        raw.pad = pad_info_for(ev.type == SDL_CONTROLLERBUTTONDOWN ? ev.cbutton.which : ev.caxis.which);
        app_->on_raw_input(raw);
    }

    // [3.7 T-CILASON 1] a pad's buttons as player 1 chose them on Kontroller (host/common/p1_pad_map.h; a session with an input config maps its pads itself)
    void pad_to_session(const SDL_Event& e) {
        const auto& pads = app_->settings().pads.pads;
        p1_map_.pass(e, pads.empty() ? app::PadBindings{} : pads.front(), [this](const SDL_Event& o) { session_->handle_sdl_event(o); });
    }

    // [3.5 PS4-9] "only P1 drives the menus" (the Switch's swparty.h rule, here for the PS4's local play): pad 1 = pads_[0]
    switch_host::swparty::MenuPads menu_pads() const {
        switch_host::swparty::MenuPads m;
        m.party_board = last_in_.state == AppState::Party;
        m.party_room = last_in_.party_room.active;
        m.party_match = is_session_state(last_in_.state) && last_in_.match.kind == MatchKind::Party;
        return m;
    }
    // [3.5 PS4-KOL] "pad 1" for the menus is the first pad that ANSWERS: while pad 1 is switched off in a game (it keeps its player, neutral)
    // another pad can open the Tab menu and leave; otherwise nobody could until it came back
    size_t lead_pad() const {
        for (size_t i = 0; i < pads_.size(); ++i)
            if (!pads_[i].away) return i;
        return 0;
    }
    bool is_p1_pad(SDL_JoystickID jid) const { return !pads_.empty() && pads_[lead_pad()].info.id == jid; }

    // [3.5 PS4-9] the stylus (the Switch's KS-ZR, host/switch/docked_stylus.h): pad 1's right stick moves the point on the lower DS screen,
    // R2 touches there: Down on the press, Move every frame while held, Up on the release. The events are the ones the session takes
    // from a mouse (its two-screen coordinates: y + 192). R2 counts by its trigger axis OR its digital button (ps4_pad.h).
    void update_stylus(float dt) {
        if (pads_.empty()) return;
        OpenPad& lp = pads_[lead_pad()];   // [3.5 PS4-KOL]
        if (!lp.gc || lp.mute != 0) return;
        SDL_GameController* gc = lp.gc;
        SDL_Joystick* joy = SDL_GameControllerGetJoystick(gc);
        const bool r2_button = joy && SDL_JoystickGetButton(joy, ps4pad::kR2) != 0;
        const int r2 = voice_.zr_cancelled(lp.info.id)   // [3.5 PS4-11] ruling 75: L2 + R2 belong to the "Hep acik" gesture: no touch
                           ? 0
                           : ps4pad::touch_key_value(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), r2_button);
        const switch_host::stylus::Step st = switch_host::stylus::step(
            stylus_, SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTX), SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTY), r2, dt);
        if (st.ev == switch_host::stylus::TouchEvent::None) return;
        SDL_Event m{};
        if (st.ev == switch_host::stylus::TouchEvent::Move) {
            m.type = SDL_MOUSEMOTION;
            m.motion.state = SDL_BUTTON_LMASK;
            m.motion.x = st.ds_x;
            m.motion.y = 192 + st.ds_y;
        } else {
            const bool down = st.ev == switch_host::stylus::TouchEvent::Down;
            m.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
            m.button.button = SDL_BUTTON_LEFT;
            m.button.state = down ? SDL_PRESSED : SDL_RELEASED;
            m.button.x = st.ds_x;
            m.button.y = 192 + st.ds_y;
        }
        if (session_) session_->handle_sdl_event(m);
    }

    // a stylus touch held when the game stops owning the input (the Tab menu, the leave card, the keyboard) is let go in the game
    void release_match_pointers() {
        const switch_host::stylus::Step up = switch_host::stylus::release(stylus_);
        if (session_ && up.ev == switch_host::stylus::TouchEvent::Up) {
            SDL_Event m{};
            m.type = SDL_MOUSEBUTTONUP;
            m.button.button = SDL_BUTTON_LEFT;
            m.button.state = SDL_RELEASED;
            m.button.x = up.ds_x;
            m.button.y = 192 + up.ds_y;
            session_->handle_sdl_event(m);
        }
    }

    // the stylus cursor on the lower DS screen, drawn last, only while the game owns the input; "docked" look (it fades 3 s after the
    // last use; the PS4 is always a TV console), the arrow of ruling 110
    void draw_stylus_cursor(const UiFrameInput& in) {
        const bool match_owns = in.state == AppState::Match && !in.match.leave_guard.asking && in.match.kind != MatchKind::Replay;
        if (!session_ || !match_owns || ime_.running()) return;
        const switch_host::stylus::CursorLook look = switch_host::stylus::cursor_look(stylus_, true);
        const UiRect& r = in.match.ds_rect;
        if (!look.visible || r.w <= 0 || r.h <= 1) return;
        const int bot_y = r.y + r.h / 2;
        const int bot_h = r.h - r.h / 2;
        const switch_host::stylus::Point p = switch_host::stylus::cursor_point(stylus_, r.x, bot_y, r.w, bot_h);
        const float rad = switch_host::stylus::cursor_radius(r.w);
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->PushClipRect(ImVec2(float(r.x), float(bot_y)), ImVec2(float(r.x + r.w), float(bot_y + bot_h)), false);
        switch_host::stylus_cursor::draw(dl, cursor_style_, ImVec2(p.x, p.y), rad, look.pressed, look.alpha);
        dl->PopClipRect();
    }

    // the pads drive ImGui's navigation (the Switch host's feed_switch_gamepad_to_imgui, PS face buttons by position)
    void feed_pads_to_imgui(ImGuiIO& io, bool enabled) {
        if (!enabled || pads_.empty()) {
            io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
            stick_nav_.reset();
            return;
        }
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        bool fa = false, fb = false, fx = false, fy = false, up = false, down = false, left = false, right = false, l1 = false,
             r1 = false;
        float lx = 0, ly = 0;
        // [3.5 PS4-9] on the Parti board, in a room with local players and in a Parti Modu match only pad 1 navigates, so the presses of
        // pads 2..8 join the party or play their bombers without clicking the menu (the Switch's rule)
        // [3.5 PS4-KOL] "pad 1" = the first pad that answers (lead_pad)
        const bool lead_only = switch_host::swparty::p1_only(menu_pads());
        const size_t lead = lead_pad();
        for (size_t pi = 0; pi < pads_.size(); ++pi) {
            if (lead_only && pi != lead) continue;
            const auto& p = pads_[pi];
            SDL_GameController* gc = p.gc;
            if (!gc || !SDL_GameControllerGetAttached(gc)) continue;
            if (p.mute != 0) continue;   // [3.5 PS4-KLAVYE] a pad whose keyboard button is still held drives nothing until let go
            // [3.5 PS4-ARAYUZ] ruling 268: circle confirms, cross goes back (the Switch's rule by position: east confirms, south cancels)
            fa |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_B) != 0;   // circle (east): confirm
            fb |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_A) != 0;   // cross (south): back
            fx |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_X) != 0;   // square
            fy |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_Y) != 0;   // triangle
            up |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP) != 0;
            down |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN) != 0;
            left |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_LEFT) != 0;
            right |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) != 0;
            l1 |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0;
            r1 |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0;
            const float ax = float(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX)) / 32767.0f;
            const float ay = float(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY)) / 32767.0f;
            if (std::fabs(ax) > std::fabs(lx)) lx = ax;
            if (std::fabs(ay) > std::fabs(ly)) ly = ay;
        }
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, fa);    // confirm: circle
        io.AddKeyEvent(ImGuiKey_GamepadFaceRight, fb);   // back: cross
        io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, fx);
        io.AddKeyEvent(ImGuiKey_GamepadFaceUp, fy);
        io.AddKeyEvent(ImGuiKey_GamepadL1, l1);
        io.AddKeyEvent(ImGuiKey_GamepadR1, r1);
        ui::emit_dpad_and_stick_keys(io, stick_nav_.update(lx, ly), up, down, left, right);
    }

    void exec_requests(const app::AppRequests& r, const UiFrameInput&) {
        if (r.stop_session) stop_session();
        if (r.start_session) analysis_.stop(*app_, "ps4");   // [3.7 P-ANALIZ] one emulator per process: the session wins (waits for the job)
        else if (r.cancel_analysis) analysis_.cancel_async("ps4");   // [3.7 P-CILA2 PA-R1] the menus do not wait; poll lets it go
        if (r.start_session || r.cancel_analysis) analysis_later_.reset();
        if (r.start_session) start_session(*r.start_session);
        if (r.start_analysis) {
            if (starter_.busy()) analysis_later_ = *r.start_analysis;   // [3.7 X-KONSOL] an unwanted build still has the emulator: right after it
            else analysis_start(*r.start_analysis);
        }
        if (r.display_filter) fhost_.request(r.display_filter->filter, r.display_filter->check, mono_now_s());   // [3.7 Y-PS4FILTRE2]
        // [3.6 UC-ANA-PROGRAM] sound, volumes, cushion, input block, pause, copy, leave guard, host gone (host/common/session_control.h)
        starter_.note(r);   // [3.7 X-KONSOL] what a session still being built will be told
        host::common::apply_common_requests(r, session_.get(), platform_.get());   // copy_text: Ps4Platform::set_clipboard (SDL)
        if (r.quit) quit_ = true;
    }

    // [3.7 P-ANALIZ] «Analiz» (docs/v37/P-ANALIZ.md): the headless job on a thread of its own while the menus run. Its session has no audio
    // device (the console has one, the menu sounds keep it) and draws no pictures (one 2D worker, pictures skipped: nobody sees them,
    // the emulated state is the same); the crash record knows that a session lives.
    void analysis_start(const app::AnalysisRequest& r) {
        host::AnalysisHooks h;
        h.stack = size_t(4) << 20;
        const int t2d = melonDS::DefaultSoft2DThreads();
        h.create = [](const session::SessionConfig& c, std::string* e) {
            blt2::ps4crash::set_session_live(true);
            melonDS::SetDefaultSoft2DThreads(1);
            melonDS::SetSoft2DSkipPictures(true);
            return session::EngineSession::create(c, e);
        };
        h.end = [t2d] {
            melonDS::SetSoft2DSkipPictures(false);
            melonDS::SetDefaultSoft2DThreads(t2d);
            blt2::ps4crash::set_session_live(false);
        };
        analysis_.start(r, std::move(h), session_ != nullptr, *app_, "ps4");
    }
    host::common::AnalysisRunner analysis_;

    // [3.7 X-KONSOL H-128] the session is built beside this loop (host/common/session_starter.h): the room screen goes on drawing
    // ("Açılıyor…"), the lobby is served, and leaving works at once. The longest stops left on this loop are logged with their steps.
    void start_session(const session::SessionConfig& cfg) {
        ime_.abort("a session starts");   // [3.5 PS4-KLAVYE] e.g. the room's match starts while a joiner types in the chat
        stop_session();
        host::common::StartHooks h;
        h.stack = size_t(4) << 20;   // as the analysis thread's
        h.prepare = [this, kind = cfg.kind] { session_prepare(kind); };
#ifndef __ORBIS__
        if (const char* e = std::getenv("BLT2_PS4_HOST_BUILD_MS"); e && std::atoi(e) > 0) {   // desk twin: a console's slow build
            h.create = [ms = std::atoi(e)](session::SessionConfig& c, std::string* err) {
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                return session::EngineSession::create(c, err);
            };
        }
        if (desk_) desk_->event("session_build", "{\"kind\":" + std::to_string(int(cfg.kind)) + "}");
#endif
        starter_.start(cfg, std::move(h));
    }

    // this loop, right before the thread starts: what needs the renderer, the pads or the menus' devices
    void session_prepare(session::SessionKind kind) {
        const double t0 = mono_now_s();
        voice_gap_skip_ = true;           // [3.5 PS4-11] this work keeps the loop busy: not a suspension
        voice_.set_session_active(true);  // [3.5 PS4-11] the room output closes before the session opens the game's audio device
        const double t1 = mono_now_s();
        // [3.7 Y-PS4IZLE] the menu sounds' own device goes before the session opens the game's (one SDL output device on the PS4; the
        // kept port passes to the game device: sdl_ps4_portkeep.c REUSE); the game's callback carries the sounds in the match
        if (sfx_dev_.is_open()) hlog(false, "menu sounds: own output device closed (a session starts)");
        sfx_dev_.close();
        sfx_reopen_.reset();
        const double t2 = mono_now_s();
        chord_held_ = false;
        chord_hold_sec_ = 0.0f;
        UiFrameInput base = last_in_;
        base.window = window_metrics();
        ui::prewarm(&base, false);
        const double t3 = mono_now_s();
        (void)fhost_.warm(last_in_.match.ds_rect);   // [3.7 Y-OYUNFILTRE] a filter chosen in the match allocates nothing then
        const double t4 = mono_now_s();
        // saves: the shared session/save_file.cpp (atomic replace) as on the desktop; the Switch's .bak recovery is its own file
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
        // [3.5 PS4-10] TEST only: ruling 133 on the console. With <data>/room_digest.on present, a room session writes the live digest
        // (rng / scene / recs / objs per consumed set; the session's own BLT2_REPLAY_DIGEST writer) to <data>/room_digest_room_<n>.txt,
        // the file a Mac station of the same room writes with BLT2_RUNNER_ENV=BLT2_REPLAY_DIGEST=...; never set in a live build
        if (kind == session::SessionKind::RoomHost || kind == session::SessionKind::RoomClient) {
            struct stat dst{};
            const char* have = std::getenv("BLT2_REPLAY_DIGEST");
            if ((have == nullptr || *have == 0) && ::stat((g_data + "/room_digest.on").c_str(), &dst) == 0) {
                setenv("BLT2_REPLAY_DIGEST", (g_data + "/room_digest_{kind}_{seq}.txt").c_str(), 1);
                hlog(true, "room digest: on (room_digest.on): %s/room_digest_room_<n>.txt", g_data.c_str());
            }
        }
#endif
        hlog(true, "session start: this loop stood %.0f ms (room sound output %.0f, menu sound output %.0f, screens %.0f, display filters %.0f); "
             "the session is built beside it", (mono_now_s() - t0) * 1e3, (t1 - t0) * 1e3, (t2 - t1) * 1e3, (t3 - t2) * 1e3, (t4 - t3) * 1e3);
        stage("session", "begin (EngineSession::create)");
    }

    // once per frame, before the session's step: the built session comes over to this loop
    void session_poll() {
        using What = host::common::SessionStarter::What;
        host::common::SessionStarter::Result r = starter_.poll();
        if (r.what == What::None) return;
        const double t0 = mono_now_s();
        const session::SessionConfig& cfg = r.cfg;
        const double ms = r.build_ms;
        if (r.what == What::Dropped) {
            stage("session", "end (not wanted any more)");
            hlog(true, "session start: given up before the session was ready");
#ifndef __ORBIS__
            if (desk_) desk_->event("session_build_dropped", "{}");
#endif
            voice_.set_session_active(false);
            analysis_resume();
            return;
        }
        session_ = std::move(r.session);
        stage("session", session_ ? "end" : "end (failed)");
        if (!session_) {
            hlog(true, "session create failed (%.0f ms): %s", ms, r.error.c_str());
            voice_.set_session_active(false);   // [3.5 PS4-11] no session: the room output may open again
#ifndef __ORBIS__
            if (desk_) desk_->event("session_failed", "{\"error\":" + app::json::quote(r.error) + "}");   // [3.5 PS4-10]
#endif
            host::common::session_create_failed(*app_, r.error);
            analysis_resume();
            return;
        }
        session::emu_prio::apply();   // the thread that steps the session (create raised the one that built it)
        SDL_GL_SetSwapInterval(0);   // the session paces itself (and interval 1 blocks on this console)
        p1_map_.begin(host::P1PadMap::wanted(cfg));   // [3.7 T-CILASON 1]
        host::common::apply_session_settings(*session_, *app_);   // sound, volumes, the late-data cushion in force
        starter_.apply_noted(*session_);
        host::common::pace_session_start(pace_, cfg.kind);   // [3.7 X-AKIS]
        blt2::ps4crash::set_session_live(true);   // [3.5 PS4-9]
        if (cfg.kind == session::SessionKind::RoomHost || cfg.kind == session::SessionKind::RoomClient) {   // [3.5 PS4-10]
            meter_pending_ = true;   // begins when the session leaves its boot walk (phase InGame): the boot's fast-forward is not play
            meter_frames_ = UINT64_MAX;
            hlog(false, "room meter: armed (%s; from the game's own screens on, one line every 10 s, a SUMMARY at the end; ps4/src/ps4_room_meter.h)",
                 cfg.kind == session::SessionKind::RoomHost ? "this station is the room's parent" : "this station is a child");
        }
        hlog(true, "session started (kind %d, %.0f ms): engine %s, soft-2D workers %d running, identity %s", int(cfg.kind), ms,
             session_->jit() ? "JIT" : "interpreter", melonDS::ActiveSoft2DWorkers(), session_->identity().c_str());
        hlog(true, "session start: %u frames drawn while it was built, the longest time between two %.0f ms; taking it over %.0f ms", r.polls,
             r.longest_ms, (mono_now_s() - t0) * 1e3);
#ifndef __ORBIS__
        if (desk_) desk_->event("session_created", "{\"kind\":" + std::to_string(int(cfg.kind)) + ",\"slot\":" + std::to_string(cfg.slot) +
                                                   ",\"emu_thread\":false,\"build_ms\":" + std::to_string(int(ms)) +
                                                   ",\"frames\":" + std::to_string(r.polls) + ",\"longest_ms\":" + std::to_string(int(r.longest_ms + 0.5)) + "}");   // [3.5 PS4-10]
#endif
    }

    // an analysis the app asked for while an unwanted build still had the emulator
    void analysis_resume() {
        if (!analysis_later_) return;
        const app::AnalysisRequest q = std::move(*analysis_later_);
        analysis_later_.reset();
        analysis_start(q);
    }
    std::optional<app::AnalysisRequest> analysis_later_;
    host::common::SessionStarter starter_;
    host::P1PadMap p1_map_;   // [3.7 T-CILASON 1]

    void stop_session() {
        if (starter_.wanted()) {   // [3.7 X-KONSOL] still being built: this loop does not wait for it (session_poll says when it is gone)
            hlog(true, "session start: the session is not wanted any more");
            starter_.drop();
        }
        if (!session_) return;
        const uint64_t frames = session_->stats().frames;
        meter_pending_ = false;
        if (meter_.on()) {   // [3.5 PS4-10]
            const session::SessionStats& ss = session_->stats();
            hlog(true, "%s", meter_.summary_line(mono_now_s(), ss.frames, ss.audio_underruns, meter_stats()).c_str());
        }
        {   // [3.7 Y-PS4FILTRE2] the last frame (RAM only) and the typical play step for later filter checks
            const session::FrameView fv = session_->frame();
            const bool cpu = fv.kind == session::FrameView::Kind::CpuPixels;
            fhost_.session_ended(cpu ? fv.top : nullptr, cpu ? fv.bottom : nullptr);
        }
        host::common::pace_session_end(pace_);   // [3.7 X-AKIS]
        session_.reset();   // flushes the save, joins the threads
#ifndef __ORBIS__
        if (desk_) desk_->event("session_destroyed", "{\"why\":\"stop\",\"frames\":" + std::to_string(frames) + "}");   // [3.5 PS4-10]
#else
        (void)frames;
#endif
        blt2::ps4crash::set_session_live(false);   // [3.5 PS4-9]
        voice_.set_session_active(false);          // [3.5 PS4-11] the room output may open again
        hlog(true, "session stopped (audio device events seen by the filter: %u removed, %u added)", unsigned(g_aev_removed.load()),
             unsigned(g_aev_added.load()));
#ifdef __ORBIS__
        {   // [3.5 PS4-9] what the saves cost this run (ps4_safe_io.h; the "disk write:" lines above have each one)
            char sb[420];
            ps4io_summary(sb, sizeof sb);
            hlog(true, "%s", sb);
        }
#endif
    }

    // [3.5 PS4-10] the room meter's session facts: lockstep L, own round trip, relay state and REJECT reason, the game timer ratio
    std::string meter_stats() const {
        if (!session_) return "no session";
        const session::SessionStats& s = session_->stats();
        char b[200];
        std::snprintf(b, sizeof b, "L %d, rtt %d ms, relay %s, reject %d, timer ratio %.3f, late-fill %s", s.input_delay_L, s.own_rtt_ms,
                      s.relay_state.empty() ? "-" : s.relay_state.c_str(), s.relay_reject_reason, s.match_timer_ratio, s.net_late ? "on" : "off");
        return b;
    }

    ps4meter::RoomMeter meter_;   // [3.5 PS4-10]
    bool meter_pending_ = false;           // a room session waits for phase InGame
    uint64_t meter_frames_ = UINT64_MAX;   // the session's frame count before the previous step (UINT64_MAX: none yet)
    double meter_step_ms_ = 0;             // the previous step's time
    SDL_Renderer* renderer_;
    ps4::AutoRun* auto_;
    std::unique_ptr<Ps4Platform> platform_;
    std::unique_ptr<app::LobbyClient> lobby_client_;
    std::unique_ptr<app::LobbyService> lobby_;
    std::unique_ptr<app::LanDiscovery> lan_;
    std::unique_ptr<app::RelayChild> relay_;
#ifndef __ORBIS__
    std::unique_ptr<ps4desk::DeskPort> desk_;   // [3.5 PS4-10] desk twin only (BLT2_APP_DEBUG_PORT)
#endif
    std::unique_ptr<app::AppMachine> app_;
    std::unique_ptr<session::EngineSession> session_;
    std::vector<OpenPad> pads_;
    std::vector<UiAction> pending_actions_;
    UiFrameInput last_in_;
    SDL_Texture* ds_top_tex_ = nullptr;
    SDL_Texture* ds_bot_tex_ = nullptr;
    ps4filter::FilterHost fhost_;   // [3.7 Y-PS4FILTRE2] the display filters
    ui::StickNav stick_nav_;
    double last_time_s_ = 0;
    uint64_t frame_no_ = 0;
    switch_host::spect::BufferGuard spect_guard_;   // [3.7 Y-PS4IZLE] the spectator link's backlog guard (the Switch's SEY-10)
    double spect_guard_t_ = 0, spect_log_t_ = 0;
    UiSfxEvent sfx_ev_[4]{};                        // [3.7 Y-PS4IZLE] this frame's menu sound events
    sfx::MenuSfxDevice sfx_dev_;                    // [3.7 Y-PS4IZLE] the menu sounds' own output outside a session
    switch_host::small::SfxReopen sfx_reopen_;      // [3.7 Y-PS4IZLE] the retries of a failed open: 0.5, 1, 2, then 5 s
    ps4sfx::Off sfx_off_ = ps4sfx::Off::Unset;      // [3.7 Y-PS4IZLE] decided on the first frame (ps4_menu_sfx.h)
    uint64_t sfx_opens_ = 0;
    double last_pace_wait_s_ = 0.0;   // round 7: how long the previous frame's after_present() waited for its pacer
    ps4::PresentPacer pacer_;         // round 8
    ps4ime::ImeHost ime_;             // [3.5 PS4-KLAVYE] the system keyboard
    switch_host::SwitchVoiceHost voice_;   // [3.5 PS4-11] ruling 71 / 161: voice chat as on the Switch (L2 push-to-talk, L2 + R2 = Hep acik)
    ps4pad::AwayWatch away_watch_;         // [3.5 PS4-KOL]
    ps4pad::LoginWatch login_watch_;       // [3.5 PS4-KOL]
    double pad_poll_s_ = 0;                // [3.5 PS4-KOL]
    bool notice_mic_ = false, notice_audio_ = false;   // [3.6 PS4-MIK-YOK-YAZI] each warning toast once per run
    AppState voice_board_prev_{};          // [PS4-MIK-1] the state of the last update_voice (Sesli sohbet opened = a new probe)
    bool ime_was_running_ = false;         // [3.5 PS4-11] the keyboard's transition (the microphone closes behind it)
    double port_line_s_ = 0.0;             // [3.5 PS4-SES-PORT] the last 10 s port line
    // [3.5 PS4-SES-PORT] one app20.log line: the microphone and room output ports (ps4_voice_dev.h) and the game's SDL device port
    void log_port_line() const {
        if (!voice_.available() && !ps4voice::fns().out_ok()) return;
        char sdl[200] = "sdl: n/a (desk twin)";
#ifdef __ORBIS__
        int32_t v[7] = {0, 0, 0, 0, 0, -1, 0};
        if (SDL_PS4_AudioPortStats(v, 7) == 7)
            std::snprintf(sdl, sizeof sdl, "sdl opens=%d closes=%d refused=%d reuses=%d keeps=%d held=0x%X last_rc=0x%08X", int(v[0]), int(v[2]),
                          int(v[1]), int(v[3]), int(v[4]), unsigned(v[5]), unsigned(v[6]));
#endif
        std::fprintf(stderr, "[blt2][ps4][voice] %s; %s\n", ps4voice::port_stats_line().c_str(), sdl);
        std::fflush(stderr);
    }
    bool voice_gap_skip_ = false;          // [3.5 PS4-11] the next loop gap is a keyboard's or a session start's, not a suspension
    uint64_t held_frames_ = 0;
    bool hold_logged_ = false;
    ps4draw::Report draw_rep_;            // [3.5 PS4-CIZIM] the last frame's ImGui draw
    const void* ds_up_session_ = nullptr;   // [3.5 PS4-CIZIM] the session and DS frame the DS textures hold
    uint64_t ds_up_frames_ = 0;
    bool ds_up_valid_ = false;
    double draw_log_at_ = -10.0;
    unsigned long long draw_err_total_ = 0;
    int draw_err_lines_ = 0;
    unsigned long long draw_retries_total_ = 0, draw_retries_ok_total_ = 0, draw_kept_total_ = 0;   // [3.5 PS4-CIZIM-2]
    int draw_kept_run_ = 0;               // [3.5 PS4-CIZIM-2] frames in a row not presented (failed UI upload)
    AppState draw_prev_state_{};          // [3.5 PS4-CIZIM-2] "after game" line
    // [3.5 PS4-9] the stylus (right stick + R2), the cursor's look, the "-" hold's origin, the save-time watch
    switch_host::stylus::State stylus_;
    switch_host::stylus_cursor::Style cursor_style_ = switch_host::stylus_cursor::Style::Arrow;   // ruling 110: the arrow
    switch_host::small::ChordWhere chord_origin_ = switch_host::small::ChordWhere::Other;
    bool save_pending_ = false;
    double save_t0_ = 0.0;
    uint64_t save_w0_ = 0, save_e0_ = 0, save_bursts_ = 0;
    bool chord_held_ = false, chord_fired_ = false, quit_chord_pulse_ = false;
    bool sonan_hide_pulse_ = false;   // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's pad button seen: hide / show for one frame
    bool matris_pulse_ = false;   // [3.5 KUCUK-2] L3 seen: "Patlatma skorları" for one frame
    float chord_hold_sec_ = 0.0f;
    bool quit_ = false, quit_requested_ = false;
};

}  // namespace

// the platform's immediate exit (the watchdog of ps4_auto.cpp, and the end of main)
extern "C" void ps4_exit_now(int code) {
    // [3.5 PS4-9] an orderly exit (code 0) takes the run marker away; any other code is an unexpected end: one record in crash.log and the
    // marker stays, so the next start copies this run's host log into crash.log (ps4_crash.h)
    g_exit_done.store(true);
    if (g_run_marker_on) {
        if (code == 0) {
            blt2::ps4crash::Fs fs = blt2::ps4crash::real_fs();
            blt2::ps4crash::end_run_clean(fs, g_crash_names);
        } else {
            blt2::ps4crash::Record r;
            r.kind = "exit";
            r.rc = code;
            blt2::ps4crash::write_now(r);
        }
    }
    if (g_hostlog) std::fflush(g_hostlog);
    std::fflush(stderr);
#ifdef __ORBIS__
    // before SDL_Init passed, libSceSystemService may not be loaded yet: load it, or LoadExec itself would trap
    if (!g_sdl_up) hlog(true, "exit %d before SDL: sysmodule SYSTEM_SERVICE -> 0x%x", code,
                        unsigned(ps4m_sysmod_load_internal(kSysmodSystemService)));
    sceSystemServiceLoadExec("exit", nullptr);   // returning from main traps SIGSYS (PS4-1b)
    for (;;) sceKernelSleep(1);
#else
    _exit(code);
#endif
}

int main(int, char**) {
    signal(SIGPIPE, SIG_IGN);
    std::set_terminate(on_terminate);
    signal(SIGABRT, on_sigabrt);
#ifdef __ORBIS__
    g_data = BLT2_PS4_DATA_DIR;
#else
    const char* hd = std::getenv("BLT2_PS4_HOST_DATA");
    g_data = hd && *hd ? hd : "ps4_data";
    ::mkdir(g_data.c_str(), 0777);
    // the host desk check has no path map: the fixed Kurulum files are found under <data>/sdmc:/switch/octoblast/
    // (ps4/tools/host_auto.sh makes that folder with links to the files), so the same relative path resolves
    if (chdir(g_data.c_str()) != 0) std::fprintf(stderr, "chdir %s failed\n", g_data.c_str());
#endif
#ifndef __ORBIS__
    // the host desk check's SDL software renderer is slow at 1080p: BLT2_PS4_HOST_WIN=WxH (no effect on the game or its digests)
    if (const char* w = std::getenv("BLT2_PS4_HOST_WIN"); w && std::sscanf(w, "%dx%d", &kWidth, &kHeight) != 2) {
        kWidth = 1920;
        kHeight = 1080;
    }
#endif
    setenv("BLT2_CONFIG_DIR", g_data.c_str(), 1);
    // the log files of this launch: the previous one is kept once
    const std::string hl = g_data + "/ps4_host.log", al = g_data + "/app20.log";
    std::rename(hl.c_str(), (g_data + "/ps4_host.prev.log").c_str());
    std::rename(al.c_str(), (g_data + "/app20.prev.log").c_str());
    g_hostlog = std::fopen(hl.c_str(), "w");
    hlog(true, "==== Octoblast PS4 (PS4-8 main): channel %s, title %s (%s), data %s; build %s, %d files, policy %s, core %s: %s",
         BLT2_PS4_CHANNEL, BLT2_PS4_TITLE_ID, BLT2_PS4_TITLE, g_data.c_str(), BLT2_STATIC_IDENTITY, BLT2_STATIC_IDENTITY_FILES,
         BLT2_ENGINE_POLICY_NAME, BLT2_CORE_COMMIT, BLT2_CORE_VERIFIED);
    hlog(true, "room class (PS4-7): %s; PS4 build identity %s (%d files)", BLT2_PS4_ROOM_CLASS, BLT2_PS4_BUILD_IDENTITY,
         BLT2_PS4_BUILD_FILES);
    hlog(true, "host log %s: %s", hl.c_str(), g_hostlog ? "open" : "FAILED");
    // [3.5 PS4-9] the crash log: what the PREVIOUS run left (its host log was rotated just above), then this run's marker and handlers
    {
        g_crash_names.dir = g_data;
        blt2::ps4crash::Fs fs = blt2::ps4crash::real_fs();
        const uint64_t now_s = uint64_t(time(nullptr));
        const std::string banner = std::string("Octoblast 3.7 PS4 ") + (std::strcmp(BLT2_PS4_CHANNEL, "live") == 0 ? "" : "TEST ") + "(" + BLT2_PS4_TITLE_ID + ")";
        const blt2::ps4crash::Pickup pk = blt2::ps4crash::pickup_previous(fs, g_crash_names, banner.c_str(), now_s);
        hlog(true, "crash log %s/crash.log: %s", g_data.c_str(), pk.unclean ? pk.summary.c_str() : "the previous run ended cleanly (no run marker)");
        const std::string run_id = blt2::ps4crash::make_run_id(now_s, uint64_t(getpid()));
        g_run_marker_on = blt2::ps4crash::begin_run(fs, g_crash_names, run_id, now_s, BLT2_PS4_BUILD_IDENTITY);
        static char banner_buf[160], run_buf[64];
        std::snprintf(banner_buf, sizeof banner_buf, "%s", banner.c_str());
        std::snprintf(run_buf, sizeof run_buf, "%s", run_id.c_str());
        blt2::ps4crash::install((g_data + "/crash.log").c_str(), banner_buf, run_buf, ps4_thread_name_self);
        hlog(true, "crash records: SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, std::terminate and a non-zero exit write one line to crash.log; run %s, marker %s",
             run_id.c_str(), g_run_marker_on ? "written (removed by an orderly exit)" : "NOT written");
    }
#ifdef __ORBIS__
    ps4io_set_log([](const char* line) { hlog(true, "%s", line); });   // [3.5 PS4-9] one "disk write:" line per settings / save write
    hlog(true, "disk writes: a temporary file is flushed (fsync) before its rename, and every write is timed (ps4_safe_io.h)");
#endif
    hlog(true, "fatal hooks: std::set_terminate + SIGABRT (thread names oct<n>@<start routine> on the console)");
#ifndef __ORBIS__
    // host desk check only: BLT2_PS4_HOST_THROW=1 throws from a std::thread to show the hooks' lines (never on the console)
    if (const char* ht = std::getenv("BLT2_PS4_HOST_THROW"); ht && *ht == '1') {
        std::thread([] { throw std::runtime_error("host desk check: deliberate uncaught exception"); }).join();
    }
#endif
#ifdef __ORBIS__
    stage("stderr", "begin");
    (void)redirect_stderr(al);
    stage("stderr", "end");
    stage("sysmodules", "begin");
    load_net();
    hlog(true, "Neo mode %d; cpu %d", sceKernelIsNeoMode(), sceKernelGetCurrentCpu());
    stage("sysmodules", "end");
#endif

    {   // [3.5 PS4-10] who may host: built-in ON (CMake PS4_LAN_HOST / PS4_INET_HOST), a TEST build also reads the environment
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
        constexpr bool kTestEnv = false;
#else
        constexpr bool kTestEnv = true;
#endif
        g_net = ps4net::read_knobs(BLT2_PS4_LAN_HOST != 0, BLT2_PS4_INET_HOST != 0, kTestEnv, [](const char* k) { return std::getenv(k); });
        hlog(true, "rooms (PS4-10): %s; LAN rooms: discovery + join%s; internet rooms: join%s", g_net.why.c_str(),
             g_net.lan_host ? " + host (in-process LAN server)" : "", g_net.inet_host ? " + create" : "");
    }
    stage("auto-config", "begin");
    ps4::AutoConfig acfg = ps4::load_auto_config(g_data);
    hlog(true, "measurement: %s (%s)", acfg.on ? "on" : "off", acfg.note.c_str());
    std::unique_ptr<ps4::AutoRun> autorun;
    if (acfg.on) autorun = std::make_unique<ps4::AutoRun>(acfg, g_data, [](const std::string& l) { hlog(true, "%s", l.c_str()); });
    const bool measuring = autorun && autorun->active();
    if (measuring) {
        // round 8: the SPEED instrument's clocks (ps4_auto.h ClockSample): the RTC (gettimeofday), a second kernel clock,
        // the audio port's grains (console)
        autorun->set_clock_probe([](ps4::ClockSample& c) {
            struct timeval tv{};
            gettimeofday(&tv, nullptr);
            c.rtc_s = double(tv.tv_sec) + double(tv.tv_usec) * 1e-6;
            struct timespec ts{};
#ifdef __ORBIS__
            clock_gettime(7, &ts);   // Linux CLOCK_BOOTTIME -> FreeBSD CLOCK_UPTIME (ps4/src/clock_map.h)
            Uint64 v[11] = {};
            if (SDL_PS4_AudioMeterRead(v, 11) && v[10] > 0) {
                c.port_grains = v[1];
                c.port_s = double(v[1]) * double(v[9]) / double(v[10]);
            }
#else
            clock_gettime(CLOCK_UPTIME_RAW, &ts);
#endif
            c.uptime_s = double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
        });
    }
#ifdef __ORBIS__
    if (measuring) {   // the summary's audio condition (round 8: the meter ran, every grain full, no catch-up beyond 0.1 %)
        autorun->set_audio_check([](std::string& line) {
            Uint64 v[13] = {};
            const int on = SDL_PS4_AudioMeterRead(v, 13);
            const Uint64 g = v[1], c = v[5], shortg = v[7];
            const bool ok = on && g > 0 && shortg == 0 && c * 1000 <= g && v[2] > 0;
            char b[420];
            std::snprintf(b, sizeof b, "AUDIO METER %s: %s, %llu grains, %llu short grains, %llu catch-ups (%llu frames), %llu app ticks "
                          "(%llu pulled, %llu busy), %llu device pulls, %llu source frames; needs on, grains > 0, short grains 0, "
                          "catch-ups <= 0.1 %% of the grains, app ticks > 0", ok ? "PASS" : "FAIL", on ? "on" : "OFF",
                          (unsigned long long)g, (unsigned long long)shortg, (unsigned long long)c, (unsigned long long)v[6],
                          (unsigned long long)v[2], (unsigned long long)v[3], (unsigned long long)v[12], (unsigned long long)v[4],
                          (unsigned long long)v[8]);
            line = b;
            return ok;
        });
    }
#endif
    stage("auto-config", "end");

    // the session's knobs of this platform (the Switch's values): 2 soft-2D workers (PS4-JIT GO bench), the late catch-up
    melonDS::SetDefaultSoft2DThreads(measuring ? acfg.t2d : 2);
    if (!std::getenv("BLT2_LATE_CATCHUP")) setenv("BLT2_LATE_CATCHUP", "1.25", 1);

    // [3.5 PS4-CIZIM-2] default "sample-1080-big": the PS4-5 1080p configuration with 4 MiB (instead of 1 MiB) driver command and
    // LCUE buffers, from the same 250 MB system / 512 MB video pools (docs/v35/PS4-CIZIM-2.md; it ran on the owner's PS4 Pro)
    SDL_SetHint("SDL_PS4_PIGLET_CONFIG", "sample-1080-big");
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
    {   // [3.5 PS4-CIZIM, PS4-CIZIM-2] TEST only: <data>/piglet_config.txt reading "sample-1080" goes back to the 1 MiB buffers;
        // <data>/vbo_upload.txt reading "data" makes the SDL vertex ring upload with glBufferData of the slot size instead of
        // glBufferSubData (ps4/patches/sdl_gles2_vbo_patch.py); anything else = default
        auto read_word = [](const char* file) {
            std::string want;
            if (FILE* pf = std::fopen((g_data + "/" + file).c_str(), "r")) {
                char lb[64] = {};
                if (std::fgets(lb, sizeof lb, pf)) want = lb;
                std::fclose(pf);
                while (!want.empty() && (want.back() == '\n' || want.back() == '\r' || want.back() == ' ')) want.pop_back();
            }
            return want;
        };
        const std::string want = read_word("piglet_config.txt");
        if (want == "sample-1080") SDL_SetHint("SDL_PS4_PIGLET_CONFIG", "sample-1080");
        hlog(true, "piglet config: %s (piglet_config.txt %s)", want == "sample-1080" ? "sample-1080" : "sample-1080-big",
             want.empty() ? "absent" : want.c_str());
        const std::string vbo = read_word("vbo_upload.txt");
        if (vbo == "data") SDL_SetHint("SDL_PS4_VBO_UPLOAD", "data");
        hlog(true, "vbo upload: %s (vbo_upload.txt %s)", vbo == "data" ? "data" : "sub", vbo.empty() ? "absent" : vbo.c_str());
    }
#endif
    SDL_SetHint("SDL_PS4_LOGFILE", (g_data + "/sdl_log.txt").c_str());
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
    SDL_SetHint("SDL_PS4_GL_CHECK", "1");   // [3.5 PS4-CIZIM] TEST: GL errors after an upload come back from SDL_RenderFlush
#endif
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    // audio is its own stage below (SDL_InitSubSystem), so a crash in the PS4 audio driver is named as such
    Uint32 sdl_flags = SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS;
#ifndef __ORBIS__
    // the host desk check never reads the Mac's own controllers (a touched pad would change the scripted input)
    if (const char* np = std::getenv("BLT2_PS4_HOST_NOPADS"); np && *np == '1') sdl_flags &= ~Uint32(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
#endif
    stage("sdl-init", "begin (SDL loads SYSTEM_SERVICE, USER_SERVICE, PAD, AUDIOOUT; video, pads, events)");
    if (SDL_Init(sdl_flags) != 0) {
        hlog(true, "SDL_Init failed: %s", SDL_GetError());
        ps4_exit_now(1);
    }
    g_sdl_up = true;
#ifndef __ORBIS__
    // [3.5 PS4-ARAYUZ] the desk twin's fake pads: BLT2_PS4_HOST_VPADS=N attaches N virtual DualShock 4s (the console's 17 buttons, 6 axes, 1 hat;
    // ps4_pad.h) before the app enumerates its pads; the real pads of this Mac are then ignored (open_pad). `vpad <n> <button> [frames]` on the
    // automation port presses them. Never in the console program.
    if (const char* vp = std::getenv("BLT2_PS4_HOST_VPADS"); vp && std::atoi(vp) > 0) {
        for (int i = 0; i < std::atoi(vp) && i < 8; ++i) {
            g_vpads.push_back(nullptr);
            g_vpad_away.push_back(0);
            g_vpad_inst.push_back(-1);
            // [3.5 PS4-KOL] BLT2_PS4_HOST_VPADS_ON=k: only the first k are switched on at the start (the rest come later: `vpad attach <n>`)
            const char* on = std::getenv("BLT2_PS4_HOST_VPADS_ON");
            if (!on || !*on || i < std::atoi(on)) vpad_attach(i);
        }
        hlog(true, "desk twin: %d virtual pads, %d on (each with its own GUID, as the console driver's per-user tag gives)", int(g_vpads.size()),
             int(std::count_if(g_vpads.begin(), g_vpads.end(), [](SDL_Joystick* j) { return j != nullptr; })));
    }
#endif
    stage("sdl-init", "end");
    stage("piglet", "begin (window + GLES2 renderer, Piglet sample-1080-big by default)");
    SDL_Window* window = SDL_CreateWindow(BLT2_PS4_TITLE, 0, 0, kWidth, kHeight, 0);
    if (!window) {
        hlog(true, "SDL_CreateWindow %dx%d failed: %s", kWidth, kHeight, SDL_GetError());
        ps4_exit_now(1);
    }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);   // no PRESENTVSYNC (blocks here)
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, 0);
    if (!renderer) {
        hlog(true, "SDL_CreateRenderer failed: %s", SDL_GetError());
        ps4_exit_now(1);
    }
    SDL_GL_SetSwapInterval(0);
    {
        SDL_RendererInfo ri{};
        SDL_GetRendererInfo(renderer, &ri);
        int ow = 0, oh = 0;
        SDL_GetRendererOutputSize(renderer, &ow, &oh);
        hlog(true, "video: renderer %s flags 0x%x output %dx%d swap interval %d; texture formats %s", ri.name ? ri.name : "?",
             unsigned(ri.flags), ow, oh, SDL_GL_GetSwapInterval(), renderer_formats(renderer).c_str());
    }
    stage("piglet", "end");
    stage("audio", "begin (SDL audio subsystem; the device opens with the session)");
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) hlog(true, "SDL audio init failed: %s (the game runs without sound)", SDL_GetError());
    {
        const char* ad = SDL_GetCurrentAudioDriver();
        hlog(true, "audio driver %s", ad ? ad : "none");
    }
    SDL_SetEventFilter(ps4_event_filter, nullptr);   // PS4-8 r3: a removed output device is not real on this console
    hlog(true, "event filter: an output SDL_AUDIODEVICEREMOVED is dropped (first 8 audio device events logged)");
    stage("audio", "end");

    {   // [3.5 PS4-11] voice chat: the TEST channel's words, then the devices (taken by name; a missing one = listen only)
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
        constexpr bool kVoiceTestWords = false;
#else
        constexpr bool kVoiceTestWords = true;
#endif
        std::string words;
        if (kVoiceTestWords) {
            std::ifstream vf(g_data + "/voice_knobs.txt", std::ios::binary);
            if (vf) {
                std::ostringstream vs;
                vs << vf.rdbuf();
                words = vs.str();
            }
        }
        g_voice = ps4voice::read_knobs(kVoiceTestWords, words, [](const char* k) { return std::getenv(k); });
        // [3.5 PS4-SES-PORT] the audio ports are opened once and kept; the TEST word "portreopen" brings the 03.61 open / close per use
        // back (the voice ports and the game's SDL device)
        ps4voice::set_port_keep(!g_voice.portreopen);
        if (g_voice.portreopen) SDL_SetHint("SDL_PS4_AUDIO_KEEPPORT", "0");
        stage("voice-devices", "begin (sysmodule AUDIOIN, sceAudioIn / sceAudioOut by name)");
#ifdef __ORBIS__
        ps4voice::set_fns(load_voice_devices());
#else
        {   // the desk twin: the room output is a fake (no sound); the microphone only with the fakemic knob (the real adapter, a fake device)
            ps4voice::SceFns f = g_fake_sce.fns();
            if (g_voice.fakemic) {
                g_fake_sce.tone_hz = g_voice.fakemic_hz;
                g_fake_sce.only_freq = g_voice.fakemic_rate;
            } else {
                f.in_open = nullptr;
                f.in_input = nullptr;
                f.in_close = nullptr;
            }
            ps4voice::set_fns(f);
            hlog(true, "voice devices (desk twin): fake sceAudioOut (no sound); microphone %s",
                 g_voice.fakemic ? "FAKE tone through the real capture path" : "none (listen only)");
        }
#endif
        stage("voice-devices", "end");
        // [PS4-MIK-1] the microphone probe matrix: every (user, port type, rate, channels, grain) once, on a helper thread (about
        // 5 to 45 s); the capture path waits for it and then takes the best combination that delivered signal
        if (!g_voice.novoice && ps4voice::fns().in_ok())
            start_mic_probe("start");
    }

    ui::InitInfo ui_info;
    ui_info.assets_dir = Ps4HostApp::assets_dir();
    ui_info.dpi_scale = 1.0f;
    ui_info.platform.kind = PlatformKind::Ps4;
    ui_info.platform.can_host_lan = g_net.lan_host;        // [3.5 PS4-10] the first frame's flags; every snapshot sets them again
    ui_info.platform.can_host_internet = g_net.inet_host;
    ui_info.platform.online_party = true;   // [3.5 PS4-12] (every snapshot sets it again)
    ui_info.platform.can_open_folder = false;
    ui_info.platform.has_touch = false;
    ui_info.platform.has_keyboard = false;
    ui_info.platform.has_mouse = false;
    std::string ui_err;
    stage("ui", "begin (U3 UI, fonts, ImGui backends)");
    if (!ui::init(ui_info, &ui_err)) hlog(true, "ui::init note: %s", ui_err.c_str());
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
    ImGui_ImplSDLRenderer2_Init(renderer);
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigNavSwapGamepadButtons = false;
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
    if (measuring) {   // TEST only (round 4, K-FONT): does an RGBA32 texture (the font atlas format) keep its alpha?
        const std::string l = texture_selfcheck(renderer);
        hlog(true, "%s", l.c_str());
        autorun->add_check_line(l);
    }
    stage("ui", "end");
#ifdef __ORBIS__
    stage("ime", "begin (system keyboard: sysmodule IME_DIALOG)");
    g_ime = load_ime();
    stage("ime", "end");
#endif

    {
        stage("app", "begin (settings, Kurulum, identity, services)");
        Ps4HostApp host(window, renderer, autorun.get());
        stage("app", "end; first frame next");
        while (host.tick_frame()) {
        }
        stage("exit", "begin (session, app, pads, textures)");
        // [3.5 PS4-9] K1: the shutdown is watched. If it stalls (a thread that does not join), this thread ends the process after 12 s the
        // same way the normal exit does, but as an unexpected end (the run marker stays, crash.log gets a record)
        const double exit_t0 = mono_now_s();
        std::thread([exit_t0] {
            while (!g_exit_done.load()) {
                if (mono_now_s() - exit_t0 > 12.0) {
                    hlog(true, "FATAL the shutdown did not finish in 12 s: leaving anyway (an unexpected end, not a clean exit)");
                    ps4_exit_now(2);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }).detach();
        host.shutdown();
    }
    if (autorun) autorun->finish("app closed");   // no-op when the measurement already wrote its summary
    autorun.reset();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ui::shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    hlog(true, "clean exit: the run marker goes, the process leaves through sceSystemServiceLoadExec(\"exit\"); the system's own log may add 'Exit spawn failed 0x80aa001a' (its exit request, no crash report follows: 0104..0108)");
    ps4_exit_now(0);
    return 0;
}
