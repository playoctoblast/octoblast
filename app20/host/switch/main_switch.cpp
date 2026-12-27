// app20/host/switch/main_switch.cpp — Full Nintendo Switch application host (GÖREV 06, Phase A; G06 fix round).
//
// Joins the U3 UI (app20/ui), AppMachine (app20/app), and the real EngineSession
// (app20/session) against the Switch melonDS core (switch20/melonDS-sw).
// G06 fix round (review 2026-10-21): the UI's own quit maps to the platform exit (F2), crash paths end the process
// (F4, crash_exit.*), the save is replaced atomically and recovered (F5), releases reach the session in the Tab menu
// (F8), and the [v22-s1] leave guard of current main is wired as on the desktop host.
// SW-2D S2 on the Switch (docs/SW2D_S2_SWITCH.md): BLT2_RENDERER=gl builds draw with one SDL OpenGL window and context
// (host/switch/switch_gl.*), the shared DS presenter (host/desktop/gl_present.*) and imgui_impl_opengl3; soft builds keep
// the SDL_Renderer path below unchanged. Test-only knobs come from the NRO's file name (sw2d_perf.h), never from the UI.
// Switch B1 (docs/SWITCH_B1.md): hbmenu title "BLT2 2.2 Switch"; − held 0.6 s on Ana ekran opens the quit card (SW-A2);
// a quit or HOME close during a session tells the app the session ended, as the desktop host does (N1); the test knob
// "clk1224" holds 1224 MHz instead of 1785 MHz (SW-1200 measurement); the pad list resyncs with SDL (SW-A3).
// Switch B2 (docs/SWITCH_B2.md): rooms. The room identity is the desktop's (switch_room_class.cmake, logged at boot); text
// fields in a room open the INLINE keyboard (swkbd_inline.h) so the main loop, the lobby events and the network keep
// running, with the full-screen keyboard + auto-unready as the fallback (NRO token "kbdfull" forces it); HOME and sleep
// suspend the process and the relay drops this station after t_drop in a match (K1, nothing new in the network code):
// the pause watch logs it ([blt2][switch][k1]) and what the session reports afterwards.
// [v3-upscale] (docs/V3_UPSCALE.md; soft builds, BLT2_PRESENT_GL): the display filters of Ayarlar > Ekran. While a filter is
// on or being checked the host runs in a GL present mode: the window is rebuilt with an OpenGL context (switch_gl.*), the
// DS screens go through the shared presenter (host/desktop/gl_present.*) and present/filter_chain.*; Standart is the
// SDL_Renderer path below, unchanged. The 3 s check and the 10 s watchdog are present/filter_guard.* (as the desktop).
// The setting is per operation mode (docked / handheld, AppMachine::set_display_docked); a mode change applies the
// other mode's saved filter (after the session when one runs). BUILD AND LINK ONLY so far: measured on the console later
// (README_B2.txt "V3 görüntü filtreleri").
// [V3-SWFILTER] (docs/V3_SWFILTER.md; console 4 Nov 2026: CRT and HQx held 60 FPS, xBRZ ~30 and the check reverted it,
// but every way back to Standart aborted): the GL mode's core context left SDL_GL_CONTEXT_FLAGS = FORWARD_COMPATIBLE in
// SDL's process-wide GL attributes and the opengles2 renderer's ES 2.0 context inherited it (Mesa: EGL_BAD_ATTRIBUTE).
// The filter state moved to display_mode.* (host-tested against a model of the console): every SDL_Renderer window starts
// from SDL_GL_ResetAttributes, a renderer that still does not open leaves the GL mode drawing Standart (no abort), and a
// quit with a filter on rebuilds nothing.
// RC 2.2 console fix: start_session builds every session inside a zero_alloc::Window (session_zero_alloc.h), so the
// second session of a launch starts from zeroed memory like the first (it crashed in GPU::GPU on the recycled heap).
// v3 Switch polish (docs/V3_SWITCH_POLISH.md): the right-stick stylus draws a cursor on the lower DS screen, ZR stays the
// touch key (KS-ZR, docked_stylus.h); the Switch's voice push-to-talk default is ZL, never ZR (switch_buttons.h); exit is
// locked, so HOME -> X ends the session cleanly and leaves no "beklenmedik şekilde kapandı" card (KS-T9, exit_lock.h;
// NRO token "nolockexit" turns it off); the K1 pause log tells the session construct at a match start from a suspension
// (KS-BOOT, switch_room_policy.h judge_gap). Network identity unchanged: these files are Switch-only.
// [v3 T1] ruling 69 (docs/V3_HOST_ROUNDOK_PLAN.md stage 1 commit 7; docs/V3_T1.md), host/switch only (no identity input):
// the hosting knobs (hosting_knobs.h; F3 ON since stage 4, docs/V3_T2.md §29; F4 ON since stage 5 / console C3, §32):
// CMake BLT2_SWITCH_INET_HOST and NRO tokens inethost / noinethost (wins) feed AppConfig::console_inet_host (F3); CMake
// BLT2_SWITCH_LAN_HOST and tokens lanhost / nolanhost (wins) make the in-process LAN server (F4, [v3 lanhost] below).
// The K1 pause log knows what this station was (member, parent, parent+server; F3-2 with F2 S7). The hidden console
// spike lansrv_spike (NRO token "lansrvspike", lansrv_spike.h) for console session C1.
// [v3-switch-voice] PLAN 8.1 rulings 71, 72, 75, 76, 77 (docs/V3_SWITCH_VOICE.md): voice chat as on the desktop
// (voice_host_switch.h). ZL push-to-talk (never ZR), ZL + ZR held 0.5 s toggles "Hep açık" (that press's ZR touch is
// cancelled, the session sees the triggers released once), HOME / sleep stop the capture at resume, the room output hands
// over to the game's device at a match start, 8 BSD sessions, AppConfig::voice_available. NRO tokens novoice, voicetone,
// voiceloop. host/switch and session/switch only: no room identity input.
// [v3 lanhost] ruling 69 F4, PLAN 8.1 rulings 69 and 90 (docs/V3_LANHOST.md; stage 5 commit 7): the Switch hosts LAN rooms.
// With BLT2_SWITCH_LAN_HOST=ON (the default since console C3, 5 Nov 2026; docs/V3_T2.md §32) or the NRO token "lanhost"
// ("nolanhost" wins) the relay child is the in-process C++ LAN server (lan_host_switch.h, app20/lansrv) instead of the
// null object, so Oda Kur appears on the LAN screen; 8 BSD sessions; tokens "lanhostip" (own connection by the
// console's IP) and "lanhostnosusp" (NoSuspend while hosting, C3 A/B).
// The rest of this file is unchanged (the K1 pause log already names "parent+server"). No room identity input.
// [v3.1 SW-1200] (docs/V31_SW1200.md; sw1200_policy.h, host-tested): the soft 2D renderer draws on worker threads (core
// patch wp2/patches/0005): 2 workers outside rooms, 1 in rooms (R1: core 2 is voice and the LAN server's), set before
// every console (session::switch_ext::set_soft2d_threads); NRO tokens t2d0 / t2d1 / t2d2 / t2dinline force a count. The
// held clock follows the policy every frame (owner rulings 96/97, 5 Nov 2026): handheld in game with a worker running
// 1224 MHz for Standart and CRT, 1428 MHz for HQx and xBRZ; 1785 MHz docked (a dock change moves it on the next frame,
// the worker count stays), for the console construct and boot, and with no worker. The fallback ladder (ClockGovernor)
// raises an over-budget session one step (1224 -> 1428 -> 1785, each at most once); GOV-2: it judges this console's own
// frame cost (step + present, without the swap's display wait), never frames with a battery-save write (or 1 s after
// one) and settles 5 s after booting -> match. A display filter's 3 s check runs at the clock that filter plays at (a
// held clock outside sessions too, for the check only). Tokens clk1224 / clk1428 / clk1785 force one. The perf CSV gets
// the held clock per frame (clk_mhz) and the session's workers and final clock in its name. host/switch and
// session/switch only: no room identity input.
// [v3.1 GPU] (docs/v31/w1_GPU.md; PLAN 8.1 rulings 91 (1) and 98; gpu_policy.h, host-tested): HQx and xBRZ are GPU-bound in
// the hand, so with the GPU boost knob on (NRO tokens gpu768 / gpu921 = test only, nogpu wins; build default
// BLT2_SWITCH_GPU_BOOST, ON since ruling 127) ClockHold also holds the GPU at 768 MHz while HQx or xBRZ is on screen
// in game, handheld, and during their 3 s check (so the check judges them at the play GPU clock); Standart, CRT, menus
// and docked play leave the system's GPU clock, and every way out of the hold gives it back (filter change, session end,
// app exit, HOME / sleep). The perf CSV gets gpu_mhz per frame and "_gpu768" in a boosted session's name; the check's
// verdict and the watchdog lines end with the clocks read back; "[blt2][switch][gpu]" lines log the system's own GPU and
// memory clocks at launch, a dock change and after a pause, and each session's boost time and battery. No room identity
// input.
// [v3.1 XBRZDEF] (docs/v31/w1_XBRZDEF.md; xbrz_tune.h): xBRZ runs XBRZPERF's lut + sync passes by default (the 9 Nov console
// run: the only xBRZ path that passed the check and played at 60 FPS, in the hand and docked); NRO token xbrz31 = the 3.1
// passes. [v3.1 CILA2-SW] ruling 146: HQx runs with sync by default too; hqx31 = the 3.1 HQx passes (hqxsync: no-op).
// With the pass profiler ("xbrzprof") its lines wait in memory while a match is on screen or a filter check runs and go
// to app20.log on the next menu frame (an SD card write per second inside the frame was the profiler's own hitch on
// 9 Nov: +3 ms once a second, 31-50 ms about once a minute).
// [v3.1 SWSLEEP] (docs/v31/w1_SWSLEEP.md; auto_sleep_owner.h): HOS auto-sleep is off while the app is in a network room
// (Wi-Fi LAN, internet or local play; lobby or match) and back to the value before when it leaves the room and on every
// exit path; the LDN link's hold (ruling 130) goes through the same owner. Single player and Parti Modu without a room
// keep the system's auto-sleep.

#define SDL_MAIN_HANDLED
#include <switch.h>

#include <SDL.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_sdl2.h"
#if BLT2_RENDERER_GL
#include "backends/imgui_impl_opengl3.h"
#include "host/desktop/gl_present.h"
#include "switch_gl.h"
#else
#include "backends/imgui_impl_sdlrenderer2.h"
#if BLT2_PRESENT_GL
#include "backends/imgui_impl_opengl3.h"
#include "host/desktop/gl_present.h"
#include "present/filter_chain.h"
#include "present/filter_guard.h"
#include "present/pass_prof.h"   // [v3.1 XBRZPERF] the pass profiler (NRO token "xbrzprof")
#include "session/gl_api.h"
#include "switch_gl.h"
#include "display_mode.h"   // [V3-SWFILTER] the two display modes and the filter state (host-tested)
#include "gl_standard.h"    // [v3.1 PRES34] Standart in the GL present mode ("glstd")
#endif
#endif

#include "app/app_api.h"
#include "app/net_sock.h"   // [3.7 Q-IOS5] LanIf: the Wi-Fi's netmask for the LAN rooms' search
#include "app/matris_keys.h"   // [3.5 KUCUK-2]
#include "app/sonan_keys.h"    // [3.6 D-SAHIP-CEVAP DAR-2]
#include "session/net_late.h"   // [3.5 KUCUK-2] cushion_max_setting
#include "auto_sleep_owner.h"   // [v3.1 SWSLEEP] auto-sleep off while in a network room (one owner with the LDN link's hold)
#include "clock_hold.h"
#include "crash_exit.h"
#include "docked_stylus.h"
#include "stylus_cursor.h"   // [SW30-CUR] the cursor looks (NRO tokens cur1 / cur2 / cur3)
#include "exit_lock.h"
#include "host_small.h"   // [3.5 CILA-SWNET] the chord origin, the pad open retry, the menu-sound reopen
#include "lan_host_switch.h"   // [v3 lanhost] ruling 69 F4: the in-process LAN server
#include "ldn/ldn_mode.h"      // [v3.1 LDN-5] LAN rooms over Nintendo local wireless (NRO token "ldnlan")
#include "ldn/ldn_ui.h"        // [v3.1 LDN-7] LAN'da Oyna's "Wi-Fi | Kablosuz (yalnız Switch)" selector and its cards
#include "lansrv_spike.h"
#include "socket_pool.h"   // console C3 fix: the BSD socket buffer pool (docs/V3_LANHOST.md §11)
#include "session/save_file.h"   // [v3.1 SW-1200] GOV-2: blt2_save_writes / blt2_save_errors (save-write frames)
#include "app/perf_line.h"   // [3.6 DURUM-CIHAZ]
#include "session/session_api.h"
#include "session/switch/save_file_switch.h"
#include "session/switch/switch_session_ext.h"
#include "session_zero_alloc.h"
#include "sw2d_perf.h"
#include "sdl_audio_guard.h"   // [3.5 SWFREEZE-2] the audio columns of the perf CSV
#include "xbrz_tune.h"   // [v3.1 XBRZDEF] the display-filter passes from the NRO tokens
#include "sw1200_policy.h"   // [v3.1 SW-1200] 2D worker count and the play clock (host-tested)
#include "gpu_policy.h"      // [v3.1 GPU] the GPU clock while HQx or xBRZ is on screen (host-tested)
#include "filter_check.h"   // [v3.1 FILTCHK]
#include "hosting_knobs.h"   // [v3 stage 4] the hosting knobs from the build default and the NRO tokens (host-tested)
#include "swboot.h"          // [v3.1 SWBOOT] room -> match time: construct/boot meters, ROM cache, boot draw throttle
#include "evt_zone_switch.h"   // [3.5 EVT-2] the console's own time zone for the event calendar
#include <malloc.h>   // [3.5 SEY-10] mallinfo: the heap in use, logged while a spectator link lives
#include "spect_switch.h"   // [3.5 SEY-10] the spectator link of this host and its memory guard (host-tested)
#include "swparty.h"   // [v3.1 SWPARTY] ruling 73: the online-party knob, npad / pump logs, C3b, only P1 drives menus
#include "sdl_thread_prio.h"   // [v3.1 SWFREEZE] SDL's audio thread above the emulation (the Parti Modu quit freeze)
#include "swkbd_bridge.h"
#include "kbd_open.h"   // [3.7 X-KONSOL H-024]
#include "controller_screen.h"   // [3.7 X-KONSOL H-118]
#include "ui/app_lifecycle.h"
#include "swkbd_inline.h"
#include "switch_buttons.h"
#include "switch_room_policy.h"
#include "voice_host_switch.h"   // [v3-switch-voice]
#include "sfx/menu_sfx_sdl.h"   // [B1] the menu sounds
#include "host/common/app_config_fill.h"   // [3.6 UC-ANA-PROGRAM] the main programs' shared layer
#include "host/common/mem_probe.h"   // [3.6 DURUM-CIHAZ] the heap numbers of the [perf] lines
#include "host/common/menu_sfx_feed.h"
#include "host/common/analysis_runner.h"   // [3.7 P-ANALIZ]
#include "host/common/session_starter.h"   // [3.7 X-KONSOL H-029]
#include "session/emu_thread_prio.h"
#include "host/common/pace_meter.h"   // [3.7 X-AKIS]
#include "host/switch/display_clock_switch.h"   // [3.7 X-60HZ]
#include "host/common/session_control.h"
#include "host/common/turbo_input.h"   // [3.6 TURBO-BOMBA]
#include "session/audio_gain.h"   // [B1] volume_to_q15
#include "blt2_static_identity.h"   // generated (switch_identity.cmake): the room class line and the Switch build identity
#include "ui/stick_nav.h"   // [W5-CILAUI] Q-2
#include "ui/ui.h"
#include "ui/widgets.h"   // [v3.1 CILA2-SW] W1-G04-255: text_field_max_chars

#include <algorithm>
#include <ctime>
#include <array>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

extern "C" {

alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void __libnx_exception_handler(ThreadExceptionDump* ctx) {
    if (blt2::session::switch_ext::handle_switch_jit_fault(ctx)) {
        return;
    }
    // G06 fix F4 / review finding 11: one record through the FS service, then svcExitProcess. No newlib stdio and no
    // ClockHold::shutdown (mutex, thread join, IPC) in exception context.
    blt2::switch_host::crash::on_cpu_exception(ctx);
}

// KS-T9: libnx's exit mode (applet.o, weak, 0). main() sets 1 only after a system exit request, so libnx's exit ends the
// application through am (ISelfController::Exit) instead of returning into hbloader (exit_lock.h ExitPath::AppletExit).
extern u32 __nx_applet_exit_mode;

} // extern "C"

namespace {

using namespace blt2;
namespace swperf = blt2::switch_host::perf;   // [3.6 DURUM-CIHAZ] not "perf": blt2::perf (app/perf_line.h) comes in by the using above
namespace room = blt2::switch_host::room;   // Switch B2
namespace lansrv_spike = blt2::switch_host::lansrv_spike;   // [v3 T1] ruling 69 F4 S0 console spike
namespace stylus = blt2::switch_host::stylus;      // KS-ZR
namespace buttons = blt2::switch_host::buttons;    // v3 Switch polish: button roles, the voice push-to-talk default
namespace exit_lock = blt2::switch_host::exit_lock;   // KS-T9

constexpr int   kWindowWidth      = 1280;
constexpr int   kWindowHeight     = 720;
constexpr float kMenuChordHoldSec = 0.60f;
constexpr double kVoiceResumeGapS = 1.0;   // [v3-switch-voice] a main-loop gap this long (not a keyboard, not a session start)
                                           // is a HOME / sleep suspension for voice

// KS-T9: set by the applet hook when the system asks this app to exit (HOME -> X, power off, another title); exit is
// locked (exit_lock.h), so the message arrives instead of a silent kill. Read by main() after the loop.
std::atomic<bool> g_system_exit_requested{false};

// [v3 polish 1] The public v3 channel (BLT2_V3_SETUP) has its own folder for settings, saves and logs (finding F9: never
// the 2.x NRO's, which would rewrite the settings without the v3 keys) and its public name (PLAN 8.1 ruling 61 (2)).
// [v3 r-host] PLAN 8.1 ruling 85: the ROM is read ONLY from sdmc:/switch/octoblast/ (app_api.h kSwitchRomPath; [E-FREEBIOS] no BIOS;
// never blt2_20/ or blt2/). The friends' (live) NRO keeps its saves, settings and logs in that folder too; the TEST NRO
// (BLT2_CHANNEL test) has its own folder sdmc:/switch/octoblast_test/ for them (a test never writes over the live NRO's
// data, and its package names that folder), and reads the ROM from sdmc:/switch/octoblast/ (one copy on the card).
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define BLT2_SW_DATA_DIR "sdmc:/switch/octoblast"
#define BLT2_SW_APP_NAME "Octoblast"
#else
#define BLT2_SW_DATA_DIR "sdmc:/switch/octoblast_test"
#define BLT2_SW_APP_NAME "Octoblast TEST"
#endif
constexpr const char* kSwitchBaseDir  = "sdmc:/switch/octoblast";   // the ROM folder (ruling 85), both channels
constexpr const char* kDefaultRomPath = blt2::app::kSwitchRomPath;
#else
#define BLT2_SW_DATA_DIR "sdmc:/switch/blt2_20"
#define BLT2_SW_APP_NAME "BLT2 2.2 Switch"
constexpr const char* kSwitchBaseDir  = "sdmc:/switch/blt2";
constexpr const char* kDefaultRomPath = "sdmc:/switch/blt2/blt2.nds";
#endif
constexpr const char* kSwitchDataDir  = BLT2_SW_DATA_DIR;
#if BLT2_RENDERER_GL
constexpr bool kGlRendererBuild = true;    // [v3.1 SW-1200] the GL 2D renderer: no soft 2D workers (sw1200_policy.h)
#else
constexpr bool kGlRendererBuild = false;
#endif

double mono_now_s() noexcept {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// [v3.1 CILA2-SW] W12 W5: the identity is probed once at boot (main(), FreeBIOS); the log line, AppConfig's short / long
// identity and JIT flag and the replays' static identity all use that one result. The app's own probe at start
// (cfg.identity_probe; [E-FREEBIOS] once, FreeBIOS only) is unchanged.
struct BootIdentity {
    bool probed = false;   // main() ran the probe (false: SwitchHostApp probes itself, as before)
    bool ok = false;
    session::IdentityProbe p;
    std::string err;
    double ms = 0;         // the probe's own time (the console log's before / after: before, the boot ran it three times)
};
BootIdentity g_boot_identity;

// [3.7 S-DIL] the console's system language ("en-US", "de", ...; "" = the settings service gives no answer) for the very first start
// (app/device_lang.h). The Switch has no Turkish, so today every new install starts in English; SDL's Switch port has no locale answer.
std::string system_language() {
    char tag[sizeof(u64) + 1] = {0};
    u64 code = 0;
    Result rc = setInitialize();
    if (R_SUCCEEDED(rc)) {
        rc = setGetSystemLanguage(&code);
        setExit();
    }
    if (R_SUCCEEDED(rc)) std::memcpy(tag, &code, sizeof code);
    std::fprintf(stderr, "[blt2][switch] system language: '%s' (rc 0x%x)\n", tag, static_cast<unsigned>(rc));
    return tag;
}

void switch_set_ime_data(ImGuiContext*, ImGuiViewport*, ImGuiPlatformImeData*) {}

// [v3.1 SWPARTY] [swparty][npad]: is this Npad's controller connected (the attribute libnx's pad reads, from the state of
// its first standard style); other styles (GameCube, System, ...) count as connected while assigned
bool npad_connected(HidNpadIdType id, u32 style) {
    HidNpadCommonState st{};
    size_t n = 0;
    if (style & HidNpadStyleTag_NpadFullKey) n = hidGetNpadStatesFullKey(id, &st, 1);
    else if (style & HidNpadStyleTag_NpadHandheld) n = hidGetNpadStatesHandheld(id, &st, 1);
    else if (style & HidNpadStyleTag_NpadJoyDual) n = hidGetNpadStatesJoyDual(id, &st, 1);
    else if (style & HidNpadStyleTag_NpadJoyLeft) n = hidGetNpadStatesJoyLeft(id, &st, 1);
    else if (style & HidNpadStyleTag_NpadJoyRight) n = hidGetNpadStatesJoyRight(id, &st, 1);
    else return style != 0;
    return n > 0 && (st.attributes & HidNpadAttribute_IsConnected) != 0;
}

const char* focus_state_name() {
    switch (appletGetFocusState()) {
        case AppletFocusState_InFocus: return "in_focus";
        case AppletFocusState_OutOfFocus: return "out_of_focus";
        case AppletFocusState_Background: return "background";
    }
    return "?";
}

bool file_exists(const char* path) {
    struct stat st{};
    return path && ::stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool has_rom_ext(const char* name) {
    const size_t len = std::strlen(name);
    if (len < 5) {
        return false;
    }
    const char* ext = name + len - 4;
    return SDL_strcasecmp(ext, ".nds") == 0 || SDL_strcasecmp(ext, ".srl") == 0;
}

[[maybe_unused]] std::string scan_dir_for_rom(const char* dir_path) {   // (2.x only: a v3 build has one fixed ROM path)
    DIR* d = ::opendir(dir_path);
    if (!d) {
        return {};
    }
    std::string best;
    while (struct dirent* e = ::readdir(d)) {
        if (e->d_name[0] == '.') {
            continue;
        }
        if (has_rom_ext(e->d_name)) {
            const std::string candidate = std::string(dir_path) + "/" + e->d_name;
            if (file_exists(candidate.c_str())) {
                if (best.empty() || candidate < best) {
                    best = candidate;
                }
            }
        }
    }
    ::closedir(d);
    return best;
}

std::string find_switch_rom_path() {
    if (const char* env_rom = std::getenv("BLT2_ROM_PATH"); env_rom && file_exists(env_rom)) {
        return env_rom;
    }
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
    return kDefaultRomPath;   // [v3 r-host] ruling 85: the Kurulum's one place (app_api.h kSwitchRomPath); no other folder
#else
    const char* exact_candidates[] = {
        "sdmc:/switch/blt2/blt2.nds",
        "sdmc:/switch/blt2/rom/blt2.nds",
        "sdmc:/switch/blt2_20/blt2.nds",
        "sdmc:/switch/blt2_20/rom/blt2.nds",
    };
    for (const char* p : exact_candidates) {
        if (file_exists(p)) {
            return p;
        }
    }
    const char* scan_dirs[] = {
        "sdmc:/switch/blt2",
        "sdmc:/switch/blt2/rom",
        "sdmc:/switch/blt2_20",
        "sdmc:/switch/blt2_20/rom",
    };
    for (const char* d : scan_dirs) {
        const std::string found = scan_dir_for_rom(d);
        if (!found.empty()) {
            return found;
        }
    }
    return kDefaultRomPath;
#endif
}

void ensure_switch_dirs() {
    ::mkdir("sdmc:/switch", 0777);
    ::mkdir(kSwitchBaseDir, 0777);
    ::mkdir(kSwitchDataDir, 0777);
    ::mkdir(BLT2_SW_DATA_DIR "/saves", 0777);
    ::mkdir(BLT2_SW_DATA_DIR "/logs", 0777);
}

bool check_application_mode_or_refuse() {
    const AppletType at = appletGetAppletType();
    u64 total_mem = 0;
    svcGetInfo(&total_mem, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    const u64 total_mb = total_mem / (1024ULL * 1024ULL);

    const bool mode_ok =
        (at == AppletType_Application || at == AppletType_SystemApplication) &&
        (total_mb >= 1024ULL);

    if (mode_ok) {
        return true;
    }

    if (FILE* f = std::fopen(BLT2_SW_DATA_DIR "/boot.log", "w")) {
        std::fprintf(f,
            "[blt2][switch] REFUSED applet mode: applet_type=%d total_mem_mb=%llu\n"
            "TR: Bu uygulama Applet modunda calismaz. Lutfen R tusuna basili tutarak bir oyun uzerinden hbmenu'yu acin.\n"
            "EN: Title Takeover (Application mode) is required. Hold R while launching any game to open hbmenu.\n",
            static_cast<int>(at),
            static_cast<unsigned long long>(total_mb));
        std::fclose(f);
    }

    consoleInit(nullptr);
    PadState pad{};
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    std::printf("\n");
    std::printf("  ============================================================\n");
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
    std::printf("  Octoblast\n");
#else
    std::printf("  Bomberman Land Touch! 2 (BLT2 2.2 Switch)\n");
#endif
    std::printf("  ============================================================\n\n");
    std::printf("  [TR] TAM BELLEK (APPLICATION) MODU GEREKLI\n");
    std::printf("       Uygulama su anda Applet (Album) modunda acildi\n");
    std::printf("       (applet_type=%d, RAM=%llu MB).\n\n",
                static_cast<int>(at), static_cast<unsigned long long>(total_mb));
    std::printf("       Cozum: Ana ekranda herhangi bir oyunun uzerine gelin,\n");
    std::printf("       R tusuna BASILI TUTARAK oyunu acin ve hbmenu'den\n");
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
    std::printf("       Octoblast'i tekrar baslatin.\n\n");
#else
    std::printf("       BLT2 2.2 Switch'i tekrar baslatin.\n\n");
#endif
    std::printf("  ------------------------------------------------------------\n\n");
    std::printf("  [EN] APPLICATION MODE (TITLE TAKEOVER) REQUIRED\n");
    std::printf("       Launched in Applet mode (applet_type=%d, RAM=%llu MB).\n\n",
                static_cast<int>(at), static_cast<unsigned long long>(total_mb));
    std::printf("       Fix: Hold R while launching any installed game from the\n");
    std::printf("       Switch HOME screen to open hbmenu with full RAM.\n\n");
    std::printf("  ============================================================\n");
    std::printf("  [+ / B] hbmenu'ye don / Return to hbmenu\n");
    consoleUpdate(nullptr);

    while (appletMainLoop()) {
        padUpdate(&pad);
        const u64 kDown = padGetButtonsDown(&pad);
        if (kDown & (HidNpadButton_Plus | HidNpadButton_B | HidNpadButton_A)) {
            break;
        }
        svcSleepThread(16'666'667ULL);
    }

    consoleExit(nullptr);
    return false;
}

void export_p1_pad_map(const app::Settings& s) {
    const app::PadBindings pb = s.pads.pads.empty() ? app::PadBindings{} : s.pads.pads[0];
    auto btn_code = [](const std::string& name, SDL_GameControllerButton fallback) -> int {
        const SDL_GameControllerButton b = SDL_GameControllerGetButtonFromString(name.c_str());
        return b != SDL_CONTROLLER_BUTTON_INVALID ? static_cast<int>(b) : static_cast<int>(fallback);
    };
    const int move_mode = (pb.movement == "dpad") ? 1 : ((pb.movement == "lstick") ? 2 : 0);
    // Order matches P1PadConfig in sdl_io_switch.cpp:
    // 0:A, 1:B, 2:Select, 3:Start, 4:Right, 5:Left, 6:Up, 7:Down, 8:R, 9:L, 10:X, 11:Y, 12:move_mode
    char buf[160]{};
    std::snprintf(buf, sizeof(buf), "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
                  btn_code(pb.a, SDL_CONTROLLER_BUTTON_B),
                  btn_code(pb.b, SDL_CONTROLLER_BUTTON_A),
                  btn_code(pb.select, SDL_CONTROLLER_BUTTON_BACK),
                  btn_code(pb.start, SDL_CONTROLLER_BUTTON_START),
                  static_cast<int>(SDL_CONTROLLER_BUTTON_DPAD_RIGHT),
                  static_cast<int>(SDL_CONTROLLER_BUTTON_DPAD_LEFT),
                  static_cast<int>(SDL_CONTROLLER_BUTTON_DPAD_UP),
                  static_cast<int>(SDL_CONTROLLER_BUTTON_DPAD_DOWN),
                  btn_code(pb.r, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER),
                  btn_code(pb.l, SDL_CONTROLLER_BUTTON_LEFTSHOULDER),
                  btn_code(pb.x, SDL_CONTROLLER_BUTTON_Y),
                  btn_code(pb.y, SDL_CONTROLLER_BUTTON_X),
                  move_mode);
    ::setenv("BLT2_P1_PAD_MAP", buf, 1);
}

struct OpenController {
    SDL_GameController* gc = nullptr;
    app::PadInfo info;
};

struct SwkbdPendingRequest {
    bool pending = false;
    std::string initial_text;
    int max_chars = 255;
    bool numpad = false;
    bool in_room = false;   // Switch B2: a full-screen keyboard in a room (the fallback): auto-unready around it
};

// [3.7 Q-IOS5] the Wi-Fi's (or the cable's) address and netmask, for the search of LAN rooms on a network wider than a /24
// [3.7 Q-CILA1 SW-NIFM] nifm is asked at most once in 10 s (the search probes every 2.5 s; one answer per Wi-Fi change is enough), and
// while LDN is in use (ldn:u open) the answer is "none": the Wi-Fi's address must never take the place of the LDN address
// (net::pick_lan_if would otherwise pick it as the first private-address interface)
std::atomic<switch_host::ldn::LdnMode*> g_lanif_ldn{nullptr};
app::net::LanIf wifi_lan_if() {
    if (switch_host::ldn::LdnMode* m = g_lanif_ldn.load(); m != nullptr && m->link().active()) return {};
    static std::mutex mu;
    static app::net::LanIf cached;
    static u64 asked_at = 0;
    static bool have = false;
    std::lock_guard<std::mutex> lock(mu);
    const u64 now = armGetSystemTick();
    if (have && armTicksToNs(now - asked_at) < 10'000'000'000ULL) return cached;
    app::net::LanIf i;
    if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
        u32 ip = 0, mask = 0, gw = 0, d1 = 0, d2 = 0;
        if (R_SUCCEEDED(nifmGetCurrentIpConfigInfo(&ip, &mask, &gw, &d1, &d2))) {
            i.ip = __builtin_bswap32(ip);
            i.mask = __builtin_bswap32(mask);
        }
        nifmExit();
    }
    cached = i;
    asked_at = now;
    have = true;
    return i;
}

class SwitchPlatform final : public app::PlatformServices {
public:
    app::Os os() const override { return app::Os::Switch; }
    double now_s() const override { return mono_now_s(); }
    std::string local_ip() const override { return ip_override ? ip_override() : app::detect_local_ip(); }
    std::function<std::string()> ip_override;   // [v3.1 LDN-5] "ldnlan": the LDN address while LDN is in use
    void open_folder(const std::string&) override {}
    void open_fix(FixKind) override {}
    void set_clipboard(const std::string& text) override {
        SDL_SetClipboardText(text.c_str());
    }
    std::string display_path(const std::string& path) const override {
        return path;
    }
};

// SW-2D S3 test knobs (off by default; set from the NRO file name in main(), never from the UI)
struct HostTestKnobs {
    bool perf = false;   // "perf": the per-frame timing log (sw2d_perf.h)
    // [v3.1 SW-1200] "clk1224" / "clk1428" / "clk1785": force the held clock (else the policy, sw1200_policy.h); "t2d0" / "t2d1" /
    // "t2d2" / "t2dinline": force the 2D worker count (else 2 outside rooms, 1 in rooms)
    switch_host::sw1200::ClockKnob clock = switch_host::sw1200::ClockKnob::Auto;
    int t2d = switch_host::sw1200::kNoToken;
    // [v3.1 GPU] "gpu768" / "gpu921" (test only) / "nogpu" (wins), else the build default BLT2_SWITCH_GPU_BOOST
    switch_host::gpu::Knob gpu = switch_host::gpu::Knob::Off;
    int up_scale = 0;    // "up2x" / "up3x" (gl builds): the upscaling-filter cost probe (switch_gl.h UpscaleProbe)
    int up_taps = 9;     // "crt" = 9 taps (default), "xbrz" = 25 taps per output pixel
    bool kbd_full = false;   // Switch B2 "kbdfull": no inline keyboard; the full-screen one with auto-unready in rooms
    bool no_lock_exit = false;   // KS-T9 "nolockexit": exit not locked (HOME -> X kills the process, as up to 2.2)
    // [v3 T1] ruling 69 hosting knobs: CMake default (both ON since stage 5), overridden by the NRO name tokens
    bool inet_host = false;      // BLT2_SWITCH_INET_HOST / "inethost", "noinethost" wins: AppConfig::console_inet_host (F3)
    bool lan_host = false;       // BLT2_SWITCH_LAN_HOST / "lanhost", "nolanhost" wins: F4, the in-process LAN server
    bool lansrv_spike = false;   // "lansrvspike": the hidden F4 S0 console spike (lansrv_spike.h), nothing else changes
    bool lansrv_nosusp = false;  // "lansrvnosusp" (with the spike): NoSuspend focus mode for the HOME A/B
    bool lanhost_ip = false;     // [v3 lanhost] "lanhostip" (with lan_host): own server by the console's IP, not 127.0.0.1
    bool lanhost_nosusp = false; // [v3 lanhost] "lanhostnosusp" (with lan_host): NoSuspend while hosting (console C3 A/B)
    bool ldn_lan = false;        // [v3.1 LDN-5] "ldnlan": LAN'da Oyna over LDN (ldn/ldn_mode.h); off = the Wi-Fi LAN, unchanged
                                 // [v3.1 LDN-7] now: the selector starts on Kablosuz (a test override; implies ldn_ui)
    bool ldn_ui = false;         // [v3.1 LDN-7] BLT2_SWITCH_LDN / "ldnlan", "noldn" wins: the selector (UiPlatform::can_wireless)
    switch_host::VoiceKnobs voice;   // [v3-switch-voice] "novoice", "voicetone", "voiceloop"
    // [v3.1 PRES34] BLT2_SWITCH_GL_STANDARD (ON since ruling 147) / "glstd", "noglstd" wins: Standart through the GL present
    // mode (gl_standard.h)
    bool gl_std = false;
    bool std_sync = false;   // [v3.1 CILA3] Standart's early upload + flush (gl_standard.h): default on (ruling 152), "nostdsync" = the way back
    bool fchk_off = false;   // [v3.1 FILTCHK] "fchkoff": the 3.0 filter check (benign picture, no emulation load; A/B, way back)
    bool fchk_mem = false;   // [v3.1 FILTCHK2] "fchkmem": FILTCHK's read-modify-write burn instead of the pointer chase (A/B)
    // [v3.1 SWPARTY] ruling 73: BLT2_SWITCH_ONLINE_PARTY (ON since ruling 153) / "swparty", "noswparty" wins (the way
    // back): AppConfig::console_online_party
    bool online_party = false;
    // [SW30-CUR] docked stylus cursor look: NRO tokens "cur1" arrow, "cur2" ring, "cur3" pen; none = the 3.0 look
    switch_host::stylus_cursor::Style cursor_style = switch_host::stylus_cursor::Style::Classic;
    // [v3.1 SWBOOT] "noswboot": no ROM cache and no boot draw throttle (swboot.h; the console A/B, the way back)
    bool swboot = true;
    // [CORE-35 SWBOOT-1] "noskip2d": the 2D workers draw the boot fast-forward's pictures as in 3.1 (the console A/B;
    // "noswboot" turns it off too). Default: no 2D pictures while the session boots (nobody sees them)
    bool skip2d = true;
    bool ctrl_block = false;   // [3.7 X-KONSOL H-118] "ctrlblock": the system's controller screen stops a room's game too, as up to 3.6
    // [v3.1 XBRZPERF] (docs/v31/w1_XBRZPERF.md; ruling 127), all test only: "xbrzprof" the pass profiler once a second
    // (present/pass_prof.h; "proffin" = glFinish brackets instead of timer queries); "gpu921dock" the docked 921.6 MHz
    // GPU boost for HQx / xBRZ (gpu_policy.h; "nogpu" wins)
    bool xbrz_prof = false;
    bool prof_finish = false;
    // [v3.1 XBRZDEF] the passes (xbrz_tune.h): xBRZ lut + sync by default; "xbrz31" = the 3.1 passes; "xbrzlut" /
    // "xbrzsync" / "xbrzfuse" / "xbrzall" add candidates; [v3.1 CILA2-SW] HQx sync by default (ruling 146), "hqx31" =
    // the 3.1 HQx passes, "hqxsync" adds sync to hqx31 (alone: the default)
    switch_host::xbrz_tune::Tune xtune = switch_host::xbrz_tune::from_nro(nullptr);
    bool gpu_dock921 = false;
};
#ifndef BLT2_SWITCH_INET_HOST
#define BLT2_SWITCH_INET_HOST 0
#endif
#ifndef BLT2_SWITCH_LAN_HOST
#define BLT2_SWITCH_LAN_HOST 0
#endif
#ifndef BLT2_SWITCH_ONLINE_PARTY
#define BLT2_SWITCH_ONLINE_PARTY 0   // [v3.1 SWPARTY]
#endif
#ifndef BLT2_SWITCH_GL_STANDARD
#define BLT2_SWITCH_GL_STANDARD 0   // [v3.1 PRES34]
#endif
#ifndef BLT2_SWITCH_GPU_BOOST
#define BLT2_SWITCH_GPU_BOOST 0   // [v3.1 GPU]
#endif
#ifndef BLT2_SWITCH_LDN
#define BLT2_SWITCH_LDN 0   // [v3.1 LDN-7]
#endif

class SwitchHostApp
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
    // [V3-SWFILTER] the window work and the app's side of display_mode.h FilterState
    : private switch_host::display::WindowOps, private switch_host::display::AppPort
#endif
{
public:
#if BLT2_RENDERER_GL
    SwitchHostApp(SDL_Window* win, host::GlDsPresenter* pres, bool gl_es, const std::string& rom_path,
                  const HostTestKnobs& knobs)
        : window_(win), gl_pres_(pres), gl_es_(gl_es) {
#else
    SwitchHostApp(SDL_Window* win, SDL_Renderer* ren, const std::string& rom_path, const HostTestKnobs& knobs)
        : window_(win), renderer_(ren) {
#endif
        clock_knob_ = knobs.clock;   // [v3.1 SW-1200]
        gpu_knob_ = knobs.gpu;       // [v3.1 GPU]
        gpu_dock921_ = knobs.gpu_dock921;   // [v3.1 XBRZPERF]
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        ftune_.lut = knobs.xtune.lut;   // [v3.1 XBRZPERF]; [v3.1 XBRZDEF] lut + sync by default (xbrz_tune.h)
        ftune_.fuse = knobs.xtune.fuse;
        ftune_.sync = knobs.xtune.sync;
        ftune_.hqx_sync = knobs.xtune.hqx_sync;
        fstd_sync_ = knobs.std_sync;   // [v3.1 CILA3]
        fprof_want_ = knobs.xbrz_prof;
        fprof_finish_ = knobs.prof_finish;
        std::fprintf(stderr, "[blt2][switch][xbrzperf] filter passes: %s (NRO tokens xbrz31 = the 3.1 xBRZ passes, xbrzlut / "
                     "xbrzfuse / xbrzsync / xbrzall add, hqx31 = the 3.1 HQx passes, hqxsync adds sync to hqx31); "
                     "pass profiler: %s (xbrzprof, proffin); docked GPU boost: %s (gpu921dock, test only)\n",
                     switch_host::xbrz_tune::describe(knobs.xtune).c_str(),
                     !fprof_want_ ? "off" : (fprof_finish_ ? "on, glFinish brackets" : "on, timer queries"),
                     gpu_dock921_ ? "921.6 MHz for HQx / xBRZ docked" : "off (the system's docked clock)");
        fchk_load_ = !knobs.fchk_off;   // [v3.1 FILTCHK]
        fchk_burn_ = knobs.fchk_mem ? switch_host::fcheck::BurnKind::Traffic : switch_host::fcheck::BurnKind::Chase;   // [v3.1 FILTCHK2]
        std::fprintf(stderr, "[blt2][switch][filter] filter check: %s (NRO tokens fchkoff = the 3.0 check, fchkmem = FILTCHK's "
                     "traffic burn)\n", !fchk_load_ ? "the 3.0 check (fchkoff: benign picture, no load)"
                     : knobs.fchk_mem ? "busy picture + the load of 1x play (model capped), burn traffic (fchkmem)"
                                      : "busy picture + the load of 1x play (model capped), burn chase");
#endif
        t2d_token_ = knobs.t2d;
        swboot_ = knobs.swboot;   // [v3.1 SWBOOT]
        skip2d_ = knobs.swboot && knobs.skip2d;   // [CORE-35 SWBOOT-1]
        force_full_kbd_ = knobs.kbd_full;
        ctrl_block_ = knobs.ctrl_block;
        ui::ui_app_background().store(0);   // [3.7 X-KONSOL H-118] on screen; k1_pause_check reports a pause that cost a room's game
        cursor_style_ = knobs.cursor_style;   // [SW30-CUR]
        std::fprintf(stderr, "[stylus] cursor look: %s\n", switch_host::stylus_cursor::style_name(cursor_style_));
        // Switch B2: applet messages for the K1 pause log (observer only; the default focus mode still suspends the
        // process on HOME / sleep)
        appletHook(&applet_cookie_, &SwitchHostApp::on_applet_hook, this);
        applet_hooked_ = true;
        if (knobs.ldn_ui) {   // [v3.1 LDN-5] before every other service: discovery, the lobby client and hosting use it
            ldn_ = switch_host::ldn::make_switch_mode(BLT2_STATIC_IDENTITY, app::kLiveChannel, [](const std::string& l) {
                std::fprintf(stderr, "%s\n", l.c_str());
                std::fflush(stderr);
            });
        }
        auto platform = std::make_unique<SwitchPlatform>();
        g_lanif_ldn.store(ldn_.get());   // [3.7 Q-CILA1 SW-NIFM]
        app::net::g_console_lan_if = wifi_lan_if;
        if (ldn_) platform->ip_override = [m = ldn_.get()] { return m->local_ip([] { return app::detect_local_ip(); }); };
        platform_ = std::move(platform);
        lobby_client_ = app::make_tcp_lobby_client();
        if (ldn_) lobby_client_ = ldn_->wrap(std::move(lobby_client_));   // [v3.1 LDN-5] 169.254 hosts: Connect first
        lobby_ = app::make_lobby_service(*lobby_client_, *platform_);
        // [v3.1 LDN-7] the selector: the LDN scans on Kablosuz, the Wi-Fi LAN's UDP prober on Wi-Fi (LDN-5: scans only)
        lan_ = ldn_ ? ldn_->make_selectable_discovery([] { return mono_now_s(); },
                                                      app::make_lan_discovery(*lobby_client_, *platform_))
                    : app::make_lan_discovery(*lobby_client_, *platform_);
        if (knobs.lan_host) {   // [v3 lanhost] ruling 69 F4: the in-process LAN server (else the null object: joins only)
            switch_host::lan_host::Options lo;
            lo.force_ip = knobs.lanhost_ip;
            lo.no_suspend = knobs.lanhost_nosusp;
            lo.build_note = BLT2_SWITCH_ROOM_CLASS;
            lo.voice_talkers = knobs.voice.talkers;   // [v3.1 VOICE8] voice4 / voice7: the hosted room's talker cap
            lo.ldn = ldn_ ? ldn_->host_hooks() : nullptr;   // [v3.1 LDN-5]
            relay_ = switch_host::lan_host::make_relay_child(lo);
        } else {
            relay_ = app::make_relay_child();
        }
        if (ldn_) {   // [v3.1 LDN-7] the selector's state and cards (its start position before any service runs)
            switch_host::ldn::UiConfig uc;
            uc.start_wireless = knobs.ldn_lan;
            uc.now_s = [] { return mono_now_s(); };
            uc.server_running = [this] { return relay_ && relay_->running(); };
            uc.stop_server = [this] { if (relay_) relay_->stop(); };
            ldn_ui_ = std::make_unique<switch_host::ldn::LdnUi>(*ldn_, uc);
        }

        app::AppConfig cfg;
        cfg.os = app::Os::Switch;
        cfg.base_dir = kSwitchBaseDir;
        cfg.assets_dir = "romfs:";
        cfg.rom_path = rom_path;
        // [E-FREEBIOS] the built-in FreeBIOS and the generated firmware: one class, probed once by the app at start
        cfg.identity_probe = host::common::identity_probe_fn("[blt2][switch]");
        cfg.setup_fixed_paths = true;
        cfg.console_inet_host = knobs.inet_host;   // [v3 T1] ruling 69 F3: off unless the build or the NRO token says so
        // [v3.1 SWPARTY] ruling 73: the Parti board's "Odaya katıl" (3.0's C1 gate; on by default since ruling 153,
        // "noswparty" turns it off)
        cfg.console_online_party = knobs.online_party;
        // [3.5 EVT-2] the event calendar writes times in the console's own zone (libnx time service), not UTC (EVT-UI KI-2)
        cfg.evt_zone = switch_host::evtzone::device_zone();
        cfg.device_language = system_language();   // [3.7 S-DIL] the language of the very first start
        {
            const std::string zl = switch_host::evtzone::device_zone_log_line(static_cast<int64_t>(std::time(nullptr)));
            std::fprintf(stderr, "%s\n", zl.c_str());
        }
        // [v3-switch-voice] ruling 71: the engine and its threads first (no audio device or service is opened here); every
        // v3 Switch listens, one with a microphone in the jack also talks
        cfg.voice_available = voice_.init(knobs.voice);
        {   // [3.6 UC-ANA-PROGRAM] the common AppConfig fill (host/common/app_config_fill.h): identity, replays, spectator link
            host::common::CommonFill cf;
            if (g_boot_identity.probed) {   // [v3.1 CILA2-SW] W12 W5: main()'s boot probe (the same FreeBIOS class), not two more
                cf.identity.ok = g_boot_identity.ok;
                cf.identity.probe = g_boot_identity.p;
                cf.identity.error = g_boot_identity.err;
            } else {
                cf.identity = host::common::probe_once();
            }
            // [LANSRV-PAR] RV-2 / [3.5 SEY-10]: the watch identity (a room this Switch hosts sends it with its engine, so its
            // relay makes return keys) and the spectator link: the shared session path through a guard that remembers the
            // link so the loop can end a watch whose backlog grew too big (spect_switch.h). No `now` mode here (the app asks
            // `next` outside Apple Silicon: ruling 140); BLT2_SPECTATE=0 in the environment (a test) still turns it off.
            cf.spectator_link = [this](const session::SpectatorConfig& c, std::string* e) { return spect_guard_.start(c, e); };
            host::common::fill_common(cfg, cf);
            // [3.7 P-ANALIZ] «Analiz»: the job's thread needs a session without a GL context: not in the GL 2D renderer's test build
            cfg.replay_analysis = cfg.replay_playback && !kGlRendererBuild;
            blt2::perf::set_mem_reader(&host::common::mem_read);   // [3.6 DURUM-CIHAZ] the [perf] lines' heap numbers
        }

        app::AppServices svc;
        svc.platform = platform_.get();
        svc.lobby_client = lobby_client_.get();
        svc.lobby = lobby_.get();
        svc.lan = lan_.get();
        svc.relay = relay_.get();

        app_ = std::make_unique<app::AppMachine>(std::move(cfg), svc);

        const int num_joy = SDL_NumJoysticks();
        for (int i = 0; i < num_joy; ++i) {
            if (SDL_IsGameController(i)) {
                open_pad(i);
            }
        }
        poll_npads();   // [v3.1 SWPARTY] the "[swparty][npad] start" line

#if !BLT2_RENDERER_GL
        ensure_ds_textures(app_->settings().texture_upscale > 1);
#endif
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        // [v3.1 PRES34] "glstd": Standart through the GL present mode too (start() opens it; gl_standard.h)
        fmode_.use_gl_for_standard(knobs.gl_std);
        // [v3-upscale] the operation mode's saved display filter (no check: it passed when it was turned on)
        fmode_.start(appletGetOperationMode() == AppletOperationMode_Console);
        std::fprintf(stderr, "[blt2][switch][present] Standart draws through %s (glstd=%d, build default %d, ruling 147; "
                     "stdsync=%d, early upload + flush, default on since ruling 152, nostdsync = the way back); now: %s mode, path %s\n",
                     knobs.gl_std ? "the GL present mode (SDL_RenderCopy's geometry and sampling, gl_standard.h)"
                                  : "the SDL_Renderer window (opengles2; noglstd)", knobs.gl_std ? 1 : 0,
                     BLT2_SWITCH_GL_STANDARD, knobs.std_sync ? 1 : 0, switch_host::display::to_string(fmode_.mode()),
                     present_path_now(app_->settings().texture_upscale > 1));
        std::fflush(stderr);
#endif
        if (knobs.perf) {
            std::string log_name = BLT2_SWITCH_RENDERER;
            if (clock_knob_ != switch_host::sw1200::ClockKnob::Auto) {   // SW-1200: the CSV name says a forced clock
                log_name += "_clk" + std::to_string(switch_host::sw1200::knob_hz(clock_knob_) / 1000000u);
            }
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
            // [v3.1 PRES34] the A/B's CSVs say which Standart they measured. [3.5 CILA-SWPERF PRES34-CSV] what is OPEN says it,
            // not the knob: if the GL present mode (or StandardDraw) could not be made at boot, the frames are the SDL_Renderer's
            const bool glstd_live = knobs.gl_std && gl_mode() && fstd_ && fstd_->ready();
            if (knobs.gl_std && !glstd_live) {
                std::fprintf(stderr, "[blt2][switch][present] glstd is on but not in effect (%s): the CSV names are not _glstd\n",
                             gl_mode() ? "StandardDraw not ready" : "the GL present mode is not open");
            }
            if (glstd_live) log_name += "_glstd";
            if (knobs.std_sync && glstd_live) log_name += "_stdsync";   // [v3.1 CILA3]
#endif
#if BLT2_RENDERER_GL
            if (knobs.up_scale != 0) {
                std::string perr;
                if (probe_.init(gl_es_, knobs.up_scale, knobs.up_taps, &perr)) {
                    probe_timer_on_ = probe_timer_.init(gl_es_);
                    log_name += "_up" + std::to_string(probe_.scale()) + "x_" + (probe_.taps() == 25 ? "xbrz" : "crt");
                    std::fprintf(stderr, "[sw2d-perf] upscale cost probe: %dx, %d taps per output pixel (a cost proxy, "
                                 "never shown)\n", probe_.scale(), probe_.taps());
                } else {
                    std::fprintf(stderr, "[sw2d-perf] upscale cost probe off: %s\n", perr.c_str());
                }
            }
#endif
            perf_.enable(std::string(kSwitchDataDir) + "/logs", log_name);
#if BLT2_RENDERER_GL
            gpu_timer_on_ = gpu_timer_.init(gl_es_);
#endif
            std::fprintf(stderr, "[sw2d-perf] per-frame log on (NRO name token \"perf\"): %s/logs/sw2d_perf_%s_<time>_<n>.csv, "
                         "GPU timer %s\n", kSwitchDataDir, BLT2_SWITCH_RENDERER,
#if BLT2_RENDERER_GL
                         gpu_timer_on_ ? "on" : "not available on this context");
#else
                         "n/a (soft)");
#endif
        }

        {   // v3 Switch polish: the right trigger's job here and the Switch's push-to-talk default (switch_buttons.h)
            const app::Settings& s = app_->settings();
            const app::PadBindings pb = s.pads.pads.empty() ? app::PadBindings{} : s.pads.pads[0];
            const std::string ptt = buttons::voice_ptt_for_switch(s.voice_ptt_pad, buttons::game_map_of(pb));
            std::fprintf(stderr, "[blt2][switch] buttons: %s = touch key of the right-stick stylus (cursor on the lower DS "
                         "screen); voice push-to-talk %s (setting '%s'; voice chat %s, PLAN 8.1 ruling 71); ZL + ZR held "
                         "0.5 s = Hep açık on / off\n", buttons::switch_label(buttons::kStylusTouchButton),
                         ptt.empty() ? "none (no free button)" : buttons::switch_label(ptt), s.voice_ptt_pad.c_str(),
                         voice_.available() ? "on" : "off");
        }

        last_time_s_ = mono_now_s();
        // [v3.1 GPU] the system's clocks once the launch has settled (and at every later dock change)
        gpu_note_docked_ = appletGetOperationMode() == AppletOperationMode_Console;
        gpu_note_at_ = last_time_s_ + 2.0;
        gpu_note_why_ = "2 s after the launch";
        last_in_ = app_->snapshot();
        last_in_.window = window_metrics();
        if (ldn_ui_) ldn_ui_->fill(last_in_);   // [v3.1 LDN-7] the selector is part of the boards prewarm draws
        ui::prewarm(&last_in_, true);
        // [B1] the menu sounds' own device, now while nothing else needs the audio service (a device open takes a while)
        if (!sfx_dev_.open(&sfx::g_menu_sfx())) std::fprintf(stderr, "[blt2][switch][sfx] no output device for the menu sounds: %s\n", SDL_GetError());
        // [v3.1 SWBOOT] (2) the ROM image of this run, read on core 1 in the background while the menus run (swboot.h)
        if (swboot_) {
            if (switch_host::swboot::install_device()) {
                switch_host::swboot::RomCache::install(&rom_cache_);
                last_rom_path_ = rom_path;
                rom_refill();
            } else {
                swboot_rom_ = false;
                std::fprintf(stderr, "[blt2][switch][swboot] the %s device could not be registered: sessions read the ROM "
                             "themselves\n", switch_host::swboot::kDevice);
            }
        }
    }

    ~SwitchHostApp() {
        shutdown();
        switch_host::swboot::RomCache::install(nullptr);   // [v3.1 SWBOOT] the image goes with the app (a fill is joined)
        rom_cache_.release();
    }

    // KS-T9: the system asked this app to exit (exit is locked: HOME -> X, power off, another title) and main()'s
    // appletMainLoop took the message (when SDL's pump takes it first it becomes SDL_QUIT, handled in pump_events). Does
    // what the UI's quit does: the app saves its settings and leaves the room; shutdown() then ends a running session as a
    // quit does, so the marker goes and the next launch shows no card.
    void on_system_exit() {
        std::fprintf(stderr, "[blt2][switch] exit request from the system (HOME -> X, power off or another title): "
                     "clean shutdown\n");
        std::fflush(stderr);
        if (app_) {
            app_->apply(make_action(UiActionKind::Quit));
        }
    }

    void shutdown() {
        switch_host::controller_screen::shutdown();   // [3.7 X-KONSOL H-118]
        sleep_room_release("app exit");   // [v3.1 SWSLEEP] the room's hold goes first (the loop no longer watches)
        if (app_) analysis_stop();        // [3.7 P-ANALIZ] no result file from a cancelled job
        if ((session_ || starter_.wanted()) && app_) {
            starter_.shutdown();   // [3.7 X-KONSOL] a session still being built: the thread is waited for, what it built goes
            // N1: a quit (Tab menu, Ayarlar, the Ana ekran card) or a HOME close during a session is a clean exit, not a
            // crash. Tell the app the session ended, as the desktop host does (host_loop.cpp DesktopApp::shutdown): it
            // removes blt2-session.marker, so the next launch shows no "Oyun beklenmedik şekilde kapandı".
            stop_session();
            host::common::session_ended_by_exit(*app_);
            app_->take_requests();
            std::fprintf(stderr, "[blt2][switch] exit during a session: session ended sent (crash marker removed)\n");
            std::fflush(stderr);
        }
        starter_.shutdown();
        stop_session();
        voice_.shutdown();     // [v3-switch-voice] BYE while the room and the sockets still exist; the owners stop and close
        sfx_dev_.close();      // [B1]
        inline_kbd_.close();   // Switch B2
        if (applet_hooked_) {
            appletUnhook(&applet_cookie_);
            applet_hooked_ = false;
        }
        app_.reset();
        ldn_ui_.reset();       // [v3.1 LDN-7] (it calls the relay child)
        lan_.reset();
        lobby_.reset();
        lobby_client_.reset();
        relay_.reset();
        platform_.reset();
        g_lanif_ldn.store(nullptr);   // [3.7 Q-CILA1 SW-NIFM] (the search that asks it is gone already)
        ldn_.reset();          // [v3.1 LDN-5] after the relay child and discovery: Destroy/Close/Disconnect, ldnExit, auto-sleep
        // [v3.1 SWSLEEP] the net: whatever still holds lets go, the value before the first hold comes back (a no-op and
        // silent when nothing holds; a second shutdown() from the destructor too)
        switch_host::auto_sleep::console().release_all("app exit");
        for (auto& p : pads_) {
            if (p.gc) {
                SDL_GameControllerClose(p.gc);
                p.gc = nullptr;
            }
        }
        pads_.clear();
#if BLT2_RENDERER_GL
        gpu_timer_.shutdown();
        probe_timer_.shutdown();
        probe_.shutdown();
#else
#if BLT2_PRESENT_GL
        // [V3-SWFILTER] quitting with a filter on closes the GL present mode and rebuilds nothing (it used to rebuild the
        // SDL_Renderer window for main()'s teardown, the same abort as a switch to Standart); main() then finds no window
        fmode_.quit();
#endif
        destroy_ds_textures();
#endif
    }

#if !BLT2_RENDERER_GL
    // [v3-upscale] the window and renderer of now (a display-filter mode switch rebuilds them); main()'s teardown
    SDL_Window* window() const { return window_; }
    SDL_Renderer* renderer() const { return renderer_; }
#endif

    bool tick_frame() {
        const double now = mono_now_s();
        const double gap = now - last_time_s_;
        const float dt = static_cast<float>(std::clamp(gap, 0.0001, 0.25));
        last_time_s_ = now;
        k1_pause_check(gap, now);   // Switch B2: HOME / sleep / a blocking keyboard stopped this loop
        if (gap > 1.0) {   // [v3.1 GPU] what the system did to the clocks during the pause, a moment after it
            gpu_note_at_ = now + 1.0;
            gpu_note_why_ = "after a pause (HOME, sleep or a blocking keyboard)";
        }
        gpu_note_tick(now);

        if (!pump_events(dt)) {
            return false;
        }
        kbd_tick(now);   // Switch B2: the inline keyboard's update, its result into ImGui, the watchdog

        session_poll();   // [3.7 X-KONSOL H-029]

        // SW-2D S3 timing (the perf knob): kept only while a session exists
        const bool rec = perf_.enabled() && session_ != nullptr;
        swperf::FrameRec fr;
#if BLT2_RENDERER_GL
        if (rec && gpu_timer_on_) {
            gpu_timer_.begin((perf_gen_ << 40) | perf_.frames().size());   // the core's GL 2D work included
        }
#endif
        double t_step_end = mono_now_s();

        double t_step = t_step_end;   // [v3.1 SW-1200] GOV-2: the step's start (= its end when no step ran)
        double play_step_ms = -1;     // [v3.1 FILTCHK2] this frame's step in game (the play load, noted below)
        uint32_t play_step_hz = 0;
        if (session_ && is_session_state(app_->state())) {
            switch_host::ClockHold::instance().start(switch_host::sw1200::construct_hz(clock_knob_));
            sw1200_clock_tick(now);   // [v3.1 SW-1200] the policy's clock for this frame (no-op when unchanged)
            spect_guard_tick(now);    // [3.5 SEY-10] a watch whose backlog grew too big ends (memory guard)
            session::switch_ext::poll_fastmem_ever_active();
            if (rec && (clk_tick_++ % 60u) == 0u) {   // SW-1200: the clock the frames ran at, once a second
                const uint32_t rd_hz = switch_host::ClockHold::instance().read_cpu_hz();
                // [3.5 CILA-SWPERF SR-2] the min / max line counts the game only: the boot fast-forward holds 1785 MHz by
                // design and used to put 1785 into every session's maximum
                if (session_->phase() == session::SessionPhase::InGame) clock_watch(rd_hz);
                rec_rd_cpu_mhz_ = static_cast<uint16_t>(rd_hz / 1000000u);   // [3.5 CILA-SWPERF GPU-CSV] the CSV's read-back column
                // [3.5 CILA-SWPERF SR-1] game audio underruns and the match timer against the wall clock (once a second)
                const session::SessionStats& rs = session_->stats();
                rec_und_ = static_cast<int32_t>(rs.audio_underruns);
                rec_tmr_pm_ = rs.match_timer_ratio > 0.0 ? static_cast<int32_t>(std::lround(rs.match_timer_ratio * 1000.0)) : -1;
            }
            gpu_session_tick(dt);   // [v3.1 GPU] the boost time and the GPU clock read once a second
            // [CORE-35 SWBOOT-1] the boot's DS frames are never shown (only Match / MatchMenu draw the screens): the 2D
            // workers skip their pictures then; the emulation state is the same (core: SetSoft2DSkipPictures)
            session::switch_ext::set_soft2d_skip_pictures(skip2d_ && session_->phase() == session::SessionPhase::Booting);
            host::common::start_gate().before_step(*session_);   // [3.7 X-GIRIS] the host's START waits for the members on their way
            t_step = mono_now_s();
            session_->step();
            t_step_end = mono_now_s();
            boot_.on_step(t_step_end - t_step);   // [v3.1 SWBOOT] (1) the boot window's steps
            fr.emu_us = static_cast<int32_t>((t_step_end - t_step) * 1e6);
            if (session_->phase() == session::SessionPhase::InGame) {   // [v3.1 FILTCHK2] noted after the frame input
                play_step_ms = (t_step_end - t_step) * 1e3;
                play_step_hz = switch_host::ClockHold::instance().is_holding() ? switch_host::ClockHold::instance().target_hz() : 0u;
            }
            fr.clk_mhz = static_cast<uint16_t>(switch_host::ClockHold::instance().is_holding()
                                                   ? switch_host::ClockHold::instance().target_hz() / 1000000u : 0u);
            fr.gpu_mhz = static_cast<uint16_t>(switch_host::ClockHold::instance().gpu_target_hz() / 1000000u);   // [v3.1 GPU]
            fr.und = rec_und_;                 // [3.5 CILA-SWPERF SR-1] refreshed once a second (see above)
            fr.tmr_pm = rec_tmr_pm_;
            fr.rd_cpu_mhz = rec_rd_cpu_mhz_;   // [3.5 CILA-SWPERF GPU-CSV] the clocks read back, not the targets
            fr.rd_gpu_mhz = rec_rd_gpu_mhz_;
            host::common::drain_session_events(*session_, *app_, [&](const session::SessionEvent& ev) {
                if (now < k1_watch_until_s_) {
                    std::fprintf(stderr, "[blt2][switch][k1] +%.1f s after the pause: session event kind=%d phase=%d "
                                 "reason=%d %s\n", now - k1_resumed_at_s_, int(ev.kind), int(ev.phase), ev.reason,
                                 ev.text.c_str());
                }
            });
            k1_watch(now);
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
            present_smooth_watch();   // [v3.1 CILA2-SW] PRES34-LOGSMOOTH
#endif
            if (boot_.active() && session_->phase() != session::SessionPhase::Booting) {   // [v3.1 SWBOOT] (1)
                boot_finish(session_->phase() == session::SessionPhase::InGame ? "InGame" : "the session ended");
                // [v3.1 CILA2-SW] SW12-T3 / REC-AUTO RV-3: the walk's last lines ("Recruiting is open / in a room ...: the
                // walk is done", or its give-up kDoneGrace = 5 s after the last press) can follow the boot's end; boot_finish
                // flushed what is there, this flushes once more when the walk is surely over
                walk_flush_at_s_ = now + kWalkFlushAfterBootS;
            }
            if (walk_flush_at_s_ > 0 && now >= walk_flush_at_s_) {
                walk_flush_at_s_ = 0;
                std::fflush(stderr);
            }
        } else if (!session_ && !starter_.busy()) {   // [3.7 X-KONSOL] a session being built holds the construct's clock
            check_clock_tick();   // [v3.1 SW-1200] a filter check outside a session runs at its play clock, else no hold
        }
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        check_load_tick();   // [v3.1 FILTCHK] the emulation's share of the frame while a check has no stepping session
#endif

        analysis_poll();   // [3.7 P-ANALIZ]
        app_->tick(now);

        UiFrameInput in = build_frame_input(now, dt);
        sleep_room_watch(in);   // [v3.1 SWSLEEP] before the boot draw throttle's early return below
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        note_play_load(in, play_step_ms, play_step_hz);   // [v3.1 FILTCHK2] only frames of normal 1x play count
#else
        (void)play_step_ms;
        (void)play_step_hz;
#endif
        if (in.state != prev_state_) {
            if (now < k1_watch_until_s_) {   // Switch B2 K1: what the app did after the pause
                std::fprintf(stderr, "[blt2][switch][k1] +%.1f s after the pause: screen %s -> %s\n", now - k1_resumed_at_s_,
                             to_string(prev_state_), to_string(in.state));
            }
            prev_state_ = in.state;
        }

        // [v3.1 SWBOOT] (3) a boot fast-forward tick may leave the room screen as it is (swboot.h BootMeter::skip_draw:
        // the next draw still comes within the voice heartbeat's window); the UI actions wait for the next drawn tick
        if (boot_.active() && in.state == AppState::Booting && !inline_kbd_.visible() && !swkbd_req_.pending &&
            boot_.skip_draw(mono_now_s())) {
            boot_.on_skipped();
            last_in_ = in;
            app::AppRequests req = app_->take_requests();
            if (session_) {
                session_->after_present();
            }
            boot_.on_tick_end(mono_now_s());
            exec_requests(req, in);
            return !quit_;
        }

        const double t_draw0 = mono_now_s();
#if BLT2_RENDERER_GL
        switch_host::gl::clear(in.window.fb_w, in.window.fb_h, 13, 12, 20);
#else
#if BLT2_PRESENT_GL
        if (gl_mode()) {
            // [v3.1 XBRZPERF] the profiler's frame and (xbrzsync) the upload and off-screen passes before framebuffer 0
            xbrzperf_before_clear(in, (t_step_end - t_step) * 1e3, (t_draw0 - t_step_end) * 1e3);
            switch_host::gl::clear(in.window.fb_w, in.window.fb_h, 13, 12, 20);
            if (fprof_) fprof_->mark("clear");
        } else
#endif
        {
            SDL_SetRenderDrawColor(renderer_, 13, 12, 20, 255);
            SDL_RenderClear(renderer_);
        }
#endif

        const bool ds_visible =
            session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu);
        fr.match = ds_visible ? 1 : 0;
        if (ds_visible) {   // [B12] Son An: the CPU pixels for the round-end board (a no-op while Ayarlar "Son An" is off)
            const session::FrameView sv = session_->frame();
            const bool cpu = sv.kind == session::FrameView::Kind::CpuPixels;
            blt2::ui::sonan_feed(cpu ? sv.top : nullptr, cpu ? sv.bottom : nullptr, session_->stats().frames);
        }
#if BLT2_RENDERER_GL
        uint32_t ds_gl_tex = 0;   // the GL renderer's output this frame (the cost probe's source)
        if (ds_visible) {
            // the GL renderer's output texture array as it is; the stub session's CPU test patterns through an upload.
            // Nearest texels only: the soft path's "texture smoothing" (linear filter) has no GL counterpart yet.
            const session::FrameView fv = session_->frame();
            const UiRect r = in.match.ds_rect;
            const UiRect top_dst{r.x, r.y, r.w, r.h / 2};
            const UiRect bot_dst{r.x, r.y + r.h / 2, r.w, r.h - r.h / 2};
            if (fv.kind == session::FrameView::Kind::GlTextureArray) {
                gl_pres_->draw(fv.gl_texture, top_dst, bot_dst, in.window.fb_w, in.window.fb_h);
                ds_gl_tex = fv.gl_texture;
            } else if (fv.top && fv.bottom) {
                gl_pres_->upload(fv.top, fv.bottom);
                gl_pres_->draw(0, top_dst, bot_dst, in.window.fb_w, in.window.fb_h);
            }
        }
#else
#if BLT2_PRESENT_GL
        if (gl_mode()) {   // [v3-upscale] the GL present mode: the filter (or the presenter's nearest) into the DS rect
            if (ds_visible || fmode_.checking()) draw_ds_gl(in, ds_visible);
        } else
#endif
        if (ds_visible) {
            ensure_ds_textures(in.settings.texture_smoothing);
            const session::FrameView fv = session_->frame();
            if (fv.top && ds_top_tex_) {
                SDL_UpdateTexture(ds_top_tex_, nullptr, fv.top, 256 * 4);
            }
            if (fv.bottom && ds_bot_tex_) {
                SDL_UpdateTexture(ds_bot_tex_, nullptr, fv.bottom, 256 * 4);
            }
            const UiRect r = in.match.ds_rect;
            SDL_Rect top_dst{r.x, r.y, r.w, r.h / 2};
            SDL_Rect bot_dst{r.x, r.y + r.h / 2, r.w, r.h - r.h / 2};
            if (ds_top_tex_) SDL_RenderCopy(renderer_, ds_top_tex_, nullptr, &top_dst);
            if (ds_bot_tex_) SDL_RenderCopy(renderer_, ds_bot_tex_, nullptr, &bot_dst);
        }
#endif
        const double t_ui0 = mono_now_s();

#if BLT2_RENDERER_GL
        ImGui_ImplOpenGL3_NewFrame();
#else
#if BLT2_PRESENT_GL
        if (gl_mode()) ImGui_ImplOpenGL3_NewFrame();
        else
#endif
            ImGui_ImplSDLRenderer2_NewFrame();
#endif
        ImGui_ImplSDL2_NewFrame();

        ImGuiIO& io = ImGui::GetIO();
        // [v22-s1] while the leave-guard card is up the pads drive the UI, as in the Tab menu ([v22-replay] and in a replay)
        const bool in_match_play =
            (in.state == AppState::Match) && !in.match.leave_guard.asking && in.match.kind != MatchKind::Replay;
        const bool in_listen = in.controls.listening.active;
        // Switch B2: while the inline keyboard is up, the pads type on it, never on the boards behind it
        feed_switch_gamepad_to_imgui(io, !in_match_play && !in_listen && !inline_kbd_.visible() && !kbd_hold_.on());
        io.DisplaySize = ImVec2(static_cast<float>(in.window.fb_w),
                                static_cast<float>(in.window.fb_h));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

        ImGui::NewFrame();

        std::vector<UiAction> actions = std::move(pending_actions_);
        pending_actions_.clear();

        // G06 fix F2: no host-drawn quit button any more. The UI's own "Uygulamayı kapat" (Tab menu: always confirmed;
        // Ayarlar: confirmed while a match runs) emits Quit -> AppMachine::quit() -> req.quit -> the platform exit below
        // (the loop ends, the session and its JIT mapping are released, main() returns to hbmenu).
        ui::draw(in, actions);
        const int sfx_n = ui::take_menu_sfx(sfx_ev_, 4);   // [B1] played after the actions below
        log_quit_card_events(in);   // [W1-QUIT]
        // [v3-voice2] the heartbeat gate: whether this frame showed this device's "Mikrofon açık" mark (the one mark,
        // every screen); reported to the voice engine after the swap below
        const bool mic_mark = ui::last_open_mic_mark().kind != 0;
        kbd_after_draw(in);   // Switch B2: the field lost focus -> hide the inline keyboard; the typed-text strip
        draw_stylus_cursor(in);   // KS-ZR: where ZR touches (on top of the DS screens and the overlay)

        ImGui::Render();
        const double t_ui1 = mono_now_s();

        // Detect newly active InputText for full-screen libnx swkbdShow (SW-1d).
        detect_swkbd_activation(in);

        const double t_rd0 = mono_now_s();
#if BLT2_RENDERER_GL
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        if (rec && gpu_timer_on_) {
            gpu_timer_.end();
        }
        if (probe_.ready() && ds_gl_tex != 0) {   // after the frame's timer: probe_us is the probe pass alone
            if (rec && probe_timer_on_) {
                probe_timer_.begin((perf_gen_ << 40) | perf_.frames().size());
            }
            probe_.run(ds_gl_tex);
            if (rec && probe_timer_on_) {
                probe_timer_.end();
            }
        }
        const double t_swap0 = mono_now_s();
        const bool left_out = session_ && session::xd::g_hub.crowded(session::xd::now_s());   // [3.7 X-60HZ2] pictures queue here (xd_lock.h)
        if (!left_out) SDL_GL_SwapWindow(window_);
#else
#if BLT2_PRESENT_GL
        if (gl_mode()) ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        else
#endif
            ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer_);
#if BLT2_PRESENT_GL
        if (fprof_ && gl_mode()) fprof_->mark("ui");   // [v3.1 XBRZPERF]
#endif
        const double t_swap0 = mono_now_s();
        const bool left_out = session_ && session::xd::g_hub.crowded(session::xd::now_s());   // [3.7 X-60HZ2] pictures queue here (xd_lock.h)
#if BLT2_PRESENT_GL
        if (left_out && gl_mode()) {}
        else if (gl_mode()) SDL_GL_SwapWindow(window_);
        else
#endif
            if (left_out) SDL_RenderFlush(renderer_);   // nothing of this frame may stay in the renderer's list
            else SDL_RenderPresent(renderer_);
#if BLT2_PRESENT_GL
        if (fprof_ && gl_mode()) xbrzperf_after_swap(in, now);   // [v3.1 XBRZPERF]
#endif
#endif
        const double t_swap1 = mono_now_s();
        if (session_) host::common::pace_presented(pace_, t_swap1, *session_, host::common::pace_plays(in, *session_), !left_out);   // [3.7 X-AKIS]
        boot_.on_drawn(t_swap1, (t_ui1 - t_ui0) + (t_swap0 - t_rd0), t_swap1 - t_swap0);   // [v3.1 SWBOOT] (1)
        // [v3-voice2] the heartbeat gate (voice/ui_heartbeat.h): the frame is on screen. The engine sends only while these
        // come ("Hep açık": with the mark), so the keyboard applet, HOME or a session construct that keeps this loop from
        // drawing stops the sending within ~250 ms (before_system_keyboard / on_resume stay as defence in depth).
        voice_.after_frame_drawn(mic_mark && !switch_host::controller_screen::open());
        if (frame_no_ == 0) {
            std::fprintf(stderr, "[blt2][switch] first frame (%s): UI %.1f ms (the ImGui backend makes its program and font "
                         "texture here), swap %.1f ms\n", BLT2_SWITCH_RENDERER, (t_ui1 - t_ui0) * 1e3,
                         (t_swap1 - t_swap0) * 1e3);
        }
        if (rec) {
            fr.ui_us = static_cast<int32_t>((t_ui1 - t_ui0) * 1e6);
            fr.draw_us = static_cast<int32_t>(((t_ui0 - t_draw0) + (t_swap0 - t_rd0)) * 1e6);
            fr.swap_us = static_cast<int32_t>((t_swap1 - t_swap0) * 1e6);
            fr.present_us = static_cast<int32_t>((t_swap1 - t_step_end) * 1e6);
            fr.loop_us = static_cast<int32_t>((t_swap1 - now) * 1e6);
            {   // [3.5 SWFREEZE-2] the SDL audio thread's callbacks and CPU time since the previous record, per core
                const switch_host::audio_guard::AudioFrame af = switch_host::audio_guard::sample_audio_frame();
                fr.aud_cb = af.cb;
                fr.aud_us = af.us;
                fr.aud_c0_us = af.core_us[0];
                fr.aud_c1_us = af.core_us[1];
                fr.aud_c2_us = af.core_us[2];
            }
            perf_.push(fr);
        }
#if BLT2_RENDERER_GL
        if (gpu_timer_on_) {
            uint64_t tag = 0;
            int64_t ns = 0;
            while (gpu_timer_.take(&tag, &ns)) {
                if ((tag >> 40) == perf_gen_) perf_.set_gpu(tag & ((uint64_t(1) << 40) - 1), ns, false);
            }
        }
        if (probe_timer_on_) {
            uint64_t tag = 0;
            int64_t ns = 0;
            while (probe_timer_.take(&tag, &ns)) {
                if ((tag >> 40) == perf_gen_) perf_.set_gpu(tag & ((uint64_t(1) << 40) - 1), ns, true);
            }
        }
#endif

        if (swkbd_req_.pending) {
            run_swkbd_modal(io);
        }

        last_in_ = in;
        ++frame_no_;
        // [v3.1 SW-1200] GOV-2: own cost = step + present without the display wait; [v3.1 FILTCHK2] the filter check's own
        // cost is this same number (a check without a session: the burned load sits between t_step_end and the draw)
        const double gov2_own_ms = switch_host::sw1200::own_cost_ms(static_cast<int32_t>((t_step_end - t_step) * 1e6),
                                                                    static_cast<int32_t>((t_swap1 - t_step_end) * 1e6),
                                                                    static_cast<int32_t>((t_swap1 - t_swap0) * 1e6));
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        filter_after_present(in, t_swap1, (t_swap1 - now) * 1e3,   // [v3-upscale]; [V3U-2] this frame's own cost
                             gov2_own_ms);   // [v3.1 FILTCHK] without the display wait; [FILTCHK2] = GOV-2's own cost
#endif
        // [v3.1 SW-1200] the fallback ladder judges this frame
        governor_after_present(in, t_swap1, gov2_own_ms);

        apply_ui_actions(actions);
        sfx_play(sfx_n);   // [B1]
        app::AppRequests req = app_->take_requests();
        if (session_) {
            session_->after_present();
        }
        boot_.on_tick_end(mono_now_s());   // [v3.1 SWBOOT] (1)
        exec_requests(req, in);

        return !quit_;
    }

private:
    // [v3.1 SWSLEEP] the room's hold on the console's auto-sleep owner (auto_sleep_owner.h): held while the app is in a
    // network room (Wi-Fi LAN, internet, local play; lobby or match), let go when it leaves; the owner logs each change
    void sleep_room_watch(const UiFrameInput& in) {
        const bool want = switch_host::auto_sleep::room_wants_awake(in);
        if (want == sleep_room_held_) return;
        sleep_room_held_ = want;
        switch_host::auto_sleep::console().hold(switch_host::auto_sleep::Holder::Room, want,
                                                switch_host::auto_sleep::room_reason(in, ldn_ && ldn_->wireless()));
    }
    void sleep_room_release(const char* why) {
        if (!sleep_room_held_) return;
        sleep_room_held_ = false;
        switch_host::auto_sleep::console().hold(switch_host::auto_sleep::Holder::Room, false, why);
    }

    UiWindow window_metrics() const {
        int dw = kWindowWidth;
        int dh = kWindowHeight;
#if BLT2_RENDERER_GL
        SDL_GL_GetDrawableSize(window_, &dw, &dh);
#else
#if BLT2_PRESENT_GL
        if (gl_mode()) SDL_GL_GetDrawableSize(window_, &dw, &dh);
        else
#endif
            SDL_GetRendererOutputSize(renderer_, &dw, &dh);
#endif
        UiWindow m;
        m.fb_w = dw > 0 ? dw : kWindowWidth;
        m.fb_h = dh > 0 ? dh : kWindowHeight;
        m.dpi_scale = 1.0f;
        return m;
    }

#if !BLT2_RENDERER_GL
    void ensure_ds_textures(bool want_linear) {
        if (ds_top_tex_ && ds_bot_tex_ && ds_tex_linear_ == want_linear) {
            return;
        }
        destroy_ds_textures();
        ds_tex_linear_ = want_linear;
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, want_linear ? "linear" : "nearest");
        ds_top_tex_ = SDL_CreateTexture(
            renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 256, 192);
        ds_bot_tex_ = SDL_CreateTexture(
            renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 256, 192);
#if SDL_VERSION_ATLEAST(2, 0, 12)
        const SDL_ScaleMode mode = want_linear ? SDL_ScaleModeLinear : SDL_ScaleModeNearest;
        if (ds_top_tex_) SDL_SetTextureScaleMode(ds_top_tex_, mode);
        if (ds_bot_tex_) SDL_SetTextureScaleMode(ds_bot_tex_, mode);
#endif
    }

    void destroy_ds_textures() {
        if (ds_top_tex_) {
            SDL_DestroyTexture(ds_top_tex_);
            ds_top_tex_ = nullptr;
        }
        if (ds_bot_tex_) {
            SDL_DestroyTexture(ds_bot_tex_);
            ds_bot_tex_ = nullptr;
        }
    }
#endif

    UiFrameInput build_frame_input(double now, float dt) {
        UiFrameInput in = app_->snapshot();
        voice_.fill(in);   // [v3-switch-voice] link, who speaks, own talking, the microphone, the gesture, the ZL label
        app_->voice_activity(in.voice);   // [3.6 G-ONE-CIKAN] who talks now, for the match recording's markers
        in.timing.time_s = now;
        in.timing.dt_s = dt;
        in.timing.frame = frame_no_;
        in.window = window_metrics();
        in.input.last_device = last_device_;
        in.input.pads_connected = static_cast<int>(pads_.size());
        in.input.handheld_merge = npad_watch_.merge();   // [v3.1 SWPARTY] C3b: the Parti board's hint
        in.input.menu_chord_progress =
            (in.state == AppState::Match && chord_held_)
                ? std::clamp(chord_hold_sec_ / kMenuChordHoldSec, 0.0f, 1.0f)
                : 0.0f;
        in.input.quit_chord = quit_chord_pulse_;   // SW-A2: one frame
        quit_chord_pulse_ = false;
        in.input.sonan_hide_shortcut = sonan_hide_pulse_;   // [3.6 D-SAHIP-CEVAP DAR-2] one frame
        sonan_hide_pulse_ = false;
        in.input.matris_shortcut = matris_pulse_;   // [KUCUK-2] one frame
        matris_pulse_ = false;
        in.match.ds_rect = default_ds_rect(in.window.fb_w, in.window.fb_h);
#if !BLT2_RENDERER_GL
        in.match.ds_texture_top =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ds_top_tex_));
        in.match.ds_texture_bottom =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ds_bot_tex_));
#endif
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        // [v3-upscale] the host's part of "Görüntü filtresi" (the app fills chosen / note / switch_docked)
        in.display.offered = present::offered_filters();
        in.display.available = fmode_.unavailable().empty();
        in.display.checking = fmode_.checking();
        in.display.checking_filter = fmode_.checking_filter();
        in.display.check_left_s = static_cast<float>(fmode_.check_left_s(now));
        in.display.active = fmode_.active();
#endif

        if (session_) {
            const session::SessionStats& st = session_->stats();
            in.match.fps = pace_.shown.fps();   // [3.7 X-ODA H-121] pictures shown
            in.match.emu_ms = st.emu_ms_avg;
            in.match.input_delay_L = st.input_delay_L;
            in.match.own_rtt_ms = st.own_rtt_ms;
            in.match.net_late = st.net_late;   // [B15] the own network icon
            in.room.input_delay_L = st.input_delay_L;
            in.match.paused =
                (in.state == AppState::MatchMenu && in.match.kind != MatchKind::Room && !in.match.menu_runs);   // [3.7 M-DONUS]
            if (in.state == AppState::Match || in.state == AppState::MatchMenu) {
                session::ram_view::read(
                    session_->main_ram(), session_->main_ram_size(),
                    session_->rom_known(), in.match.ram);
                session_->read_ok_wait(in.match.ok_wait);
                session_->read_leave_guard(in.match.leave_guard);   // [v22-s1] V22-BGUARD: the card is drawn while asking
                session_->read_karne(in.match.karne);   // [v3.1 KARNE] the Maç Karnesi (shown on The Result)
                app_->match_karne(in.match.karne);      // [3.6 G-ONE-CIKAN-2] the recording's highlight log / the replay's «Öne çıkan anlar»
                session_->read_local_keys(in.match.local_keys);   // [v3.1 BAHIS2] the DS keys of this console's players (the dead player's direct pick)
            }
        }
        if (ldn_ui_) ldn_ui_->fill(in);   // [v3.1 LDN-7] the selector, the Kablosuz rows and cards (after the app's fields)
        return in;
    }

    bool open_pad(int device_index) {   // [3.5 W9 V3] false = SDL could not open it
        SDL_GameController* gc = SDL_GameControllerOpen(device_index);
        if (!gc) {
            return false;
        }
        SDL_Joystick* joy = SDL_GameControllerGetJoystick(gc);
        const SDL_JoystickID jid = joy ? SDL_JoystickInstanceID(joy) : -1;
        for (auto it = pads_.begin(); it != pads_.end(); ++it) {
            if (it->info.id == jid) {
                if (it->gc == gc || (it->gc && SDL_GameControllerGetAttached(it->gc))) {
                    SDL_GameControllerClose(gc);   // already open: drop the extra reference
                    return true;
                }
                // SW-A3: a stale entry (detached handle) with the same id would block the reattached pad forever
                std::fprintf(stderr, "[blt2][switch][pad] replace stale entry id=%d\n", int(jid));
                if (it->gc) SDL_GameControllerClose(it->gc);
                pads_.erase(it);
                break;
            }
        }
        OpenController oc;
        oc.gc = gc;
        oc.info.id = jid;
        oc.info.index = device_index;
        if (const char* nm = SDL_GameControllerName(gc)) {
            oc.info.name = nm;
        } else {
            oc.info.name = "Switch Controller";
        }
#if SDL_VERSION_ATLEAST(2, 24, 0)
        if (const char* path = SDL_GameControllerPath(gc)) {
            oc.info.path = path;
        }
#endif
        if (joy) {
            char guid[64]{};
            SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(joy), guid, sizeof(guid));
            oc.info.guid = guid;
        }
        pads_.push_back(oc);
        std::fprintf(stderr, "[blt2][switch][pad] open index=%d id=%d name=%s pads=%zu\n", device_index, int(jid),
                     oc.info.name.c_str(), pads_.size());

        app::RawInput raw;
        raw.kind = app::RawInput::Kind::PadAdded;
        raw.pad = oc.info;
        app_->on_raw_input(raw);
        return true;
    }

    void close_pad(SDL_JoystickID jid) {
        for (auto it = pads_.begin(); it != pads_.end(); ++it) {
            if (it->info.id == jid) {
                app::RawInput raw;
                raw.kind = app::RawInput::Kind::PadRemoved;
                raw.pad = it->info;
                if (it->gc) {
                    SDL_GameControllerClose(it->gc);
                }
                pads_.erase(it);
                app_->on_raw_input(raw);
                return;
            }
        }
    }

    // SW-A3 (22 Oct console trial): after detaching and reattaching the Joy-Cons the menus lost every pad for good.
    // Re-check the list against SDL twice a second: drop detached handles, open game controllers missing from it.
    // The session keeps its own P1 handle, so it gets the matching synthetic SDL events.
    void resync_pads() {
        for (size_t i = 0; i < pads_.size();) {
            if (!pads_[i].gc || !SDL_GameControllerGetAttached(pads_[i].gc)) {
                const SDL_JoystickID gone = pads_[i].info.id;
                std::fprintf(stderr, "[blt2][switch][pad] resync: drop detached id=%d\n", int(gone));
                close_pad(gone);
                if (session_) {
                    SDL_Event e{};
                    e.type = SDL_CONTROLLERDEVICEREMOVED;
                    e.cdevice.which = gone;
                    session_->handle_sdl_event(e);
                }
                continue;
            }
            ++i;
        }
        const int n = SDL_NumJoysticks();
        for (int i = 0; i < n; ++i) {
            if (!SDL_IsGameController(i)) continue;
            const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
            bool have = false;
            for (const auto& p : pads_) have = have || p.info.id == id;
            if (have) pad_open_retry_.opened(int(id));
            if (!have) {
                // [3.5 W9 V3] a pad SDL lists but cannot open was tried (and logged) at every resync, twice a second, for ever
                const double t_now = SDL_GetTicks() / 1000.0;
                if (!pad_open_retry_.may_try(int(id), t_now)) continue;
                std::fprintf(stderr, "[blt2][switch][pad] resync: open missing index=%d id=%d\n", i, int(id));
                if (!open_pad(i)) {
                    if (pad_open_retry_.failed(int(id), t_now)) {
                        std::fprintf(stderr, "[blt2][switch][pad] resync: SDL cannot open index=%d id=%d (%s); try %d, next in a while\n",
                                     i, int(id), SDL_GetError(), pad_open_retry_.fails(int(id)));
                    }
                    continue;
                }
                pad_open_retry_.opened(int(id));
                if (session_) {
                    SDL_Event e{};
                    e.type = SDL_CONTROLLERDEVICEADDED;
                    e.cdevice.which = i;
                    session_->handle_sdl_event(e);
                }
            }
        }
    }

    // [v3.1 SWPARTY] [swparty][npad] (V3_SWPARTY_PLAN §2.2 (d); console K0 and G): No1..No8 and Handheld, polled next to
    // the SW-A3 resync (twice a second) and after a blocked pump, logged at the start and on every change. The last
    // snapshot gives C3b's merge (Handheld and No1 both connected: SDL pad 0 reads both).
    static switch_host::swparty::NpadSnapshot read_npads() {
        namespace sp = switch_host::swparty;
        sp::NpadSnapshot s;
        for (int i = 0; i < sp::kNpadCount; ++i) {
            const HidNpadIdType id =
                i == sp::kNpadHandheld ? HidNpadIdType_Handheld : static_cast<HidNpadIdType>(HidNpadIdType_No1 + i);
            sp::NpadEntry& e = s.e[size_t(i)];
            e.style = hidGetNpadStyleSet(id);
            e.device = hidGetNpadDeviceType(id);
            e.connected = npad_connected(id, e.style);
        }
        return s;
    }
    void poll_npads() {
        std::string line;
        if (npad_watch_.update(read_npads(), &line)) {
            std::fputs(line.c_str(), stderr);
        }
    }

    // [v3.1 SWPARTY] [swparty][pump]: one SDL_PollEvent is one SDL_PumpEvents, inside which SDL 2.28's SWITCH_JoystickUpdate
    // opens the system controller screen (hidLaShowControllerSupportForSystem) when a connected pad's type or style
    // changes; that blocks this loop (the wm_net thread keeps the station alive). HOME / sleep show up here too.
    // [v3.1 CILA2-SW] SWP-2: the line is written only for the controller screen: SDL opens it for a controller change, so
    // the controllers read right after the call differ from the last snapshot (polled twice a second); a HOME, sleep or
    // resume block leaves them as they were and writes nothing here (the [k1] "main loop paused" line reports those).
    bool timed_poll(SDL_Event* ev) {
        const u64 t0 = armGetSystemTick();
        const bool got = SDL_PollEvent(ev) != 0;
        const double ms = static_cast<double>(armTicksToNs(armGetSystemTick() - t0)) / 1e6;
        if (switch_host::swparty::pump_blocked(ms)) {
            std::string npad_l;   // what the controllers look like right after it
            if (npad_watch_.update(read_npads(), &npad_l)) {
                ++pump_blocked_n_;
                const std::string l = switch_host::swparty::pump_line(ms, to_string(last_in_.state), session_ != nullptr,
                                                                      focus_state_name(), pump_blocked_n_);
                std::fputs(l.c_str(), stderr);
                std::fputs(npad_l.c_str(), stderr);
            }
        }
        return got;
    }

    // [v3.1 SWPARTY] plan SP-6, "only P1 drives menus": on the Parti board and while this device carries local players into
    // a room (lists, the room, the match and its Tab menu) only pad 0 (P1, the app's first pad) navigates, holds '-' for
    // the Tab menu or closes it; P2..P8 still play their bombers and the voice push-to-talk is anybody's (ruling 77)
    switch_host::swparty::MenuPads menu_pads() const {
        switch_host::swparty::MenuPads m;
        m.party_board = last_in_.state == AppState::Party;
        m.party_room = last_in_.party_room.active;
        // [v3.1 SWFREEZE] a Parti Modu match without a room and its Tab menu (swparty.h MenuPads::party_match)
        m.party_match = is_session_state(last_in_.state) && last_in_.match.kind == MatchKind::Party;
        return m;
    }
    bool is_p1_pad(SDL_JoystickID jid) const { return !pads_.empty() && pads_[0].info.id == jid; }
    void log_menu_pads() {
        const switch_host::swparty::MenuPads m = menu_pads();
        const bool on = switch_host::swparty::p1_only(m);
        if (on != p1_only_logged_) {
            p1_only_logged_ = on;
            std::fprintf(stderr, "[swparty][menu] only P1 drives the menus: %s (party board %d, room party %d, local players %d, "
                         "local party match %d)\n", on ? "on" : "off", m.party_board ? 1 : 0, m.party_room ? 1 : 0,
                         last_in_.party_room.local_players, m.party_match ? 1 : 0);
        }
    }

    app::PadInfo pad_info_for(SDL_JoystickID jid) const {
        for (const auto& p : pads_) {
            if (p.info.id == jid) {
                return p.info;
            }
        }
        app::PadInfo fallback;
        fallback.id = jid;
        fallback.name = "Switch Controller";
        return fallback;
    }

    // [v22-s1] the session's leave-guard card is up (read live, as the desktop host's guard_asking)
    bool guard_asking(AppState state) const {
        UiLeaveGuard g;
        return session_ && state == AppState::Match && session_->read_leave_guard(g);
    }
    // ... or [v22-replay] a replay plays: its bar takes the pads, the game gets nothing (as the desktop route_mode)
    bool ui_owns_match(AppState state) const {
        return guard_asking(state) || (state == AppState::Match && last_in_.match.kind == MatchKind::Replay);
    }

    // G06 fix F8: a touch or a ZR stylus press held when the match stops owning the input (Tab menu, leave card,
    // booting) is released in the game, as the desktop router does (releases go everywhere)
    void release_match_pointers() {
        const bool finger = touch_down_;
        const stylus::Step up = stylus::release(stylus_);   // KS-ZR: clears the ZR touch
        if (session_ && (finger || up.ev == stylus::TouchEvent::Up)) {
            SDL_Event m{};
            m.type = SDL_MOUSEBUTTONUP;
            m.button.button = SDL_BUTTON_LEFT;
            m.button.state = SDL_RELEASED;
            m.button.x = finger ? touch_last_x_ : up.ds_x;
            m.button.y = finger ? touch_last_y_ : 192 + up.ds_y;
            session_->handle_sdl_event(m);
        }
        touch_down_ = false;
    }

    bool pump_events(float dt) {
        const AppState state = last_in_.state;
        const bool in_listen = last_in_.controls.listening.active;
        const bool session_live = session_ && is_session_state(state);
        host::common::bomb_turbo_frame(*app_);   // [3.6 TURBO-BOMBA, TURBO-AYAR] the turbo in force (setting and room), every frame

        if (++pad_resync_tick_ >= 30) {
            pad_resync_tick_ = 0;
            resync_pads();
            poll_npads();   // [v3.1 SWPARTY]
        }
        log_menu_pads();   // [v3.1 SWPARTY]

        switch_host::controller_screen::set_beside(!ctrl_block_ && game_cannot_pause_ && session_taken());   // [3.7 X-KONSOL H-118]
        SDL_Event ev{};
        while (timed_poll(&ev)) {   // [v3.1 SWPARTY] SDL_PollEvent, timed ([swparty][pump])
            // re-read per event (desktop host_loop current_route_mode): a B may just have raised the guard card
            const bool in_match_play = (state == AppState::Match) && !ui_owns_match(state);

            if (ev.type == SDL_QUIT) {
                // On the Switch SDL_QUIT comes only from SDL's own appletMainLoop returning false: the system's exit
                // request (KS-T9, exit locked), taken by SDL's pump before main()'s loop saw it
                std::fprintf(stderr, "[blt2][switch] SDL_QUIT (the system's exit request, through SDL's pump): clean "
                             "shutdown\n");
                std::fflush(stderr);
                app_->apply(make_action(UiActionKind::Quit));
                quit_ = true;
                return false;
            }

            if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_CONTROLLERDEVICEREMOVED) {
                std::fprintf(stderr, "[blt2][switch][pad] event %s which=%d\n",
                             ev.type == SDL_CONTROLLERDEVICEADDED ? "added" : "removed", int(ev.cdevice.which));
            }
            if (ev.type == SDL_CONTROLLERDEVICEADDED) {
                open_pad(ev.cdevice.which);
                if (session_) {
                    session_->handle_sdl_event(ev);
                }
                continue;
            }
            if (ev.type == SDL_CONTROLLERDEVICEREMOVED) {
                close_pad(ev.cdevice.which);
                if (session_) {
                    session_->handle_sdl_event(ev);
                }
                continue;
            }

            if (kbd_hold_.on() && ev.type == SDL_CONTROLLERBUTTONDOWN) continue;   // [3.7 X-KONSOL H-024] the press that closed a keyboard

            // Switch B2: the inline keyboard is up (a text field in a room). The pads and the touches on the keyboard are
            // its input, never the boards' behind it (the applet may see the same presses); a touch elsewhere closes it,
            // as tapping outside a text field does, and then reaches the boards.
            if (inline_kbd_.visible()) {
                if (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP ||
                    ev.type == SDL_CONTROLLERAXISMOTION || ev.type == SDL_JOYBUTTONDOWN || ev.type == SDL_JOYBUTTONUP ||
                    ev.type == SDL_JOYAXISMOTION || ev.type == SDL_JOYHATMOTION) {
                    continue;
                }
                if (ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERMOTION || ev.type == SDL_FINGERUP) {
                    const int tx = static_cast<int>(ev.tfinger.x * static_cast<float>(kWindowWidth));
                    const int ty = static_cast<int>(ev.tfinger.y * static_cast<float>(kWindowHeight));
                    if (inline_kbd_.touch_on_keyboard(tx, ty)) {
                        continue;
                    }
                    if (ev.type == SDL_FINGERDOWN && inline_active_) {
                        inline_cancel("a touch outside the keyboard");
                        kbd_open_.closed_by_touch(inline_field_);   // [3.7 T-CILASON 5] XK-R3: the field is let go with its keyboard
                        if (ImGui::GetActiveID() == inline_field_) ImGui::ClearActiveID();
                    }
                }
            }
            if (ev.type == SDL_FINGERUP) kbd_open_.finger_up();

            // Track hold '-' (SDL_CONTROLLER_BUTTON_BACK) for 0.6s during Match to open MatchMenu,
            // or press '-' in MatchMenu to close it.
            // [v3.1 SWPARTY] SP-6: with local players in a room only P1's '-' does (another pad's '-' in a match still
            // reaches the game below; its release never ends P1's hold); [v3.1 SWFREEZE] also in a Parti Modu match
            const bool back_btn = (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP) &&
                                  ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK;
            const bool menu_pad = !back_btn || switch_host::swparty::pad_drives_menus(menu_pads(), is_p1_pad(ev.cbutton.which));
            if (back_btn && !menu_pad && ev.type == SDL_CONTROLLERBUTTONDOWN &&
                (in_match_play || state == AppState::Home || state == AppState::MatchMenu)) {
                std::fprintf(stderr, "[swparty][menu] '-' of pad id=%d ignored (screen=%s): only P1 drives the menus\n",
                             int(ev.cbutton.which), to_string(state));
            }
            if (ev.type == SDL_CONTROLLERBUTTONDOWN && menu_pad &&
                ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
                last_device_ = InputDevice::Pad;
                if (in_match_play || state == AppState::Home) {   // SW-A2: on Ana ekran the hold asks to quit
                    chord_held_ = true;
                    chord_hold_sec_ = 0.0f;
                    chord_fired_ = false;
                    chord_origin_ = in_match_play ? switch_host::small::ChordWhere::Match : switch_host::small::ChordWhere::Home;   // [3.5 W9 V2]
                } else if (state == AppState::MatchMenu) {
                    pending_actions_.push_back(make_action(UiActionKind::MenuClose));
                    continue;
                }
            } else if (ev.type == SDL_CONTROLLERBUTTONUP && menu_pad &&
                       ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
                chord_held_ = false;
                chord_hold_sec_ = 0.0f;
                chord_fired_ = false;
            }

            // [3.5 KUCUK-2, ruling 239] L3 (the left stick click) opens "Patlatma skorları" in every kind of game (a replay too): the host takes
            // the press itself, the UI decides whether it may (only while dead, between rounds, for a watcher). Never the game's. A player who
            // bound L3 to a DS key or to push-to-talk keeps that binding (matris_shortcut().pad is false); in a local-play room only P1's pad.
            if (state == AppState::Match && ev.type == SDL_CONTROLLERBUTTONDOWN && ev.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSTICK &&
                app::matris_shortcut(app_->settings()).pad && switch_host::swparty::pad_drives_menus(menu_pads(), is_p1_pad(ev.cbutton.which))) {
                last_device_ = InputDevice::Pad;
                matris_pulse_ = true;
                continue;
            }
            // [3.6 D-SAHIP-CEVAP DAR-2] R3 (the right stick's click; or the button the player chose on Kontroller) hides and shows the Son An board: taken by the
            // host, never the game's. A player who bound it to a DS key, push-to-talk or L3 keeps that binding (sonan_hide_shortcut().pad is empty).
            if (state == AppState::Match && ev.type == SDL_CONTROLLERBUTTONDOWN) {
                const std::string sonan_btn = app::sonan_hide_shortcut(app_->settings()).pad;
                if (!sonan_btn.empty() && ev.cbutton.button == SDL_GameControllerGetButtonFromString(sonan_btn.c_str()) &&
                    switch_host::swparty::pad_drives_menus(menu_pads(), is_p1_pad(ev.cbutton.which))) {
                    last_device_ = InputDevice::Pad;
                    sonan_hide_pulse_ = true;
                    continue;
                }
            }

            if (in_match_play) {
                if (ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERMOTION || ev.type == SDL_FINGERUP) {
                    last_device_ = InputDevice::Touch;
                    handle_match_touch(ev);
                    continue;
                }
                if (ev.type == SDL_CONTROLLERBUTTONDOWN ||
                    ev.type == SDL_CONTROLLERBUTTONUP ||
                    ev.type == SDL_CONTROLLERAXISMOTION) {
                    last_device_ = InputDevice::Pad;
                    // [v3-switch-voice] ruling 75: a trigger the "Hep açık" gesture holds (ZL + ZR) reaches the game no more
                    if (session_ && !voice_.swallow_trigger(ev)) {
                        session_->handle_sdl_event(ev);
                    }
                    continue;
                }
                if (session_) {
                    session_->handle_sdl_event(ev);
                }
                continue;
            }

            // G06 fix F8: releases reach the game in every session state (Tab menu, leave card, booting), as the
            // desktop router: the '-' of the chord (DS Select) or any button held while the menu opened is let go
            if (session_live && ev.type == SDL_CONTROLLERBUTTONUP) {
                session_->handle_sdl_event(ev);
            }

            // [v3-switch-voice] the voice push-to-talk binding (Sesli sohbet, the Tab menu): only a button nothing else uses
            // reaches the app (switch_buttons.h: never ZR, −, a game key); ZL comes as a trigger axis; B cancels
            if (last_in_.voice.binding_pad && (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERAXISMOTION)) {
                voice_binding_event(ev);
                continue;
            }

            // Outside Match (menus, MatchMenu, Controls, Party, etc.):
            if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                last_device_ = InputDevice::Pad;
                const char* bname = SDL_GameControllerGetStringForButton(
                    static_cast<SDL_GameControllerButton>(ev.cbutton.button));
                log_quit_card_input("pad button", bname ? bname : "?");   // [W1-QUIT]
                app::RawInput raw;
                raw.kind = app::RawInput::Kind::PadButtonDown;
                raw.button_name = bname ? bname : "";
                // [3.7 X-KONSOL H-031] the app reads a guest's name sheet with "a" = confirm and "b" = cancel; the console confirms with its A
                // (east, SDL's "b") and cancels with its B, so while the sheet is open the two names trade places (as main_ps4.cpp does). It
                // used to read the guest's A as "cancel" and closed the sheet at once. Anywhere else the names stay the physical buttons.
                if (last_in_.guest_entry.open && (raw.button_name == "a" || raw.button_name == "b")) raw.button_name = raw.button_name == "a" ? "b" : "a";
                raw.pad = pad_info_for(ev.cbutton.which);
                app_->on_raw_input(raw);
                if (in_listen) {
                    continue;
                }
            } else if (ev.type == SDL_CONTROLLERAXISMOTION) {
                if (ev.caxis.value < -16000 || ev.caxis.value > 16000) {
                    last_device_ = InputDevice::Pad;
                }
            }

            // Translate handheld touch into ImGui mouse events on menu screens.
            if (ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERMOTION || ev.type == SDL_FINGERUP) {
                last_device_ = InputDevice::Touch;
                ImGuiIO& io = ImGui::GetIO();
                const float px = ev.tfinger.x * static_cast<float>(last_in_.window.fb_w);
                const float py = ev.tfinger.y * static_cast<float>(last_in_.window.fb_h);
                io.AddMousePosEvent(px, py);
                if (ev.type == SDL_FINGERDOWN) {
                    log_quit_card_input("touch down at", (std::to_string(int(px)) + "," + std::to_string(int(py))).c_str());   // [W1-QUIT]
                    io.AddMouseButtonEvent(0, true);
                } else if (ev.type == SDL_FINGERUP) {
                    io.AddMouseButtonEvent(0, false);
                }
                continue;
            }

            ImGui_ImplSDL2_ProcessEvent(&ev);
        }

        kbd_hold_.frame(any_pad_button_down());   // [3.7 X-KONSOL H-024]

        const bool match_owns_input = (state == AppState::Match) && !ui_owns_match(state);
        if (!match_owns_input) {
            release_match_pointers();   // G06 fix F8
        }

        // [3.5 CILA-SWNET W9 V2] a '-' hold counts on the kind of screen where it was pressed: one still held when a match ends
        // (or when Ana ekran starts a solo game) must not go on counting there and open the quit card / the Tab menu by itself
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
        // Update hold '-' chord timer in Match state (not while the leave card asks: desktop update_chord).
        if (match_owns_input && chord_held_) {
            chord_hold_sec_ += dt;
            if (!chord_fired_ && chord_hold_sec_ >= kMenuChordHoldSec) {
                chord_fired_ = true;
                chord_held_ = false;
                chord_hold_sec_ = 0.0f;
                pending_actions_.push_back(make_action(UiActionKind::MenuOpen));
            }
        } else if (state == AppState::Home && chord_held_) {
            // SW-A2 (22 Oct console trial): Ana ekran had no visible exit. The same 0.6 s hold opens the UI's quit card
            // there (UiInputInfo::quit_chord, one frame); the card itself is the Tab menu's "Uygulama kapatılsın mı?"
            chord_hold_sec_ += dt;
            if (!chord_fired_ && chord_hold_sec_ >= kMenuChordHoldSec) {
                chord_fired_ = true;
                chord_held_ = false;
                chord_hold_sec_ = 0.0f;
                quit_chord_pulse_ = true;
                std::fprintf(stderr, "[blt2][switch] - held on Ana ekran: quit card\n");
            }
        } else if (!match_owns_input) {
            chord_held_ = false;
            chord_hold_sec_ = 0.0f;
            chord_fired_ = false;
        }

        // [v3-switch-voice] push-to-talk, the "Hep açık" gesture and the voice devices, before the stylus reads ZR (the
        // gesture's press cancels the ZR touch in the same frame)
        update_voice(state);

        // Support docked right-stick stylus + ZR tap on the lower DS screen during Match.
        if (match_owns_input && session_) {
            update_docked_stylus(dt);
        }

        return true;
    }

    // [W1-QUIT] SW-QUIT-CANCEL (the owner's 6 Nov report: on the console "Vazgeç" did not answer the controller; the cause found
    // on the Mac is a touch hiding ImGui's nav cursor, but nobody has seen it on the device yet). Records the quit card for
    // the next console session: each opening and closing with the cursor and focus state, and every button or touch that
    // arrives while it is open. stderr only, a few lines per use.
    static const char* quit_focus_name(int f) { return f == 1 ? "vazgec" : f == 2 ? "kapat" : "none"; }
    void log_quit_card_events(const UiFrameInput& in) {
        const ui::QuitCardInfo q = ui::last_quit_card();
        if (q.opened != quit_seen_.opened) {
            std::fprintf(stderr, "[blt2][switch][quitcard] open #%u screen=%s device=%s cursor=%d focus=%s\n", q.opened,
                         to_string(in.state), last_device_ == InputDevice::Touch ? "touch" : "pad", q.nav_cursor_visible ? 1 : 0,
                         quit_focus_name(q.focus));
        }
        if (q.pad_a_hidden != quit_seen_.pad_a_hidden) {
            std::fprintf(stderr, "[blt2][switch][quitcard] A with the nav cursor hidden: answered as Vazgeç (#%u)\n", q.pad_a_hidden);
        }
        if (q.closed != quit_seen_.closed) {
            std::fprintf(stderr, "[blt2][switch][quitcard] closed by %s (#%u) screen=%s\n", q.closed_by, q.closed, to_string(in.state));
        }
        if (q.open && quit_seen_.open &&
            (q.nav_cursor_visible != quit_seen_.nav_cursor_visible || q.focus != quit_seen_.focus)) {
            std::fprintf(stderr, "[blt2][switch][quitcard] cursor=%d focus=%s\n", q.nav_cursor_visible ? 1 : 0, quit_focus_name(q.focus));
        }
        quit_seen_ = q;
    }
    void log_quit_card_input(const char* what, const char* detail) {
        if (!quit_seen_.open) return;
        std::fprintf(stderr, "[blt2][switch][quitcard] %s %s (cursor=%d focus=%s)\n", what, detail, quit_seen_.nav_cursor_visible ? 1 : 0,
                     quit_focus_name(quit_seen_.focus));
    }

    // [v3-switch-voice] once per frame (voice_host_switch.h)
    void update_voice(AppState state) {
        if (!voice_.available() || !app_) return;
        std::vector<switch_host::VoicePad> vp;
        vp.reserve(pads_.size());
        for (const auto& p : pads_) {
            if (p.gc && SDL_GameControllerGetAttached(p.gc)) vp.push_back({p.info.id, p.gc});
        }
        const bool focused = appletGetFocusState() == AppletFocusState_InFocus;
        // [3.7 X-KONSOL H-118] the controller screen over a running game hides the "Mikrofon açık" mark as a system keyboard does
        const bool ctrl = switch_host::controller_screen::open();
        if (ctrl && !ctrl_was_open_) voice_.before_system_keyboard();
        ctrl_was_open_ = ctrl;
        const bool keyboard = inline_kbd_.visible() || swkbd_req_.pending || ctrl;
        const bool binding = last_in_.controls.listening.active;
        const bool board = state == AppState::Voice || state == AppState::MatchMenu;
        voice_.update(*app_, vp, focused, keyboard, binding, board, session_taken(), mono_now_s());
        if (const int t = voice_.take_toggle(); t >= 0) {   // ruling 75: this run only (RV-E3), a toast (VoiceToggleOpenMic)
            std::fprintf(stderr, "[blt2][switch][voice] Hep açık %s (ZL + ZR or HOME)\n", t ? "on" : "off");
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
                session_->handle_sdl_event(rel);
            }
        }
    }

    // [v3-switch-voice] the voice push-to-talk binding: a free button (voice_ptt_for_switch accepts it) or ZL goes to the
    // app as the binding; B (SDL "a") cancels; ZR, −, game keys and the stylus are swallowed (the app keeps listening)
    void voice_binding_event(const SDL_Event& ev) {
        last_device_ = InputDevice::Pad;
        std::string name;
        if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
            if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_A) {   // the Switch's B (south)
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
        const app::Settings& s = app_->settings();
        const app::PadBindings pb = s.pads.pads.empty() ? app::PadBindings{} : s.pads.pads[0];
        if (buttons::role_of(name, buttons::game_map_of(pb)) != buttons::Role::Free) {
            std::fprintf(stderr, "[blt2][switch][voice] binding: %s is used (%s), not taken\n", buttons::switch_label(name),
                         buttons::role_name(buttons::role_of(name, buttons::game_map_of(pb))));
            return;
        }
        app::RawInput raw;
        raw.kind = app::RawInput::Kind::PadButtonDown;
        raw.button_name = name;
        raw.pad = pad_info_for(ev.type == SDL_CONTROLLERBUTTONDOWN ? ev.cbutton.which : ev.caxis.which);
        app_->on_raw_input(raw);
    }

    void handle_match_touch(const SDL_Event& ev) {
        if (!session_) {
            return;
        }
        const UiRect& r = last_in_.match.ds_rect;
        if (r.w <= 0 || r.h <= 1) {
            return;
        }
        const float bot_x = static_cast<float>(r.x);
        const float bot_y = static_cast<float>(r.y + r.h / 2);
        const float bot_w = static_cast<float>(r.w);
        const float bot_h = static_cast<float>(r.h - r.h / 2);

        const float px = ev.tfinger.x * static_cast<float>(last_in_.window.fb_w);
        const float py = ev.tfinger.y * static_cast<float>(last_in_.window.fb_h);

        const bool inside = (px >= bot_x && px < bot_x + bot_w &&
                             py >= bot_y && py < bot_y + bot_h);

        const int ds_x = std::clamp(
            static_cast<int>((px - bot_x) * 256.0f / bot_w), 0, 255);
        const int ds_y = 192 + std::clamp(
            static_cast<int>((py - bot_y) * 192.0f / bot_h), 0, 191);

        if (ev.type == SDL_FINGERDOWN) {
            if (!inside) {
                return;
            }
            stylus::note_finger(stylus_);   // KS-ZR: a finger is the pointer now; the handheld cursor hides
            touch_down_ = true;
            touch_last_x_ = ds_x;
            touch_last_y_ = ds_y;
            SDL_Event m{};
            m.type = SDL_MOUSEBUTTONDOWN;
            m.button.button = SDL_BUTTON_LEFT;
            m.button.state = SDL_PRESSED;
            m.button.x = ds_x;
            m.button.y = ds_y;
            session_->handle_sdl_event(m);
        } else if (ev.type == SDL_FINGERMOTION && touch_down_) {
            touch_last_x_ = ds_x;
            touch_last_y_ = ds_y;
            SDL_Event m{};
            m.type = SDL_MOUSEMOTION;
            m.motion.state = SDL_BUTTON_LMASK;
            m.motion.x = ds_x;
            m.motion.y = ds_y;
            session_->handle_sdl_event(m);
        } else if (ev.type == SDL_FINGERUP && touch_down_) {
            touch_down_ = false;
            SDL_Event m{};
            m.type = SDL_MOUSEBUTTONUP;
            m.button.button = SDL_BUTTON_LEFT;
            m.button.state = SDL_RELEASED;
            m.button.x = touch_last_x_;
            m.button.y = touch_last_y_;
            session_->handle_sdl_event(m);
        }
    }

    // KS-ZR: the right stick moves the stylus point, ZR touches the game there (docked_stylus.h; the events are the ones
    // the phase-A code sent: down on the press, motion every frame while held, up on the release)
    void update_docked_stylus(float dt) {
        if (pads_.empty() || !pads_[0].gc) {
            return;
        }
        SDL_GameController* gc = pads_[0].gc;
        // [v3-switch-voice] ruling 75: while ZL + ZR belong to the "Hep açık" gesture, ZR does not touch (a touch it was
        // holding lets go: step() sends the Up)
        const int zr = voice_.zr_cancelled(pads_[0].info.id) ? 0 : SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        const stylus::Step st = stylus::step(stylus_, SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTX),
                                             SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTY), zr, dt);
        if (st.ev == stylus::TouchEvent::None) {
            return;
        }
        SDL_Event m{};
        if (st.ev == stylus::TouchEvent::Move) {
            m.type = SDL_MOUSEMOTION;
            m.motion.state = SDL_BUTTON_LMASK;
            m.motion.x = st.ds_x;
            m.motion.y = 192 + st.ds_y;
        } else {
            const bool down = st.ev == stylus::TouchEvent::Down;
            m.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
            m.button.button = SDL_BUTTON_LEFT;
            m.button.state = down ? SDL_PRESSED : SDL_RELEASED;
            m.button.x = st.ds_x;
            m.button.y = 192 + st.ds_y;
        }
        session_->handle_sdl_event(m);
    }

    // KS-ZR: the stylus cursor on the lower DS screen, drawn last (ImGui's foreground list) and only while the match owns
    // the input (never over the Tab menu, the leave card or a replay bar). Docked ([v3 r-host] ruling 85) it shows while
    // used and fades out ~3 s after the last stick motion or ZR touch; handheld only while the stylus is in use
    // (docked_stylus.h cursor_look). The look is stylus_cursor.h (NRO tokens cur1 / cur2 / cur3; none = the 3.0 ring).
    void draw_stylus_cursor(const UiFrameInput& in) {
        const bool match_owns =
            in.state == AppState::Match && !in.match.leave_guard.asking && in.match.kind != MatchKind::Replay;
        if (!session_ || !match_owns || inline_kbd_.visible()) {
            return;
        }
        const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
        const stylus::CursorLook look = stylus::cursor_look(stylus_, docked);
        const UiRect& r = in.match.ds_rect;
        if (!look.visible || r.w <= 0 || r.h <= 1) {
            return;
        }
        const int bot_y = r.y + r.h / 2;
        const int bot_h = r.h - r.h / 2;
        const stylus::Point p = stylus::cursor_point(stylus_, r.x, bot_y, r.w, bot_h);
        const float rad = stylus::cursor_radius(r.w);
        const ImVec2 c(p.x, p.y);
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->PushClipRect(ImVec2(static_cast<float>(r.x), static_cast<float>(bot_y)),
                         ImVec2(static_cast<float>(r.x + r.w), static_cast<float>(bot_y + bot_h)), false);
        switch_host::stylus_cursor::draw(dl, cursor_style_, c, rad, look.pressed, look.alpha);   // [SW30-CUR]
        dl->PopClipRect();
    }

    ui::StickNav stick_nav_;   // [W5-CILAUI] Q-2: the left stick as menu navigation

    void feed_switch_gamepad_to_imgui(ImGuiIO& io, bool enabled) {
        if (!enabled || pads_.empty()) {
            io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
            stick_nav_.reset();   // [W5-CILAUI]; [v3.1 CILA2-SW] REV-CILAUI-2: and wait for the stick's release
            return;
        }
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

        bool btn_b = false; // Switch physical A (confirm)
        bool btn_a = false; // Switch physical B (cancel/back)
        bool btn_y = false; // Switch physical X
        bool btn_x = false; // Switch physical Y
        bool d_up = false, d_down = false, d_left = false, d_right = false;
        bool l1 = false, r1 = false;
        float lx = 0.0f, ly = 0.0f;

        // On Party screen, only the first controller drives ImGui navigation so P2..P8 button presses
        // join the party without clicking UI buttons; on MatchMenu and other screens all pads navigate.
        // [v3.1 SWPARTY] SP-6: also while this device carries local players into a room (swparty.h nav_pads);
        // [v3.1 SWFREEZE] and in a Parti Modu match without a room, its Tab menu included
        const size_t max_nav_pads = switch_host::swparty::nav_pads(menu_pads(), pads_.size());

        for (size_t i = 0; i < max_nav_pads && i < pads_.size(); ++i) {
            SDL_GameController* gc = pads_[i].gc;
            if (!gc || !SDL_GameControllerGetAttached(gc)) {
                continue;
            }
            btn_b   |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_B) != 0;
            btn_a   |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_A) != 0;
            btn_y   |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_Y) != 0;
            btn_x   |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_X) != 0;
            d_up    |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP) != 0;
            d_down  |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN) != 0;
            d_left  |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_LEFT) != 0;
            d_right |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) != 0;
            l1      |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0;
            r1      |= SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0;

            const float ax = static_cast<float>(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX)) / 32767.0f;
            const float ay = static_cast<float>(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY)) / 32767.0f;
            if (std::fabs(ax) > std::fabs(lx)) lx = ax;
            if (std::fabs(ay) > std::fabs(ly)) ly = ay;
        }

        io.AddKeyEvent(ImGuiKey_GamepadFaceDown,  btn_b); // Confirm: Switch A
        io.AddKeyEvent(ImGuiKey_GamepadFaceRight, btn_a); // Cancel:  Switch B
        io.AddKeyEvent(ImGuiKey_GamepadFaceLeft,  btn_x); // Switch Y
        io.AddKeyEvent(ImGuiKey_GamepadFaceUp,    btn_y); // Switch X
        io.AddKeyEvent(ImGuiKey_GamepadL1,        l1);
        io.AddKeyEvent(ImGuiKey_GamepadR1,        r1);

        // [W5-CILAUI] Q-2: the left stick moves the menu focus like the D-pad (dead zone with hysteresis, one direction at a
        // time; ImGui's own key repeat walks the focus while it is held). The D-pad keys carry the stick's direction too and
        // the LStick analog keys only that one direction (ui/stick_nav.h), so a slider still counts one step per push.
        ui::emit_dpad_and_stick_keys(io, stick_nav_.update(lx, ly), d_up, d_down, d_left, d_right);
    }

    void detect_swkbd_activation(const UiFrameInput& in) {
        // Phase B safety rule: never open full-screen swkbdShow during an active match.
        if (in.state == AppState::Match || in.state == AppState::MatchMenu) {
            return;
        }
        ImGuiID active = ImGui::GetActiveID();
        if (kbd_open_.again(active)) {   // [3.7 T-CILASON 5] the touch that closed this field's keyboard was on the field itself
            ImGui::ClearActiveID();
            active = 0;
        }
        ImGuiInputTextState* st = active ? ImGui::GetInputTextState(active) : nullptr;
        // [3.7 X-KONSOL H-024] whatever made the field active opens the keyboard, once per activation (kbd_open.h)
        if (kbd_open_.step(st != nullptr ? active : 0)) {
            if (session_taken()) {   // the chat of a room whose game is opening: a keyboard would stand over the start
                ImGui::ClearActiveID();
                return;
            }
            SwkbdPendingRequest req;
            req.pending = true;
            if (st->TextA.Data != nullptr && st->TextLen > 0) {
                req.initial_text.assign(
                    st->TextA.Data, static_cast<size_t>(st->TextLen));
            }
            // [v3.1 CILA2-SW] W1-G04-255: the field's own limit (name 10, chat, room name 32, port 5), else the buffer's
            req.max_chars = sw_probe::swkbd_field_max_len(ui::text_field_max_chars(active), st->BufCapacity);
            req.numpad = sw_probe::swkbd_wants_numpad(st->Flags);
            req.in_room = in.room.present;
            // Switch B2: in a room the inline keyboard (the loop keeps running); else, or when it cannot, full-screen
            room::KbdContext kc;
            kc.in_room = in.room.present;
            kc.session_live = session_taken();
            kc.inline_available = inline_kbd_.available();
            kc.force_full = force_full_kbd_;
            if (room::choose_keyboard(kc) == room::KbdPath::Inline &&
                inline_kbd_.show(req.initial_text, req.max_chars, req.numpad, mono_now_s())) {
                inline_active_ = true;
                inline_field_ = active;
                inline_req_ = req;
                std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard for a room text field (max %d)\n",
                             req.max_chars);
            } else {
                swkbd_req_ = req;
            }
        }
    }

    bool ctrl_block_ = false;        // [3.7 X-KONSOL H-118] NRO token "ctrlblock"
    bool game_cannot_pause_ = false;   // ... the session (or the one being built) is a room's, a watched or a returned one
    bool ctrl_was_open_ = false;
    bool any_pad_button_down() const {
        for (const auto& p : pads_)
            for (int b = 0; p.gc && b < SDL_CONTROLLER_BUTTON_MAX; ++b)
                if (SDL_GameControllerGetButton(p.gc, static_cast<SDL_GameControllerButton>(b))) return true;
        return false;
    }

    void run_swkbd_modal(ImGuiIO& io) {
        swkbd_req_.pending = false;
        io.MouseDown[0] = false;

        // Switch B2 fallback (SWITCH_PHASE_B.md 2): the full-screen keyboard blocks this loop, so in a room a ready joiner
        // sends "not ready" first and gets it back after the keyboard closes (lobby jobs run on their own threads; the
        // lobby poller keeps the seat alive meanwhile)
        room::ReadyPlan ready;
        std::string ready_room;
        if (swkbd_req_.in_room && last_in_.room.present) {
            const UiRoom& r = last_in_.room;
            ready = room::plan_ready(true, r.i_am_host, r.members[size_t(std::clamp(r.my_slot, 0, 7))].ready);
            ready_room = r.room_id;
            std::fprintf(stderr, "[blt2][switch][kbd] full-screen keyboard in a room (%s): the main loop stops until it "
                         "closes%s\n", force_full_kbd_ ? "kbdfull" : "fallback",
                         ready.unready_before ? "; ready off while typing" : "");
            if (ready.unready_before) {
                app_->apply(make_action(UiActionKind::SetReady, std::string(), 0));
            }
        }
        k1_pause_cause_ = "full-screen keyboard";
        k1_cause_was_keyboard_ = true;   // [v3-switch-voice]
        voice_.before_system_keyboard();   // [v3-voice2] RV2-P1 (RV-E7): no open microphone behind the system keyboard

        SwkbdConfig kbd{};
        char out_buf[512]{};
        bool accepted = false;

        if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
            swkbdConfigMakePresetDefault(&kbd);
            // [KARNE-2, owner 22 Nov] the preset is QWERTY only (no Turkish letters); Normal is the type the chat's inline keyboard
            // uses (swkbd_inline.cpp), so the name box offers the same layouts. NOT tried on a console yet.
            swkbdConfigSetType(&kbd, SwkbdType_Normal);
            if (swkbd_req_.numpad) {
                swkbdConfigSetType(&kbd, SwkbdType_NumPad);
            }
            swkbdConfigSetStringLenMax(&kbd, static_cast<u32>(swkbd_req_.max_chars));
            if (!swkbd_req_.initial_text.empty()) {
                swkbdConfigSetInitialText(&kbd, swkbd_req_.initial_text.c_str());
            }
            const Result rc = swkbdShow(&kbd, out_buf, sizeof(out_buf));
            accepted = R_SUCCEEDED(rc);
            swkbdClose(&kbd);
        }

        // [v3.1 CILA2-SW] W1-G04-255: the text that comes back is cut to the field's limit by UTF-8 characters
        const std::string got = sw_probe::swkbd_clip_utf8(out_buf, swkbd_req_.max_chars);
        if (accepted && got.size() != std::strlen(out_buf)) {
            std::fprintf(stderr, "[blt2][switch][kbd] full-screen keyboard text cut to %d characters\n", swkbd_req_.max_chars);
        }
        sw_probe::swkbd_feed_result(io, accepted, got.c_str());
        kbd_hold_.closed();
        if (ready.restore_after) {   // sent from ready_restore_tick() once the "not ready" job is done (one job per tag)
            ready_restore_room_ = ready_room;
            ready_restore_until_s_ = mono_now_s() + 10.0;
        }
    }

    // Switch B2: the ready mark taken back for a full-screen keyboard, restored in the same room only
    void ready_restore_tick(double now) {
        if (ready_restore_room_.empty()) return;
        if (now > ready_restore_until_s_) {
            std::fprintf(stderr, "[blt2][switch][kbd] ready not restored: the lobby stayed busy\n");
            ready_restore_room_.clear();
            return;
        }
        if (lobby_ && lobby_->busy("ready")) return;
        const UiRoom& r = last_in_.room;
        const bool same = r.present && r.room_id == ready_restore_room_;
        room::ReadyPlan p;
        p.restore_after = true;
        // the snapshot may still show the old mark while the "not ready" job lands: it was this host that took it back,
        // and nothing else can set it while the keyboard had the screen
        if (room::restore_ready_now(p, same, false)) {
            app_->apply(make_action(UiActionKind::SetReady, std::string(), 1));
            std::fprintf(stderr, "[blt2][switch][kbd] ready restored after the keyboard\n");
        }
        ready_restore_room_.clear();
    }

    // Switch B2: the inline keyboard, once per frame before ImGui's frame (its result is fed like swkbdShow's)
    void kbd_tick(double now) {
        ready_restore_tick(now);
        if (!inline_kbd_.started()) return;
        inline_kbd_.update(now);
        std::string text;
        const auto outcome = inline_kbd_.take_outcome(&text);
        if (outcome != switch_host::InlineKeyboard::Outcome::None && inline_active_) {
            inline_active_ = false;
            const bool ok = outcome == switch_host::InlineKeyboard::Outcome::Entered;
            const std::string got = sw_probe::swkbd_clip_utf8(text.c_str(), inline_req_.max_chars);   // [v3.1 CILA2-SW]
            if (ok && got.size() != text.size()) {
                std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard text cut to %d characters\n", inline_req_.max_chars);
            }
            text = got;
            sw_probe::swkbd_feed_result(ImGui::GetIO(), ok, text.c_str());
            kbd_hold_.closed();
            std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard %s (%zu bytes)\n", ok ? "entered" : "cancelled",
                         text.size());
        }
        if (inline_active_ && inline_kbd_.waiting_s(now) > kInlineAppearTimeoutS) {
            // watchdog: it never appeared -> the full-screen keyboard for this field (with auto-unready in a room)
            std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard did not appear in %.0f s (state %d): full-screen "
                         "keyboard instead, for the rest of this run\n", kInlineAppearTimeoutS, inline_kbd_.state());
            inline_kbd_.give_up("did not appear in time");
            inline_active_ = false;
            swkbd_req_ = inline_req_;
            swkbd_req_.pending = true;
        }
        if (!inline_active_ && inline_kbd_.started() && !last_in_.room.present) {
            inline_kbd_.close();   // out of the room: the applet is started again for the next room
        }
    }

    void inline_cancel(const char* why) {
        if (!inline_active_) return;
        inline_kbd_.hide();
        inline_active_ = false;
        std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard hidden: %s\n", why);
    }

    // Switch B2: after ui::draw. The field lost focus (another screen, the room closed, a match starts) -> hide the
    // keyboard. While it is up, a strip above it shows the text being typed (the field itself may be under the keyboard).
    void kbd_after_draw(const UiFrameInput& in) {
        if (!inline_active_) return;
        if (ImGui::GetActiveID() != inline_field_ || !in.room.present || session_taken()) {
            inline_cancel("the text field lost focus");
            return;
        }
        if (!inline_kbd_.shown()) return;
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const float w = static_cast<float>(in.window.fb_w);
        const float h = static_cast<float>(in.window.fb_h);
        const float kh = static_cast<float>(inline_kbd_.height_px()) * (h / static_cast<float>(kWindowHeight));
        const float y1 = std::max(80.0f, h - kh - 14.0f);
        const float y0 = y1 - 58.0f;
        const ImVec2 a(40.0f, y0), b(w - 40.0f, y1);
        dl->AddRectFilled(a, b, IM_COL32(24, 20, 48, 240), 14.0f);
        dl->AddRect(a, b, IM_COL32(150, 110, 255, 255), 14.0f, 3.0f);
        ImFont* font = ImGui::GetFont();
        const float size = 26.0f;
        const float fit_w = (b.x - a.x) - 40.0f;
        std::string t = inline_kbd_.text();
        t += "_";
        size_t from = 0;   // show the tail when it does not fit
        while (from < t.size() && font->CalcTextSizeA(size, FLT_MAX, 0.0f, t.c_str() + from).x > fit_w) {
            ++from;
            while (from < t.size() && (static_cast<unsigned char>(t[from]) & 0xC0) == 0x80) ++from;
        }
        dl->AddText(font, size, ImVec2(a.x + 20.0f, y0 + 14.0f), IM_COL32(240, 240, 250, 255), t.c_str() + from);
    }

    // Switch B2: applet messages, logged for the K1 console check (observer only). The focus lines need a Notify focus
    // mode; with libnx's default (SuspendHomeSleep) am sends no focus messages, which is why the RC2 logs have none.
    // KS-T9: the exit request (exit is locked) is noted for main() and logged.
    static void on_applet_hook(AppletHookType hook, void* param) {
        (void)param;
        if (lansrv_spike::running()) {   // [v3 T1] F4 S0 spike: the message list with times (nothing without the token)
            lansrv_spike::note_applet(int(hook), hook == AppletHookType_OnFocusState ? int(appletGetFocusState())
                                                 : hook == AppletHookType_OnOperationMode ? int(appletGetOperationMode())
                                                                                          : 0);
        }
        // [v3.1 SAVEWRITE] ruling 128: the battery save is written 0.5 s after its last piece (on a writer thread), so
        // anything that can suspend or end the process first puts the pending image in the file: the exit request (HOME -> X,
        // power off, another title), losing focus (HOME, another applet, sleep) and an operation-mode change. A no-op when
        // nothing is pending; at most one SD write (8 KB) on the loop thread. With libnx's default focus mode (suspend)
        // am sends no focus message: the 0.5 s debounce is then the bound (docs/v31/w1_SAVEWRITE.md).
        if (hook == AppletHookType_OnExitRequest ||
            (hook == AppletHookType_OnFocusState && appletGetFocusState() != AppletFocusState_InFocus) ||
            hook == AppletHookType_OnOperationMode) {
            blt2_save_flush_sync();
        }
        if (hook == AppletHookType_OnExitRequest) {
            g_system_exit_requested.store(true);
            std::fprintf(stderr, "[blt2][switch] applet exit request at %.3f (HOME -> X, power off or another title)\n",
                         mono_now_s());
            std::fflush(stderr);
        } else if (hook == AppletHookType_OnFocusState) {
            std::fprintf(stderr, "[blt2][switch][k1] applet focus state %d (1 in focus, 2 applet over us, 3 HOME/sleep) at "
                         "%.3f\n", int(appletGetFocusState()), mono_now_s());
            std::fflush(stderr);   // [v3.1 CILA2-SW] SW12-T3: focus loss / HOME may suspend the process next
        } else if (hook == AppletHookType_OnResume) {
            std::fprintf(stderr, "[blt2][switch][k1] applet resume message at %.3f\n", mono_now_s());
            std::fflush(stderr);   // [v3.1 CILA2-SW] SW12-T3
        } else if (hook == AppletHookType_OnOperationMode) {
            std::fprintf(stderr, "[blt2][switch][k1] operation mode %d (0 handheld, 1 docked) at %.3f\n",
                         int(appletGetOperationMode()), mono_now_s());
        }
    }

    // Switch B2 K1: a frame gap means this loop did not run (HOME / sleep suspend the process, a full-screen keyboard
    // blocks it). Logs what that means for a room, then watches what the session reports for 30 s.
    // KS-BOOT: a match start builds the session on this loop (start_session, k1_construct_s_): that part of the gap is
    // busy time, logged as such, and K1's t_drop is judged on the rest only (switch_room_policy.h judge_gap). Log only.
    void k1_pause_check(double gap, double now) {
        const char* cause = k1_pause_cause_ ? k1_pause_cause_ : "HOME, sleep or the system: the process was suspended";
        k1_pause_cause_ = nullptr;
        const double construct = k1_construct_s_;
        k1_construct_s_ = 0.0;
        if (frame_no_ == 0) return;   // the first frame's gap is the start-up
        lansrv_spike::note_main_gap(gap);   // [v3 T1] F4 S0 spike (nothing without the token)
        // [v3-switch-voice] HOME / sleep suspended the process (no message came before): the capture stops and drops what
        // it held, push-to-talk is up, "Hep açık" goes off, the voice link is made again after >= 2 s. Not for a full-screen
        // keyboard or the session construct (the loop was busy, not suspended).
        if (k1_cause_was_keyboard_) {
            k1_cause_was_keyboard_ = false;
        } else if (gap - construct >= kVoiceResumeGapS) {
            voice_.on_resume(gap - construct, now);
        }
        // [3.5 SEY-10] a spectator's view is a Room-kind match without a relay seat: no K1 drop to report
        const bool room_match = session_ && last_in_.match.kind == MatchKind::Room && is_session_state(last_in_.state) &&
                                !last_in_.match.spect.active;
        room::GapInput gi;
        gi.gap_s = gap;
        gi.construct_s = construct;
        gi.room_match_live = room_match;
        gi.in_room = last_in_.room.present;
        // [v3 T1] ruling 69 (F3-2 with F2 S7): what this station was before the gap. The parent is the session's role (the
        // lobby's owner can differ once F2 exists); the LAN server is here only with an in-process server (F4; never yet)
        const bool server_here = last_in_.room.present && last_in_.room.mode == RoomMode::Lan && relay_ && relay_->running();
        gi.role = room::gap_role(session_ != nullptr && session_parent_, server_here);
        gi.room_owner = last_in_.room.present && last_in_.room.i_am_host;
        const room::GapVerdict v = room::judge_gap(gi);
        if (!v.log) return;
        const std::string relay = session_ ? session_->stats().relay_state : std::string("-");
        const char* relay_s = relay.empty() ? "-" : relay.c_str();
        if (v.construct) {
            std::fprintf(stderr, "[blt2][switch][k1] main loop blocked %.1f s by a session start (%.1f s in start_session, "
                         "the session construct): busy, not suspended: screen %s, room %d, room match %d, relay %s\n", gap,
                         construct, to_string(last_in_.state), last_in_.room.present ? 1 : 0, room_match ? 1 : 0, relay_s);
            if (room_match) {
                std::fprintf(stderr, "[blt2][switch][k1] the construct is not a K1 drop: this station had not linked to the "
                             "relay for this match yet (relay %s); it links after the construct\n", relay_s);
            }
            if (v.other_logged) {
                std::fprintf(stderr, "[blt2][switch][k1] plus %.1f s the construct does not explain (%s)\n", v.other_s,
                             cause);
            }
        } else {
            std::fprintf(stderr, "[blt2][switch][k1] main loop paused %.1f s (%s): screen %s, room %d, room match %d, "
                         "relay %s, role %s%s\n", gap, cause, to_string(last_in_.state), last_in_.room.present ? 1 : 0,
                         room_match ? 1 : 0, relay_s, room::gap_role_name(gi.role), gi.room_owner ? " (room owner)" : "");
        }
        // [3.7 X-KONSOL H-118] the player learns why: the card a phone shows for the same thing ("Uygulama arka planda kaldığı için oyundan
        // çıktın. ..."; ui/bg_policy.h leaves the game that went on without this console, "Oyuna dön" stays in the room). Not where this
        // console also runs the room's server: that room moves to another player
        // (a game still opening has no seat in the relay yet: it goes on, as before)
        if ((v.client_k1 || (v.parent_dropped && !server_here)) && last_in_.state != AppState::Booting) ui::ui_app_background_seq().fetch_add(1);
        if (v.client_k1) {
            std::fprintf(stderr, "[blt2][switch][k1] >= %.0f s in a room match: the relay has dropped this station (K1), the "
                         "match went on for the others; this station now takes the game's own error path alone\n",
                         room::kK1DropSec);
        }
        if (v.parent_dropped) {   // [v3 T1] F3-2 / F2 S7: a parent is not a K1 statue
            std::fprintf(stderr, "[blt2][switch][k1] >= %.0f s in a room match: the relay has dropped this station, the "
                         "match's PARENT (host): without host migration the relay ended the match for everyone "
                         "(parent_gone); with it (F2) the relay made this host a statue and the match went on for the "
                         "others; the room's owner may have moved\n", room::kK1DropSec);
        }
        if (v.server_lost) {
            std::fprintf(stderr, "[blt2][switch][k1] >= %.0f s in a room: this station also runs the room's LAN server, "
                         "which was suspended with it: every station lost the lobby and the relay; the room re-homes to "
                         "another player (ROOM_MOVED, F2/F4)\n", room::kK1DropSec);
        }
        if (v.lobby_seat_lost) {
            std::fprintf(stderr, "[blt2][switch][k1] >= %.0f s in a room: the lobby has dropped this seat (no poll while "
                         "suspended); a 'Bağlantı koptu' or room-left card is expected\n", room::kLobbyStaleSec);
        }
        if (v.owner_moved) {
            std::fprintf(stderr, "[blt2][switch][k1] this station owned the room: the lobby hands the room to another "
                         "player\n");
        }
        if (session_ || last_in_.room.present) {
            k1_watch_until_s_ = now + 30.0;
            k1_resumed_at_s_ = now;
            k1_last_relay_ = relay;
        }
        std::fflush(stderr);   // [v3.1 CILA2-SW] SW12-T3: back from a pause (HOME, sleep, a keyboard): a rare event
    }

    void k1_watch(double now) {
        if (now >= k1_watch_until_s_ || !session_) return;
        const std::string& r = session_->stats().relay_state;
        if (r != k1_last_relay_) {
            std::fprintf(stderr, "[blt2][switch][k1] +%.1f s after the pause: relay %s -> %s\n", now - k1_resumed_at_s_,
                         k1_last_relay_.empty() ? "-" : k1_last_relay_.c_str(), r.empty() ? "-" : r.c_str());
            k1_last_relay_ = r;
        }
    }

    // [B1] menu sounds. Outside a session the host's own small SDL device carries them (sfx/menu_sfx_sdl.h); while a session
    // runs its SDL callback does (session/switch/sdl_io_switch.cpp), and the own device is CLOSED: on the Switch SDL plays
    // through one process-wide audren renderer, so a second device must not exist next to the game's (as the voice room
    // output, which uses audout, is closed before a session). It is opened again on the first sound after the session ended.
    void sfx_play(int n) {
        sfx::MenuSfx& m = sfx::g_menu_sfx();
        const uint32_t now = sfx::MenuSfx::now_ms();
        host::common::menu_sfx_feed(m, app_->settings(), false, sfx_ev_, n, now);   // [3.6 UC-ANA-PROGRAM]
        if (!session_taken() && !sfx_dev_.is_open() && m.enabled() && m.active() && sfx_reopen_.may_try(now)) {
            // [3.5 CILA-SWNET B1-1] the first sound after a session opens the device at once; a failed open (the game's SDL device
            // may still hold the audio renderer) is tried again after 0.5, 1, 2, then 5 s, not after a flat 5 s
            if (sfx_dev_.open(&m)) {
                sfx_reopen_.opened();
            } else if (sfx_reopen_.failed(now)) {
                std::fprintf(stderr, "[blt2][switch][sfx] no output device for the menu sounds: %s (try %d)\n", SDL_GetError(),
                             sfx_reopen_.fails());
            }
            log_sdl_audio_prio();   // [v3.1 SWFREEZE] its SDL audio thread runs at the same raised priority
        }
        sfx_dev_.tick(now);
    }

    // [v3.1 SWFREEZE] one line per SDL audio thread the link wrapper raised (sdl_thread_prio.h; the game's device per session,
    // the menu sounds' own device): its priority, the set's result and the core it runs on
    static void log_sdl_audio_prio() {
        const std::string l = switch_host::sdl_prio::take_line();
        if (!l.empty()) std::fputs(l.c_str(), stderr);
    }

    void apply_ui_actions(const std::vector<UiAction>& actions) {
        for (const auto& a : actions) {
            if (ldn_ui_ && ldn_ui_->on_action(a, app_->state())) continue;   // [v3.1 LDN-7] the selector is the host's
            // Ensure "Tek oyunculu" (StartSingle) always starts 1-player even if Party slots were added earlier.
            if (a.kind == UiActionKind::StartSingle && last_in_.party.count > 1) {
                for (int idx = last_in_.party.count - 1; idx >= 1; --idx) {
                    UiAction rem = make_action(UiActionKind::PartyRemove);
                    rem.index = idx;
                    app_->apply(rem);
                }
            }
            // On Switch, when PartyAdd is triggered and there is a connected controller not yet in a Party slot,
            // assign the next connected controller in connection order via RawInput::PadButtonDown.
            if (a.kind == UiActionKind::PartyAdd && pads_.size() > 1) {
                bool assigned_pad = false;
                for (size_t k = 1; k < pads_.size(); ++k) {
                    const int cand_id = pads_[k].info.id;
                    bool already_in_party = false;
                    for (const auto& pi : last_in_.controls.pads) {
                        if (pi.id == cand_id && pi.player >= 1) {
                            already_in_party = true;
                            break;
                        }
                    }
                    if (!already_in_party) {
                        app::RawInput raw;
                        raw.kind = app::RawInput::Kind::PadButtonDown;
                        raw.button_name = "b";
                        raw.pad = pads_[k].info;
                        app_->on_raw_input(raw);
                        assigned_pad = true;
                        break;
                    }
                }
                if (assigned_pad) {
                    last_in_ = app_->snapshot();
                    continue;
                }
            }
            app_->apply(a);
        }
    }

    void exec_requests(const app::AppRequests& r, const UiFrameInput&) {
        if (r.stop_session) {
            stop_session();
        }
        if (r.start_session) analysis_stop();   // [3.7 P-ANALIZ] one emulator per process: the session wins (waits for the job)
        else if (r.cancel_analysis) analysis_.cancel_async("switch");   // [3.7 P-CILA2 PA-R1] the menus do not wait; analysis_poll lets it go
        if (r.start_session || r.cancel_analysis) analysis_later_.reset();
        if (r.start_session) {
            start_session(*r.start_session);
        }
        if (r.start_analysis) {
            if (starter_.busy()) analysis_later_ = *r.start_analysis;   // [3.7 X-KONSOL] an unwanted build still has the emulator: right after it
            else analysis_start(*r.start_analysis);
        }
        starter_.note(r);   // [3.7 X-KONSOL] what a session still being built will be told
        // [3.6 UC-ANA-PROGRAM] sound, volumes, cushion, input block, pause, copy, leave guard, host gone (host/common/session_control.h)
        host::common::apply_common_requests(r, session_.get(), platform_.get());   // copy_text: SwitchPlatform::set_clipboard (SDL)
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        if (r.display_filter) {   // [v3-upscale] the player's choice for the current mode
            fmode_.apply(r.display_filter->filter, r.display_filter->check, "player");
        }
#endif
        if (r.quit) {
            quit_ = true;
        }
    }

    // [3.7 P-ANALIZ] «Analiz» (docs/v37/P-ANALIZ.md): the headless job on core 2 (nothing of a room runs meanwhile: the app refuses it in a
    // room, and [3.7 P-CILA2 PA-R1] ends a running one as a lobby or a watcher's registration comes up, so the voice and the in-app LAN
    // server get core 2 back after the job's last step and teardown), below the main thread's priority; its session is built as start_session's: from
    // zeroed memory, with the crash handler told that a JIT mapping may exist, one 2D worker whose pictures are skipped (nobody sees
    // them; the emulated state is the same, as in the boot's fast-forward), and the construct's CPU clock for the whole run.
    void analysis_start(const app::AnalysisRequest& r) {
        host::AnalysisHooks h;
        h.stack = size_t(4) << 20;
        h.begin = [] {
            const Result r1 = svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);
            const Result r2 = svcSetThreadPriority(CUR_THREAD_HANDLE, 0x30);
            std::fprintf(stderr, "[blt2][switch][analysis] thread on core %u (rc 0x%x), prio 0x30 (rc 0x%x)\n",
                         unsigned(svcGetCurrentProcessorNumber()), unsigned(r1), unsigned(r2));
        };
        h.create = [](const session::SessionConfig& c, std::string* e) {
            switch_host::crash::set_session_live(true);
            session::switch_ext::set_soft2d_threads(1);
            session::switch_ext::set_soft2d_skip_pictures(true);
            switch_host::zero_alloc::Window zero_window;
            return session::EngineSession::create(c, e);
        };
        h.end = [] {
            session::switch_ext::set_soft2d_skip_pictures(false);
            switch_host::crash::set_session_live(false);
        };
        if (!session_) switch_host::ClockHold::instance().start(switch_host::sw1200::construct_hz(clock_knob_));
        analysis_.start(r, std::move(h), session_ != nullptr, *app_, "switch");
        if (!analysis_.running()) analysis_clock_off();
    }
    void analysis_clock_off() {
        if (!session_ && switch_host::ClockHold::instance().is_holding()) switch_host::ClockHold::instance().stop();
    }
    void analysis_poll() {
        if (!analysis_.running()) return;
        analysis_.poll(*app_, "switch");
        if (!analysis_.running()) analysis_clock_off();
    }
    void analysis_stop() {
        if (!analysis_.running()) return;
        analysis_.stop(*app_, "switch");
        analysis_clock_off();
    }
    host::common::AnalysisRunner analysis_;

    // [3.7 X-KONSOL H-029] the session is built beside this loop (host/common/session_starter.h) on core 1 (the 2D worker's core: it does
    // not exist yet), at this loop's priority: the room screen goes on drawing ("Açılıyor…"), the lobby is served, leaving works at once.
    // What this loop still does itself (session_prepare before, session_built after) is in the construct line and in KS-BOOT's gap.
    bool session_taken() const { return session_ != nullptr || starter_.busy(); }

    void start_session(const session::SessionConfig& cfg) {
        ct_ = switch_host::swboot::ConstructTimes{};
        const double t0 = mono_now_s();
        stop_session();
        ct_.stop_ms = (mono_now_s() - t0) * 1e3;
        k1_construct_s_ += mono_now_s() - t0;

        // G06 fix F5: a save left as <save>.bak by a write that stopped between its renames is put back first
        std::string save_note;
        const bool restored = blt2_save_recover(cfg.save_path, &save_note);
        if (!save_note.empty()) {
            std::fprintf(stderr, "[blt2][switch] save recovery: %s%s\n", save_note.c_str(), restored ? "" : " (no change)");
            std::fflush(stderr);
        }
        if (!restored && !save_note.empty()) {   // N2: .bak is the only copy; a session would overwrite and drop it
            session::SessionEvent ev;
            ev.kind = session::SessionEventKind::Error;
            ev.text = "Kayıt geri yüklenemedi, oyun başlatılmadı: " + save_note;
            app_->on_session_event(ev, session::SessionStats{});
            return;
        }

        game_cannot_pause_ = cfg.kind == session::SessionKind::RoomHost || cfg.kind == session::SessionKind::RoomClient || cfg.spectator != nullptr;
        host::common::StartHooks h;
        h.stack = size_t(4) << 20;   // as the analysis thread's
        h.on_loop = kGlRendererBuild;   // its GL renderer is made on this loop's context
        h.prepare = [this, kind = cfg.kind, rom = cfg.rom_path] { session_prepare(kind, rom); };
        const unsigned prio = main_thread_prio();
        h.begin = [prio] {
            const Result r1 = svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 1u << 1);
            const Result r2 = svcSetThreadPriority(CUR_THREAD_HANDLE, prio);
            std::fprintf(stderr, "[blt2][switch] session construct: thread on core %u (rc 0x%x), prio 0x%X (rc 0x%x)\n",
                         unsigned(svcGetCurrentProcessorNumber()), unsigned(r1), prio, unsigned(r2));
        };
        h.create = [this](session::SessionConfig& c, std::string* err) { return session_construct(c, err); };
        starter_.start(cfg, std::move(h));
    }
    static unsigned main_thread_prio() {
        s32 p = 0x2C;
        if (R_FAILED(svcGetThreadPriority(&p, CUR_THREAD_HANDLE))) p = 0x2C;
        return unsigned(p);
    }

    // [v3.1 SWBOOT] (2) fill the ROM cache in the background (app start, and after a session that could not use it)
    void rom_refill() {
        if (!swboot_ || !swboot_rom_ || last_rom_path_.empty() || rom_cache_.ready()) return;
#if BLT2_SWBOOT_SHA1
        const switch_host::swboot::Sha1Fn sha1 = switch_host::swboot::real_sha1;
#else
        const switch_host::swboot::Sha1Fn sha1 = nullptr;   // the stub session links no gba::sha1: bytes only
#endif
        rom_cache_.start(last_rom_path_, sha1, std::size_t(4) << 20, /*core*/ 1);
        rom_fill_logged_ = false;
    }

    // [v3.1 SWBOOT] (1) the boot window ended: its line, with the DS frame counts from the session's frontend stats
    void boot_finish(const char* why) {
        if (!boot_.active()) return;
        uint64_t nds = 0, turbo = 0;
        if (session_) {
            const std::string js = session_->debug_command("{\"cmd\":\"frontend_stats\"}");
            nds = switch_host::swboot::json_number(js, "nds_frames");
            turbo = switch_host::swboot::json_number(js, "turbo_frames");
        }
        std::fprintf(stderr, "%s\n", boot_.finish(mono_now_s(), why, nds, turbo).c_str());
        std::fflush(stderr);
    }

    // this loop, right before the thread starts: what needs the window, the pads, the menus' devices or the clock
    void session_prepare(session::SessionKind kind, const std::string& rom_path) {
        const double t_prep0 = mono_now_s();
        if (inline_kbd_.started()) {   // Switch B2: a Launch while typing in the room: the match takes the screen
            if (inline_active_) std::fprintf(stderr, "[blt2][switch][kbd] a session starts: the inline keyboard closes\n");
            inline_active_ = false;
            inline_kbd_.close();
        }
        touch_down_ = false;
        stylus_.touching = false;   // KS-ZR: no ZR touch carried into the new session (the point keeps its place)
        chord_held_ = false;
        chord_hold_sec_ = 0.0f;
        chord_fired_ = false;

        UiFrameInput base = last_in_;
        base.window = window_metrics();
        ui::prewarm(&base, false);
        const double t1 = mono_now_s();

        filter_warm_for_session();   // [3.7 Y-OYUNFILTRE] before the match: a filter chosen in the in-game menu builds nothing then
        const double t2 = mono_now_s();

        export_p1_pad_map(app_->settings());

        // [v3.1 SW-1200] the console construct and the boot fast-forward run at 1785 MHz (unless a clk token forces its
        // clock); the policy moves the clock when the session is in game (sw1200_clock_tick). A filter check's hold
        // (check_clock_tick) may still be on: move it, as start() keeps a running hold's target
        if (switch_host::ClockHold::instance().is_holding()) {
            switch_host::ClockHold::instance().set_target(switch_host::sw1200::construct_hz(clock_knob_));
        } else {
            switch_host::ClockHold::instance().start(switch_host::sw1200::construct_hz(clock_knob_));
        }
        // [v3.1 SW-1200] the 2D worker count of this console, set before it is built (sw1200_policy.h)
        const bool room_session = kind == session::SessionKind::RoomHost || kind == session::SessionKind::RoomClient;
        const int t2d_want = switch_host::sw1200::choose_workers(t2d_token_, kGlRendererBuild, room_session);
        session::switch_ext::set_soft2d_threads(t2d_want);
        governor_.reset();
        save_marks_ = ~uint64_t(0);   // GOV-2: the next governor sample takes the save counters' baseline
        gpu_session_start();          // [v3.1 GPU] the session's boost time, GPU reads and battery from here

        // [v3-switch-voice] the room output (audout) closes before the session opens the game's SDL audio device; voice then
        // goes through the game's callback (session/switch/sdl_io_switch.cpp)
        voice_.set_session_active(true);
        sfx_dev_.close();   // [B1] the menu sounds' own device goes before the game's SDL device opens (the game's callback carries them)
        sfx_reopen_.reset();   // [3.5 B1-1] a failed series of before the session does not slow the first reopen after it

        last_rom_path_ = rom_path;
        ct_.prep_ms = (mono_now_s() - t_prep0) * 1e3;
        k1_construct_s_ += mono_now_s() - t_prep0;
        std::fprintf(stderr, "[blt2][switch] session start: the loop stood %.0f ms (screens %.0f, display filters %.0f, clock and sound outputs "
                     "%.0f); the session is built beside it\n", ct_.prep_ms, (t1 - t_prep0) * 1e3, (t2 - t1) * 1e3, (mono_now_s() - t2) * 1e3);
        std::fflush(stderr);
    }

    // the build thread: the ROM image (it may wait for the cache's fill), then EngineSession::create. The members it writes are read by the
    // loop only after the thread has ended (session_built)
    std::unique_ptr<session::EngineSession> session_construct(session::SessionConfig& scfg, std::string* err) {
        // [v3.1 SWBOOT] (2) the ROM through the cache when it holds this very file (swboot.h): the same bytes, no card read
        const std::string rom = scfg.rom_path;
        ct_rom_cached_ = false;
        if (swboot_ && swboot_rom_ && rom_cache_.ready_for(rom, &ct_.rom_wait_ms)) {
            scfg.rom_path = switch_host::swboot::kDevicePath;
            ct_rom_cached_ = true;
            ct_rom_size_ = rom_cache_.size();
        } else {
            ct_rom_size_ = switch_host::swboot::stamp_of(rom).size;
        }
        memo_hits0_ = rom_cache_.memo_hits();
        memo_misses0_ = rom_cache_.memo_misses();
        switch_host::crash::set_session_live(true);   // G06 fix F4: from here a JIT mapping may exist
        // RC 2.2 fix (session_zero_alloc.h): the session is built from zeroed memory, as the launch's first one is;
        // the second session of a launch otherwise met the first one's GPU capture flags (null Rend, far 0)
        switch_host::zero_alloc::Window zero_window;
        std::unique_ptr<session::EngineSession> s = session::EngineSession::create(scfg, err);
        ct_.create_ms = zero_window.elapsed_us() / 1e3;
        ct_zero_ = zero_window.stats();
        return s;
    }

    // once per frame, before the session's step: the built session comes over to this loop
    void session_poll() {
        using What = host::common::SessionStarter::What;
        host::common::SessionStarter::Result r = starter_.poll();
        if (r.what == What::None) return;
        if (r.what == What::Dropped) {
            std::fprintf(stderr, "[blt2][switch] session start: given up before the session was ready\n");
            std::fflush(stderr);
            switch_host::crash::set_session_live(false);
            session_none();
            analysis_resume();
            return;
        }
        const double t0 = mono_now_s();
        session_ = std::move(r.session);
        session_built(r);
        const double t1 = mono_now_s();
        k1_construct_s_ += t1 - t0;
        // [v3.1 SWBOOT] (1) a create ran: the construct's lines, then the boot window's meter
        ct_.after_ms = (t1 - t0) * 1e3;
        std::fprintf(stderr, "%s (session #%d of this run)\n%s\n",
                     switch_host::swboot::construct_line(ct_, ct_zero_, swboot_, ct_rom_cached_, ct_rom_size_).c_str(),
                     session_no_, switch_host::swboot::timeline_line(ct_zero_, ct_rom_size_,
                                                                     session::switch_ext::nds_object_size()).c_str());
        std::fprintf(stderr, "[blt2][switch] session start: %u frames drawn while the session was built (%.0f ms), the longest time between two "
                     "%.0f ms; taking it over %.0f ms\n", r.polls, r.build_ms, r.longest_ms, ct_.after_ms);
        std::fflush(stderr);
        if (session_) boot_.begin(t1, (ct_.stop_ms + ct_.prep_ms + r.build_ms + ct_.after_ms) / 1e3, swboot_);
        else analysis_resume();
    }

    // no session and none being built any more: what was held for one is let go
    void session_none() {
        voice_.set_session_active(false);   // [v3-switch-voice] the room output may open again
        if (switch_host::ClockHold::instance().is_holding()) switch_host::ClockHold::instance().stop();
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
    uint64_t memo_hits0_ = 0, memo_misses0_ = 0;   // [v3.1 SWBOOT] the cache's counters before the construct

    void session_built(const host::common::SessionStarter::Result& r) {
        const session::SessionConfig& cfg = r.cfg;
        const bool room_session = cfg.kind == session::SessionKind::RoomHost || cfg.kind == session::SessionKind::RoomClient;
        const int t2d_want = switch_host::sw1200::choose_workers(t2d_token_, kGlRendererBuild, room_session);
        const switch_host::zero_alloc::Stats& zeroed = ct_zero_;
#if !BLT2_SWITCH_SESSION_STUB
        if (session_) session::emu_prio::apply();   // the thread that steps the session (create raised the one that built it)
#endif
        if (swboot_ && swboot_rom_ && !rom_fill_logged_) {
            std::fprintf(stderr, "%s\n", rom_cache_.fill_line().c_str());
            rom_fill_logged_ = true;
        }
        ++session_no_;
        if (ct_rom_cached_) {
            std::fprintf(stderr, "[blt2][switch][swboot] ROM SHA-1 answered from the cache for %llu call(s) of this "
                         "construct (%llu ROM-sized call(s) with other bytes computed)\n",
                         static_cast<unsigned long long>(rom_cache_.memo_hits() - memo_hits0_),
                         static_cast<unsigned long long>(rom_cache_.memo_misses() - memo_misses0_));
        }
        session_parent_ = cfg.kind == session::SessionKind::RoomHost;   // [v3 T1] the K1 pause log's role
        std::fprintf(stderr, "[blt2][switch] session construct: %llu allocations zeroed (%llu bytes)\n",
                     static_cast<unsigned long long>(zeroed.allocations),
                     static_cast<unsigned long long>(zeroed.bytes));
        session_workers_ = session_ ? session::switch_ext::active_soft2d_workers() : 0;
        std::fprintf(stderr, "[blt2][switch][sw1200] session (%s): 2D threads %d wanted (%s), %d worker thread(s) running; "
                     "clock knob %s\n", room_session ? "room" : "outside rooms", t2d_want,
                     switch_host::sw1200::workers_reason(t2d_token_, kGlRendererBuild, room_session), session_workers_,
                     switch_host::sw1200::to_string(clock_knob_));
        log_sdl_audio_prio();   // [v3.1 SWFREEZE] the game's SDL audio thread, raised by the wrapper as it started
        std::fflush(stderr);
        session::switch_ext::poll_fastmem_ever_active();

        if (!session_) {
            switch_host::crash::set_session_live(false);
            session_none();
            host::common::session_create_failed(*app_, r.error);
            return;
        }
#if BLT2_RENDERER_GL
        SDL_GL_SetSwapInterval(0);   // the session paces itself (does the swap still block on Horizon? swap_us, perf log)
#else
#if BLT2_PRESENT_GL
        if (gl_mode()) SDL_GL_SetSwapInterval(0);
        else
#endif
            SDL_RenderSetVSync(renderer_, 0); // the session paces itself
#endif
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        {   // [v3.1 PRES34] the present path of this session's frames (the console A/B reads it next to the perf CSV)
            const bool smooth = app_->settings().texture_upscale > 1;
            std::fprintf(stderr, "[blt2][switch][present] session start: %s mode, path %s (filter %s, Doku yumuşatma %s, "
                         "glstd=%d)\n", switch_host::display::to_string(fmode_.mode()), present_path_now(smooth),
                         to_string(fmode_.active()), smooth ? "on" : "off", fmode_.standard_in_gl() ? 1 : 0);
            std::fflush(stderr);
            present_smooth_valid_ = true;   // [v3.1 CILA2-SW] PRES34-LOGSMOOTH: present_smooth_watch() logs a flip
            present_smooth_ = smooth;
        }
#endif
        host::common::apply_session_settings(*session_, *app_);   // sound, volumes, the late-data cushion in force
        starter_.apply_noted(*session_);
        host::common::pace_session_start(pace_, cfg.kind);   // [3.7 X-AKIS]
        if (session::xd::g_hub.wants_display()) display_clock_.start();   // [3.7 X-60HZ]
    }

    // [v3.1 SW-1200] once per frame while a session holds the clock: the policy's target (sw1200_policy.h). ClockHold moves
    // the clock only when the target changes; the 1224 MHz fallback watches only while the policy holds 1224 MHz itself
    // (ClockGovernor::follow: a fresh watch with its grace on every way down to 1224, stop on every way up to 1785).
    // Docked play holds 1785 MHz (owner ruling, 5 Nov 2026); a dock change in a match moves the clock on the next frame
    // (the operation mode is the one the last present saw), never the session's worker count.
    // [3.5 SEY-10] once a second while a session runs: the spectator link's backlog (sets received, not yet taken by the
    // emulation) against spect_switch.h's cap (a no-op unless a spectator link is alive). Over it, the watch ends through the app's own "stop watching" action (the
    // room list again; the link says BYE); the log line names the numbers. Nothing here for any other session.
    void spect_guard_tick(double now) {
        if (now - spect_guard_t_ < 1.0) return;
        spect_guard_t_ = now;
        const bool tripped = spect_guard_.poll();
        if (spect_guard_.alive() && now - spect_log_t_ >= 10.0) {   // the console's own memory number for the report (docs/v35/SEY-10.md)
            spect_log_t_ = now;
            const struct mallinfo mi = mallinfo();
            spect_heap_peak_ = std::max<size_t>(spect_heap_peak_, mi.uordblks);
            std::fprintf(stderr, "[blt2][switch][spect] heap in use %.1f MiB (peak %.1f MiB), backlog %llu sets (peak %llu, cap %llu)\n",
                         double(mi.uordblks) / 1048576.0, double(spect_heap_peak_) / 1048576.0,
                         static_cast<unsigned long long>(spect_guard_.last_buffered()),
                         static_cast<unsigned long long>(spect_guard_.peak_buffered()),
                         static_cast<unsigned long long>(switch_host::spect::kBufferedMax));
            std::fflush(stderr);
        }
        if (!tripped) return;
        std::fprintf(stderr, "[blt2][switch][spect] backlog %llu sets over the cap %llu (the emulation is far behind the stream): "
                     "the watch ends to protect the console's memory\n", static_cast<unsigned long long>(spect_guard_.last_buffered()),
                     static_cast<unsigned long long>(switch_host::spect::kBufferedMax));
        std::fflush(stderr);
        app_->apply(make_action(UiActionKind::SpectateStop, {}, 1));   // [3.6 S10-2] value 1 = the guard: the app shows "İzleme durdu."
    }

    void sw1200_clock_tick(double now) {
        if (!switch_host::ClockHold::instance().is_holding()) return;
        switch_host::sw1200::ClockInputs ci;
        ci.knob = clock_knob_;
        ci.workers = session_workers_;
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        ci.filter = fmode_.active();   // the filter on screen; a filter being checked is on screen (owner rulings 96/97)
        ci.docked = fmode_.docked();   // display_mode.h FilterState: the operation mode of the last present
#else
        ci.docked = appletGetOperationMode() == AppletOperationMode_Console;
#endif
        ci.in_game = session_->phase() == session::SessionPhase::InGame;
        ci.catching_up = last_in_.match.spect.catching_up;   // [3.5 SEY-10] a spectator's catch-up: 1785; [3.5 REJOIN-SW] a returning player's too (no `active`)
        ci.floor_hz = governor_.floor_hz();
        const uint32_t hz = switch_host::sw1200::choose_play_hz(ci);
        // [v3.1 CILA2-SW] LOG-1: the line also when the ladder or the filter changes without a new clock, and it says
        // what applies: at 1785 MHz the ladder has no step left (Standart/CRT used to read "ladder on, floor 1785")
        const int ladder = !switch_host::sw1200::ladder_applies(ci) ? 0 : hz >= switch_host::sw1200::kPlayHz1785 ? 2 : 1;
        const bool hz_changed = hz != switch_host::ClockHold::instance().target_hz();
        const bool tuple_changed = clk_line_valid_ && (ladder != clk_line_ladder_ || ci.filter != clk_line_filter_);
        if (hz_changed) switch_host::ClockHold::instance().set_target(hz);
        if (hz_changed || tuple_changed) {
            char floor_s[24];
            if (ci.floor_hz) std::snprintf(floor_s, sizeof floor_s, "floor %u", ci.floor_hz / 1000000u);
            else std::snprintf(floor_s, sizeof floor_s, "no floor");
            std::fprintf(stderr, "[blt2][switch][sw1200] clock %u MHz%s: %s (workers %d, %s, filter %s, ladder %s, %s)\n",
                         hz / 1000000u, hz_changed ? "" : " (same clock)", switch_host::sw1200::clock_reason(ci),
                         session_workers_, ci.docked ? "docked" : "handheld", to_string(ci.filter),
                         ladder == 0 ? "off" : ladder == 1 ? "on" : "at its top step (no step above 1785)", floor_s);
            std::fflush(stderr);
        }
        clk_line_valid_ = true;
        clk_line_ladder_ = ladder;
        clk_line_filter_ = ci.filter;
        governor_.follow(clock_knob_, hz, now, switch_host::sw1200::ladder_applies(ci));
        // [v3.1 GPU] the GPU clock of the same frame (gpu_policy.h): HQx/xBRZ on screen in game, handheld -> the knob's
        // clock; anything else -> the system's GPU clock (a filter being checked is on screen, so it is judged boosted)
        switch_host::gpu::Inputs gi;
        gi.knob = gpu_knob_;
        gi.docked = ci.docked;
        gi.filter = ci.filter;
        gi.in_game = ci.in_game;
        gi.dock921 = gpu_dock921_;   // [v3.1 XBRZPERF]
        apply_gpu(switch_host::gpu::choose_hz(gi), switch_host::gpu::reason(gi), gi.docked, gi.filter);
    }

    // [v3.1 GPU] the GPU hold to `hz` (0 = the system's GPU clock) when the ask differs (ClockHold logs the set and the read
    // back); one line per change
    void apply_gpu(uint32_t hz, const char* why, bool docked, DisplayFilter f) {
        auto& ch = switch_host::ClockHold::instance();
        if (hz == ch.gpu_asked_hz()) return;
        ch.set_gpu_target(hz);
        if (ch.gpu_asked_hz() != hz) return;   // no CPU hold / exit requested: nothing changed
        std::fprintf(stderr, "[blt2][switch][gpu] gpu %s%s: %s (knob %s, %s, filter %s, cpu %u MHz)\n",
                     hz ? switch_host::gpu::mhz(hz).c_str() : "system clock", hz ? " MHz" : "", why,
                     switch_host::gpu::to_string(gpu_knob_), docked ? "docked" : "handheld", to_string(f),
                     ch.target_hz() / 1000000u);
        std::fflush(stderr);
    }

    // [v3.1 GPU] the system's clocks a moment after a change the system makes itself (launch, an operation mode change, a
    // pause), whatever the knob: the console's own answer to "what does the GPU run at, handheld and docked", and whether a
    // GPU hold came back after HOME / sleep (ClockHold's monitor re-applies it)
    void gpu_note_tick(double now) {
        const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
        if (docked != gpu_note_docked_) {
            gpu_note_docked_ = docked;
            gpu_note_at_ = now + 2.0;
            gpu_note_why_ = docked ? "2 s after docking" : "2 s after undocking";
        }
        if (gpu_note_at_ <= 0.0 || now < gpu_note_at_) return;
        gpu_note_at_ = 0.0;
        auto& ch = switch_host::ClockHold::instance();
        std::fprintf(stderr, "[blt2][switch][gpu] %s: gpu %s MHz, cpu %u MHz, memory %s MHz (%s); gpu hold %s%s, re-applies "
                     "%u; knob %s; battery %d %% (charger %d)\n", gpu_note_why_, switch_host::gpu::mhz(ch.read_gpu_hz()).c_str(),
                     ch.read_cpu_hz() / 1000000u, switch_host::gpu::mhz(ch.read_emc_hz()).c_str(),
                     docked ? "docked" : "handheld",
                     ch.gpu_target_hz() ? switch_host::gpu::mhz(ch.gpu_target_hz()).c_str() : "none (the system's clock)",
                     ch.gpu_target_hz() ? " MHz" : "", ch.gpu_reapply_count(), switch_host::gpu::to_string(gpu_knob_),
                     ch.read_battery_percent(), ch.read_charger());
        std::fflush(stderr);
    }

    // [v3.1 GPU] per session: the time the GPU boost was held, the GPU clock read once a second (knob on or perf), the
    // battery at its start
    void gpu_session_start() {
        sess_t0_ = mono_now_s();
        sess_batt0_ = switch_host::ClockHold::instance().read_battery_percent();
        sess_gpu_s_ = 0.0;
        sess_gpu_max_mhz_ = 0;
        gpu_min_hz_ = gpu_max_hz_ = 0;
        gpu_samples_ = 0;
        gpu_tick_ = 0;
    }
    void gpu_session_tick(float dt) {
        auto& ch = switch_host::ClockHold::instance();
        const uint32_t tgt = ch.gpu_target_hz();
        if (tgt != 0u) {
            sess_gpu_s_ += dt;
            sess_gpu_max_mhz_ = std::max<uint32_t>(sess_gpu_max_mhz_, tgt / 1000000u);
        }
        // the read is an IPC: only when the knob is on or the perf log runs (the default build reads nothing in play)
        if (gpu_knob_ == switch_host::gpu::Knob::Off && !perf_.enabled()) return;
        if ((gpu_tick_++ % 60u) != 0u) return;
        const uint32_t hz = ch.read_gpu_hz();
        rec_rd_gpu_mhz_ = static_cast<uint16_t>(hz / 1000000u);   // [3.5 CILA-SWPERF GPU-CSV]
        if (gpu_samples_ == 0 || hz < gpu_min_hz_) gpu_min_hz_ = hz;
        if (gpu_samples_ == 0 || hz > gpu_max_hz_) gpu_max_hz_ = hz;
        ++gpu_samples_;
    }
    void gpu_session_end() {
        auto& ch = switch_host::ClockHold::instance();
        std::fprintf(stderr, "[blt2][switch][gpu] session end: gpu boost (knob %s) held %.1f of %.1f s%s%s%s; gpu read min %s "
                     "max %s MHz (%u samples, one per 60 frames), re-applies %u; battery %d %% -> %d %% (charger %d)\n",
                     switch_host::gpu::to_string(gpu_knob_), sess_gpu_s_, mono_now_s() - sess_t0_,
                     sess_gpu_max_mhz_ ? " at " : "", sess_gpu_max_mhz_ ? std::to_string(sess_gpu_max_mhz_).c_str() : "",
                     sess_gpu_max_mhz_ ? " MHz" : "", switch_host::gpu::mhz(gpu_min_hz_).c_str(),
                     switch_host::gpu::mhz(gpu_max_hz_).c_str(), gpu_samples_, ch.gpu_reapply_count(), sess_batt0_,
                     ch.read_battery_percent(), ch.read_charger());
        std::fflush(stderr);
    }

    // [v3.1 SW-1200] no session: a display filter's 3 s check runs at the clock that filter will play at (owner rulings
    // 96/97: CRT 1224, HQx/xBRZ 1428, docked 1785; check_hz with the worker count of the next session outside rooms), so
    // the check judges the filter as it will play. Menus otherwise hold no clock (as 3.0); the hold ends with the check.
    void check_clock_tick() {
        auto& ch = switch_host::ClockHold::instance();
        uint32_t want = 0;
        uint32_t gpu_want = 0;   // [v3.1 GPU] the GPU clock the filter will play at (0 = the system's)
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        if (fmode_.checking()) {
            want = switch_host::sw1200::check_hz(clock_knob_, fmode_.checking_filter(), fmode_.docked(),
                                                 switch_host::sw1200::choose_workers(t2d_token_, kGlRendererBuild, false));
            gpu_want = switch_host::gpu::check_hz(gpu_knob_, fmode_.checking_filter(), fmode_.docked(), gpu_dock921_);
        }
#endif
        if (want == 0) {
            if (ch.is_holding()) ch.stop();
            return;
        }
        bool changed = true;
        if (!ch.is_holding()) {
            ch.start(want);
        } else if (ch.target_hz() != want) {
            ch.set_target(want);
        } else {
            changed = false;
        }
        if (gpu_want != ch.gpu_asked_hz()) {   // [v3.1 GPU] the check runs at the play GPU clock too
            ch.set_gpu_target(gpu_want);
            changed = true;
        }
        if (!changed) return;
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
        std::fprintf(stderr, "[blt2][switch][sw1200] filter check %s at %u MHz, gpu %s (%s, gpu knob %s, %s)\n",
                     to_string(fmode_.checking_filter()), ch.target_hz() / 1000000u,
                     ch.gpu_target_hz() ? (switch_host::gpu::mhz(ch.gpu_target_hz()) + " MHz").c_str() : "the system's clock",
                     switch_host::sw1200::to_string(clock_knob_), switch_host::gpu::to_string(gpu_knob_),
                     fmode_.docked() ? "docked" : "handheld");
        std::fflush(stderr);
#endif
    }

    // [v3.1 SW-1200] once per presented frame: the fallback ladder's sample. `own_ms` = own_cost_ms() of this frame
    // (GOV-2); a frame during which the battery save was written (blt2_save_writes / blt2_save_errors moved) is marked.
    void governor_after_present(const UiFrameInput& in, double t_present, double own_ms) {
        if (!session_) return;
        const uint64_t marks = blt2_save_writes() + blt2_save_errors();
        switch_host::sw1200::GovernorFrame gf;
        gf.now_s = t_present;
        gf.visible = appletGetFocusState() == AppletFocusState_InFocus;
        gf.session_live = session_live_now(in);
        gf.session_frames = session_->stats().frames;
        gf.own_ms = own_ms;
        gf.save_write = save_marks_ != ~uint64_t(0) && marks != save_marks_;
        gf.replay_not_1x = replay_not_1x(in) || in.match.spect.catching_up || in.match.spect.backlog;   // [3.5 RJ-KEYS HITCH-5]   // [v3.1 FILTCHK2] [3.5 SEY-10] a spectator's unpaced catch-up is not 1x play either
        save_marks_ = marks;
        if (!governor_.on_frame(gf)) return;
        std::fprintf(stderr, "[blt2][switch][sw1200] fallback step %d: %.2f FPS, own frame cost %.2f ms (budget %.2f) at %u MHz "
                     "for %.0f s -> %u MHz for the rest of the session (each step at most once); gpu %s MHz (%s)\n",
                     governor_.steps(), governor_.fired_fps(), governor_.fired_cost_ms(), governor_.budget_ms(),
                     governor_.fired_from_hz() / 1000000u, switch_host::sw1200::kGovernorWatchS,
                     governor_.floor_hz() / 1000000u,
                     switch_host::gpu::mhz(switch_host::ClockHold::instance().read_gpu_hz()).c_str(),
                     switch_host::ClockHold::instance().gpu_target_hz() ? "boost held" : "the system's clock");
        std::fflush(stderr);
    }

    // a session's DS frames count for the 59.5 rules: in game, the match screen, not paused, the relay not waiting
    bool session_live_now(const UiFrameInput& in) const {
        if (!session_ || !(in.state == AppState::Match || in.state == AppState::MatchMenu)) return false;
        const session::SessionStats& st = session_->stats();
        return session_->phase() == session::SessionPhase::InGame && !in.match.paused && st.relay_state != "stalled" &&
               st.relay_state != "connecting";
    }

    switch_host::DisplayClock display_clock_;   // [3.7 X-60HZ] runs only with "xdlock" / "xdwatch" in the NRO's name
    host::common::PaceMeter pace_;   // [3.7 X-AKIS] how even the pictures are, one log line a minute (docs/v37/X-AKIS.md)

    // [v3.1 FILTCHK2] a replay plays but not at 1x: 2x / 4x, seeking ("Sonraki tur"), paused or ended (the bar's state, the
    // app's ReplayControls and the session's ReplayProgress). Its presents do not step one DS frame each, so neither the
    // fallback ladder nor the filter watchdog judges it (sw1200_policy.h GovernorFrame, display_mode.h Frame).
    bool replay_not_1x(const UiFrameInput& in) const {
        if (!session_ || in.match.kind != MatchKind::Replay) return false;
        const UiReplayPlayer& pl = in.replay.player;
        return pl.speed > 1 || pl.seeking || pl.paused || pl.ended;
    }

    void clock_watch(uint32_t hz) {
        if (clk_samples_ == 0 || hz < clk_min_hz_) clk_min_hz_ = hz;
        if (clk_samples_ == 0 || hz > clk_max_hz_) clk_max_hz_ = hz;
        ++clk_samples_;
    }

    void stop_session() {
        if (starter_.wanted()) {   // [3.7 X-KONSOL] still being built: this loop does not wait for it (session_poll says when it is gone)
            std::fprintf(stderr, "[blt2][switch] session start: the session is not wanted any more\n");
            starter_.drop();
        }
        bool ended = false;   // [v3.1 CILA2-SW] SW12-T3
        if (session_) {
            boot_finish("the session stopped during the boot");   // [v3.1 SWBOOT] (1), when the boot had not ended
            session::switch_ext::poll_fastmem_ever_active();
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
            keep_last_session_frame();   // [v3.1 FILTCHK] the next check's picture and load, from this session (RAM only)
#endif
            host::common::pace_session_end(pace_);   // [3.7 X-AKIS]
            display_clock_.stop();   // [3.7 X-60HZ]
            session_.reset();   // ~NDS -> ~Compiler unmaps the JIT code memory
            log_sdl_audio_prio();   // [v3.1 SWFREEZE] a thread the start line did not see yet (one line per thread)
            switch_host::crash::set_session_live(false);
#if BLT2_RENDERER_GL
            SDL_GL_SetSwapInterval(1);
#else
#if BLT2_PRESENT_GL
            if (gl_mode()) SDL_GL_SetSwapInterval(1);
            else
#endif
                SDL_RenderSetVSync(renderer_, 1);
#endif
            const uint32_t final_mhz = switch_host::ClockHold::instance().is_holding()
                                           ? switch_host::ClockHold::instance().target_hz() / 1000000u : 0u;
            if (clk_samples_ > 0) {   // SW-1200: was the target clock held while the frames were measured?
                std::fprintf(stderr, "[sw2d-perf] cpu clock in game (the boot is not counted): final target %u MHz, read min %u max %u MHz "
                             "(%u samples, one per 60 frames), re-applies %u\n", final_mhz,
                             clk_min_hz_ / 1000000u, clk_max_hz_ / 1000000u, clk_samples_,
                             switch_host::ClockHold::instance().reapply_count());
                clk_samples_ = 0;
            }
            clk_tick_ = 0;
            rec_und_ = rec_tmr_pm_ = -1;   // [3.5 CILA-SWPERF] the next session starts from nothing
            rec_rd_cpu_mhz_ = rec_rd_gpu_mhz_ = 0;
            std::fprintf(stderr, "[blt2][switch][sw1200] session end: %d 2D worker(s), final clock %u MHz, fallback %s "
                         "(%d step(s), floor %u MHz); replay frames not at 1x, not judged: %ld; judged play with the room "
                         "under 59.5 FPS and this console's own cost inside the budget: %.1f s (SR-3); clock contention "
                         "episodes: %u (F12)\n", session_workers_, final_mhz,
                         governor_.raised() ? "FIRED" : "not fired", governor_.steps(), governor_.floor_hz() / 1000000u,
                         governor_.replay_not_1x_frames(), governor_.room_slow_s(),
                         switch_host::ClockHold::instance().contention_episodes());
            gpu_session_end();   // [v3.1 GPU]
            // SW-2D S3 timing (perf knob only); [v3.1] the name says the session's workers and its final clock; [v3.1 GPU]
            // "_gpu768" when the GPU boost was held in it
            perf_.flush("session stopped", "t2d" + std::to_string(session_workers_) + "_" + std::to_string(final_mhz) +
                                               (governor_.raised() ? "_raised" : "") +
                                               (sess_gpu_max_mhz_ ? "_gpu" + std::to_string(sess_gpu_max_mhz_) : ""));
            switch_host::audio_guard::audio_frame_reset();   // [3.5 SWFREEZE-2] the next session's first sample is a baseline
            session_workers_ = 0;
            governor_.reset();
            ++perf_gen_;
            rom_refill();   // [v3.1 SWBOOT] (2) a session that could not use the cache: fill it for the next one
            clk_line_valid_ = false;   // [v3.1 CILA2-SW] LOG-1: the next session's first clock tuple is its own
            present_smooth_valid_ = false;   // [v3.1 CILA2-SW] PRES34-LOGSMOOTH: until the next session start line
            walk_flush_at_s_ = 0;      // [v3.1 CILA2-SW] SW12-T3: no walk flush after the session
            ended = true;
        }
        if (!starter_.busy()) session_none();   // [v3-switch-voice] the room output may open again; the clock goes back
        if (ended) std::fflush(stderr);   // [v3.1 CILA2-SW] SW12-T3: a session end is a rare event: its lines to the card
    }

#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
    // ───────────────────────── [v3-upscale] display filters (soft build: the GL present mode) ─────────────────────────
    // [V3-SWFILTER] (docs/V3_SWFILTER.md) the state (the player's choice, the 3 s check, the watchdog, the operation mode,
    // the switch back after a session) is display_mode.h FilterState, host-tested against a model of the console; this
    // host does the window work (WindowOps) and speaks for the app (AppPort). Until 4 Nov every GL -> SDL_Renderer rebuild
    // here aborted on the console: the GL mode's core context left SDL_GL_CONTEXT_FLAGS = FORWARD_COMPATIBLE in SDL's
    // process-wide attributes, which the opengles2 renderer's ES 2.0 context inherited and Mesa refused.

    bool gl_mode() const { return fmode_.gl(); }

    // ── display::WindowOps (Horizon has one window: each close leaves none, each open makes one) ──

    void close_renderer() override {
        ImGui_ImplSDLRenderer2_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        destroy_ds_textures();
        if (renderer_) SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
        if (window_) SDL_DestroyWindow(window_);
        window_ = nullptr;
        fds_valid_ = false;
    }

    void close_gl() override {
        if (!fprof_held_.empty() || fprof_held_dropped_ > 0) {   // [v3.1 XBRZDEF] a quit from the match: its lines too
            xbrzperf_write_held();
            std::fflush(stderr);
        }
        if (fprof_) fprof_->shutdown();   // [v3.1 XBRZPERF] its queries go while the context is still current
        fprof_.reset();
        if (fstd_) fstd_->shutdown();   // [v3.1 PRES34]
        fstd_.reset();
        if (filters_) filters_->shutdown();   // GL objects go while their context is still current
        filters_.reset();
        if (fpres_) fpres_->shutdown();
        fpres_.reset();
        switch_host::gl::shutdown_imgui();
        if (gl_ctx_) SDL_GL_DeleteContext(gl_ctx_);
        gl_ctx_ = nullptr;
        if (window_) SDL_DestroyWindow(window_);
        window_ = nullptr;
        fds_valid_ = false;
    }

    // SDL_VideoInit's GL attributes (it calls SDL_GL_ResetAttributes itself): what main()'s SDL_Renderer window had
    void reset_gl_attributes() override { SDL_GL_ResetAttributes(); }

    // The SDL_Renderer window as main() makes it. False: no window is left.
    bool open_renderer(std::string* err) override {
        window_ = SDL_CreateWindow(BLT2_SW_APP_NAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, kWindowWidth, kWindowHeight,
                                   SDL_WINDOW_SHOWN);
        if (!window_) {
            *err = std::string("SDL_CreateWindow: ") + SDL_GetError();
            return false;
        }
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE | SDL_RENDERER_PRESENTVSYNC);
        if (!renderer_) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED);
        if (!renderer_) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer_) {
            *err = std::string("SDL_CreateRenderer: ") + SDL_GetError();
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            return false;
        }
        ImGui_ImplSDL2_InitForSDLRenderer(window_, renderer_);
        ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
        ImGui_ImplSDLRenderer2_Init(renderer_);
        ImGui::GetPlatformIO().Platform_SetImeDataFn = switch_set_ime_data;   // the SDL backend set its own
        ensure_ds_textures(app_->settings().texture_upscale > 1);
        SDL_RenderSetVSync(renderer_, session_ ? 0 : 1);
        return true;
    }

    // The GL present mode: window + OpenGL context (switch_gl.h), ImGui's OpenGL3 backend, the presenter and the filter
    // chain. False: nothing of it is left (no window).
    bool open_gl(std::string* err) override {
        switch_host::gl::ContextInfo info;
        double ms = 0;
        bool imgui_ok = false;
        bool ok = switch_host::gl::open_window(BLT2_SW_APP_NAME, kWindowWidth, kWindowHeight, SDL_WINDOW_SHOWN,
                                               switch_host::gl::Profile::Auto, &window_, &gl_ctx_, &info, err);
        if (ok) {
            glapi::reset();
            ok = imgui_ok = switch_host::gl::init_imgui(window_, gl_ctx_, info.es, &ms, err);
            ImGui::GetPlatformIO().Platform_SetImeDataFn = switch_set_ime_data;   // the SDL backend set its own
        }
        if (ok) {
            fpres_ = std::make_unique<host::GlDsPresenter>();
            filters_ = std::make_unique<present::FilterChain>();
            ok = fpres_->init(err) && filters_->init(err);
        }
        if (ok) {
            filters_->set_tune(ftune_);   // [v3.1 XBRZPERF] the candidates (all off by default)
            if (fprof_want_) {
                fprof_ = std::make_unique<present::PassProfiler>();
                std::string why;
                fprof_->init(fprof_finish_ ? present::PassProfiler::Mode::Finish : present::PassProfiler::Mode::Timer,
                             info.es, &why);
                filters_->set_profiler(fprof_.get());
                std::fprintf(stderr, "[blt2][switch][xbrzprof] pass profiler: %s: %s; candidates %s\n", fprof_->mode_name(),
                             why.c_str(), present::describe(ftune_).c_str());
            }
        }
        if (ok) {
            // [v3.1 PRES34] "glstd": Standart as SDL_RenderCopy draws it (nearest / "Doku yumuşatma" linear). Without the
            // knob (or when it cannot be made) Standart in the GL mode is the presenter's own nearest, as up to 3.1
            std::string serr;
            if (fmode_.standard_in_gl()) {
                fstd_ = std::make_unique<switch_host::glstd::StandardDraw>();
                if (!fstd_->init(&serr)) {
                    std::fprintf(stderr, "[blt2][switch][present] Standart draw unavailable (%s): Standart in the GL "
                                 "present mode is the presenter's nearest (no Doku yumuşatma)\n", serr.c_str());
                    fstd_.reset();
                }
            }
            ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
            SDL_GL_SetSwapInterval(session_ ? 0 : 1);
            std::fprintf(stderr, "[blt2][switch][filter] GL present mode: %s | %s (%s)\n", info.version.c_str(),
                         info.renderer.c_str(), info.es ? "ES" : "core");
            std::fflush(stderr);
            return true;
        }
        if (fprof_) fprof_->shutdown();   // [v3.1 XBRZPERF]
        fprof_.reset();
        if (filters_) filters_->shutdown();
        filters_.reset();
        if (fpres_) fpres_->shutdown();
        fpres_.reset();
        if (imgui_ok) switch_host::gl::shutdown_imgui();
        if (gl_ctx_) {
            SDL_GL_DeleteContext(gl_ctx_);
            gl_ctx_ = nullptr;
        }
        if (window_) SDL_DestroyWindow(window_);
        window_ = nullptr;
        return false;
    }

    // ── display::AppPort ──

    DisplayFilter saved_filter() const override { return app_->display_filter(); }
    void set_docked(bool docked) override { app_->set_display_docked(docked); }
    void report(app::DisplayFilterReport::Kind k, DisplayFilter f, double fps, const std::string& detail) override {
        app::DisplayFilterReport r;
        r.kind = k;
        r.filter = f;
        r.fps = static_cast<float>(fps);
        r.detail = detail;
        app_->on_display_filter(r);
        std::fprintf(stderr, "[blt2][switch][filter] %s %s %.2f FPS (%s mode)%s%s\n", app::to_string(k), to_string(f), fps,
                     fmode_.docked() ? "docked" : "handheld", detail.empty() ? "" : ": ", detail.c_str());
        if (!session_shown()) std::fflush(stderr);   // [3.7 Y-OYUNFILTRE] no card write on the game's thread in a match (the session's end flushes)
    }
    bool session_running() const override { return session_ != nullptr; }
    bool session_shown() const override {   // [3.7 Y-OYUNFILTRE]
        const AppState st = app_->state();
        return session_ && (st == AppState::Match || st == AppState::MatchMenu);
    }
    // [v3.1 FILTCHK] what the 3 s check of `f` shows and adds (filter_check.h): in a stepping session nothing (real frames,
    // real emulation); otherwise a busy DS picture (the last session's frame, else a synthetic one) and the emulation's
    // share of the frame burned before every present
    switch_host::fcheck::CheckPlan plan_check(DisplayFilter f) override {
        switch_host::fcheck::PlanInput pi;
        pi.session_exists = session_ != nullptr;
        const AppState st = app_->state();
        pi.session_stepping = session_ && is_session_state(st);
        pi.frame_shown = session_ && (st == AppState::Match || st == AppState::MatchMenu);
        pi.captured_ok = fcaptured_ok_;
        pi.play_ms_ref = fplay_.ms_at_ref();   // [v3.1 FILTCHK2] the typical 1x play step of this run (or none: the model)
        pi.play_frames = fplay_.run_frames();
        pi.burn = fchk_burn_;
        pi.check_hz = switch_host::sw1200::check_hz(clock_knob_, f, fmode_.docked(),
                                                    switch_host::sw1200::choose_workers(t2d_token_, kGlRendererBuild, false));
        pi.load_enabled = fchk_load_;
        return switch_host::fcheck::plan_check(pi);
    }

    // [v3.1 FILTCHK2] the load of the next checks: a frame of normal 1x play only (filter_check.h PlayLoad): a room, single
    // player or party session (never a replay), in game on the match screen, not paused, the relay not waiting; the step
    // with the clock it ran at
    void note_play_load(const UiFrameInput& in, double step_ms, uint32_t step_hz) {
        if (step_ms < 0 || !session_ || in.match.kind == MatchKind::Replay || !session_live_now(in)) return;
        fplay_.add(step_ms, step_hz);
    }
    // at the session's end: the last frame it showed (when busy enough) and the session's play load (when >= 600 frames)
    void keep_last_session_frame() {
        fcaptured_ok_ = false;
        if (session_) {
            const session::FrameView fv = session_->frame();
            if (fv.kind == session::FrameView::Kind::CpuPixels && fv.top && fv.bottom &&
                switch_host::fcheck::frame_is_busy_enough(fv.top, fv.bottom)) {
                fcaptured_.resize(switch_host::fcheck::kBothPixels);
                std::memcpy(fcaptured_.data(), fv.top, switch_host::fcheck::kDsPixels * sizeof(uint32_t));
                std::memcpy(fcaptured_.data() + switch_host::fcheck::kDsPixels, fv.bottom,
                            switch_host::fcheck::kDsPixels * sizeof(uint32_t));
                fcaptured_ok_ = true;
            }
        }
        const bool taken = fplay_.end_session();
        std::fprintf(stderr, "[blt2][switch][filter] session end: last frame kept for the next check %s; %s\n",
                     fcaptured_ok_ ? "yes" : "no (too flat or not readable)",
                     switch_host::fcheck::describe_session_end(fplay_, taken).c_str());
        std::fflush(stderr);
    }

    // while a check runs without a stepping session: the emulation's share of the frame, on this thread, before the draw
    void check_load_tick() {
        if (!fmode_.checking() || fmode_.plan().load_ms <= 0) return;
        // [3.7 Y-OYUNFILTRE] a check that began in a menu goes on into a session: never any load of ours beside a game (its real frames are
        // measured; in a room a late frame makes every other player wait)
        if (session_ && is_session_state(app_->state())) return;
        if (!fload_) fload_ = std::make_unique<switch_host::fcheck::LoadBurner>(fchk_burn_);
        fload_->burn(fmode_.plan().load_ms, &mono_now_s);
    }
    double now_s() const override { return mono_now_s(); }
    // [v3.1 GPU] the clocks now, appended to the check's verdict and the watchdog line (display_mode.cpp)
    std::string clock_note() const override {
        auto& ch = switch_host::ClockHold::instance();
        const uint32_t gt = ch.gpu_target_hz();
        return "; clocks now: cpu " + std::to_string(ch.read_cpu_hz() / 1000000u) + " MHz" + (ch.is_holding() ? " held" : "") +
               ", gpu " + switch_host::gpu::mhz(ch.read_gpu_hz()) + " MHz (" +
               (gt ? "boost " + switch_host::gpu::mhz(gt) : std::string("the system's clock")) + ", knob " +
               switch_host::gpu::to_string(gpu_knob_) + ")";
    }
    // [3.5 CILA-SWPERF FILT-WD-GL] how Standart is drawn from now on (the watchdog / failed check line says it)
    std::string standard_path_note() const override {
        return std::string(switch_host::display::to_string(fmode_.mode())) + " mode, path " +
               present_path_now(app_->settings().texture_upscale > 1);
    }
    // stderr is fully buffered after main()'s freopen and svcExitProcess drops the buffer: the filter lines are rare,
    // so each one goes to the card at once (4 Nov: the last ones before the abort never reached app20.log)
    void log(const std::string& line) override {
        std::fprintf(stderr, "[blt2][switch][filter] %s\n", line.c_str());
        if (!session_shown()) std::fflush(stderr);   // [3.7 Y-OYUNFILTRE] as report()
    }
    void fatal(const std::string& why) override {
        std::fprintf(stderr, "[blt2][switch] FATAL: %s\n", why.c_str());
        std::fflush(stderr);
        std::abort();   // no window is left: crash.log + back to HOME (crash_exit.h)
    }

    // [3.7 Y-OYUNFILTRE] ruling 379: the in-game menu turns a filter on while the match runs, and everything here runs on the game's thread.
    // Every program, table and framebuffer of the offered filters is built and drawn once before the session (both operation modes' scales,
    // so docking in a match builds nothing either); the frame that follows clears the picture. Costs time only at the first match of a run.
    void filter_warm_for_session() {
        if (!gl_mode() || !filters_ || !fpres_) return;
        const double t0 = mono_now_s();
        if (!fds_valid_) {
            if (fpattern_.empty()) {
                fpattern_.resize(switch_host::fcheck::kBothPixels);
                switch_host::fcheck::fill_benign_frame(fpattern_.data());
            }
            fpres_->upload(fpattern_.data(), fpattern_.data() + switch_host::fcheck::kDsPixels);
        }
        int fw = 0, fh = 0;
        SDL_GL_GetDrawableSize(window_, &fw, &fh);
        const UiRect r = default_ds_rect(fw, fh);
        const uint8_t want = uint8_t(present::offered_filters() & ~(1u << unsigned(DisplayFilter::Standard)));
        const uint8_t bad = filters_->warm(want, fpres_->own_texture(), UiRect{r.x, r.y, r.w, r.h / 2}, UiRect{r.x, r.y + r.h / 2, r.w, r.h - r.h / 2},
                                           fw, fh);
        std::fprintf(stderr, "[blt2][switch][filter] before the match: the programs of 0x%02x are ready (%.1f ms%s)\n", unsigned(want & ~bad),
                     (mono_now_s() - t0) * 1e3, bad ? "; some did not build" : "");
    }

    void draw_ds_gl(const UiFrameInput& in, bool ds_visible) {
        if (!fpres_) return;
        if (!fprep_done_) {   // [v3.1 XBRZPERF] sync uploaded (and ran the off-screen passes) before the clear ([v3.1 CILA3] or stdsync)
            ds_gl_upload(ds_visible);
            if (fprof_) fprof_->mark("upload");
        }
        fprep_done_ = false;
        if (!fds_valid_) return;
        UiRect a, b;
        ds_gl_rects(in, &a, &b);
        bool drawn = false;
        const DisplayFilter cur = fmode_.current();
        if (cur != DisplayFilter::Standard && filters_) {
            drawn = filters_->draw(cur, fpres_->own_texture(), a, b, in.window.fb_w, in.window.fb_h);
        }
        // [v3.1 PRES34] Standart: the SDL_Renderer window's picture (SDL_RenderCopy's geometry and sampling, gl_standard.h),
        // "Doku yumuşatma" = linear
        if (!drawn && cur == DisplayFilter::Standard && fstd_ && fstd_->ready()) {
            fstd_->draw(fpres_->own_texture(), a, b, in.window.fb_w, in.window.fb_h, in.settings.texture_smoothing);
            drawn = true;
        }
        if (!drawn) fpres_->draw(0, a, b, in.window.fb_w, in.window.fb_h);
        if (fprof_ && cur != DisplayFilter::Xbrz && cur != DisplayFilter::Hqx && cur != DisplayFilter::Crt) {
            fprof_->mark("draw");   // [v3.1 XBRZPERF] Standart (the filters mark their own passes)
        }
    }

    // [v3.1 XBRZPERF] the DS rects of the GL present mode (top, bottom), as draw_ds_gl always drew them
    static void ds_gl_rects(const UiFrameInput& in, UiRect* a, UiRect* b) {
        const UiRect r = in.match.ds_rect;
        *a = UiRect{r.x, r.y, r.w, r.h / 2};
        *b = UiRect{r.x, r.y + r.h / 2, r.w, r.h - r.h / 2};
    }

    // [v3.1 XBRZPERF] the frame's DS pictures into the presenter's array (draw_ds_gl's upload, unchanged); fds_valid_
    void ds_gl_upload(bool ds_visible) {
        if (ds_visible) {
            const session::FrameView fv = session_->frame();
            if (fv.top && fv.bottom) {
                fpres_->upload(fv.top, fv.bottom);
                fds_valid_ = true;
            }
        } else if (fmode_.checking() && fmode_.plan().source != switch_host::fcheck::FrameSource::Benign) {
            // [v3.1 FILTCHK] the check outside a match presents a busy DS picture and uploads it every frame, as a session
            // does: the session's own frame when one exists, the last session's, else the synthetic one
            using switch_host::fcheck::FrameSource;
            const uint32_t *top = nullptr, *bot = nullptr;
            if (fmode_.plan().source == FrameSource::SessionFrame && session_) {
                const session::FrameView fv = session_->frame();
                if (fv.kind == session::FrameView::Kind::CpuPixels) { top = fv.top; bot = fv.bottom; }
            } else if (fmode_.plan().source == FrameSource::LastSession && fcaptured_ok_) {
                top = fcaptured_.data();
                bot = fcaptured_.data() + switch_host::fcheck::kDsPixels;
            }
            if (!top || !bot) {
                if (fbusy_.empty()) {
                    fbusy_.resize(switch_host::fcheck::kBothPixels);
                    switch_host::fcheck::fill_busy_frame(fbusy_.data());
                }
                top = fbusy_.data();
                bot = fbusy_.data() + switch_host::fcheck::kDsPixels;
            }
            fpres_->upload(top, bot);
            fds_valid_ = true;
        } else if (!fds_valid_) {   // "fchkoff": the 3.0 check's pixel-art test picture behind the board
            if (fpattern_.empty()) {
                fpattern_.resize(switch_host::fcheck::kBothPixels);
                switch_host::fcheck::fill_benign_frame(fpattern_.data());
            }
            fpres_->upload(fpattern_.data(), fpattern_.data() + 256u * 192u);
            fds_valid_ = true;
        }
    }

    // [v3.1 XBRZPERF] before the frame's first draw into framebuffer 0: the profiler's frame begins (with the step and the
    // time before the draw as CPU numbers); with sync for the filter on screen (xBRZ by default, [v3.1 CILA2-SW] ruling 146:
    // HQx by default too, "hqx31" = the 3.1 HQx passes; the desktop stays off), the upload and the filter's off-screen passes
    // run now and are flushed (FilterChain::prepare), the clear comes after them. [v3.1 CILA3] Standart sync (ruling 152): Standart on the
    // glstd path has no off-screen pass, so its upload alone runs now and is flushed (gl_standard.h)
    void xbrzperf_before_clear(const UiFrameInput& in, double step_ms, double before_draw_ms) {
        fprep_done_ = false;
        if (fprof_) {
            fprof_->begin_frame();
            fprof_->cpu_add("step", step_ms);
            fprof_->cpu_add("before_draw", before_draw_ms);
        }
        if (!fpres_) return;
        const bool ds_visible = session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu);
        if (!ds_visible && !fmode_.checking()) return;
        const DisplayFilter cur = fmode_.current();
        const bool chain_early = filters_ && ((cur == DisplayFilter::Xbrz && ftune_.sync) || (cur == DisplayFilter::Hqx && ftune_.hqx_sync));
        const bool std_early = cur == DisplayFilter::Standard && fstd_sync_ && fstd_ && fstd_->ready();   // [v3.1 CILA3]
        if (!chain_early && !std_early) return;
        ds_gl_upload(ds_visible);
        if (fprof_) fprof_->mark("upload");
        fprep_done_ = true;
        if (std_early) {   // [v3.1 CILA3]
            fstd_->early_flush();
            if (fprof_) fprof_->cpu_mark("flush");
            return;
        }
        if (!fds_valid_) return;
        UiRect a, b;
        ds_gl_rects(in, &a, &b);
        filters_->prepare(cur, fpres_->own_texture(), a);
    }

    // [v3.1 XBRZPERF] after the swap: the profiler's frame ends under a label that says what was drawn, with which
    // candidates, where and at which clocks (a new label closes the window); its lines once a second
    void xbrzperf_after_swap(const UiFrameInput& in, double now) {
        fprof_->cpu_mark("swap");
        const bool ds_visible = session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu);
        const DisplayFilter cur = fmode_.current();
        auto& ch = switch_host::ClockHold::instance();
        std::string label = to_string(cur);
        if ((cur == DisplayFilter::Xbrz || cur == DisplayFilter::Hqx) && filters_) {
            const present::FilterChain::Ran& ran = filters_->last_ran();
            label += " k" + std::to_string(filters_->last_scale());
            std::string t;
            if (ran.lut) t += " lut";
            if (ran.fused) t += " fuse";
            if (ran.fixed) t += " sync";
            if (ran.prepared) t += "+early";
            label += t.empty() ? " 3.1" : t;
        }
        if (cur == DisplayFilter::Standard && fstd_sync_ && fstd_ && fstd_->ready()) label += " sync+early";   // [v3.1 CILA3]
        label += std::string(fmode_.docked() ? " docked" : " handheld") + " cpu " +
                 std::to_string(ch.is_holding() ? ch.target_hz() / 1000000u : 0u) + " gpu " +
                 (ch.gpu_target_hz() ? switch_host::gpu::mhz(ch.gpu_target_hz()) : std::string("sys")) +
                 (ds_visible ? " match" : (fmode_.checking() ? " check" : " menu"));
        fprof_->end_frame(label);
        // [v3.1 XBRZDEF] while a match is on screen or a filter check runs, the lines wait in memory (no SD card write
        // inside a judged frame); the first menu frame writes them, then its own (its label-change line closes the window)
        std::vector<std::string> lines;
        for (std::string l = fprof_->take_pending(); !l.empty(); l = fprof_->take_pending()) lines.push_back(std::move(l));
        if (std::string l = fprof_->take_line(now); !l.empty()) lines.push_back(std::move(l));
        if (ds_visible || fmode_.checking()) {
            for (std::string& l : lines) {
                if (fprof_held_.size() < kProfHeldMax) fprof_held_.push_back(std::move(l));
                else ++fprof_held_dropped_;
            }
            return;
        }
        if (fprof_held_.empty() && fprof_held_dropped_ == 0 && lines.empty()) return;
        xbrzperf_write_held();
        for (const std::string& l : lines) std::fprintf(stderr, "[blt2][switch]%s\n", l.c_str());
        std::fflush(stderr);
    }

    // [v3.1 XBRZDEF] the profiler lines held during a match, into app20.log (the caller flushes)
    void xbrzperf_write_held() {
        for (const std::string& l : fprof_held_) std::fprintf(stderr, "[blt2][switch]%s\n", l.c_str());
        if (fprof_held_dropped_ > 0) {
            std::fprintf(stderr, "[blt2][switch][xbrzprof] %d more lines of this match not kept (%zu held at most)\n",
                         fprof_held_dropped_, kProfHeldMax);
        }
        fprof_held_.clear();
        fprof_held_dropped_ = 0;
    }

    // [v3.1 PRES34] the present path of a frame now (gl_standard.h present_path), for the log
    const char* present_path_now(bool smoothing) const {
        return switch_host::glstd::present_path(gl_mode(), fmode_.active(), smoothing, fstd_ && fstd_->ready(), fstd_sync_);
    }

    // [v3.1 CILA2-SW] PRES34-LOGSMOOTH: Doku yumuşatma (texture_upscale > 1) flipped while a session runs (Ayarlar from
    // the Tab menu): one [present] line with the new path, as the session start line says it (a rare event: flushed)
    void present_smooth_watch() {
        if (!present_smooth_valid_) return;
        const bool smooth = app_->settings().texture_upscale > 1;
        if (smooth == present_smooth_) return;
        present_smooth_ = smooth;
        std::fprintf(stderr, "[blt2][switch][present] Doku yumuşatma %s during the session: %s mode, path %s (filter %s, "
                     "glstd=%d)\n", smooth ? "on" : "off", switch_host::display::to_string(fmode_.mode()),
                     present_path_now(smooth), to_string(fmode_.active()), fmode_.standard_in_gl() ? 1 : 0);
        std::fflush(stderr);
    }

    // Once per presented frame: the operation mode, the check / watchdog, the deferred mode switch. `local_ms` ([V3U-2]):
    // this frame's own cost, from the loop's start to the end of the swap (the pacer's waits come after it), so a room
    // slowed by another station never turns this console's filter off (present/filter_guard.h).
    void filter_after_present(const UiFrameInput& in, double t_present, double local_ms, double own_ms) {
        switch_host::display::Frame fr;
        fr.now_s = t_present;
        fr.docked = appletGetOperationMode() == AppletOperationMode_Console;
        fr.visible = appletGetFocusState() == AppletFocusState_InFocus;
        fr.session_live = session_live_now(in);
        if (session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu)) {
            fr.session = true;   // [3.7 Y-OYUNFILTRE]
            fr.session_frames = session_->stats().frames;
        }
        fr.local_ms = local_ms;   // [V3U-2] as 3.0 (the filter watchdog is unchanged; the clock ladder has its own sample)
        fr.own_ms = own_ms;       // [v3.1 FILTCHK] the check's log only
        fr.replay_not_1x = replay_not_1x(in);   // [v3.1 FILTCHK2] the watchdog does not judge a replay not at 1x
        {   // [3.5 KUCUK-4, ruling 261] nor any other frame that is not normal play (as the desktop host)
            present::PlayPhase ph;
            ph.round_decided = in.match.ram.valid && in.match.ram.decided;
            ph.round_end_screen = in.match.ok_wait.active;
            ph.fast = in.match.spect.catching_up;
            ph.hidden = !fr.visible;
            fr.not_play = present::not_play_of(ph);
        }
        fmode_.after_present(fr);
    }

    SDL_GLContext gl_ctx_ = nullptr;
    std::unique_ptr<host::GlDsPresenter> fpres_;
    std::unique_ptr<present::FilterChain> filters_;
    std::unique_ptr<switch_host::glstd::StandardDraw> fstd_;   // [v3.1 PRES34] Standart in the GL present mode
    bool fstd_sync_ = false;   // [v3.1 CILA3] "stdsync": its upload before the clear, flushed (gl_standard.h)
    // [v3.1 XBRZPERF] the xBRZ candidates and the pass profiler (test NRO tokens; docs/v31/w1_XBRZPERF.md)
    present::FilterTune ftune_;
    bool fprof_want_ = false, fprof_finish_ = false;
    std::unique_ptr<present::PassProfiler> fprof_;
    // [v3.1 XBRZDEF] the profiler's lines while a match or a check is on (~0.5 KB each, one a second: 1800 = 30 min, ~1 MB)
    static constexpr size_t kProfHeldMax = 1800;
    std::vector<std::string> fprof_held_;
    int fprof_held_dropped_ = 0;
    bool fprep_done_ = false;   // this frame's upload (and off-screen passes) ran before the clear (sync; [v3.1 CILA3] stdsync)
    switch_host::display::FilterState fmode_{*this, *this, present::offered_filters()};
    bool fds_valid_ = false;
    std::vector<uint32_t> fpattern_;
    // [v3.1 FILTCHK] the honest check: busy synthetic picture, the last session's frame (RAM only), its step cost, the load
    std::vector<uint32_t> fbusy_, fcaptured_;
    bool fcaptured_ok_ = false;
    switch_host::fcheck::PlayLoad fplay_;   // [v3.1 FILTCHK2] the 1x play load of this run (RAM only)
    std::unique_ptr<switch_host::fcheck::LoadBurner> fload_;
    bool fchk_load_ = true;
    switch_host::fcheck::BurnKind fchk_burn_ = switch_host::fcheck::BurnKind::Chase;   // [v3.1 FILTCHK2] "fchkmem": Traffic
#endif

    SDL_Window* window_ = nullptr;
#if BLT2_RENDERER_GL
    host::GlDsPresenter* gl_pres_ = nullptr;
    bool gl_es_ = false;
    switch_host::gl::GpuTimer gpu_timer_;
    bool gpu_timer_on_ = false;
    switch_host::gl::UpscaleProbe probe_;   // test NROs only (knobs.up_scale)
    switch_host::gl::GpuTimer probe_timer_;
    bool probe_timer_on_ = false;
#else
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* ds_top_tex_ = nullptr;
    SDL_Texture* ds_bot_tex_ = nullptr;
    bool ds_tex_linear_ = false;
#endif
    swperf::FrameLog perf_;
    uint64_t perf_gen_ = 0;   // GPU timer tags carry the session's generation: a late result never lands in the next one
    // [v3.1 LDN-5] declared before the services that use it: destroyed after them (shutdown() resets it last)
    std::unique_ptr<switch_host::ldn::LdnMode> ldn_;
    std::unique_ptr<app::PlatformServices> platform_;
    std::unique_ptr<app::LobbyClient> lobby_client_;
    std::unique_ptr<app::LobbyService> lobby_;
    std::unique_ptr<app::LanDiscovery> lan_;
    std::unique_ptr<app::RelayChild> relay_;
    std::unique_ptr<switch_host::ldn::LdnUi> ldn_ui_;   // [v3.1 LDN-7] the selector (null without ldn_)
    std::unique_ptr<app::AppMachine> app_;
    std::unique_ptr<session::EngineSession> session_;
    std::vector<OpenController> pads_;
    int pad_resync_tick_ = 0;
    switch_host::small::PadOpenRetry pad_open_retry_;   // [3.5 W9 V3]
    switch_host::swparty::NpadWatch npad_watch_;   // [v3.1 SWPARTY] [swparty][npad] and C3b's merge
    int pump_blocked_n_ = 0;                       // [v3.1 SWPARTY] [swparty][pump] lines so far (CILA2-SW: controller screens)
    bool p1_only_logged_ = false;                  // [v3.1 SWPARTY] [swparty][menu]
    std::vector<UiAction> pending_actions_;
    UiSfxEvent sfx_ev_[4]{};          // [B1] this frame's menu sound events
    sfx::MenuSfxDevice sfx_dev_;      // [B1] the menu sounds' own output outside a session
    switch_host::small::SfxReopen sfx_reopen_;   // [B1] / [3.5 B1-1] the retries of a failed open: 0.5, 1, 2, then 5 s
    UiFrameInput last_in_;
    AppState prev_state_ = AppState::Home;
    bool sleep_room_held_ = false;   // [v3.1 SWSLEEP] the room holds auto-sleep off (sleep_room_watch)
    SwkbdPendingRequest swkbd_req_{};
    switch_host::KbdOpen kbd_open_;   // [3.7 X-KONSOL H-024]
    switch_host::KbdHold kbd_hold_;
    // Switch B2: the inline keyboard (rooms), its field and the request kept for the full-screen fallback
    static constexpr double kInlineAppearTimeoutS = 4.0;
    switch_host::InlineKeyboard inline_kbd_;
    bool inline_active_ = false;
    ImGuiID inline_field_ = 0;
    SwkbdPendingRequest inline_req_{};
    bool force_full_kbd_ = false;
    std::string ready_restore_room_;   // auto-unready: the room whose ready mark is to be restored
    double ready_restore_until_s_ = 0.0;
    // Switch B2 K1 pause watch
    const char* k1_pause_cause_ = nullptr;
    bool k1_cause_was_keyboard_ = false;   // [v3-switch-voice] the next gap is a full-screen keyboard's, not a suspension
    double k1_construct_s_ = 0.0;   // KS-BOOT: start_session time in the frame the next gap covers
    double k1_watch_until_s_ = 0.0;
    double k1_resumed_at_s_ = 0.0;
    switch_host::spect::BufferGuard spect_guard_;   // [3.5 SEY-10]
    double spect_guard_t_ = 0, spect_log_t_ = 0;
    size_t spect_heap_peak_ = 0;
    bool session_parent_ = false;   // [v3 T1] the running session is a room's parent (SessionKind::RoomHost)
    std::string k1_last_relay_;
    AppletHookCookie applet_cookie_{};
    bool applet_hooked_ = false;
    uint64_t frame_no_ = 0;
    double last_time_s_ = 0.0;
    InputDevice last_device_ = InputDevice::Pad;
    bool chord_held_ = false;
    float chord_hold_sec_ = 0.0f;
    switch_host::small::ChordWhere chord_origin_ = switch_host::small::ChordWhere::Other;   // [3.5 W9 V2] where the hold started
    bool chord_fired_ = false;
    bool sonan_hide_pulse_ = false;   // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's pad button seen: hide / show for one frame
    bool matris_pulse_ = false;       // [3.5 KUCUK-2] L3 seen: "Patlatma skorları" for one frame
    bool quit_chord_pulse_ = false;   // SW-A2: the Ana ekran hold fired; sent to the UI in the next frame input
    ui::QuitCardInfo quit_seen_;      // [W1-QUIT] SW-QUIT-CANCEL: the quit card as the last frame left it (the log below)
    // [v3.1 CILA2-SW] LOG-1: the last printed clock line's (MHz, ladder, filter); a change of any of them prints the line
    bool clk_line_valid_ = false;
    int clk_line_ladder_ = 0;   // 0 off, 1 on, 2 at its top step (1785, nothing above)
    DisplayFilter clk_line_filter_ = DisplayFilter::Standard;
    // [v3.1 CILA2-SW] PRES34-LOGSMOOTH: Doku yumuşatma (texture_upscale > 1) as the session last logged it
    bool present_smooth_valid_ = false;
    bool present_smooth_ = false;
    // [v3.1 CILA2-SW] SW12-T3 / REC-AUTO RV-3: one stderr flush this long after the boot ends (the walk's last lines)
    static constexpr double kWalkFlushAfterBootS = 6.0;
    double walk_flush_at_s_ = 0.0;
    // [v3.1 SW-1200] the clock and 2D worker knobs (sw1200_policy.h), this session's workers and the 1224 MHz fallback
    switch_host::sw1200::ClockKnob clock_knob_ = switch_host::sw1200::ClockKnob::Auto;
    int t2d_token_ = switch_host::sw1200::kNoToken;
    int session_workers_ = 0;
    switch_host::sw1200::ClockGovernor governor_;
    uint64_t save_marks_ = ~uint64_t(0);   // GOV-2: blt2_save_writes + blt2_save_errors at the last governor sample
    // [3.5 CILA-SWPERF] the perf CSV's once-a-second numbers (sw2d_perf.h und / tmr_pm / rd_cpu_mhz / rd_gpu_mhz), reset per session
    int32_t rec_und_ = -1, rec_tmr_pm_ = -1;
    uint16_t rec_rd_cpu_mhz_ = 0, rec_rd_gpu_mhz_ = 0;
    uint32_t clk_min_hz_ = 0, clk_max_hz_ = 0, clk_samples_ = 0, clk_tick_ = 0;   // perf knob: the clock read in a session
    // [v3.1 GPU] the GPU boost knob, the deferred note of the system's clocks, the session's boost time / GPU reads / battery
    switch_host::gpu::Knob gpu_knob_ = switch_host::gpu::Knob::Off;
    bool gpu_dock921_ = false;   // [v3.1 XBRZPERF] "gpu921dock": docked HQx / xBRZ at 921.6 MHz (test only)
    bool gpu_note_docked_ = false;
    double gpu_note_at_ = 0.0;
    const char* gpu_note_why_ = "";
    double sess_t0_ = 0.0, sess_gpu_s_ = 0.0;
    int sess_batt0_ = -1;
    uint32_t sess_gpu_max_mhz_ = 0;
    uint32_t gpu_min_hz_ = 0, gpu_max_hz_ = 0, gpu_samples_ = 0, gpu_tick_ = 0;
    bool touch_down_ = false;
    int touch_last_x_ = 128;
    int touch_last_y_ = 288;
    switch_host::stylus_cursor::Style cursor_style_ = switch_host::stylus_cursor::Style::Classic;   // [SW30-CUR]
    stylus::State stylus_;   // KS-ZR: the right-stick stylus point, the ZR touch and the cursor's idle time
    bool quit_ = false;
    switch_host::SwitchVoiceHost voice_;   // [v3-switch-voice] ruling 71
    // [v3.1 SWBOOT] (swboot.h) the knob, the ROM cache (its device in use), the construct's numbers, the boot meter
    bool swboot_ = true;
    bool swboot_rom_ = true;
    bool skip2d_ = true;   // [CORE-35 SWBOOT-1]
    switch_host::swboot::RomCache& rom_cache_ = switch_host::swboot::RomCache::process();
    bool rom_fill_logged_ = false;
    std::string last_rom_path_;
    switch_host::swboot::ConstructTimes ct_;
    switch_host::zero_alloc::Stats ct_zero_;
    bool ct_rom_cached_ = false;
    uint64_t ct_rom_size_ = 0;
    int session_no_ = 0;
    switch_host::swboot::BootMeter boot_;
};

} // namespace

int main(int argc, char* argv[]) {
    // SW-2D S3 test knobs from the NRO file name (hbloader passes its path as argv[0]); none in a normal install
    const char* nro_path = argc > 0 ? argv[0] : nullptr;
    HostTestKnobs knobs;
    knobs.perf = swperf::name_has_token(nro_path, "perf");
    knobs.up_scale = swperf::name_has_token(nro_path, "up3x") ? 3 : (swperf::name_has_token(nro_path, "up2x") ? 2 : 0);
    knobs.up_taps = swperf::name_has_token(nro_path, "xbrz") ? 25 : 9;
    knobs.cursor_style = switch_host::stylus_cursor::style_from_tokens(   // [SW30-CUR]
        swperf::name_has_token(nro_path, "cur1"), swperf::name_has_token(nro_path, "cur2"), swperf::name_has_token(nro_path, "cur3"),
        swperf::name_has_token(nro_path, "curclassic"));
    knobs.kbd_full = swperf::name_has_token(nro_path, "kbdfull");   // Switch B2: the keyboard fallback on purpose
    knobs.fchk_off = switch_host::fcheck::check_load_off_token(nro_path);   // [v3.1 FILTCHK]
    knobs.fchk_mem = switch_host::fcheck::burn_traffic_token(nro_path);     // [v3.1 FILTCHK2]
    knobs.no_lock_exit = swperf::name_has_token(nro_path, "nolockexit");   // KS-T9: the 2.2 exit behaviour (A/B, way back)
    // [v3 T1] ruling 69 hosting knobs (F3 ON since stage 4, F4 ON since stage 5 / C3); the "no" token wins (the way
    // back, hosting_knobs.h; both lines are what tests/test_hosting_knobs.cpp checks)
    knobs.inet_host = switch_host::hosting_knob(BLT2_SWITCH_INET_HOST != 0, nro_path, "inethost", "noinethost");
    knobs.lan_host = switch_host::hosting_knob(BLT2_SWITCH_LAN_HOST != 0, nro_path, "lanhost", "nolanhost");
    // [v3.1 SWPARTY] ruling 73: on by default since ruling 153; "noswparty" wins (the way back), "swparty" is still
    // accepted (tests/test_swparty.cpp)
    knobs.online_party = switch_host::swparty::online_party_knob(BLT2_SWITCH_ONLINE_PARTY != 0, nro_path);
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL
    // [v3.1 PRES34] "glstd": Standart through the GL present mode, "noglstd" wins (tests/test_gl_standard.cpp)
    knobs.gl_std = switch_host::glstd::knob(BLT2_SWITCH_GL_STANDARD != 0, nro_path);
    knobs.std_sync = switch_host::glstd::sync_knob(knobs.gl_std, nro_path);   // [v3.1 CILA3]
#endif
    // [3.5 CILA-SWPERF REL30-SPIKE] the spike is linked only with CMake BLT2_SWITCH_LANSRV_SPIKE=ON (default OFF: the token is ignored)
    knobs.lansrv_spike = BLT2_SWITCH_LANSRV_SPIKE != 0 && swperf::name_has_token(nro_path, "lansrvspike");
    knobs.lansrv_nosusp = knobs.lansrv_spike && swperf::name_has_token(nro_path, "lansrvnosusp");
    knobs.lanhost_ip = knobs.lan_host && swperf::name_has_token(nro_path, "lanhostip");          // [v3 lanhost]
    knobs.lanhost_nosusp = knobs.lan_host && swperf::name_has_token(nro_path, "lanhostnosusp");  // [v3 lanhost]
    // [v3.1 LDN-7] the Wi-Fi | Kablosuz selector: CMake BLT2_SWITCH_LDN, "ldnlan" (LDN-5's test token) turns it on and starts
    // it on Kablosuz, "noldn" wins (the way back: LAN'da Oyna exactly as in 3.0, ldn:u never opened)
    knobs.ldn_ui = switch_host::hosting_knob(BLT2_SWITCH_LDN != 0, nro_path, "ldnlan", "noldn");
    knobs.ldn_lan = knobs.ldn_ui && swperf::name_has_token(nro_path, "ldnlan");   // [v3.1 LDN-5] Kablosuz first
    // [v3-switch-voice] voice chat test tokens (docs/V3_SWITCH_VOICE.md): no engine / a test tone instead of the
    // microphone / the engine's loopback with test bursts (single player hears itself through the game's audio)
    knobs.voice.novoice = swperf::name_has_token(nro_path, "novoice");
    knobs.voice.tone = swperf::name_has_token(nro_path, "voicetone");
    knobs.voice.loop = swperf::name_has_token(nro_path, "voiceloop");
    // [v3.1 VOICE8] "voice4" (wins: the way back) / "voice7" (a no-op since ruling 153's default 7): the decode cap and
    // the cap of a room this Switch hosts
    knobs.voice.talkers = switch_host::voice_talkers_knob([&](const char* t) { return swperf::name_has_token(nro_path, t); });
    knobs.clock = blt2::switch_host::sw1200::clock_knob(nro_path);   // [v3.1 SW-1200] clk1224 / clk1428 / clk1785 (wins)
    knobs.t2d = blt2::switch_host::sw1200::workers_token(nro_path);  // [v3.1 SW-1200] t2d0 / t2d1 / t2d2 / t2dinline
    knobs.gpu = blt2::switch_host::gpu::knob(BLT2_SWITCH_GPU_BOOST != 0, nro_path);   // [v3.1 GPU] gpu768 / gpu921 / nogpu
    // [v3.1 XBRZPERF] test only: the docked GPU boost, the pass profiler and the xBRZ candidates
    knobs.gpu_dock921 = blt2::switch_host::gpu::dock_boost(nro_path);
    knobs.xbrz_prof = swperf::name_has_token(nro_path, "xbrzprof");
    knobs.prof_finish = swperf::name_has_token(nro_path, "proffin");
    knobs.xtune = blt2::switch_host::xbrz_tune::from_nro(nro_path);   // [v3.1 XBRZDEF] (tests/test_xbrz_tune.cpp)
    knobs.swboot = !swperf::name_has_token(nro_path, "noswboot");      // [v3.1 SWBOOT]
    knobs.skip2d = !swperf::name_has_token(nro_path, "noskip2d");      // [CORE-35 SWBOOT-1]
    knobs.ctrl_block = swperf::name_has_token(nro_path, "ctrlblock");  // [3.7 X-KONSOL H-118]
    // [3.7 X-60HZ2] "xdlock": single player and Parti Modu follow the display (off without the word until a console has shown that it is never
    // worse: trial T-96); "xdwatch": only counts repeats and skips, for the A/B (session/xd_lock.h)
    if (swperf::name_has_token(nro_path, "xdlock")) ::setenv("BLT2_XD_LOCK", "1", 1);
    else if (swperf::name_has_token(nro_path, "xdwatch")) ::setenv("BLT2_XD_LOCK", "watch", 1);
    // [v3.1 SWBOOT-C1] "walk10": the session's 1.0 auto walk (REC-AUTO's: 1.0's menu frames, the boot fast-forward to frame
    // 2320) instead of C1 (session/auto_walk.h, read by the session at every match start; the console A/B, the way back)
    const bool walk10 = swperf::name_has_token(nro_path, "walk10");
    if (walk10) ::setenv("BLT2_WALK_C1", "0", 1);
    // [v3.1 SWBOOT-C2] "noc2": C1 alone (the title and Battle Mode on 1.0's frames 1200-1561) instead of C1+C2 (the boot
    // screens by the game's fades); the console A/B. walk10 wins (it has no C2).
    const bool noc2 = swperf::name_has_token(nro_path, "noc2");
    if (noc2) ::setenv("BLT2_WALK_C2", "0", 1);
    if (knobs.up_scale != 0) {
        knobs.perf = true;   // the probe is measured through the perf log
    }
    {   // [B12] Son An tuning tokens (TEST NROs only, docs/v31/w1_SONAN.md). [3.5 SONAN-35, ruling 161] Son An is on by default
        // on every platform (no token needed; Ayarlar "Son An" turns it off); "sonan" sets BLT2_SONAN=1 (the default anyway),
        // "sonan20" / "sonan15" lower the record rate (default 30 frames/s), "sonan96" / "sonan64" the tile, "sonanpal8" /
        // "sonanrgba" the ring format (default rgb565).
        static const char* const kSonan[][3] = {{"sonan", nullptr, nullptr},
                                                {"sonan20", "BLT2_SONAN_FPS", "20"}, {"sonan15", "BLT2_SONAN_FPS", "15"},
                                                {"sonan96", "BLT2_SONAN_TILE", "96"}, {"sonan64", "BLT2_SONAN_TILE", "64"},
                                                {"sonanpal8", "BLT2_SONAN_FMT", "pal8"}, {"sonanrgba", "BLT2_SONAN_FMT", "rgba"}};
        for (const auto& t : kSonan) {
            if (!swperf::name_has_token(nro_path, t[0])) continue;
            ::setenv("BLT2_SONAN", "1", 1);
            if (t[1] != nullptr) ::setenv(t[1], t[2], 1);
        }
    }
#if BLT2_RENDERER_GL
    // "gles": skip the desktop OpenGL 3.3 core context and take OpenGL ES 3.2 (the fallback path, tested on purpose)
    const auto gl_profile = swperf::name_has_token(nro_path, "gles") ? blt2::switch_host::gl::Profile::Es
                                                                   : blt2::switch_host::gl::Profile::Auto;
#endif

    // G06 fix F4: SIGABRT, std::terminate and the abort/_exit link wraps end the process (crash_exit.h); [V3-SWFILTER] each
    // record names this build (the Switch build identity), so its caller / pc offsets go with the right debug ELF
    blt2::switch_host::crash::install(BLT2_SWITCH_BUILD_IDENTITY);
    ensure_switch_dirs();

    // Deliverable 1: Refuse Applet mode with a clear bilingual TR/EN screen.
    if (!check_application_mode_or_refuse()) {
        return 0;
    }

    // Redirect stderr to <data dir>/app20.log for diagnostic capture,
    // and print the static & room identity lines immediately.
    // [v3.1 CILA2-SW] SW12-T3: the previous run's log is kept as app20.prev.log (one generation; FAT32 renames only onto a
    // free name). stderr stays fully buffered (an SD write per line would stall the loop): it is flushed at rare events
    // only (session start / end, the end of the auto walk, focus changes, a pause (HOME / sleep), the exit paths).
    const int prev_rm = std::remove(BLT2_SW_DATA_DIR "/app20.prev.log");
    const int prev_mv = std::rename(BLT2_SW_DATA_DIR "/app20.log", BLT2_SW_DATA_DIR "/app20.prev.log");
    FILE* log_fp = std::freopen(BLT2_SW_DATA_DIR "/app20.log", "w", stderr);
    (void)log_fp;
    {
        std::fprintf(stderr, "[blt2][switch] log: the previous run's app20.log %s (one generation)\n",
                     prev_mv == 0 ? "is now app20.prev.log"
                     : prev_rm == 0 ? "could not be renamed (app20.prev.log was removed)"
                                    : "was not there (or could not be renamed): no app20.prev.log");
        // [v3.1 CILA2-SW] W12 W5: the one identity probe of the boot (SwitchHostApp reuses it, g_boot_identity)
        const double t_probe0 = mono_now_s();
        g_boot_identity.ok = blt2::session::probe_identity(&g_boot_identity.p, &g_boot_identity.err);
        g_boot_identity.ms = (mono_now_s() - t_probe0) * 1e3;
        g_boot_identity.probed = true;
        const blt2::session::IdentityProbe& boot_ip = g_boot_identity.p;
        if (g_boot_identity.ok) {
            std::fprintf(stderr,
                         "[blt2][switch] identity=%s static=%s jit_avail=%d room_jit=%d\n%s",
                         boot_ip.id.c_str(),
                         boot_ip.static_id.c_str(),
                         boot_ip.jit_available ? 1 : 0,
                         boot_ip.room_jit ? 1 : 0,
                         boot_ip.text.c_str());
        } else {
            std::fprintf(stderr, "[blt2][switch] probe_identity error: %s\n", g_boot_identity.err.c_str());
        }
        std::fprintf(stderr, "[blt2][switch] identity probed once at boot in %.1f ms (W12 W5: the app's identity and the "
                     "replays' static reuse it; 3.1 before this probed it three times at boot)\n", g_boot_identity.ms);
        std::fprintf(stderr, "[blt2][switch] room class: %s; Switch build identity %s (%d files)\n", BLT2_SWITCH_ROOM_CLASS,
                     BLT2_SWITCH_BUILD_IDENTITY, BLT2_SWITCH_BUILD_FILES);
        // [v3.1 CILA2-SW] SWF-3: the product name and the version Gelişmiş shows (app::AppConfig::version), not "BLT2 2.2"
        std::fprintf(stderr,
                     "[blt2][switch] %s %s Switch: compile flavour %s; crash paths (cpu exception, abort, "
                     "SIGABRT, terminate, _exit with a session) -> " BLT2_SW_DATA_DIR "/crash.log + svcExitProcess\n",
                     blt2::app::kAppTitle, blt2::app::AppConfig{}.version.c_str(), BLT2_SWITCH_FLAVOUR);
        std::fprintf(stderr, "[blt2][switch] DS renderer %s%s; nro=%s; test knobs: perf=%d up=%dx/%d taps clock=%s t2d=%d "
                     "kbdfull=%d nolockexit=%d%s\n",
                     BLT2_SWITCH_RENDERER, BLT2_SWITCH_SESSION_STUB ? " (STUB SESSION: cloud link check, no emulator)" : "",
                     nro_path ? nro_path : "?", knobs.perf ? 1 : 0, knobs.up_scale, knobs.up_taps,
                     blt2::switch_host::sw1200::to_string(knobs.clock), knobs.t2d,
                     knobs.kbd_full ? 1 : 0, knobs.no_lock_exit ? 1 : 0,
                     (knobs.up_scale != 0 && std::strcmp(BLT2_SWITCH_RENDERER, "gl") != 0) ? " (the probe needs a gl build: ignored)" : "");
        // [v3 T1] ruling 69 hosting knobs
        std::fprintf(stderr, "[blt2][switch] hosting: inethost=%d (build default %d) lanhost=%d (build default %d) "
                     "lansrvspike=%d lansrvnosusp=%d\n", knobs.inet_host ? 1 : 0, BLT2_SWITCH_INET_HOST,
                     knobs.lan_host ? 1 : 0, BLT2_SWITCH_LAN_HOST, knobs.lansrv_spike ? 1 : 0, knobs.lansrv_nosusp ? 1 : 0);
        // [v3.1 SWPARTY] ruling 73: the package check greps "online_party=1" (plan P-2); default 1 since ruling 153
        std::fprintf(stderr, "[blt2][switch] online party: online_party=%d (build default %d, ruling 153; NRO tokens "
                     "noswparty = the way back, swparty accepted)\n", knobs.online_party ? 1 : 0, BLT2_SWITCH_ONLINE_PARTY);
        std::fprintf(stderr, "[blt2][switch] voice chat: build %d, tokens novoice=%d voicetone=%d voiceloop=%d talkers=%d "
                     "(voice4 = the way back, voice7 accepted; build default %d, ruling 153)\n", BLT2_SWITCH_VOICE_IN_APP,
                     knobs.voice.novoice ? 1 : 0, knobs.voice.tone ? 1 : 0, knobs.voice.loop ? 1 : 0, knobs.voice.talkers,
                     BLT2_SWITCH_VOICE_TALKERS);
        // [v3.1 GPU] the package check can grep "gpu boost knob: off"
        std::fprintf(stderr, "[blt2][switch][gpu] gpu boost knob: %s (build default BLT2_SWITCH_GPU_BOOST=%d; NRO tokens gpu768, "
                     "gpu921 = test only, nogpu wins): %s\n", blt2::switch_host::gpu::to_string(knobs.gpu), BLT2_SWITCH_GPU_BOOST,
                     knobs.gpu == blt2::switch_host::gpu::Knob::Off
                         ? "the system's GPU clock everywhere (3.1 behaviour)"
                         : (std::string("HQx / xBRZ in game and in their check, handheld, at ") +
                            blt2::switch_host::gpu::mhz(blt2::switch_host::gpu::knob_hz(knobs.gpu)) +
                            " MHz; everything else and docked at the system's GPU clock").c_str());
        std::fprintf(stderr, "[blt2][switch][swboot] match start: %s (NRO token noswboot turns the ROM cache and the boot "
                     "draw throttle off; the construct and boot lines are logged either way)\n",
                     knobs.swboot ? "ROM cache + boot draw throttle on" : "noswboot: the 3.1 path (ROM read by each session)");
        std::fprintf(stderr, "[blt2][switch][swboot] boot 2D pictures: %s (CORE-35 SWBOOT-1; NRO token noskip2d = drawn as "
                     "in 3.1)\n", (knobs.swboot && knobs.skip2d) ? "skipped while the session boots" : "drawn");
        std::fprintf(stderr, "[blt2][switch][walk] auto walk: %s (NRO tokens walk10 = the 1.0 walk, noc2 = C1 alone)\n",
                     walk10 ? "walk10: the 1.0 walk (menu frames 2140-2290, fast-forward to frame 2320)"
                     : noc2 ? "noc2: C1 (the title and Battle Mode on 1.0's frames 1200-1561, the battle menus by the game's "
                              "state, the fast-forward until the WM session starts)"
                            : "C1+C2 (the opening animation, the title, Select Mode and the battle menus by the game's state, "
                              "the fast-forward until the WM session starts)");
        std::fprintf(stderr, "[blt2][switch][ldn] wireless selector: can_wireless=%d (build default BLT2_SWITCH_LDN=%d; NRO "
                     "tokens ldnlan = on and Kablosuz first, noldn = off) ldnlan=%d: %s\n", knobs.ldn_ui ? 1 : 0,
                     BLT2_SWITCH_LDN, knobs.ldn_lan ? 1 : 0,
                     !knobs.ldn_ui ? "LAN'da Oyna uses the Wi-Fi LAN only (no selector; ldn:u is never opened)"
                     : knobs.ldn_lan ? "LAN'da Oyna shows Wi-Fi | Kablosuz and starts on Kablosuz (Nintendo local wireless, LDN)"
                                     : "LAN'da Oyna shows Wi-Fi | Kablosuz and starts on Wi-Fi (ldn:u opens only on Kablosuz)");
        if (knobs.lan_host) {   // [v3 lanhost]
            std::fprintf(stderr, "[blt2][switch] lanhost: the Switch hosts LAN rooms (ruling 69 F4: the in-process server "
                         "app20/lansrv, lan_host_switch.h); lanhostip=%d lanhostnosusp=%d\n", knobs.lanhost_ip ? 1 : 0,
                         knobs.lanhost_nosusp ? 1 : 0);
        }
    }

    // KS-T9 (exit_lock.h): lock exit, so HOME -> X, a power-off or another title arrives as an exit request and the
    // session ends cleanly (no "beklenmedik şekilde kapandı" card on the next launch). Application mode is checked above.
    // The guard's destructor unlocks on every return below; the end of main unlocks explicitly before the exit path.
    exit_lock::Ops exit_ops;
    exit_ops.lock = []() -> uint32_t { return appletLockExit(); };
    exit_ops.unlock = []() -> uint32_t { return appletUnlockExit(); };
    exit_lock::Guard exit_guard(!knobs.no_lock_exit, exit_ops);
    if (exit_guard.held()) {
        std::fprintf(stderr, "[blt2][switch] exit locked: HOME -> X ends the session cleanly (exit request, then exit "
                     "through am)\n");
    } else {
        std::fprintf(stderr, "[blt2][switch] exit NOT locked (%s): HOME -> X ends the process without running the app, "
                     "a session marker stays (2.2 behaviour)\n",
                     exit_guard.tried() ? "appletLockExit failed" : "NRO token nolockexit");
        if (exit_guard.tried()) {
            std::fprintf(stderr, "[blt2][switch] appletLockExit rc=0x%x\n", static_cast<unsigned>(exit_guard.lock_rc()));
        }
    }
    std::fflush(stderr);

    const Result romfs_rc = romfsInit();
    const bool romfs_ok = R_SUCCEEDED(romfs_rc);
    const Result pl_rc = plInitialize(PlServiceType_User);
    const bool pl_ok = R_SUCCEEDED(pl_rc);
    // [v3 T1] the F4 S0 spike asks for more BSD sessions (8, 6, 4, then the default) and records each answer
    // [v3-switch-voice] 8 BSD sessions where voice runs (the default 3: the relay thread, the lobby worker and the voice
    // engine's socket would each hold one in a blocking call, a 4th waits; plan finding V-S3), the same 8 / 6 / 4 / default
    // order as the F4 spike's probe
    // [C3 fix] (socket_pool.h, docs/V3_LANHOST.md §11): the socket buffer pool doubles (sb_efficiency 8, libnx's buffer
    // sizes otherwise). On libnx's pool the relay socket's 1 MiB + 1 MiB (wm_net.cpp) left no room for a TCP socket once
    // a hosted match linked: every lobby poll failed and the session ended after 8 (console C3). Each session count is
    // tried with the larger pool first, then with libnx's (the pre-fix config), then the default as before.
    namespace sp = blt2::switch_host::socket_pool;
    const SocketInitConfig nx_dflt = *socketGetDefaultInitConfig();
    auto to_pool = [](const SocketInitConfig& c) {
        sp::Config p;
        p.tcp_tx = c.tcp_tx_buf_size;
        p.tcp_rx = c.tcp_rx_buf_size;
        p.tcp_tx_max = c.tcp_tx_buf_max_size;
        p.tcp_rx_max = c.tcp_rx_buf_max_size;
        p.udp_tx = c.udp_tx_buf_size;
        p.udp_rx = c.udp_rx_buf_size;
        p.sb_efficiency = c.sb_efficiency;
        p.sessions = c.num_bsd_sessions;
        return p;
    };
    if (!sp::same_buffers(to_pool(nx_dflt), sp::libnx_default()) ||
        nx_dflt.sb_efficiency != sp::libnx_default().sb_efficiency) {
        std::fprintf(stderr, "[blt2][switch] socket pool: libnx's default config differs from socket_pool.h's copy (%s): "
                     "the C3 pool model is off for this libnx\n", sp::describe(to_pool(nx_dflt)).c_str());
    }
    // libnx's buffers (whatever this libnx's are), the attempt's sb_efficiency and session count
    auto try_pool = [&](const sp::Config& want, const char* tag) {
        SocketInitConfig sc = nx_dflt;
        sc.sb_efficiency = want.sb_efficiency;
        sc.num_bsd_sessions = want.sessions;
        const Result rc = socketInitialize(&sc);
        std::fprintf(stderr, "[blt2][switch]%s socketInitialize with %u BSD sessions, socket %s: rc=0x%x\n", tag,
                     unsigned(want.sessions), sp::describe(to_pool(sc)).c_str(), static_cast<unsigned>(rc));
        return rc;
    };
    sp::Config sock_pool = to_pool(nx_dflt);   // what the process got (the probe's log line)
    Result sock_rc = 0;
    if (knobs.lansrv_spike) {
        sock_rc = static_cast<Result>(blt2::switch_host::lansrv_spike::socket_init_probe());
    } else if ((BLT2_SWITCH_VOICE_IN_APP && !knobs.voice.novoice) || knobs.lan_host) {   // [v3 lanhost] the LAN server too
        const u32 dflt = nx_dflt.num_bsd_sessions;
        bool got = false;
        for (const sp::Config& want : sp::init_attempts({8u, 6u, 4u})) {
            sock_rc = try_pool(want, "[voice]");
            if (R_SUCCEEDED(sock_rc)) {
                sock_pool = want;
                got = true;
                break;
            }
        }
        if (!got) {
            sock_rc = socketInitializeDefault();
            std::fprintf(stderr, "[blt2][switch][voice] socketInitializeDefault (%u BSD sessions): rc=0x%x\n", dflt,
                         static_cast<unsigned>(sock_rc));
        }
    } else {
        sock_rc = try_pool(sp::app_config(nx_dflt.num_bsd_sessions), "");
        if (R_SUCCEEDED(sock_rc)) {
            sock_pool = sp::app_config(nx_dflt.num_bsd_sessions);
        } else {
            sock_rc = socketInitializeDefault();
        }
    }
    const bool sock_ok = R_SUCCEEDED(sock_rc);
    if (sock_ok && !knobs.lansrv_spike) {
        if (sock_pool.sb_efficiency != sp::kAppEfficiency) {
            std::fprintf(stderr, "[blt2][switch] socket pool: the larger pool was refused; libnx's pool runs (the C3 "
                         "condition: a hosted match may lose its lobby once the relay links)\n");
        }
        if (knobs.lan_host) {   // measured before any other socket exists (socket_pool.h)
            std::fprintf(stderr, "[blt2][switch][lanhost] %s\n",
                         sp::describe(sp::probe(32), sock_pool).c_str());
        }
        std::fflush(stderr);
    }
    if (knobs.lansrv_spike && sock_ok) {
        blt2::switch_host::lansrv_spike::Config sc;
        sc.out_path = "sdmc:/switch/blt2_20/lansrv_spike.txt";   // the console session's pick-up folder (docs/V3_T1.md)
        sc.discovery_port = blt2::app::kDefaultLobbyPort;
        sc.listen_secs = 600;
        sc.no_suspend = knobs.lansrv_nosusp;
        sc.build_note = std::string(BLT2_SW_APP_NAME) + ", nro " + (nro_path ? nro_path : "?") + ", " + BLT2_SWITCH_ROOM_CLASS;
        blt2::switch_host::lansrv_spike::start(sc);
        std::fprintf(stderr, "[blt2][switch] lansrv_spike started: UDP+TCP 0.0.0.0:%d for %d s, results in %s\n",
                     sc.discovery_port, sc.listen_secs, sc.out_path.c_str());
        std::fflush(stderr);
    }

    // Deliverable 1: Switch data directory is sdmc:/switch/blt2_20 ([v3 polish 1] v3: sdmc:/switch/octoblast; [v3 r-host]
    // the v3 TEST NRO: sdmc:/switch/octoblast_test).
    ::setenv("BLT2_CONFIG_DIR", kSwitchDataDir, 1);

    const std::string rom_path = find_switch_rom_path();
    ::setenv("BLT2_ROM_PATH", rom_path.c_str(), 1);
    std::fprintf(stderr, "[blt2][switch] rom_path=%s config_dir=%s\n",
                 rom_path.c_str(), kSwitchDataDir);
    std::fflush(stderr);

    // Deliverable 3: Initialize 1785 MHz clock hold module & exit hooks.
    blt2::switch_host::ClockHold::instance().init();

    // Initialize SDL2 with positional Switch button labels (B=East=Switch A, A=South=Switch B).
    SDL_SetMainReady();
    blt2::session::sdl_hints_before_init();
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_JOYSTICK |
                 SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "[blt2][switch] SDL_Init failed: %s\n", SDL_GetError());
        blt2::switch_host::ClockHold::instance().shutdown();
        if (sock_ok) socketExit();
        if (pl_ok) plExit();
        if (romfs_ok) romfsExit();
        return 1;
    }

#if BLT2_RENDERER_GL
    // SW-2D S2: one OpenGL window and context for the core's GL 2D renderer, the DS presenter and ImGui, current on this
    // thread (which also runs the session) for the whole run; never recreated on HOME / applet / focus changes
    SDL_Window* window = nullptr;
    SDL_GLContext gl_ctx = nullptr;
    blt2::switch_host::gl::ContextInfo gl_info;
    std::string gl_err;
    if (!blt2::switch_host::gl::open_window(BLT2_SW_APP_NAME, kWindowWidth, kWindowHeight, SDL_WINDOW_SHOWN, gl_profile,
                                            &window, &gl_ctx, &gl_info, &gl_err)) {
        std::fprintf(stderr, "[blt2][switch][gl] %s\n", gl_err.c_str());
        SDL_Quit();
        blt2::switch_host::ClockHold::instance().shutdown();
        if (sock_ok) socketExit();
        if (pl_ok) plExit();
        if (romfs_ok) romfsExit();
        return 1;
    }
    std::fprintf(stderr, "[blt2][switch][gl] GL_VERSION=%s | GL_RENDERER=%s | GL_VENDOR=%s | GLSL=%s | %s; window+context "
                 "%.1f ms\n", gl_info.version.c_str(), gl_info.renderer.c_str(), gl_info.vendor.c_str(),
                 gl_info.glsl.c_str(), gl_info.es ? "OpenGL ES" : "desktop OpenGL core", gl_info.create_ms);
    std::fflush(stderr);
#else
    SDL_Window* window = SDL_CreateWindow(
        BLT2_SW_APP_NAME,
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        kWindowWidth,
        kWindowHeight,
        SDL_WINDOW_SHOWN);
    if (!window) {
        std::fprintf(stderr, "[blt2][switch] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        blt2::switch_host::ClockHold::instance().shutdown();
        if (sock_ok) socketExit();
        if (pl_ok) plExit();
        if (romfs_ok) romfsExit();
        return 1;
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    }
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        std::fprintf(stderr, "[blt2][switch] SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        blt2::switch_host::ClockHold::instance().shutdown();
        if (sock_ok) socketExit();
        if (pl_ok) plExit();
        if (romfs_ok) romfsExit();
        return 1;
    }
#endif

    blt2::ui::InitInfo ui_info;
    ui_info.assets_dir = "romfs:";
    ui_info.dpi_scale = 1.0f;
    ui_info.platform.kind = blt2::PlatformKind::Switch;
    ui_info.platform.is_switch = true;
    ui_info.platform.can_host_lan = false;
    ui_info.platform.can_host_internet = knobs.inet_host;   // [v3 T1] ruling 69 F3 (the snapshot says the same per frame)
    ui_info.platform.online_party = knobs.online_party;     // [v3.1 SWPARTY] ruling 73 (the snapshot says the same per frame)
    ui_info.platform.can_open_folder = false;
    ui_info.platform.can_wireless = knobs.ldn_ui;   // [v3.1 LDN-7] the selector (the frames say the same, ldn_ui.h)
    ui_info.platform.has_touch = true;
    ui_info.platform.has_keyboard = false;
    ui_info.platform.has_mouse = false;

    std::string ui_err;
    if (!blt2::ui::init(ui_info, &ui_err)) {
        std::fprintf(stderr, "[blt2][switch] ui::init note: %s\n", ui_err.c_str());
    }

#if BLT2_RENDERER_GL
    // imgui_impl_sdl2 + imgui_impl_opengl3 (the core's glad as its loader; GLSL of the context's profile) and the DS
    // presenter's program, compiled here at boot. The core's GL 2D programs compile when a session starts, during
    // "Açılıyor" (session/emu_session.cpp gl_attach logs "[gl] ... init N ms").
    double imgui_ms = 0;
    blt2::host::GlDsPresenter ds_presenter;
    const double t_pres0 = mono_now_s();
    const bool gl_ui_ok = blt2::switch_host::gl::init_imgui(window, gl_ctx, gl_info.es, &imgui_ms, &gl_err) &&
                          ds_presenter.init(&gl_err);
    if (!gl_ui_ok) {
        std::fprintf(stderr, "[blt2][switch][gl] %s\n", gl_err.c_str());
        blt2::ui::shutdown();
        SDL_GL_DeleteContext(gl_ctx);
        SDL_DestroyWindow(window);
        SDL_Quit();
        blt2::switch_host::ClockHold::instance().shutdown();
        if (sock_ok) socketExit();
        if (pl_ok) plExit();
        if (romfs_ok) romfsExit();
        return 1;
    }
    std::fprintf(stderr, "[blt2][switch][gl] ImGui GL backend (%s) %.1f ms; DS presenter program (%s) %.1f ms\n",
                 blt2::switch_host::gl::imgui_glsl_version(gl_info.es), imgui_ms,
                 ds_presenter.es() ? "GLSL ES 3.00" : "GLSL 330 core", (mono_now_s() - t_pres0) * 1e3 - imgui_ms);
    std::fflush(stderr);
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
#else
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
    ImGui_ImplSDLRenderer2_Init(renderer);
#endif
    ImGui::GetPlatformIO().Platform_SetImeDataFn = switch_set_ime_data;

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigNavSwapGamepadButtons = false;
    if (io.Fonts->Fonts.empty()) {
        bool font_loaded = false;
        if (pl_ok) {
            PlFontData fd{};
            if (R_SUCCEEDED(plGetSharedFontByType(&fd, PlSharedFontType_Standard)) &&
                fd.address != nullptr && fd.size > 0) {
                ImFontConfig fc;
                fc.FontDataOwnedByAtlas = false;
                font_loaded = (io.Fonts->AddFontFromMemoryTTF(
                                   fd.address, static_cast<int>(fd.size), 18.0f, &fc) != nullptr);
            }
        }
        if (!font_loaded) {
            io.Fonts->AddFontDefault();
        }
    }

    {
#if BLT2_RENDERER_GL
        SwitchHostApp host_app(window, &ds_presenter, gl_info.es, rom_path, knobs);
#else
        SwitchHostApp host_app(window, renderer, rom_path, knobs);
#endif
        bool applet_loop = true;
        while ((applet_loop = appletMainLoop())) {
            if (!host_app.tick_frame()) {
                break;
            }
        }
        if (!applet_loop) {   // KS-T9: this appletMainLoop took the system's exit request (exit locked)
            g_system_exit_requested.store(true);
            host_app.on_system_exit();
        }
        host_app.shutdown();
#if !BLT2_RENDERER_GL
        window = host_app.window();       // [v3-upscale] a display-filter mode switch rebuilt them; both null after a
        renderer = host_app.renderer();   // quit from the GL present mode ([V3-SWFILTER])
#endif
    }

    // Deliverable 3 & 4: Restore starting clock, tear down ImGui/SDL/services cleanly.
    blt2::switch_host::ClockHold::instance().shutdown();

#if BLT2_RENDERER_GL
    ds_presenter.shutdown();   // the context is still current
    blt2::switch_host::gl::shutdown_imgui();
    blt2::ui::shutdown();

    SDL_GL_DeleteContext(gl_ctx);
    SDL_DestroyWindow(window);
#else
    if (renderer) {   // [V3-SWFILTER] a quit from the GL present mode closed its window and ImGui backends already
        ImGui_ImplSDLRenderer2_Shutdown();
        ImGui_ImplSDL2_Shutdown();
    }
    blt2::ui::shutdown();

    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
#endif
    SDL_Quit();

    blt2::switch_host::lansrv_spike::stop();   // [v3 T1] the final result file; a no-op without the token
    if (sock_ok) {
        socketExit();
    }
    if (pl_ok) {
        plExit();
    }
    if (romfs_ok) {
        romfsExit();
    }

    const bool fastmem_was_active =
        blt2::session::switch_ext::poll_fastmem_ever_active();
    // KS-T9: after a system exit request the process ends through am, never back into hbloader (hbmenu or the forwarder)
    const exit_lock::ExitPath exit_path =
        exit_lock::choose_exit(g_system_exit_requested.load(), fastmem_was_active, exit_guard.held());   // [3.5 F17]
    std::fprintf(stderr, "[blt2][switch] clean exit complete (fastmem_was_active=%d, exit path: %s)\n",
                 fastmem_was_active ? 1 : 0, exit_lock::exit_path_name(exit_path));
    std::fflush(stderr);

    // libnx: unlock before main returns. After an exit request am may end the process right here: everything above
    // (the session end that removes the marker, the settings, the log) is done by now.
    exit_guard.release();

    if (exit_path == exit_lock::ExitPath::ProcessExit) {
        fsdevUnmountAll();
        svcExitProcess();
    }
    if (exit_path == exit_lock::ExitPath::AppletExit) {
        __nx_applet_exit_mode = 1;   // libnx's exit: ISelfController::Exit, then sleep until am ends the process
    }

    return 0;
}
