// app20/session/emu_session.cpp -- EngineSession (U3 A1; docs/U3_A1_SESSION.md): wp2/src/main.cpp split into
// create / step / after_present / destroy without changing emulation, pacing or network behaviour, plus the CLI
// mode (cli_main: the same binary with blt2_runner's command line behaves like blt2_runner).
//
// Everything from here to "U3 A1: the session core" is wp2/src/main.cpp lines 29-1012, verbatim except:
//   * includes: sha1.h, session/session_api.h, <optional>, <new>;
//   * make_console builds the NDS in zero-filled memory with NumFrames = 0 (R1 fix, see there);
//   * g_input_blocked (Tab menu in app mode) in publish_input; the CLI never sets it.
// The original header comment of wp2/src/main.cpp follows.
//
// blt2_runner: the 2.0 desktop TEST runner frontend (WP2;
// blt2-2.0/docs/WP2_FRONTEND.md), grown from the E6 spike frontend
// (e6/src/main.cpp) with the 1.0 runner's frontend features ported from
// ndsrecomp/runner/src/frontend.cpp:
//   * SDL2 window, stacked layout (256x384 logical, integer scale, DS
//     aspect), --fullscreen off|borderless|exclusive and F11, keyboard map
//     (NDS_KEYMAP), game controller (+ left stick as D-pad), mouse touch on
//     the lower screen (held for at least 2 frames);
//   * the audio device fed from melonDS's SPU output: single player is
//     audio-paced (drain_audio, prebuffer + glide), NDS_WM_BACKEND=net relay
//     sessions are frame-timer paced (net_pace_frame) with the audio-depth
//     nudge, the child phase lock, the layer-C nudge and the M5/P1 audio-led
//     refill, all as in 1.0;
//   * the debug-server subset the relay flows use (keys, touch,
//     framebuffer, frontend_stats, event_counts, read_mem, wm_hle,
//     hle_replace, identity, ping, quit/frontend_exit), POSIX and Winsock;
//   * battery-save write-back (atomic, after the game has been quiet).
// The pinned melonDS core (906e9eb + patches/0001-0004) and layers A/C and the
// wmnet client (byte-identical 1.0 sources) run exactly as in E6/E12:
// FreeBIOS only (E-FREEBIOS, ruling 283), generated firmware, fixed RTC, software
// renderer, AudioInterpolation None, null MP/Net, direct boot.
//
// Engine (PLAN §8.1 ruling 22): --engine interp|jit|auto. auto (default):
// the JIT for single-device play, the interpreter for network rooms
// (NDS_WM_BACKEND=net; desktop Shape S, strict identity), the interpreter
// when the build has no JIT. The launcher passes the engine per launch.
// Network identity v3 (E12): engine, JIT settings, pins and BIOS/firmware
// hashes enter the relay build hash; --print-identity prints it.
//
// SW-2D S2 (BLT2_RENDERER=gl, docs/SW2D_DESIGN.md 5; outside the verbatim wp2 part's rules, marked "[sw2d-s2]"): the
// console draws with the S1 GL 2D renderer (core tree melonDS-2.0-gl, wp2/patches-gl) and soft 3D on the one GL context
// of the process (app mode: the host's window context; CLI mode and the session tests: a hidden window of its own);
// renderer=gl in the identity; frame() hands out the output texture; the screen hashes, the debug "framebuffer"
// command and CLI mode read pixels back (session/gl_readback.h); the S1 capture tripwire stops the session fail-closed
// (app mode: SessionEventKind::RendererStopped; CLI: the core's message + exit 70, as blt2_runner_gl). Soft builds
// compile none of it. Two test-only inputs serve the soft-vs-GL gate in both builds: BLT2_KEY_SCRIPT (frame-keyed P1
// input) and BLT2_SCREEN_HASH_LOG (one screen hash per emulated frame).
#include "NDS.h"
#include "NDSCart.h"
#include "GPU.h"
#if BLT2_RENDERER_GL
#include "GPU_OpenGL.h"   // [sw2d-s2] GLRenderer (wp2/patches-gl); pulls in the core's glad
#endif
#include "SPU.h"
#include "RTC.h"
#include "SPI_Firmware.h"
#include "Args.h"
#include "Platform.h"
#ifdef JIT_ENABLED
#include "ARMJIT_Memory.h"
#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS]
#if TARGET_OS_IOS
#error "iOS has no JIT (no executable memory for an app): configure the core with ENABLE_JIT=OFF; the engine is the interpreter"
#endif
#endif
#endif

#include "adapter.h"
#include "seam_tap.h"   // debug tap at the WM layers' seams (tests only); inert unless a developer tracer is linked
#include "debug_net.h"
#include "frame_logs.h"
#include "net_identity.h"
#include "save_file.h"
#include "sdl_io.h"
#include "state.h"
#include "wm_layer.h"   // layers A/C: old or clean (BLT2_WM_LAYER)
#include "wm_net.h"
#include "party.h"   // Y1 party mode (docs/WP4_Y1.md)
#include "blt2_static_identity.h"
#include "sha1.h"
#include "session/session_api.h"
#include "session/karne_ram.h"   // [v3.1 KARNE] the Maç Karnesi tally (docs/v31/w1_KARNE.md)
#include "ui/karne_card.h"        // [3.6 D-KARNE] the card's rows and the Kim kimi matrix as JSON (the `karne_card` debug command)
#include "session/gec_seats.h"   // [GEC-1] empty seats and the team rule (docs/v35/GEC-1.md)
#include "session/v22_ram.h"   // [v22-s1] V21-OK, V22-BGUARD, V22-TEAMS, U3I-5 1b (docs/V22_S1.md)
#include "session/auto_walk.h"   // [v3.1 REC-AUTO] the auto walk keyed on the game's state (docs/v31/w1_REC-AUTO.md)
#include "session/replay.h"    // [v22-replay] match replays (docs/V22_REPLAY_WIRE.md)
#include "session/durum.h"     // [DURUM-CEKIRDEK] round-start state transfer, behind BLT2_DURUM (docs/v36/DURUM-CEKIRDEK.md)
#include "session/spect_session.h"   // [SEY-8] the spectator's rebuild (docs/v35/SEY-8.md)
#include "session/emu_thread_prio.h"   // [v22-prio] the emulation thread's scheduling class (docs/V22_PRIO.md)
#include "session/net_late.h"   // [B15] late fill: the own network icon and the pacer's catch-up (docs/v31/w1_B15_design.md)
#include "session/xd_lock.h"   // [3.7 X-60HZ] a local session at the display's pace, behind BLT2_XD_LOCK=1 (docs/v37/X-60HZ.md)
#include "session/sim_identity.h"   // [REPLAY-SIMID] the simulation identity recordings carry (docs/v35/REPLAY-SIMID.md)
#if BLT2_RENDERER_GL
#include "session/gl_readback.h"   // [sw2d-s2] the one GL -> CPU pixel helper (no GL header)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>

using namespace melonDS;
using clk = std::chrono::steady_clock;

namespace melonDS::Platform { extern int g_LogLevel; }

namespace {

constexpr uint64_t kFrameCycles = 560190;   // 2130 x 263
constexpr uint64_t kVblankCycles = 2130u * 192u;   // [Y-X64TEKRAR R4] scanline 192 (VBlank) starts this far into a frame (GPU.cpp LINE_CYCLES)
constexpr double kSysHz = 33513982.0;
const double kBaseS = double(kFrameCycles) / kSysHz;

enum class EngineSel { Auto, Interp, Jit };

struct Options {
    std::string rom, save, player = "Bomber", wm_backend, identity_mac;
    std::string layout = "stacked", fullscreen = "off";
    int instance = 0, port = 0, frames = 0, log = 2;
    EngineSel engine = EngineSel::Auto;
    bool dev_room = false, print_identity = false, headless = false, save_readonly = false;
    bool require_known_rom = false;   // [v3 app polish, V2-2] SessionConfig::require_known_rom (app mode only)
    // JIT settings (melonDS JITArgs defaults); they enter the identity
    unsigned jit_max_block = 32;
    bool jit_literal = true, jit_branch = true, jit_fastmem = true;
};

// [AND-OS] JIT fastmem on Android is forced OFF, whatever the options say. The A64 JIT with fastmem on would be the "fm1" engine
// (a different identity member: the relay answers REJECT 4), and the AND-1 gate proved the fm0 A64 JIT on the Redmi A5 with digests
// equal to the desktop class. IsFastMemSupported() says yes on Android (4 KiB pages), so the old expression below would have
// claimed fm1 silently. BLT2_ANDROID_FASTMEM_TEST (never set by a product build) lifts the force for the one gate that proves fm1 is refused.
#if defined(__ANDROID__) && !defined(BLT2_ANDROID_FASTMEM_TEST)
constexpr bool kFastmemForcedOff = true;
#else
constexpr bool kFastmemForcedOff = false;
#endif
inline bool want_fastmem(bool requested) { return requested && !kFastmemForcedOff; }

std::vector<u8> read_file(const std::string& path) {
    std::vector<u8> d;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return d;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    d.resize(size_t(n));
    if (n > 0 && std::fread(d.data(), 1, size_t(n), f) != size_t(n)) d.clear();
    std::fclose(f);
    return d;
}

// [v3-pub round 2, ruling 61 (5)] a trimmed copy of the European image (game code YB2P): the 0xFF tail after the header's
// "total used ROM size" (u32 at 0x80) was cut off. melonDS pads a short image with 0x00 (PadToPowerOf2), so the core
// would see other bytes than the whole image there; the tail is put back as 0xFF up to the card size of the header
// (128 KiB << byte 0x14), so a trimmed copy runs the very bytes of the whole image (and rom_known, the SHA-1 of the
// whole image, holds). Only when what is left of the tail is 0xFF already: any other file is left exactly as it is.
// Returns the size before the fill, 0 when nothing was done.
size_t untrim_rom(std::vector<u8>& rom) {
    if (rom.size() < 0x200 || std::memcmp(rom.data() + 0x0C, "YB2P", 4) != 0 || rom[0x14] > 12) return 0;
    const size_t used = size_t(rom[0x80]) | (size_t(rom[0x81]) << 8) | (size_t(rom[0x82]) << 16) | (size_t(rom[0x83]) << 24);
    const size_t card = size_t(0x20000) << rom[0x14];
    if (used < 0x200 || used > rom.size() || rom.size() >= card) return 0;
    for (size_t i = used; i < rom.size(); ++i) {
        if (rom[i] != 0xFF) return 0;
    }
    const size_t was = rom.size();
    rom.resize(card, 0xFF);
    return was;
}

bool parse(int argc, char** argv, Options& o) {
    // runner flags that take a value and are ignored here (1.0 launcher /
    // flow command lines)
    static const char* kIgnoredVal[] = {"--boot", "--local-wireless", "--local-wireless-port",
        "--internal-resolution", "--texture-upscale", "--antialiasing", "--frame-interpolation",
        "--renderer", "--audio", nullptr};
    static const char* kIgnoredFlag[] = {"--interactive", "--freebios", "--generated-firmware",
        "--no-coverage-manifest", nullptr};
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(2); }
            return argv[++i];
        };
        bool done = false;
        for (const char** p = kIgnoredVal; *p; ++p) if (a == *p) { next(); done = true; break; }
        if (done) continue;
        for (const char** p = kIgnoredFlag; *p; ++p) if (a == *p) { done = true; break; }
        if (done) continue;
        if (a == "--rom") o.rom = next();
        else if (a == "--save-path" || a == "--save") o.save = next();
        else if (a == "--save-readonly") o.save_readonly = true;
        else if (a == "--instance-index") o.instance = std::atoi(next().c_str());
        else if (a == "--player-name") o.player = next();
        else if (a == "--identity-mac") o.identity_mac = next();
        else if (a == "--port") o.port = std::atoi(next().c_str());
        else if (a == "--engine") {
            const std::string e = next();
            if (e == "jit") o.engine = EngineSel::Jit;
            else if (e == "interp") o.engine = EngineSel::Interp;
            else if (e == "auto") o.engine = EngineSel::Auto;
            else { std::fprintf(stderr, "--engine must be interp, jit or auto\n"); return false; }
        }
        else if (a == "--frames") o.frames = std::atoi(next().c_str());
        else if (a == "--wm-backend") o.wm_backend = next();
        else if (a == "--dev-room") o.dev_room = true;
        else if (a == "--log") o.log = std::atoi(next().c_str());
        else if (a == "--bios-dir" || a == "--bios7" || a == "--bios9") {
            // [E-FREEBIOS] ruling 283: FreeBIOS and the generated firmware only; a user BIOS is never loaded. Old
            // command lines still parse (the value is skipped), so every station of a room presents the same identity.
            const std::string v = next();
            std::fprintf(stderr, "[blt2] %s %s ignored: this build runs the built-in FreeBIOS only\n", a.c_str(), v.c_str());
        }
        else if (a == "--headless") o.headless = true;
        else if (a == "--screen-layout") o.layout = next();
        else if (a == "--fullscreen") o.fullscreen = next();
        else if (a == "--jit-max-block") {
            const int v = std::atoi(next().c_str());
            if (v < 1 || v > 32) { std::fprintf(stderr, "--jit-max-block must be 1..32\n"); return false; }
            o.jit_max_block = unsigned(v);
        }
        else if (a == "--jit-literal") o.jit_literal = std::atoi(next().c_str()) != 0;
        else if (a == "--jit-branch") o.jit_branch = std::atoi(next().c_str()) != 0;
        else if (a == "--jit-fastmem") o.jit_fastmem = std::atoi(next().c_str()) != 0;
        else if (a == "--party" || a == "--input-config" || a == "--party-config" || a == "--party-script") {   // Y1
            std::string pe;
            if (!party_option(a, next(), &pe)) { std::fprintf(stderr, "%s\n", pe.c_str()); return false; }
        }
        else if (a == "--print-identity") o.print_identity = true;
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return false; }
    }
    return o.print_identity || !o.rom.empty();
}

// 1.0 main.cpp parse_identity_mac: a unicast AA:BB:CC:DD:EE:FF
bool parse_mac(const std::string& text, MacAddress& out) {
    unsigned b[6];
    char extra = 0;
    if (std::sscanf(text.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%c", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5],
                    &extra) != 6)
        return false;
    if (b[0] & 0x01u) return false;
    for (int i = 0; i < 6; ++i) out[i] = u8(b[i]);
    return true;
}

bool apply_player_data(Firmware& fw, const Options& o) {
    auto& hdr = fw.GetHeader();
    // base MAC: --identity-mac (the launcher's per-install identity, 1.0
    // main.cpp) or the E3 harness MAC; instance i is then offset as the
    // runner's firmware_user_settings.cpp nds_apply_instance_mac does.
    // The MAC is masked out of the network identity (per-player field).
    MacAddress mac = {0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20};
    if (!o.identity_mac.empty() && !parse_mac(o.identity_mac, mac)) {
        std::fprintf(stderr, "invalid --identity-mac (expected a unicast AA:BB:CC:DD:EE:FF)\n");
        return false;
    }
    const unsigned i = unsigned(o.instance);
    mac[3] = u8(mac[3] + i);
    mac[4] = u8(mac[4] + i * 0x44u);
    mac[5] = u8(mac[5] + i * 0x10u);
    hdr.MacAddr = mac;
    hdr.UpdateChecksum();
    std::u16string nick;
    for (char c : o.player.substr(0, 10)) nick.push_back(char16_t(c));
    for (auto& ud : fw.GetUserData()) {
        std::memset(ud.Nickname, 0, sizeof(ud.Nickname));
        std::memcpy(ud.Nickname, nick.data(), nick.size() * sizeof(char16_t));
        ud.NameLength = u16(nick.size());
        ud.FavoriteColor = 0;
        ud.BirthdayMonth = 1;
        ud.BirthdayDay = 1;
    }
    fw.UpdateChecksums();
    return true;
}

// Console arguments and the identity inputs, fixed before layer A is
// configured (the identity is part of the relay HELLO). E12 make_args; WP2:
// --identity-mac, the SPU output rate of the audio device.
bool make_args(const Options& o, bool jit, NDSArgs& args, blt2id::GuestConfig& cfg) {
    cfg = blt2id::GuestConfig{};
    // [E-FREEBIOS] ruling 283 (owner, 7 Dec 2026): every station runs melonDS's built-in FreeBIOS (NDSArgs default:
    // FreeBIOS ARM9 / ARM7 images, BSD-2-Clause, melonDS src/FreeBIOS.h) and the generated firmware. BLT2_BIOS_DIR and
    // the --bios-dir / --bios7 / --bios9 flags are gone; one room class for every platform.
    if (const char* e = std::getenv("BLT2_BIOS_DIR"); e && *e)
        std::fprintf(stderr, "[blt2] BLT2_BIOS_DIR ignored: this build runs the built-in FreeBIOS only\n");
    args.Firmware = Firmware(0);
    cfg.bios_source = "freebios";
    cfg.firmware_source = "generated";
    if (!apply_player_data(args.Firmware, o)) return false;
    if (jit) {
        JITArgs j;
        j.MaxBlockSize = o.jit_max_block;
        j.LiteralOptimizations = o.jit_literal;
        j.BranchOptimizations = o.jit_branch;
        j.FastMemory = want_fastmem(o.jit_fastmem);   // [AND-OS]
        args.JIT = j;
    } else {
        args.JIT = std::nullopt;
    }
    args.Interpolation = AudioInterpolation::None;
    args.BitDepth = AudioBitDepth::Auto;
    // host-only: the blip resampler's output rate (the audio device rate)
    args.OutputSampleRate = kSpuOutputRate;
    args.GDB = std::nullopt;
    // software renderer, UNTHREADED on every platform: melonDS creates the
    // soft renderer with Threaded = false and this frontend never calls
    // SetThreaded(true). Required on x86_64 (PLAN §8.1 ruling 30: the x64
    // JIT with the threaded soft renderer hung on the Air after boot);
    // wp3/tools/build_runner_universal.sh refuses sources that enable it.
    args.Renderer = nullptr;

    // identity inputs: effective values, as the core will apply them
#ifdef JIT_ENABLED
    if (jit) {
        cfg.engine = blt2id::host_jit_kind();
        cfg.jit.max_block = std::clamp(o.jit_max_block, 1u, 32u);
        cfg.jit.literal = o.jit_literal;
        cfg.jit.branch = o.jit_branch;
        cfg.jit.fastmem = want_fastmem(o.jit_fastmem) && ARMJIT_Memory::IsFastMemSupported();   // [AND-OS]
    }
#else
    if (jit) {
        std::fprintf(stderr, "[blt2] --engine jit: this build has no JIT\n");
        return false;
    }
#endif
#if BLT2_RENDERER_GL
    cfg.renderer = "gl";     // [sw2d-s2] GL 2D (wp2/patches-gl) + soft 3D: a soft and a gl station never share a room
#else
    cfg.renderer = "soft";
#endif
    cfg.audio_interp = "none";
    cfg.console = "ds";
    cfg.boot = "direct";
    cfg.rtc = "2026-01-01T12:00:00";
    cfg.mp = "null";
    cfg.bios9 = blt2id::sha256(args.ARM9BIOS->data(), args.ARM9BIOS->size());
    cfg.bios7 = blt2id::sha256(args.ARM7BIOS->data(), args.ARM7BIOS->size());
    cfg.firmware = blt2id::firmware_code_hash(args.Firmware);
    return true;
}

// the constructed console must match the identity it presents (fail closed)
bool verify_console(NDS& nds, const blt2id::GuestConfig& cfg) {
    const bool want_jit = cfg.engine != blt2id::EngineKind::Interp;
    if (nds.IsJITEnabled() != want_jit) {
        std::fprintf(stderr, "[blt2] identity check: console JIT=%d, identity engine=%s\n",
                     nds.IsJITEnabled() ? 1 : 0, blt2id::engine_token(cfg.engine));
        return false;
    }
#ifdef JIT_ENABLED
    if (want_jit) {
        blt2id::JitSettings got;
        got.max_block = unsigned(nds.JIT.GetMaxBlockSize());
        got.literal = nds.JIT.LiteralOptimizationsEnabled();
        got.branch = nds.JIT.BranchOptimizationsEnabled();
        got.fastmem = nds.JIT.FastMemoryEnabled();
        if (!(got == cfg.jit)) {
            std::fprintf(stderr, "[blt2] identity check: console JIT settings mbs%u,lit%d,br%d,fm%d differ "
                                 "from the identity\n", got.max_block, got.literal, got.branch, got.fastmem);
            return false;
        }
    }
#endif
    return true;
}

// U3 A1 (R1 fix): the console object is built in zero-filled memory and its frame counters are set to 0. melonDS
// never initialises NDS::NumFrames / NumLagFrames (NDS.h; only savestates and RunFrame touch them): in a fresh
// process the object lands in fresh, zero pages, but a second console in the same process gets recycled heap
// memory, so NumFrames started at the previous session's count and the frame-keyed boot walk, the turbo limit and
// the party script ran at the wrong frames (soak: hashes differed from frame 0, the room walk never reached the
// relay). Zero memory = exactly the fresh-process start, for every member the constructor leaves alone.
struct NdsDeleter {
    void operator()(NDS* p) const {
        p->~NDS();
        ::operator delete(static_cast<void*>(p), std::align_val_t(alignof(NDS)));
    }
};
using NdsPtr = std::unique_ptr<NDS, NdsDeleter>;
NdsPtr new_console_zeroed(NDSArgs&& args) {
    void* mem = ::operator new(sizeof(NDS), std::align_val_t(alignof(NDS)));
    std::memset(mem, 0, sizeof(NDS));
#if defined(__GNUC__)
    // [CORE-35 S2S-2] GCC (devkitA64, MSYS2; -flifetime-dse, on by default) deleted the memset above: the object's
    // lifetime starts at the placement new, so stores before it were dead. The empty asm may read *mem, which keeps
    // them. clang kept them anyway; MSVC does not build this file.
    __asm__ __volatile__("" : : "r"(mem) : "memory");
#endif
    NDS* nds = new (mem) NDS(std::move(args), nullptr);
    nds->NumFrames = 0;
    nds->NumLagFrames = 0;
    return NdsPtr(nds);
}

NdsPtr make_console(NDSArgs&& args, const std::vector<u8>& rom, const std::vector<u8>& sav) {
    auto nds = new_console_zeroed(std::move(args));
    std::unique_ptr<u8[]> savbuf;
    if (!sav.empty()) {
        savbuf = std::make_unique<u8[]>(sav.size());
        std::memcpy(savbuf.get(), sav.data(), sav.size());
    }
    NDSCart::NDSCartArgs cartargs;
    cartargs.SRAM = std::move(savbuf);
    cartargs.SRAMLength = u32(sav.size());
    auto cart = NDSCart::ParseROM(rom.data(), u32(rom.size()), nullptr, std::move(cartargs));
    if (!cart) { std::fprintf(stderr, "ParseROM failed\n"); return nullptr; }
    nds->SetNDSCart(std::move(cart));
    nds->Reset();
    nds->SetupDirectBoot("blt2.nds");
    nds->RTC.SetDateTime(2026, 1, 1, 12, 0, 0);
    nds->SetKeyMask(0xFFF);
    nds->Start();
    return nds;
}

// ── JSON helpers (one request line) ──────────────────────────────────────
std::string json_str(const std::string& line, const char* key, const char* def) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = line.find(k);
    if (p == std::string::npos) return def;
    p = line.find(':', p + k.size());
    if (p == std::string::npos) return def;
    p = line.find('"', p);
    if (p == std::string::npos) return def;
    size_t e = line.find('"', p + 1);
    return line.substr(p + 1, e - p - 1);
}
uint64_t json_u64(const std::string& line, const char* key, uint64_t def) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = line.find(k);
    if (p == std::string::npos) return def;
    p = line.find(':', p + k.size());
    if (p == std::string::npos) return def;
    ++p;
    while (p < line.size() && (line[p] == ' ' || line[p] == '"')) ++p;
    return std::strtoull(line.c_str() + p, nullptr, 0);
}
bool json_bool(const std::string& line, const char* key, bool def) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = line.find(k);
    if (p == std::string::npos) return def;
    p = line.find(':', p + k.size());
    if (p == std::string::npos) return def;
    ++p;
    while (p < line.size() && line[p] == ' ') ++p;
    return line.compare(p, 4, "true") == 0 || line.compare(p, 1, "1") == 0;
}
std::string json_escape(const std::string& in) {
    std::string out;
    for (char ch : in) {
        if (ch == '"' || ch == '\\') { out += '\\'; out += ch; }
        else if (ch == '\n') out += "\\n";
        else if (static_cast<unsigned char>(ch) < 0x20) out += ' ';
        else out += ch;
    }
    return out;
}
std::string hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.resize(n * 2);
    for (size_t i = 0; i < n; ++i) { s[2 * i] = d[p[i] >> 4]; s[2 * i + 1] = d[p[i] & 15]; }
    return s;
}

uint64_t now_ms();

// ── frontend state ───────────────────────────────────────────────────────
NDS* g_nds = nullptr;
std::atomic<bool> g_quit{false};
int g_role = 0;   // NDS_AUTO_BATTLE_ROLE: 0 off, 1 host, 2 client, 3 menu ([KUCUK-4] the single player's intro skip)
std::string walk_status_fields();   // [KUCUK-4] "walk":..., "walk_stage":..., "walk_done":N for event_counts (defined below)

// input sources (1 = pressed), combined into the DS key mask
uint16_t g_debug_mask = 0xFFF;   // keys from the debug server (1 = released)
uint16_t g_kb = 0, g_pad = 0, g_stick = 0, g_auto_pressed = 0;
bool g_debug_touch = false, g_auto_touch = false, g_mouse_touch = false;
uint16_t g_dtx = 0, g_dty = 0, g_atx = 0, g_aty = 0, g_mtx = 0, g_mty = 0;
bool g_mouse_down = false, g_touch_release_pending = false;
unsigned g_touch_frames_held = 0;
uint64_t g_host_presses = 0;   // host keyboard/mouse/debug presses (client auto-join stops)
bool g_input_blocked = false;  // U3 A1: Tab menu open (app mode): host devices read as released
bool g_ui_input_blocked = false;  // [3.5 RJ-KEYS] the Tab menu itself (set_input_blocked's own value, before a spectator's force)
// [REPLAY-SP] a playing single-player replay: the console's input is the recorded one (publish_input uses it, nothing else)
struct ReplayIn {
    bool active = false;
    uint16_t keys = 0;
    bool touch = false;
    uint16_t x = 0, y = 0;
} g_replay_in;
bool g_test_input_only = false;   // [v22-polish-1] BLT2_KEY_SCRIPT set: host devices never reach the game (tests)
bool g_state_loaded = false;   // a debug state load happened: restart the audio queue

AudioOut g_audio;
AudioQueue g_aq;
Presenter g_pres;
FILE* g_wav = nullptr;
uint64_t g_wav_frames = 0;

struct Stats {
    uint64_t frames = 0, emu_frames = 0, slices = 0, service_calls = 0, service_cycles = 0, turbo_frames = 0;
    double emu_ms_sum = 0, emu_ms_max = 0, wait_ms_sum = 0, present_ms_sum = 0;
    std::vector<float> emu_ms_ring = std::vector<float>(600, 0.f);
    uint64_t audio_samples = 0, audio_dropped = 0, audio_queue_errors = 0;
    uint64_t late_frames = 0;
    int audio_peak = 0;           // max |sample| produced (proof of sound)
    double audio_sumsq = 0;       // for the RMS over every produced sample
    uint32_t aq_min = std::numeric_limits<uint32_t>::max(), aq_max = 0;
    uint64_t audio_restarts = 0;
    uint64_t audio_losses = 0, audio_reopens = 0, audio_open_fails = 0;   // [mac-ses]
} g_st;

struct Pacer {   // 1.0 frontend.cpp NetFramePacer
    bool armed = false;
    clk::time_point due{}, frame_start{};
    double avg = 0.0;            // smoothed audio queue depth
    bool lock_valid = false;
    double lock = 0.0, step_left_s = 0.0, service_s = 0.0005;
    uint64_t lock_samples = 0, ds_nudged = 0, refills = 0;
    // the last frame wait (hitch log, M5 close): valid once per wait
    bool wait_valid = false;
    double wait_s = 0.0, wait_svc_s = 0.0, wait_over_s = 0.0;
} g_p;

// [v22-prio] the net pacer's catch-up allowance (docs/V22_PRIO.md): frames of debt that the frame timer still makes up
// with unpaced frames before it gives the rest up (resync); below the audio low-water mark the audio-led refill keeps
// up to 30. 8 (was 2, 1.0): measured, a stall of the whole app up to ~130 ms is then made up without a resync (no FPS
// drop; 3-5 instead of 11-16 underruns per 6 stalls of 120 ms with 2/4/6); a catch-up burst is <= ~12 fast frames.
// Pacing only: the game state, the lockstep input and the identity never see it, and stations with different values
// keep identical game digests (measured). BLT2_NET_CATCHUP and the debug command `pace` change it for measurements.
constexpr int kNetCatchupPeriods = 8;
int g_net_catchup = kNetCatchupPeriods;
// [MAC-60SLOW] how a session without the relay (single player, Parti Modu, a replay at 1x) paces its frames once the audio
// runs: false = the queue wait of 1.0 (drain_audio: the next frame starts when the device took a block, so the frames
// follow the callback's cadence); true = BLT2_SP_PACE=timer: the frame timer of the net-paced stations (net_pace_frame with
// the audio term: its +-0.2 % trim holds the queue at the floor, so the long-run rate is still the device's). Per session.
bool g_sp_timer_pace = false;
// The default when BLT2_SP_PACE is not set (docs/v35/MAC-60SLOW.md has the measurement that picks it): the frame timer on
// macOS (the desktop app); the queue wait everywhere else until measured there. BLT2_SP_PACE=audio is the way back.
#if defined(__APPLE__) && TARGET_OS_OSX
constexpr bool kSpTimerPaceDefault = true;
#else
constexpr bool kSpTimerPaceDefault = false;
#endif

// [B15] late fill, the client side (session/net_late.h, docs/v31/w1_B15_design.md 2.3): layer C's own_lag_bad rises when
// a relay with late fill substituted this station's record; the tracker then shows the network icon and lets the pacer
// run frames early (period / g_late_factor) while it makes up its own stalls. Until the first substitute of a session
// the pacer is exactly as before (a lockstep relay never substitutes). Layer C is read every 6th frame until then, every
// frame after. BLT2_LATE_CATCHUP=F sets the factor (1 = no catch-up; default 2, Switch 1.25).
blt2::session::netlate::Tracker g_netlate;
double g_late_factor = 0.0;   // 0 = not read yet
uint64_t g_late_poll = 0, g_late_early = 0;
int g_late_lag_margin = 0;   // [L26-FIX] BLT2_LATE_LAG_MARGIN (measurements only)
bool g_late_lag_margin_set = false;   // [L26-YASTIK-SES] the knob overrides the dynamic cushion
// [L26-FIX] O1 (net_late.h): audio samples the catch-up's early frames left in the queue beyond what the device drains
// in their shortened periods; the pacer's audio trim does not count them and drain_audio cuts them out.
// Always 0 in a session that never ran an early frame (every room without late fill): nothing below changes there.
double g_late_surplus = 0.0;
// [L26-YASTIK-SES] the skips that take the surplus out (net_late.h SkipPlanner): only while the tracker is armed (or
// audio is still held from then); a station that was never armed queues its blocks exactly as before.
blt2::session::netlate::SkipPlanner g_skip;
std::vector<int16_t> g_skip_out;
FILE* g_late_wav = nullptr;      // BLT2_LATE_AUDIO_OUT=FILE (tests): the audio as queued to the device (after skips and drops)
// [3.5 SES-AYRI-1] the music / effects gains (Settings::music_volume / effects_volume via set_mix_volumes): applied to the
// SPU's mixer on this thread before each frame runs (SPU::SetMixGains, wp2/patches/0006); never in a set, a savestate or a
// recording. Test knobs (env, read once): BLT2_MIX_MUSIC / BLT2_MIX_EFFECTS = percent (override the host's values),
// BLT2_MIX_FORCE_SPLIT=1 (classify and take the split path even at 100 / 100), BLT2_MIX_MUSIC_PRIO="64,..." (replace the
// data list of audio_gain.h), BLT2_MIX_SPLIT_LOG=FILE (per frame: the decision counts; player starts / stops with their
// priority; FILE.summary every 600 frames and at the end). ROM-derived logs: keep them outside git.
std::atomic<uint32_t> g_mix_music_q15{blt2::session::kGainUnity};
std::atomic<uint32_t> g_mix_effects_q15{blt2::session::kGainUnity};
struct MixSplitHost {
    bool env_read = false;
    int env_music = -1, env_effects = -1;
    bool forced = false;
    std::vector<uint8_t> prios;
    NDS* nds = nullptr;   // the console the values below were given to
    uint32_t music = blt2::session::kGainUnity, effects = blt2::session::kGainUnity;
    FILE* log = nullptr;
    std::string log_path;
    uint64_t last[SPU::MixKinds] = {};
    u16 players = 0;
    u8 prio[16] = {};
    uint32_t frames = 0;
} g_mix;
FILE* g_late_cutlog = nullptr;   // FILE.cuts.txt next to it: one line per cut / dropped block, at its output frame
uint64_t g_late_wav_frames = 0;

void mix_split_summary() {
    if (!g_mix.log || !g_nds) return;
    FILE* f = std::fopen((g_mix.log_path + ".summary").c_str(), "w");
    if (!f) return;
    const SPU::MixSplitStats& st = g_nds->SPU.GetMixSplitStats();
    static const char* const kn[SPU::MixKinds] = {"direct_music", "direct_effect", "inherited_music", "inherited_effect",
                                                  "ambiguous", "unverified"};
    std::fprintf(f, "frames %u nds_frame %u active %d forced %d music_q15 %u effects_q15 %u\n", g_mix.frames, g_nds->NumFrames,
                 int(g_nds->SPU.MixSplitActive()), int(g_mix.forced), g_mix.music, g_mix.effects);
    std::fprintf(f, "work_area region %d offset 0x%x verified_frame %d scans %u losses %u\n", st.Region, st.Offset,
                 st.VerifiedFrame == 0xFFFFFFFFu ? -1 : int(st.VerifiedFrame), st.Scans, st.Losses);
    for (int k = 0; k < SPU::MixKinds; ++k) std::fprintf(f, "decision %s %llu\n", kn[k], (unsigned long long)st.ChanSamples[k]);
    for (int pr = 0; pr < 256; ++pr) {
        if (!st.PrioSamples[pr]) continue;
        bool mus = false;
        for (uint8_t m : g_mix.prios) mus = mus || m == pr;
        std::fprintf(f, "prio %d chsamples %llu music %d\n", pr, (unsigned long long)st.PrioSamples[pr], int(mus));
    }
    std::fclose(f);
    std::fflush(g_mix.log);
}

// before the frames of a step run: the gains the host (or the test knobs) want, on the console that runs now
void mix_split_apply() {
    if (!g_nds) return;
    if (!g_mix.env_read) {
        g_mix.env_read = true;
        auto pct = [](const char* n) { const char* v = std::getenv(n); return v && *v ? std::clamp(std::atoi(v), 0, 100) : -1; };
        g_mix.env_music = pct("BLT2_MIX_MUSIC");
        g_mix.env_effects = pct("BLT2_MIX_EFFECTS");
        const char* fs = std::getenv("BLT2_MIX_FORCE_SPLIT");
        g_mix.forced = fs && *fs == '1';
        g_mix.prios = blt2::session::mix_music_priorities(std::getenv("BLT2_MIX_MUSIC_PRIO"));
        if (const char* lp = std::getenv("BLT2_MIX_SPLIT_LOG"); lp && *lp) {
            g_mix.log_path = lp;
            g_mix.log = std::fopen(lp, "w");
            if (g_mix.log) std::fprintf(g_mix.log, "# frame dm de im ie amb unv (non-silent channel-samples of the frame) | P frame player start|stop prio\n");
        }
        if (g_mix.env_music >= 0 || g_mix.env_effects >= 0 || g_mix.forced)
            std::fprintf(stderr, "[mix] test knobs: music %d effects %d forced %d prios %zu\n", g_mix.env_music, g_mix.env_effects,
                         int(g_mix.forced), g_mix.prios.size());
    }
    const uint32_t m = g_mix.env_music >= 0 ? blt2::session::volume_to_q15(g_mix.env_music) : g_mix_music_q15.load(std::memory_order_relaxed);
    const uint32_t e = g_mix.env_effects >= 0 ? blt2::session::volume_to_q15(g_mix.env_effects) : g_mix_effects_q15.load(std::memory_order_relaxed);
    if (g_mix.nds != g_nds) {   // a new console: the data list and the test switch first
        g_mix.nds = g_nds;
        g_nds->SPU.SetMixMusicPriorities(g_mix.prios.data(), uint32_t(g_mix.prios.size()));
        g_nds->SPU.SetMixSplitForced(g_mix.forced);
        g_nds->SPU.SetMixGains(m, e);
        g_mix.music = m;
        g_mix.effects = e;
        std::memset(g_mix.last, 0, sizeof g_mix.last);
        return;
    }
    if (m != g_mix.music || e != g_mix.effects) {
        g_nds->SPU.SetMixGains(m, e);
        g_mix.music = m;
        g_mix.effects = e;
    }
}

// after every emulated frame (tests only: BLT2_MIX_SPLIT_LOG)
void mix_split_after_frame() {
    if (!g_mix.log || !g_nds) return;
    const SPU::MixSplitStats& st = g_nds->SPU.GetMixSplitStats();
    std::fprintf(g_mix.log, "%u", g_nds->NumFrames);
    for (int k = 0; k < SPU::MixKinds; ++k) {
        std::fprintf(g_mix.log, " %llu", (unsigned long long)(st.ChanSamples[k] - g_mix.last[k]));
        g_mix.last[k] = st.ChanSamples[k];
    }
    std::fputc('\n', g_mix.log);
    u8 pr[16];
    const u16 pl = g_nds->SPU.GetMixSplitPlayers(pr);
    for (int p = 0; p < 16; ++p) {
        const bool a = pl >> p & 1, b = g_mix.players >> p & 1;
        if (a != b || (a && pr[p] != g_mix.prio[p]))
            std::fprintf(g_mix.log, "P %u %d %s %u\n", g_nds->NumFrames, p, a ? "start" : "stop", unsigned(a ? pr[p] : g_mix.prio[p]));
    }
    g_mix.players = pl;
    std::memcpy(g_mix.prio, pr, sizeof pr);
    if (++g_mix.frames % 600 == 0) mix_split_summary();
}

long long lc_field(const std::string& j, const char* key) {
    const size_t p = j.find(key);
    return p == std::string::npos ? -1 : std::atoll(j.c_str() + p + std::strlen(key));
}

void netlate_frame() {
    if (g_late_factor == 0.0) {
        const char* e = std::getenv("BLT2_LATE_CATCHUP");
        const double f = e ? std::atof(e) : blt2::session::netlate::kCatchupDefault;
        g_late_factor = std::clamp(f > 0.0 ? f : 1.0, 1.0, 4.0);
        // [L26-FIX] measurements only: BLT2_LATE_LAG_MARGIN=M shifts the lag rule's lag_q by M sets (default 0)
        if (const char* m = std::getenv("BLT2_LATE_LAG_MARGIN"); m && *m) {
            g_late_lag_margin = std::clamp(std::atoi(m), -4, 4);
            g_late_lag_margin_set = true;   // [L26-YASTIK-SES] a fixed cushion instead of the dynamic one
        }
    }
    g_netlate.set_cushion_override(g_late_lag_margin_set, g_late_lag_margin);
    const uint64_t k = g_late_poll++;   // frames seen
    if (!g_netlate.armed() && (k % 6) != 0) return;
    const std::string j = WM_C(stats_json)();
    blt2::session::netlate::LayerC c;
    c.ds_epoch = lc_field(j, "\"ds_epoch\":");
    c.L = lc_field(j, "\"L\":");
    c.sets_rx = lc_field(j, "\"sets_rx\":");
    c.sets_consumed = lc_field(j, "\"sets_consumed\":");
    c.sets_stale = lc_field(j, "\"sets_stale\":");
    c.sets_dropped_full = lc_field(j, "\"sets_dropped_full\":");
    c.own_lag_bad = lc_field(j, "\"own_lag_bad\":");
    c.stall_frames = lc_field(j, "\"stall_frames\":");
    if (wmnet::Client* cl = WM_A(relay_client)()) {   // [L26-FIX] the lag rule's RTT (net_late.h)
        const uint64_t r = cl->srtt_us();
        if (r > 0) c.srtt_ms = double(r) / 1000.0;
    }
    g_netlate.frame(std::chrono::duration<double>(clk::now().time_since_epoch()).count(), c);
    // one log line every ~10 s while armed (app20.log on the console: the catch-up evidence)
    static uint64_t last_log = 0;
    if (g_netlate.armed() && g_late_poll >= last_log + 600) {
        last_log = g_late_poll;
        const auto& k = g_skip.stats();
        std::fprintf(stderr, "[late] substituted=%lld early=%" PRIu64 " queued=%lld debt=%.1f factor=%.2f lag_armed=%d lag_q=%lld"
                     " cut=%" PRIu64 "/%" PRIu64 " forced=%" PRIu64 " surplus=%.0f cushion=%d jitter=%.0f\n",
                     g_netlate.substituted(), g_late_early, g_netlate.queued(), g_netlate.debt(), g_late_factor,
                     int(g_netlate.lag_armed()), g_netlate.lag_q(), k.cuts, k.frames, k.forced, g_late_surplus,
                     g_netlate.cushion(), g_netlate.jitter_ms());
    }
}

std::string netlate_json() {
    const double now = std::chrono::duration<double>(clk::now().time_since_epoch()).count();
    char b[896];
    const auto& k = g_skip.stats();   // [L26-YASTIK-SES]
    std::snprintf(b, sizeof b, "{\"armed\":%s,\"icon\":%s,\"queued\":%lld,\"substituted\":%lld,\"debt\":%.2f,"
                  "\"early\":%" PRIu64 ",\"factor\":%.2f,\"lag_armed\":%s,\"lag_q\":%lld,\"lagging\":%s,"
                  "\"surplus\":%.1f,\"cuts\":%" PRIu64 ",\"cut_frames\":%" PRIu64 ",\"cuts_forced\":%" PRIu64 ","
                  "\"cuts_quiet\":%" PRIu64 ",\"cuts_low\":%" PRIu64 ",\"cut_max\":%u,\"cut_db_mean\":%.2f,"
                  "\"cut_db_max\":%.2f,\"held\":%u,\"held_max\":%u,\"cushion\":%d,\"min_q\":%lld,\"jitter_ms\":%.1f}",
                  g_netlate.armed() ? "true" : "false", g_netlate.icon(now) ? "true" : "false", g_netlate.queued(),
                  g_netlate.substituted(), g_netlate.debt(), g_late_early, g_late_factor,
                  g_netlate.lag_armed() ? "true" : "false", g_netlate.lag_q(), g_netlate.lagging() ? "true" : "false",
                  g_late_surplus, k.cuts, k.frames, k.forced, k.quiet, k.low_flush, k.max_cut,
                  k.cuts ? k.db_sum / double(k.cuts) : 0.0, k.cuts ? k.db_max : 0.0, g_skip.held(), k.held_max,
                  g_netlate.cushion(), g_netlate.min_q(), g_netlate.jitter_ms());
    return b;
}

// ── [v22-s1] the v2.2 additions of the app session (docs/V22_S1.md). App mode only: the CLI (blt2_runner's command
// line) never enables any of them, so its input path and its emulated RAM stay as they were. ──────────────────────
namespace v22 = blt2::session::v22;

// V22-BGUARD (PLAN 8.1 ruling 50 "2"): on the screens where B leaves the room (v22::read_guard) the LOCAL B -- keys,
// pads, party P1, a touch on the bottom bar's Back -- is held back before the emulator reads it and the UI asks
// "Odadan çıkmak istediğine emin misin?". Only "Evet" lets one B through. Debug-port keys and the auto walk are never
// filtered (flows press B on purpose). The game sees what it would see if the player had not pressed B: lockstep and
// the network identity are untouched (the guard changes only which local keys reach SetKeyMask).
struct V22Guard {
    bool enabled = false;     // app mode, a room or party session, the EU ROM, BLT2_LEAVE_GUARD != off
    bool screen = false;      // RAM: B here leaves the room
    bool host = false;        // ... and closes it for everyone (Recruiting)
    bool asking = false;      // the card is up: the game gets released keys
    bool swallow = false;     // a B that asked (or one held into the screen) stays away from the game until released
    uint16_t prev = 0;        // host keys at the previous publish (edge detection)
    int pass = 0;             // frames left of the one B that "Evet" lets through
    int pass_age = 0;
    uint64_t asks = 0, touch_asks = 0, passes = 0, drops = 0, cancels = 0;
} g_guard;
uint16_t g_published_pressed = 0;   // the DS keys the game sees pressed (input_state)
// [v3-t1] F1: the human keys = the host devices (keyboard, pads, stick, party P1, after the leave guard) and the
// debug port (tests drive it in place of a player); never the auto walk, the key script or the F1 terms
uint16_t g_human_pressed = 0;
uint16_t g_v22_prev_human = 0;      // V21-OK: the local A edge restarts the reminder clock ([v3-t1] human keys only)
bool g_v22_local_a = false;
// [v3-t1] F1 (ruling 69): the round-start countdown's input terms for the next frame (v22::RoundOk::terms; 0 unless
// it acts): released keys win over every other source (host devices, debug port, walk), then the pressed keys
uint16_t g_rok_release = 0, g_rok_press = 0;
// [3.6 DURUM-UYGULAMA] the round-end waiting screen is up (V21-OK, read after every step): with the app's OK hold
// (durum_rt::ok_hold, ruling 287 items 1 and 4) this station's A and touch do not reach the game there
bool g_durum_ok_screen = false;

uint16_t guard_filter(uint16_t host) {
    V22Guard& g = g_guard;
    if (!g.enabled) return host;
    const bool b = (host & v22::kKeyB) != 0;
    const bool edge = b && !(g.prev & v22::kKeyB);
    g.prev = host;
    if (g.asking) return 0;
    if (g.swallow) {
        if (b) host = uint16_t(host & ~v22::kKeyB);
        else g.swallow = false;
    }
    if (edge && g.screen && g.pass == 0) {
        g.asking = true;
        g.swallow = true;
        ++g.asks;
        std::fprintf(stderr, "[v22] leave guard: B held back on %s, asking\n", g.host ? "Recruiting (host)" : "Join (client)");
        return 0;
    }
    return host;
}

// [sw2d-s2] BLT2_KEY_LOG: the touch state given to the emulator (defined with the key script below)
void note_published_touch();

// ── [3.6 TURBO-BOMBA, TURBO-AYAR] the turbo bomb (docs/v36/TURBO-AYAR.md) ───────────────────────────────────────────────────────────
// While the player holds the bomb key itself (this device's A: keyboard, pads, the touch controller's bomb button; exactly what the
// game would get) and the turbo is in force (bomb_turbo_allow: the player's "Turbo bomba" setting and the room's; 0 = off), the A
// that reaches the game follows bomb_turbo_pressed: the player's own first press, then up `half` frames and down `half` frames, again
// and again. Battle scene only. Input only: what reaches the game, the lockstep and the replay is ordinary key data, exactly as if the
// player tapped A that fast, so every station sees the same keys and the digests do not move (ruling 133). Off: A as it is. The Tab
// menu and a key-scripted test drop the device keys (A included) as before. The debug port's {"cmd":"bturbo","hold":1} holds the bomb
// key for the gates (still only where the turbo is in force).
std::atomic<int> g_bt_half{0};
std::atomic<bool> g_bt_debug{false};
bool g_bt_dev_a = false;    // the device's own A as publish_input last read it (before the turbo; emu thread)
bool g_bt_on = false;       // the turbo acts this frame: the published A follows g_bt_bit (emu thread)
uint16_t g_bt_bit = 0;      // the A bit the turbo gives this frame (emu thread)
uint32_t g_bt_phase = 0;    // frames since the hold began (emu thread)
uint64_t g_bt_edges = 0;    // A presses while the turbo acted, the first one included (test evidence)
uint64_t g_bt_frames = 0;   // frames the turbo ran
// [3.7 T-CILA6 TURBO-FIRLATMA, ruling 357] the turbo only puts bombs down: v22::BombTurboRule over the local player's seat (v22_ram.h
// read_turbo_seat). g_bt_pass: the rule passes the real key through this frame (the player stands on a bomb or carries one); the debug
// port's hold then counts as the held key itself (the gates), as the device's A always does
blt2::session::v22::BombTurboRule g_bt_rule;
blt2::session::v22::TurboSeat g_bt_seatv;
bool g_bt_pass = false;
int g_bt_seat = -1;
uint64_t g_bt_pass_edges = 0;   // A presses the real key made while passed through (a lift with the glove; test evidence)
uint16_t g_bt_prev_a = 0;

void publish_input() {
    if (g_replay_in.active) {   // [REPLAY-SP] a single-player replay: the recorded keys and touch, nothing local
        g_nds->SetKeyMask(uint16_t(0xFFF & ~g_replay_in.keys));
        g_published_pressed = uint16_t(g_replay_in.keys & 0xFFF);
        if (g_replay_in.touch) g_nds->TouchScreen(g_replay_in.x, g_replay_in.y);
        else g_nds->ReleaseScreen();
        return;
    }
    // U3 A1: g_input_blocked (app mode, Tab menu) drops the host devices only; the CLI path never sets it
    // [v22-polish-1] a key-scripted test run ignores the keyboard, pads and mouse: a background test window must not
    // read the owner's gamepad (ACIK_ISLER W8-MERGE); its game input is the script, the walk and the debug port
    uint16_t host = (g_input_blocked || g_test_input_only) ? uint16_t(0) : uint16_t(g_kb | g_pad | g_stick | party_p1_keys());
    host = guard_filter(host);   // [v22-s1] V22-BGUARD (a no-op unless enabled: app mode only)
    // [3.6 TURBO-AYAR] the held bomb key becomes the turbo's presses while it acts (never on a watcher's or a returning player's own DS:
    // g_input_blocked); otherwise A is untouched
    bool dev_a = (host & v22::kKeyA) != 0;
    if (g_bt_on && !g_input_blocked && (dev_a || g_bt_debug.load(std::memory_order_relaxed)))
        host = uint16_t((host & ~v22::kKeyA) | g_bt_bit);
    else if (g_bt_pass && !g_input_blocked && g_bt_debug.load(std::memory_order_relaxed))   // [3.7 T-CILA6] the gates' hold = the held key
        host = uint16_t(host | v22::kKeyA);
    const uint16_t pass = g_guard.pass > 0 ? v22::kKeyB : uint16_t(0);
    uint16_t dmask = g_debug_mask;
    const bool rejoining = blt2::session::spect_rt::rejoin_active();
    if (rejoining) {   // [REJOIN-1] the returning player's keys go to its seat, not to this DS
        // [3.5 RJ-KEYS] the same devices as `host` above: a return / takeover session is always a Party session, whose
        // party_handle_event takes every keyboard and pad event into party's P1 (g_kb / g_pad / g_stick stay 0), and its
        // own DS forces g_input_blocked; so party's P1 keys are read past that force and the Tab menu (g_ui_input_blocked)
        // releases them as on the normal path
        uint16_t dev = (g_ui_input_blocked || g_test_input_only) ? uint16_t(0) : uint16_t(g_kb | g_pad | g_stick | party_p1_device_keys());
        dev_a = (dev & v22::kKeyA) != 0;   // [3.6 TURBO-AYAR] the returning player's held bomb key, as above
        if (g_bt_on && (dev_a || g_bt_debug.load(std::memory_order_relaxed))) dev = uint16_t((dev & ~v22::kKeyA) | g_bt_bit);
        else if (g_bt_pass && g_bt_debug.load(std::memory_order_relaxed)) dev = uint16_t(dev | v22::kKeyA);   // [3.7 T-CILA6]
        blt2::session::spect_rt::rejoin_local_keys(uint16_t((~g_debug_mask | dev) & 0xFFF));
        // [3.7 M-DONUS RJ-TOUCH, H-102] its touch on the DS bottom screen too (the mouse, a phone's finger, the Switch's touch screen:
        // all end in set_touch_from_mouse; the debug port's touch for the gates), released while the Tab menu is open as the keys;
        // before 3.7 the seat's record was built from the keys alone and the touch reached nobody
        if (g_debug_touch) blt2::session::spect_rt::rejoin_local_touch(true, g_dtx, g_dty);
        else blt2::session::spect_rt::rejoin_local_touch(g_mouse_touch && !g_ui_input_blocked && !g_test_input_only, g_mtx, g_mty);
        dmask = 0xFFF;
    }
    g_bt_dev_a = dev_a;   // [3.6 TURBO-AYAR] bturbo_before_frame's "held"
    g_human_pressed = uint16_t((host | ~dmask) & 0xFFF);   // [v3-t1] F1
    uint16_t mask = uint16_t(0xFFF & dmask & ~(host | g_auto_pressed | pass));
    mask = uint16_t((mask | g_rok_release) & ~g_rok_press & 0xFFF);   // [v3-t1] F1 terms (0 unless the countdown acts)
    const bool durum_hold = g_durum_ok_screen && blt2::session::durum_rt::ok_hold();   // [3.6 DURUM-UYGULAMA] the held OK
    if (durum_hold) mask = uint16_t(mask | v22::kKeyA);
    g_nds->SetKeyMask(mask);
    g_published_pressed = uint16_t(0xFFF & ~mask);
    // [v3-t1] the local A edge from the human keys only: the walk and the F1 press never restart the reminder
    if ((g_human_pressed & v22::kKeyA) && !(g_v22_prev_human & v22::kKeyA)) g_v22_local_a = true;
    g_v22_prev_human = g_human_pressed;
    if (g_auto_touch) g_nds->TouchScreen(g_atx, g_aty);
    else if (g_debug_touch && !rejoining) g_nds->TouchScreen(g_dtx, g_dty);   // [3.7 M-DONUS] a returner's goes to its seat (above)
    else if (g_mouse_touch && !g_input_blocked && !g_guard.asking && !g_test_input_only && !durum_hold) g_nds->TouchScreen(g_mtx, g_mty);
    else g_nds->ReleaseScreen();
    note_published_touch();   // [sw2d-s2] BLT2_KEY_LOG (test only)
}

// [3.6 TURBO-BOMBA] the game's scene now (v22_ram.h kSceneCur): the turbo acts only in the battle scene (0x18), so a held key never
// races through the menus, the Results or The Result with A
uint32_t g_bt_scene = 0;
uint32_t bturbo_scene() {
    if (!g_nds) return 0;
    const uint32_t m = g_nds->MainRAMMask;
    const uint8_t* ram = g_nds->MainRAM;
    const uint32_t a = v22::kSceneCur;
    return uint32_t(ram[a & m]) | (uint32_t(ram[(a + 1) & m]) << 8) | (uint32_t(ram[(a + 2) & m]) << 16) | (uint32_t(ram[(a + 3) & m]) << 24);
}

// [3.6 TURBO-BOMBA, TURBO-AYAR] before every emulated frame: whether the turbo acts this frame and its A bit (session_api.h
// bomb_turbo_pressed over the frames since the bomb key went down)
void bturbo_before_frame() {
    const int half = g_bt_half.load(std::memory_order_relaxed);
    const bool held = g_bt_dev_a || g_bt_debug.load(std::memory_order_relaxed);
    g_bt_scene = held ? bturbo_scene() : 0u;   // (read while held, also where the turbo is off: the gates see the battle)
    const bool active = half > 0 && half <= 4 && held && !g_replay_in.active && g_bt_scene == v22::kSceneBattle;
    // [3.7 T-CILA6 TURBO-FIRLATMA, ruling 357] the local player's seat as the game shows it before this frame: a returning player's /
    // a newcomer's seat on the rebuild, else this station's own (WLWork; single player P1). Read only while the turbo may act.
    v22::TurboSeat sv;
    bool rejoin_seat = false;
    if (active && g_nds) {
        const int rs = blt2::session::spect_rt::rejoin_seat();
        rejoin_seat = blt2::session::spect_rt::rejoin_active();
        g_bt_seat = rejoin_seat ? rs : v22::read_own_seat(g_nds->MainRAM, g_nds->MainRAMMask + 1u);
        if (g_bt_seat >= 0) sv = v22::read_turbo_seat(g_nds->MainRAM, g_nds->MainRAMMask + 1u, g_bt_seat);
        g_bt_seatv = sv;
    }
    const v22::BombTurboRule::Out o = g_bt_rule.step(held, active, half, sv, rejoin_seat);
    const bool on = o.on;
    const bool pass = active && !o.on;
    const uint16_t bit = on && o.a ? v22::kKeyA : uint16_t(0);
    if (on) {
        ++g_bt_phase;
        ++g_bt_frames;
    } else {
        g_bt_phase = 0;
    }
    if (pass) {   // the real key on a bomb: its presses (with the glove: a lift) counted for the gates
        const uint16_t a = (g_bt_dev_a || g_bt_debug.load(std::memory_order_relaxed)) ? v22::kKeyA : uint16_t(0);
        if (a && !g_bt_prev_a) ++g_bt_pass_edges;
        g_bt_prev_a = a;
    } else {
        g_bt_prev_a = bit;
    }
    if (bit == g_bt_bit && on == g_bt_on && pass == g_bt_pass) return;
    if (bit && !g_bt_bit) ++g_bt_edges;
    g_bt_bit = bit;
    g_bt_on = on;
    g_bt_pass = pass;
    publish_input();
}

// V22-BGUARD: a touch on the bottom bar's "(B) Back" on a guarded screen asks instead of reaching the game
// (lower-screen pixel coordinates). True = consumed.
bool guard_touch(int x, int y) {
    V22Guard& g = g_guard;
    if (!g.enabled || !g.screen || g.asking || g.pass > 0 || !v22::guard_touch_is_back(x, y)) return false;
    g.asking = true;
    ++g.asks;
    ++g.touch_asks;
    std::fprintf(stderr, "[v22] leave guard: Back touched on %s, asking\n", g.host ? "Recruiting (host)" : "Join (client)");
    publish_input();
    return true;
}

// ── WAV dump (BLT2_AUDIO_DUMP=path; test evidence that sound is produced) ─
void wav_header(FILE* f, uint64_t frames) {
    const uint32_t data = uint32_t(frames * 4);
    auto w32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto w16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fseek(f, 0, SEEK_SET);
    std::fwrite("RIFF", 1, 4, f); w32(36 + data); std::fwrite("WAVEfmt ", 1, 8, f);
    w32(16); w16(1); w16(2); w32(kAudioFrequency); w32(kAudioFrequency * 4); w16(4); w16(16);
    std::fwrite("data", 1, 4, f); w32(data);
    std::fseek(f, 0, SEEK_END);
}

void note_samples(const int16_t* s, uint32_t frames) {
    g_st.audio_samples += frames;
    for (uint32_t i = 0; i < frames * 2; ++i) {
        const int v = s[i] < 0 ? -int(s[i]) : int(s[i]);
        if (v > g_st.audio_peak) g_st.audio_peak = v;
        g_st.audio_sumsq += double(s[i]) * double(s[i]);
    }
    if (g_wav) {
        std::fwrite(s, kAudioFrameBytes, frames, g_wav);
        g_wav_frames += frames;
    }
}

std::string frontend_stats_json() {
    std::vector<float> v(g_st.emu_ms_ring.begin(), g_st.emu_ms_ring.end());
    const size_t n = std::min<size_t>(g_st.emu_frames, v.size());
    v.resize(n);
    std::sort(v.begin(), v.end());
    auto pct = [&](double q) { return n ? v[std::min(n - 1, size_t(q * double(n)))] : 0.f; };
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now().time_since_epoch()).count();
    const double rms = g_st.audio_samples ? std::sqrt(g_st.audio_sumsq / double(g_st.audio_samples * 2)) : 0.0;
    char und[32];
    if (g_audio) std::snprintf(und, sizeof und, "%" PRIu64, g_aq.underruns.load());
    else std::snprintf(und, sizeof und, "null");
    char b[2304];
    std::snprintf(b, sizeof b,
                  "{\"frames\":%" PRIu64 ",\"now_ticks\":%lld,\"freq\":1000000000,\"underruns\":%s,"
                  "\"audio\":\"%s\",\"audio_started\":%s,\"audio_mute\":%s,\"audio_queue\":%u,"
                  "\"audio_queue_min\":%u,\"audio_queue_max\":%u,\"audio_restarts\":%" PRIu64
                  ",\"audio_dropped\":%" PRIu64 ",\"audio_peak\":%d,\"audio_rms\":%.1f,"
                  "\"nds_frames\":%u,\"slices\":%" PRIu64 ",\"service_calls\":%" PRIu64
                  ",\"service_cycles\":%" PRIu64 ",\"turbo_frames\":%" PRIu64 ",\"late_frames\":%" PRIu64
                  ",\"emu_ms_avg\":%.3f,\"emu_ms_max\":%.3f,\"emu_ms_p50_last600\":%.3f,"
                  "\"emu_ms_p90_last600\":%.3f,\"emu_ms_p99_last600\":%.3f,\"wait_ms_avg\":%.3f,"
                  "\"present_ms_avg\":%.3f,\"window\":%s,\"fullscreen\":\"%s\","
                  "\"phase_lock\":%s,\"phase_lock_samples\":%" PRIu64 ",\"ds_nudged_frames\":%" PRIu64
                  ",\"audio_refills\":%" PRIu64 ",\"engine\":\"%s\",\"audio_samples\":%" PRIu64 ",\"save_writes\":%" PRIu64
                  ",\"save_errors\":%" PRIu64 ",\"audio_losses\":%" PRIu64 ",\"audio_reopens\":%" PRIu64
                  ",\"audio_open_fails\":%" PRIu64 "}",
                  g_st.frames, (long long)now, und, g_audio ? g_audio.driver.c_str() : "none",
                  g_aq.started.load() ? "true" : "false", g_aq.mute ? "true" : "false",
                  sdl_audio_count(g_audio, g_aq), g_st.aq_min == std::numeric_limits<uint32_t>::max() ? 0u : g_st.aq_min,
                  g_st.aq_max, g_st.audio_restarts, g_st.audio_dropped, g_st.audio_peak, rms,
                  g_nds->NumFrames, g_st.slices, g_st.service_calls, g_st.service_cycles, g_st.turbo_frames,
                  g_st.late_frames, g_st.emu_frames ? g_st.emu_ms_sum / double(g_st.emu_frames) : 0.0, g_st.emu_ms_max,
                  pct(0.5), pct(0.9), pct(0.99), g_st.frames ? g_st.wait_ms_sum / double(g_st.frames) : 0.0,
                  g_st.frames ? g_st.present_ms_sum / double(g_st.frames) : 0.0, g_pres ? "true" : "false",
                  fullscreen_name(g_pres.fullscreen), g_p.lock_valid ? "true" : "false", g_p.lock_samples,
                  g_p.ds_nudged, g_p.refills,
                  g_nds->IsJITEnabled() ? "jit" : "interp", g_st.audio_samples, blt2_save_writes(),
                  blt2_save_errors(), g_st.audio_losses, g_st.audio_reopens, g_st.audio_open_fails);
    return b;
}

std::string v22_json();   // [v22-s1] the `v22` debug command (defined with the session core below)
std::string rok_json();   // [v3-t1] F1: the `round_ok` debug command (defined with the session core below)
std::string karne_json();   // [v3.1 KARNE] the `karne` debug command (defined next to v22_after_frame)
std::string karne_feed_json();   // [3.6 D-KARNE] the `karne_feed` debug command (defined next to the DataSharing set counter)
std::string karne_card_json();   // [3.6 D-KARNE] the `karne_card` debug command (defined next to karne_json)

#if BLT2_RENDERER_GL
bool gl_screen_words(const u32** top, const u32** bot);   // [sw2d-s2] below, next to hash_screens
#endif

std::string handle(const std::string& line) {
    const std::string cmd = json_str(line, "cmd", "");
    if (cmd == "ping") return "{\"ok\":true}";
    if (cmd == "v22") return v22_json();   // [v22-s1] OK marks, leave guard, teams, profile name (docs/V22_S1.md)
    if (cmd == "karne") return karne_json();   // [v3.1 KARNE] the Maç Karnesi tally and its cross-check counters
    if (cmd == "karne_feed") return karne_feed_json();   // [3.6 D-KARNE] how the tally is fed (Steps / frames)
    if (cmd == "karne_card") return karne_card_json();   // [3.6 D-KARNE] the card's rows and the Kim kimi matrix as every station shows them
    if (cmd == "round_ok") return rok_json();   // [v3-t1] F1: the round-start countdown (docs/V3_T1.md)
    if (cmd == "replay") return blt2::session::replay_rt::debug_json();   // [v22-replay] recording / playback counters
    if (cmd == "durum") return blt2::session::durum_rt::debug_json();     // [DURUM-CEKIRDEK]
    if (cmd == "spect") return blt2::session::spect_rt::debug_json();   // [SEY-8] the spectator's rebuild
    if (cmd == "bturbo") {   // [3.6 TURBO-BOMBA] {"cmd":"bturbo","hold":1|0}: hold / release the bomb key for the turbo (gates); always answers the counters
        if (line.find("\"hold\"") != std::string::npos) g_bt_debug.store(json_u64(line, "hold", 0) != 0, std::memory_order_relaxed);
        char b[640];
        // [3.7 T-CILA6] + the pulse rule (ruling 357): the seat it reads, on a bomb / carrying now, frames passed through, standing,
        // carrying, the real key's presses while passed through, placements seen, presses let up without one, the learned frames
        std::snprintf(b, sizeof b, "{\"ok\":true,\"half\":%d,\"held\":%s,\"debug\":%s,\"on\":%s,\"bit\":%s,\"edges\":%" PRIu64 ",\"frames\":%" PRIu64
                      ",\"scene\":%u,\"seat\":%d,\"pass\":%s,\"stand\":%s,\"carry\":%s,\"cell\":[%d,%d],\"passes\":%" PRIu64
                      ",\"stand_frames\":%" PRIu64 ",\"carry_frames\":%" PRIu64 ",\"pass_edges\":%" PRIu64 ",\"placed_seen\":%" PRIu64
                      ",\"timeouts\":%" PRIu64 ",\"learned\":%u}",
                      g_bt_half.load(), g_bt_dev_a ? "true" : "false", g_bt_debug.load() ? "true" : "false", g_bt_on ? "true" : "false",
                      g_bt_bit ? "true" : "false", g_bt_edges, g_bt_frames, unsigned(g_bt_scene), g_bt_seat, g_bt_pass ? "true" : "false",
                      g_bt_seatv.stand ? "true" : "false", g_bt_seatv.carry ? "true" : "false", g_bt_seatv.col, g_bt_seatv.row,
                      g_bt_rule.passes(), g_bt_rule.stands(), g_bt_rule.carries(), g_bt_pass_edges, g_bt_rule.placed_seen(),
                      g_bt_rule.timeouts(), unsigned(g_bt_rule.learned()));
        return b;
    }
    if (cmd == "keys") {
        g_debug_mask = uint16_t(json_u64(line, "mask", 0xFFF));
        if (g_debug_mask != 0xFFF) ++g_host_presses;
        publish_input();
        return "{\"ok\":true}";
    }
    if (cmd == "touch") {
        g_dtx = uint16_t(json_u64(line, "x", 0));
        g_dty = uint16_t(json_u64(line, "y", 0));
        g_debug_touch = json_bool(line, "down", true);
        if (g_debug_touch) ++g_host_presses;
        publish_input();
        return "{\"ok\":true}";
    }
    if (cmd == "framebuffer") {
        const std::string e = json_str(line, "engine", "A");
#if BLT2_RENDERER_GL
        const u32* top = nullptr; const u32* bot = nullptr;   // [sw2d-s2] the readback helper
        if (!gl_screen_words(&top, &bot)) return "{\"error\":\"framebuffer not ready\"}";
#else
        void* top = nullptr; void* bot = nullptr;
        if (!g_nds->GPU.GetFramebuffers(&top, &bot) || !top || !bot)
            return "{\"error\":\"framebuffer not ready\"}";
#endif
        const u32* fb = (const u32*)((e == "B" || e == "b") ? bot : top);
        std::vector<uint8_t> rgb(256 * 192 * 3);
        for (size_t i = 0; i < 256 * 192; ++i) {
            rgb[3 * i] = uint8_t(fb[i] >> 16);
            rgb[3 * i + 1] = uint8_t(fb[i] >> 8);
            rgb[3 * i + 2] = uint8_t(fb[i]);
        }
        return "{\"w\":256,\"h\":192,\"rgb\":\"" + hex(rgb.data(), rgb.size()) + "\"}";
    }
    if (cmd == "frontend_stats") return frontend_stats_json();
    if (cmd == "late") return netlate_json();   // [B15] the late-fill tracker (session/net_late.h)
    if (cmd == "pace") {   // [v22-prio] the catch-up allowance (set with "catchup": N) and the emulation thread's class
        if (line.find("\"catchup\"") != std::string::npos)
            g_net_catchup = int(std::clamp<uint64_t>(json_u64(line, "catchup", kNetCatchupPeriods), 1, 30));
        // a stall of the emulation thread alone (the audio device keeps draining), as a long preemption would cause;
        // the commands run on the emulation thread, so this frame ends that much later (tests only, <= 500 ms)
        if (const uint64_t st = std::min<uint64_t>(json_u64(line, "stall_ms", 0), 500); st > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(st));
        // a frame that computes too long (the thread runs without blocking): the real-time demotion watch
        if (const uint64_t sp = std::min<uint64_t>(json_u64(line, "spin_ms", 0), 500); sp > 0) {
            const clk::time_point until = clk::now() + std::chrono::milliseconds(sp);
            while (clk::now() < until) {}
        }
        char b[160];
        std::snprintf(b, sizeof b, "{\"catchup\":%d,\"late_frames\":%" PRIu64 ",\"refills\":%" PRIu64 ",\"prio\":",
                      g_net_catchup, g_st.late_frames, g_p.refills);
        return std::string(b) + blt2::session::emu_prio::json() + "}";
    }
    if (cmd == "event_counts") {
        char b[256];
        std::snprintf(b, sizeof b, "{\"vblank9\":%u,\"vblank7\":%u,\"fifo9to7_tag10\":%" PRIu64
                      ",\"fifo7to9_injected\":%" PRIu64 ",%s}", g_nds->NumFrames, g_nds->NumFrames,
                      e6_counters().fifo9_tag10, e6_counters().injected, walk_status_fields().c_str());
        return b;
    }
    if (cmd == "read_mem") {
        const int cpu = int(json_u64(line, "cpu", 9)) == 7 ? 1 : 0;
        const uint32_t addr = uint32_t(json_u64(line, "addr", 0));
        const uint32_t len = std::min<uint32_t>(uint32_t(json_u64(line, "len", 4)), 1u << 20);
        std::vector<uint8_t> b(len);
        if (!bus_debug_copy(cpu, addr, b.data(), len)) return "{\"error\":\"unmapped\"}";
        return "{\"hex\":\"" + hex(b.data(), b.size()) + "\"}";
    }
    if (cmd == "wm_hle") return WM_A(stats_json)();
    if (cmd == "net_state") {
        // research/cleanroom-net: the network state as the session sees it through the host API only
        // (design notes, not public), the same for the old and a clean layer A/C; the differential flows judge
        // with it instead of the layers' own stats JSON. ds_epoch / L: the two layer-C stats fields the session reads.
        const char* link = "none";
        long long rtt = -1;
        if (wmnet::Client* cl = WM_A(relay_client)()) {
            const wmnet::ClientStats cs = cl->stats();
            switch (cs.state) {
                case wmnet::LinkState::Idle: link = "idle"; break;
                case wmnet::LinkState::Connecting: link = "connecting"; break;
                case wmnet::LinkState::Established: link = "connected"; break;
                case wmnet::LinkState::Stalled: link = "stalled"; break;
                case wmnet::LinkState::Disconnected:
                case wmnet::LinkState::Closed: link = "gone"; break;
                case wmnet::LinkState::Rejected: link = "rejected"; break;
            }
            rtt = cs.rtt_samples ? (long long)((cs.srtt_us + 500) / 1000) : -1;
        }
        const std::string ds = WM_C(stats_json)();
        auto field = [&ds](const char* key) -> long long {
            const size_t p = ds.find(key);
            return p == std::string::npos ? -1 : std::atoll(ds.c_str() + p + std::strlen(key));
        };
        char b[320];
        std::snprintf(b, sizeof b,
                      "{\"net_backend\":%s,\"session_active\":%s,\"relay_session_active\":%s,\"link\":\"%s\","
                      "\"rtt_ms\":%lld,\"ds_epoch\":%lld,\"L\":%lld,\"frame\":%u}",
                      WM_A_NET ? "true" : "false", WM_A(session_active)() ? "true" : "false",
                      WM_A(relay_session_active)() ? "true" : "false", link, rtt, field("\"ds_epoch\":"),
                      field("\"L\":"), g_nds ? g_nds->NumFrames : 0u);
        return b;
    }
    if (cmd == "identity") {
        std::string t = blt2id::canonical(), esc;
        for (char ch : t) { if (ch == '\n') esc += "\\n"; else esc += ch; }
        return std::string("{\"identity\":\"") + blt2_net_identity() + "\",\"text\":\"" + esc + "\"}";
    }
    if (cmd == "hle_replace") return "{\"h1\":" + e6_h1_json() + ",\"layer_c\":" + WM_C(stats_json)() + "}";
    if (cmd == "turbo") return "{\"ok\":false,\"error\":\"no debug turbo in the 2.0 runner\"}";
    // host-side input/presentation probes (WP2 tests of the SDL paths):
    // sdl_key / sdl_mouse push real SDL events (window coordinates in
    // points), which then take the same route as the OS's -- the renderer's
    // logical-size mapping, the keymap, the 2-frame touch hold
    if (cmd == "sdl_key" || cmd == "sdl_mouse") {
        if (!g_pres) return "{\"error\":\"no window\"}";
        SDL_Event ev{};
        const bool down = json_bool(line, "down", true);
        if (cmd == "sdl_key") {
            const SDL_Scancode sc = SDL_GetScancodeFromName(json_str(line, "key", "").c_str());
            if (sc == SDL_SCANCODE_UNKNOWN) return "{\"error\":\"unknown key\"}";
            ev.type = down ? SDL_KEYDOWN : SDL_KEYUP;
            ev.key.windowID = g_pres.window_id;
            ev.key.state = down ? SDL_PRESSED : SDL_RELEASED;
            ev.key.keysym.scancode = sc;
            ev.key.keysym.sym = SDL_GetKeyFromScancode(sc);
        } else {
            const std::string kind = json_str(line, "kind", down ? "down" : "up");
            ev.type = kind == "move" ? SDL_MOUSEMOTION : (kind == "down" ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP);
            if (ev.type == SDL_MOUSEMOTION) {
                ev.motion.windowID = g_pres.window_id;
                ev.motion.x = int(json_u64(line, "x", 0));
                ev.motion.y = int(json_u64(line, "y", 0));
            } else {
                ev.button.windowID = g_pres.window_id;
                ev.button.button = SDL_BUTTON_LEFT;
                ev.button.state = ev.type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
                ev.button.clicks = 1;
                ev.button.x = int(json_u64(line, "x", 0));
                ev.button.y = int(json_u64(line, "y", 0));
            }
        }
        return SDL_PushEvent(&ev) == 1 ? "{\"ok\":true}" : "{\"error\":\"push failed\"}";
    }
    if (cmd == "input_state") {
        char b[512];
        // U3-3: game_pressed = the DS keys the game sees pressed (what publish_input hands to SetKeyMask, inverted):
        // the Tab-menu gate reads it (g_kb keeps the raw device state while the menu blocks the host devices).
        // [v22-s1] taken from publish_input itself, so it includes the leave guard's filter and its one passed B
        const unsigned game_pressed = g_published_pressed;
        std::snprintf(b, sizeof b, "{\"keyboard\":%u,\"pad\":%u,\"stick\":%u,\"debug_mask\":%u,\"auto\":%u,"
                      "\"mouse_down\":%s,\"mouse_touch\":%s,\"mouse_x\":%u,\"mouse_y\":%u,\"debug_touch\":%s,"
                      "\"host_presses\":%" PRIu64 ",\"touch_frames_held\":%u,\"game_pressed\":%u,\"input_blocked\":%s,"
                      "\"guard_asking\":%s}",
                      g_kb, g_pad, g_stick, g_debug_mask,
                      g_auto_pressed, g_mouse_down ? "true" : "false", g_mouse_touch ? "true" : "false", g_mtx, g_mty,
                      g_debug_touch ? "true" : "false", g_host_presses, g_touch_frames_held, game_pressed,
                      g_input_blocked ? "true" : "false", g_guard.asking ? "true" : "false");
        return b;
    }
    if (cmd == "window_info") {
        if (!g_pres) return "{\"window\":false}";
        int ww = 0, wh = 0, ow = 0, oh = 0, lw = 0, lh = 0;
        SDL_GetWindowSize(g_pres.window, &ww, &wh);
        SDL_GetRendererOutputSize(g_pres.renderer, &ow, &oh);
        SDL_RenderGetLogicalSize(g_pres.renderer, &lw, &lh);
        SDL_Rect vp{};
        SDL_RenderGetViewport(g_pres.renderer, &vp);
        float sx = 0, sy = 0;
        SDL_RenderGetScale(g_pres.renderer, &sx, &sy);
        char b[384];
        std::snprintf(b, sizeof b, "{\"window\":true,\"window_w\":%d,\"window_h\":%d,\"output_w\":%d,\"output_h\":%d,"
                      "\"logical_w\":%d,\"logical_h\":%d,\"integer_scale\":%s,\"viewport\":[%d,%d,%d,%d],"
                      "\"scale\":[%.3f,%.3f],\"fullscreen\":\"%s\",\"window_flags\":%u}", ww, wh, ow, oh, lw, lh,
                      SDL_RenderGetIntegerScale(g_pres.renderer) ? "true" : "false", vp.x, vp.y, vp.w, vp.h, sx, sy,
                      fullscreen_name(g_pres.fullscreen), SDL_GetWindowFlags(g_pres.window));
        return b;
    }
    if (cmd == "state_save" || cmd == "state_load") {
        // single-device play only (layer A refuses savestates while a WM
        // session is active); a load restarts the audio queue
        if (WM_A(session_active)()) return "{\"error\":\"savestate refused: WM session active\"}";
        const std::string path = json_str(line, "path", "");
        if (path.empty()) return "{\"error\":\"savestate needs a path\"}";
        std::string error;
        const std::string ident = std::string(blt2_net_identity());
        if (cmd == "state_load") blt2_save_detach();   // 1.0: a loaded state never replaces the save
        const bool ok = cmd == "state_save" ? wp2_state_save(path, ident, &error) : wp2_state_load(path, ident, &error);
        if (!ok) return "{\"error\":\"" + json_escape(error) + "\"}";
        if (cmd == "state_load") { g_state_loaded = true; publish_input(); }
        return "{\"ok\":true}";
    }
    if (cmd == "save_flush") {
        // 1.0 debug "save flush": write the cartridge save now. Goes through
        // the core (SetNDSSave with the current SRAM -> Platform::WriteNDSSave),
        // so it exercises the same path as a game's save transaction
        const u32 len = g_nds->GetNDSSaveLength();
        if (!len || !g_nds->GetNDSSave()) return "{\"error\":\"no cartridge save memory\"}";
        std::vector<u8> copy(g_nds->GetNDSSave(), g_nds->GetNDSSave() + len);
        const uint64_t w0 = blt2_save_writes();
        g_nds->SetNDSSave(copy.data(), len);   // -> WriteNDSSave: noted (written through in CLI mode)
        blt2_save_flush_sync();                // [v3.1 SAVEWRITE] app mode: the file is in place when this returns; a failed write retries
        const bool wrote = blt2_save_writes() > w0;
        char b[160];
        std::snprintf(b, sizeof b, "{\"ok\":true,\"written\":%s,\"bytes\":%u,\"writes\":%" PRIu64 ",\"errors\":%" PRIu64 "}",
                      wrote ? "true" : "false", len, blt2_save_writes(), blt2_save_errors());
        return b;
    }
    if (std::string pr; party_debug_command(cmd, line, &pr)) return pr;   // Y1: party, party_keys
    if (cmd == "quit" || cmd == "frontend_exit") { g_quit = true; return "{\"ok\":true}"; }
#if BLT2_RENDERER_GL
    // [sw2d-s2] test only (BLT2_SW2D_TRIP_TEST=1): the ARM9 writes DISPCAPCNT with the enable bit, exactly as a game would,
    // so the next frame's line 0 starts a capture and the real tripwire path runs (the gate's fail-closed check)
    if (cmd == "sw2d_capture_test") {
        const char* t = std::getenv("BLT2_SW2D_TRIP_TEST");
        if (!(t && *t == '1')) return "{\"error\":\"BLT2_SW2D_TRIP_TEST is not set\"}";
        g_nds->ARM9IOWrite32(0x04000064, 0x80000000u);   // capture enable, bank A, source A, 128x128
        return "{\"ok\":true}";
    }
#endif
    return "{\"error\":\"unknown cmd\"}";
}

void process_commands() { blt2_debug_pump(handle); }

// ── [v3 T1] ruling 69 F3-3: the client's auto-join window follows the parent's first beacon ─────────────────────────────
// The client walk presses A on the room list for 8 frames of every 60 at DS frames 2420-2900 (the 1.0 rule). A parent that
// shows its room after that (a Switch parent's 5.5 s session build, a slow start) leaves the client on the list. From frame
// 2390 the relay client's beacons_rx is sampled every 8 frames; the first sampled frame b0 that sees a beacon moves the
// window to [max(2420, b0 + 30), max(2900, b0 + 510)), always below frame 6000. A parent already present at 2390 gives
// b0 = 2390, so exactly 2420-2900 as before. No relay client (LocalMp) or NDS_AUTO_JOIN_LEGACY=1 (A/B runs): the fixed
// window. Input only, through the read-only client stats: no frozen file changes. The state resets with NumFrames (a new
// session starts at frame 0).
namespace autojoin {
constexpr uint64_t kSampleFrom = 2390, kSampleEvery = 8;
constexpr uint64_t kLegacyOpen = 2420, kLegacyClose = 2900, kOpenAfter = 30, kCloseAfter = 510, kCap = 6000;
struct State {
    bool init = false, legacy = false, logged = false;
    uint64_t next_sample = kSampleFrom, b0 = 0;
};
State g_aj;

bool in_window(uint64_t vb) {
    if (vb < kSampleFrom) {
        if (g_aj.init) g_aj = State{};
        return false;
    }
    if (!g_aj.init) {
        g_aj.init = true;
        const char* e = std::getenv("NDS_AUTO_JOIN_LEGACY");
        g_aj.legacy = e && e[0] == '1' && e[1] == '\0';
    }
    wmnet::Client* cl = g_aj.legacy ? nullptr : WM_A(relay_client)();
    if (!cl) {
        if (!g_aj.logged) {
            g_aj.logged = true;
            std::fprintf(stderr, "[auto] client join window %llu-%llu (fixed: %s)\n", (unsigned long long)kLegacyOpen,
                         (unsigned long long)kLegacyClose, g_aj.legacy ? "NDS_AUTO_JOIN_LEGACY=1" : "no relay client");
        }
        return vb >= kLegacyOpen && vb < kLegacyClose;
    }
    if (g_aj.b0 == 0 && vb >= g_aj.next_sample && vb < kCap) {
        g_aj.next_sample = vb + kSampleEvery;
        if (cl->stats().beacons_rx > 0) {
            g_aj.b0 = vb;
            std::fprintf(stderr, "[auto] client: first parent beacon seen by frame %llu: join window %llu-%llu\n",
                         (unsigned long long)vb, (unsigned long long)std::max(kLegacyOpen, vb + kOpenAfter),
                         (unsigned long long)std::min(kCap, std::max(kLegacyClose, vb + kCloseAfter)));
        }
    }
    if (g_aj.b0 == 0) return false;
    return vb >= std::max(kLegacyOpen, g_aj.b0 + kOpenAfter) && vb < std::max(kLegacyClose, g_aj.b0 + kCloseAfter) &&
           vb < kCap;
}

// [v3.1 SWBOOT-C1] the walk's C1 version: the window follows the room list itself. From the frame the Join A ends and
// the game's WM session is active (`from`), beacons_rx is sampled every 8 frames; the first sample b0 that sees a beacon
// opens the window [b0 + 96, b0 + 510) (ruling 69 F3-3's beacon-relative close kept: a late parent moves it), below
// frame 6000. The game's room list took A from b0 + 98..104 (arm64 JIT, app rooms; docs/v31/w1_SWBOOTC1.md 3); an
// earlier A is ignored and an A after the join is harmless (both measured), so A is pressed 4 frames of every 8 (1.0: 8
// of 60) until the walk sees the client in a room. No relay client: [from, from + 900) with the same pulse.
// NDS_AUTO_JOIN_LEGACY=1: 1.0's fixed 2420-2900 and 8 of 60 (A/B runs).
constexpr uint64_t kC1OpenAfter = 96, kC1Pulse = 8, kC1NoRelaySpan = 900;   // A on for half of every pulse
uint64_t g_c1_open_after = kC1OpenAfter, g_c1_pulse = kC1Pulse;   // BLT2_WALK_C1_GAPS' 5th / 6th values (test only)
bool c1_press(uint64_t vb, uint64_t from) {
    const uint64_t open_after = g_c1_open_after, pulse = g_c1_pulse, pulse_on = std::max<uint64_t>(1, g_c1_pulse / 2);
    if (!g_aj.init) {
        g_aj.init = true;
        const char* e = std::getenv("NDS_AUTO_JOIN_LEGACY");
        g_aj.legacy = e && e[0] == '1' && e[1] == '\0';
        g_aj.next_sample = from;
    }
    if (g_aj.legacy) {
        if (!g_aj.logged) {
            g_aj.logged = true;
            std::fprintf(stderr, "[auto] client join window %llu-%llu (fixed: NDS_AUTO_JOIN_LEGACY=1)\n",
                         (unsigned long long)kLegacyOpen, (unsigned long long)kLegacyClose);
        }
        return vb >= kLegacyOpen && vb < kLegacyClose && (vb % 60) < 8;
    }
    wmnet::Client* cl = WM_A(relay_client)();
    if (!cl) {
        if (!g_aj.logged) {
            g_aj.logged = true;
            std::fprintf(stderr, "[auto] client join window %llu-%llu (C1, no relay client: A every %llu frames)\n",
                         (unsigned long long)from, (unsigned long long)(from + kC1NoRelaySpan), (unsigned long long)pulse);
        }
        return vb >= from && vb < from + kC1NoRelaySpan && vb < kCap && ((vb - from) % pulse) < pulse_on;
    }
    if (g_aj.b0 == 0 && vb >= g_aj.next_sample && vb < kCap) {
        g_aj.next_sample = vb + kSampleEvery;
        if (cl->stats().beacons_rx > 0) {
            g_aj.b0 = vb;
            std::fprintf(stderr, "[auto] client: first parent beacon seen by frame %llu: join window %llu-%llu (C1: A every "
                                 "%llu frames until the room is seen)\n", (unsigned long long)vb,
                         (unsigned long long)(vb + open_after), (unsigned long long)std::min(kCap, vb + blt2::session::walk::kC1JoinCloseAfter),
                         (unsigned long long)pulse);
        }
    }
    if (g_aj.b0 == 0) return false;
    // [v3.5 AUTOWALK REV-2] the pulse goes on until the walk sees the client in a room (the caller stops asking then), up to
    // blt2::session::walk::kC1JoinCloseAfter frames after b0 (was b0 + 510) and the cap: a slow join is no longer left on the room list
    return blt2::session::walk::c1_join_pulse(vb, g_aj.b0, open_after, pulse, pulse_on, kCap);
}
}  // namespace autojoin

// [v3.1 REC-AUTO] the auto walk (session/auto_walk.h): 1.0 frontend.cpp step_auto_battle_inputs' boot steps on the
// frame count, then the battle menu by the game's state (a broken save's error screen gets A, a late menu moves the
// menu presses; on a normal boot every press stays on 1.0's frame). "[walk] ..." lines on stderr for each step.
namespace walk = blt2::session::walk;
namespace karne = blt2::session::karne;   // [v3.1 KARNE]
walk::AutoWalk g_walk;

// [v3.1 SWBOOT-C1] the walk's version: C1 unless BLT2_WALK_C1=0 / off (the Switch NRO token walk10 sets it: the 1.0
// walk, the A/B and the way back). BLT2_WALK_C1_GAPS=D,A,M,J[,O,P] (test only: the readiness probes of the report)
// replaces C1's four gaps (walk::C1Gaps) and, optionally, the join window's opening after the beacon and its pulse.
walk::Version walk_version(walk::C1Gaps* gaps) {
    autojoin::g_c1_open_after = autojoin::kC1OpenAfter;
    autojoin::g_c1_pulse = autojoin::kC1Pulse;
    const char* e = std::getenv("BLT2_WALK_C1");
    if (e && (!std::strcmp(e, "0") || !std::strcmp(e, "off"))) return walk::Version::Walk10;
    if (const char* g = std::getenv("BLT2_WALK_C1_GAPS"); g && *g) {
        unsigned long long d = 0, a = 0, m = 0, j = 0, o = autojoin::kC1OpenAfter, pu = autojoin::kC1Pulse;
        const int n = std::sscanf(g, "%llu,%llu,%llu,%llu,%llu,%llu", &d, &a, &m, &j, &o, &pu);
        if (n >= 4) {
            gaps->down_after_fade = d, gaps->a_after_down = a, gaps->after_mp_fade = m, gaps->join_a_after_down = j;
            autojoin::g_c1_open_after = o;
            autojoin::g_c1_pulse = std::max(2ull, pu);
            std::fprintf(stderr, "[walk] test knob BLT2_WALK_C1_GAPS=%s: DOWN %llu after the menu's fade, A %llu after a "
                                 "DOWN, %llu after the Multiplayer menu's fade, Join A %llu after its DOWN, the join window "
                                 "%llu after the beacon, A every %llu frames\n", g, d, a, m, j, o,
                         (unsigned long long)autojoin::g_c1_pulse);
        }
    }
    return walk::Version::C1;
}

// [v3.1 SWBOOT-C2] C2 (the boot screens by the fade state, with C1 only): on unless BLT2_WALK_C2=0 / off (the Switch NRO
// token noc2 sets it: C1 alone, the console A/B). BLT2_WALK_C2_GAPS=I,T,S1,S2 (test only: the readiness probes of the
// report) replaces its four gaps (walk::C2Gaps). BLT2_WALK_TRACE=FILE (test only): one line per frame while the walk reads
// the game (frame, scene, pending, MASTER_BRIGHT A / B, the walk's keys and touch), appended.
bool walk_c2(walk::C2Gaps* gaps) {
    const char* e = std::getenv("BLT2_WALK_C2");
    if (e && (!std::strcmp(e, "0") || !std::strcmp(e, "off"))) return false;
    if (const char* g = std::getenv("BLT2_WALK_C2_GAPS"); g && *g) {
        unsigned long long i = 0, t = 0, s1 = 0, s2 = 0;
        if (std::sscanf(g, "%llu,%llu,%llu,%llu", &i, &t, &s1, &s2) == 4) {
            gaps->intro = i, gaps->title = t, gaps->tap1 = s1, gaps->tap2 = s2;
            std::fprintf(stderr, "[walk] test knob BLT2_WALK_C2_GAPS=%s: the opening animation's press %llu after its "
                                 "fade-up, the title's %llu after its fade-in, Battle Mode taps %llu after Select Mode's "
                                 "fade-in and %llu apart\n", g, i, t, s1, s2);
        }
    }
    return true;
}
std::FILE* g_walk_trace = nullptr;

bool v22_namer_waiting();   // [v3.1 SWBOOT-C1] the profile-name rule (g_namer, below) has not written the name yet

void walk_configure() {
    autojoin::g_aj = autojoin::State{};   // [v3.1 SWBOOT-C1] a new session's join window
    walk::C1Gaps gaps;
    walk::C2Gaps c2gaps;
    const walk::Version ver = g_role ? walk_version(&gaps) : walk::Version::Walk10;
    const bool c2 = ver == walk::Version::C1 && walk_c2(&c2gaps);
    g_walk.configure(g_role == 1   ? walk::Role::Host
                     : g_role == 2 ? walk::Role::Client
                     : g_role == 3 ? walk::Role::Menu   // [KUCUK-4]
                                   : walk::Role::Off,
                     ver, gaps, c2, c2gaps);
    // [v3.5 AUTOWALK] BLT2_WALK_DROP=mpa,finala,jdown,intro,title,tap (test only): the first press of each is not sent, as if
    // the game had lost it (the walk presses again / backs out); logged when set
    if (const char* d = g_role ? std::getenv("BLT2_WALK_DROP") : nullptr) {
        uint32_t mask = 0;
        const std::string s = std::string(",") + d + ",";
        auto has = [&](const char* k) { return s.find(std::string(",") + k + ",") != std::string::npos; };
        if (has("mpa")) mask |= walk::AutoWalk::kDropMpA;
        if (has("finala")) mask |= walk::AutoWalk::kDropFinalA;
        if (has("jdown")) mask |= walk::AutoWalk::kDropJoinDown;
        if (has("intro")) mask |= walk::AutoWalk::kDropIntro;
        if (has("title")) mask |= walk::AutoWalk::kDropTitle;
        if (has("tap")) mask |= walk::AutoWalk::kDropTap;
        g_walk.set_test_drops(mask);
        std::fprintf(stderr, "[walk] test knob BLT2_WALK_DROP=%s: the first press of those is not sent (mask %u)\n", d, mask);
    }
    for (const std::string& l : g_walk.lines()) std::fprintf(stderr, "%s\n", l.c_str());
    if (g_walk_trace) std::fclose(g_walk_trace);
    const char* tr = g_role ? std::getenv("BLT2_WALK_TRACE") : nullptr;
    g_walk_trace = tr && *tr ? std::fopen(tr, "a") : nullptr;
    if (g_walk_trace) setvbuf(g_walk_trace, nullptr, _IOLBF, 0);
}

// [KUCUK-4] the walk's role, stage and the frame C2 finished (0 = not) for the debug port's event_counts (the gates'
// sp_to_battle waits for the single player's menu walk)
std::string walk_status_fields() {
    char b[96];
    std::snprintf(b, sizeof b, "\"walk\":\"%s\",\"walk_stage\":\"%s\",\"walk_done\":%llu",
                  g_role == 1 ? "host" : g_role == 2 ? "client" : g_role == 3 ? "menu" : "off", walk::to_string(g_walk.stage()),
                  (unsigned long long)g_walk.c2_handover());
    return b;
}

void step_auto_battle() {
    if (!g_role) return;
    const uint64_t vb = g_nds->NumFrames;
    const bool c1 = g_walk.version() == walk::Version::C1;
    const bool reading = g_walk.needs_view();
    walk::View view = reading ? walk::read_view(g_nds->MainRAM, g_nds->MainRAMMask + 1u) : walk::View{};
    if (c1 && reading) {   // [v3.1 SWBOOT-C1] the fade state, the WM session, the profile-name rule (read only)
        view.bright_a = g_nds->GPU.MasterBrightnessA;
        view.bright_b = g_nds->GPU.MasterBrightnessB;
        view.wm_active = WM_A(blocks_turbo)();
        view.namer_waiting = v22_namer_waiting();
    } else if (g_walk_trace && reading) {   // [v3.1 SWBOOT-C2] Walk10's trace (Walk10 itself never reads the fades)
        view.bright_a = g_nds->GPU.MasterBrightnessA;
        view.bright_b = g_nds->GPU.MasterBrightnessB;
    }
    const walk::Input in = g_walk.step(vb, view, g_host_presses);
    if (g_walk_trace && reading)   // [v3.1 SWBOOT-C2] BLT2_WALK_TRACE (test only)
        std::fprintf(g_walk_trace, "%llu %02x %02x %04x %04x %03x%s\n", (unsigned long long)vb, unsigned(view.scene & 0xFF),
                     unsigned(view.pending & 0xFF), unsigned(view.bright_a), unsigned(view.bright_b), unsigned(in.keys),
                     in.touch ? "+T" : "");
    // [v3.1 SWBOOT-C1] the walk's end points carry the wall time since frame 0 (both versions: the console A/B compares
    // the same events, the host's Recruiting and the client's room, not the boot screen's end that C1 moves)
    static clk::time_point s_t0;
    if (vb == 0) s_t0 = clk::now();
    for (const std::string& l : g_walk.lines()) {
        const bool end_point = l.find("the walk is done") != std::string::npos || l.find("fast-forward ends") != std::string::npos ||
                               l.find("walk stops") != std::string::npos || l.find("go on by hand") != std::string::npos ||
                               l.find("C2: Battle Mode opens") != std::string::npos;   // [v3.1 SWBOOT-C2] C2's end
        if (end_point)
            std::fprintf(stderr, "%s (+%.2f s after frame 0)\n", l.c_str(),
                         std::chrono::duration<double>(clk::now() - s_t0).count());
        else
            std::fprintf(stderr, "%s\n", l.c_str());
    }
    uint16_t keys = uint16_t(in.keys | blt2::session::spect_rt::keys());   // [SEY-8] the rebuild's host A on Recruiting
    // [v3 T1] F3-3: the client's join window, after its last walk press; it moves with the walk's menu presses
    if (g_role == 2 && keys == 0 && !in.touch && g_walk.client_join_open(vb) && g_host_presses == 0) {
        if (!c1) {
            if (autojoin::in_window(vb - g_walk.shift()) && (vb % 60) < 8) keys = 1u;
        } else if (g_walk.stage() != walk::AutoWalk::Stage::Done && g_walk.wm_frame() != 0 &&
                   autojoin::c1_press(vb, std::max(g_walk.join_open_frame(), g_walk.wm_frame()))) {
            keys = 1u;   // [v3.1 SWBOOT-C1] until the walk sees the client in a room
        }
    }
    g_auto_pressed = keys;
    g_auto_touch = in.touch;
    g_atx = in.tx;
    g_aty = in.ty;
    publish_input();
}

// ── [sw2d-s2] test-only, both builds: frame-keyed P1 input and per-frame screen hashes (the soft-vs-GL gate) ────────
// BLT2_KEY_SCRIPT=FILE: P1's keys and touch as a pure function of the DS frame (NumFrames before the frame runs), in the
// harness/scripts/e3_battle.txt format: "<frame> key A+START <frames>", "<frame> touch X Y <frames>", '#' comments,
// plus the one-frame lines BLT2_KEY_LOG writes: "<frame> mask <hex>" and "<frame> mask <hex> touch X Y" (a recorded
// run replayed frame by frame). Two runs with the same script, ROM, save, BIOS and engine see the same input on the
// same frame. ORed with the auto battle walk (rooms), which it never replaces. BLT2_KEY_LOG=FILE: the P1 input the
// frame ran with (keys pressed + touch, after every source: devices, debug port, walk, script), one line per frame
// with any input. BLT2_SCREEN_HASH_LOG=FILE: "<NumFrames> <hash_screens>" per emulated frame (boot turbo included).
// Unset (every real session): nothing is read, nothing is written, nothing changes.
struct KeyScriptEv {
    uint64_t start = 0, end = 0;
    uint16_t keys = 0;
    bool touch = false;
    uint16_t x = 0, y = 0;
};
std::vector<KeyScriptEv> g_kscript;
FILE* g_hash_log = nullptr;
FILE* g_key_log = nullptr;
bool g_key_log_touch = false;   // the touch state publish_input gave the emulator last
uint16_t g_key_log_tx = 0, g_key_log_ty = 0;

bool load_key_script(const std::string& path, std::string* err) {
    g_kscript.clear();
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) { *err = "cannot read BLT2_KEY_SCRIPT " + path; return false; }
    static const struct { const char* name; uint16_t bit; } kKeys[] = {
        {"A", 1u << 0}, {"B", 1u << 1}, {"SELECT", 1u << 2}, {"START", 1u << 3}, {"RIGHT", 1u << 4}, {"LEFT", 1u << 5},
        {"UP", 1u << 6}, {"DOWN", 1u << 7}, {"R", 1u << 8}, {"L", 1u << 9}, {"X", 1u << 10}, {"Y", 1u << 11}};
    char line[512];
    int no = 0;
    while (std::fgets(line, sizeof line, f)) {
        ++no;
        if (char* h = std::strchr(line, '#')) *h = 0;
        char kind[16] = {}, a[128] = {};
        unsigned long long frame = 0;
        unsigned b = 0, c = 0, d = 0;
        const int n = std::sscanf(line, "%llu %15s %127s %u %u %u", &frame, kind, a, &b, &c, &d);
        if (n <= 0) continue;
        KeyScriptEv e;
        e.start = frame;
        if (n >= 3 && !std::strcmp(kind, "mask")) {   // a BLT2_KEY_LOG line: exactly this frame
            unsigned mask = 0, tx = 0, ty = 0;
            char tk[16] = {};
            const int m = std::sscanf(line, "%*llu %*15s %x %15s %u %u", &mask, tk, &tx, &ty);
            if (!(m == 1 || (m == 4 && !std::strcmp(tk, "touch")))) {
                std::fclose(f);
                *err = "BLT2_KEY_SCRIPT line " + std::to_string(no) + ": expected '<frame> mask <hex> [touch X Y]'";
                return false;
            }
            e.keys = uint16_t(mask & 0xFFF);
            e.end = frame + 1;
            if (m == 4) {
                e.touch = true;
                e.x = uint16_t(tx);
                e.y = uint16_t(ty);
            }
        } else if (n == 4 && !std::strcmp(kind, "key")) {
            for (char* tok = std::strtok(a, "+"); tok; tok = std::strtok(nullptr, "+")) {
                bool known = false;
                for (const auto& k : kKeys) if (!std::strcmp(tok, k.name)) { e.keys |= k.bit; known = true; }
                if (!known) { std::fclose(f); *err = "BLT2_KEY_SCRIPT line " + std::to_string(no) + ": unknown key " + tok; return false; }
            }
            e.end = frame + b;
        } else if (n == 5 && !std::strcmp(kind, "touch")) {
            e.touch = true;
            e.x = uint16_t(std::strtoul(a, nullptr, 10));
            e.y = uint16_t(b);
            e.end = frame + c;
        } else {
            std::fclose(f);
            *err = "BLT2_KEY_SCRIPT line " + std::to_string(no) + ": expected '<frame> key K+K <n>' or '<frame> touch X Y <n>'";
            return false;
        }
        g_kscript.push_back(e);
    }
    std::fclose(f);
    std::fprintf(stderr, "[blt2] key script %s: %zu events (P1, frame-keyed; test input)\n", path.c_str(), g_kscript.size());
    return true;
}

void note_published_touch() {
    if (!g_key_log) return;
    if (g_auto_touch) { g_key_log_touch = true; g_key_log_tx = g_atx; g_key_log_ty = g_aty; }
    else if (g_debug_touch) { g_key_log_touch = true; g_key_log_tx = g_dtx; g_key_log_ty = g_dty; }
    else if (g_mouse_touch && !g_input_blocked && !g_guard.asking && !g_test_input_only) { g_key_log_touch = true; g_key_log_tx = g_mtx; g_key_log_ty = g_mty; }
    else g_key_log_touch = false;
}

// [REPLAY-SP] the input the console runs the next frame with, as publish_input gave it (the same rules as the key log)
blt2::session::replay_rt::InputNow current_input() {
    blt2::session::replay_rt::InputNow in;
    in.keys = uint16_t(g_published_pressed & 0xFFF);
    if (g_auto_touch) { in.touch = true; in.x = g_atx; in.y = g_aty; }
    else if (g_debug_touch) { in.touch = true; in.x = g_dtx; in.y = g_dty; }
    else if (g_mouse_touch && !g_input_blocked && !g_guard.asking && !g_test_input_only) { in.touch = true; in.x = g_mtx; in.y = g_mty; }
    return in;
}

// the input this frame runs with (right before RunSlice): a line when anything is pressed or touched
void log_frame_input() {
    if (!g_key_log) return;
    if (g_published_pressed == 0 && !g_key_log_touch) return;
    if (g_key_log_touch)
        std::fprintf(g_key_log, "%u mask %03x touch %u %u\n", g_nds->NumFrames, unsigned(g_published_pressed), unsigned(g_key_log_tx),
                     unsigned(g_key_log_ty));
    else
        std::fprintf(g_key_log, "%u mask %03x\n", g_nds->NumFrames, unsigned(g_published_pressed));
}

void step_key_script() {
    if (g_kscript.empty()) return;
    const uint64_t vb = g_nds->NumFrames;
    uint16_t keys = 0;
    bool td = false;
    uint16_t tx = 0, ty = 0;
    for (const KeyScriptEv& e : g_kscript) {
        if (vb < e.start || vb >= e.end) continue;
        if (e.touch) { td = true; tx = e.x; ty = e.y; }
        else keys |= e.keys;
    }
    if (!g_role) {   // no walk: the script owns the auto input
        g_auto_pressed = keys;
        g_auto_touch = td;
        g_atx = tx;
        g_aty = ty;
    } else {         // with the walk (rooms): added to it, the walk's touch wins
        g_auto_pressed = uint16_t(g_auto_pressed | keys);
        if (td && !g_auto_touch) { g_auto_touch = true; g_atx = tx; g_aty = ty; }
    }
    publish_input();
}

// S5 mid-sleep service (E6 main.cpp / 1.0 frontend.cpp service_wm_net)
void service_wm_net() {
    const uint64_t start = g_nds->Blt2SysTimestamp();
    const uint64_t frame_end = (start / kFrameCycles + 1u) * kFrameCycles;
    const uint64_t cap = frame_end - kFrameCycles / 8;
    if (start >= cap) {
        wmnet::fine_sleep_us(250);
        return;
    }
    const uint64_t limit = std::min(start + kFrameCycles / 4, cap);
    ++g_st.service_calls;
    while (g_nds->Blt2SysTimestamp() < limit && WM_A(service_wanted)()) {
        e6_service_rearm();
        const uint64_t stop = std::min(limit, g_nds->Blt2SysTimestamp() + 2130);
        ++g_st.slices;
        if (g_nds->RunSlice(stop)) {
            // the frame completed inside the service window (should not
            // happen: the cap keeps 1/8 frame); counted as a frame
            ++g_st.frames;
        }
    }
    g_st.service_cycles += g_nds->Blt2SysTimestamp() - start;
    WM_A(note_service)(g_nds->Blt2SysTimestamp() - start);
}

inline void net_sleep_slice() { wmnet::fine_sleep_us(250); }

// [3.7 X-60HZ] The base period of the next frame: the DS's own, or the display's while the lock has it (session/xd_lock.h; only in a
// session that may, never with the relay). Then the core's resampler makes the sound fit the speed and the queue's trim (`nudge`)
// goes into it instead of into the period, so the frames keep their distance to the flip.
double g_xd_skew = 1.0;   // what this console's SPU was given
// The refill's low-water mark while the lock has the pace. Right after the device took its block the queue may well read half its target
// and be fine: the next block is two frames away. An early frame would leave its place before the flip for nothing.
constexpr double kXdLowWater = 0.3;
void xd_skew(double v) {
    if (v == g_xd_skew) return;
    g_xd_skew = v;
    g_nds->SPU.SetOutputSkew(v);
}
double xd_period(bool have_audio, uint32_t queued, uint32_t target, double* nudge) {
    auto& hub = blt2::session::xd::g_hub;
    if (!hub.locks()) return kBaseS;
    if (!have_audio) {
        hub.stopped();
        xd_skew(1.0);
        return kBaseS;
    }
    const auto s = [](clk::time_point t) { return std::chrono::duration<double>(t.time_since_epoch()).count(); };
    const double now = s(clk::now()), due = s(g_p.due);
    // a short queue while the timer is behind is a stall being made up: the frames that follow at once fill it
    const double period = hub.next(now, due, double(queued) >= kXdLowWater * double(target) || due + kBaseS < now);
    if (hub.speed() == 1.0) {
        xd_skew(1.0);
        return kBaseS;
    }
    xd_skew(hub.speed() * (1.0 + *nudge));
    *nudge = 0.0;
    return period;
}

// 1.0 frontend.cpp net_pace_frame. `queued` / `target` are the audio queue
// depth and its target; have_audio false (no device): the audio terms are
// left out (E6 behaviour), the frame timer alone paces.
void net_pace_frame(bool relay, bool have_audio, uint32_t queued, uint32_t target) {
    Pacer& p = g_p;
    // [B15] a station whose record a late-fill relay substituted runs its next frame early (net_late.h)
    double late_factor = 1.0;
    if (relay) {
        netlate_frame();
        if (g_netlate.catchup() && g_late_factor > 1.0) late_factor = g_late_factor;
    }
    const clk::time_point now = clk::now();
    if (!p.armed) {
        p.armed = true;
        p.avg = double(queued);
        p.due = now;
    }
    double nudge = 0.0, err = 0.0;
    if (have_audio) {
        if (g_late_surplus > 0.0) {
            // [L26-FIX] O1: the catch-up's surplus is not lag for the trim (it is cut out by drain_audio); never more
            // than the queue holds above its target, so this can only cancel a slow-down, never cause a speed-up.
            // [L26-YASTIK-SES] the surplus now waits in the queue for its skip, so the queue's own ripple of one frame's
            // samples is allowed (else every low point of the ripple ate surplus and the trim slowed the catch-up again:
            // in the simulation the late player went from 46 % to 76 % substituted); what this lets through is bounded
            // by one frame's samples, inside the trim's +-0.2 %
            g_late_surplus = std::min(g_late_surplus,
                                      std::max(0.0, double(queued) + double(kAudioFrequency) * kBaseS - double(target)));
            p.avg += (double(queued) - g_late_surplus - p.avg) * 0.05;
        } else {
            p.avg += (double(queued) - p.avg) * 0.05;
        }
        err = (p.avg - double(target)) / double(std::max<uint32_t>(target, 1));
        nudge = std::clamp(err * 0.002, -0.002, 0.002);
    }
    if (relay) {
        // child phase lock: the parent's round lands 0.6 frame after this
        // station's frame release (1.0 comment: the game's V-count timed sync)
        uint64_t age_us = 0;
        uint32_t arrivals = 0;
        if (WM_A(child_round_phase)(&age_us, &arrivals) && arrivals == 1 &&
            p.frame_start.time_since_epoch().count() != 0) {
            const clk::time_point arr = now - std::chrono::microseconds(age_us);
            double ph = std::chrono::duration<double>(arr - p.frame_start).count() / kBaseS;
            ph -= std::floor(ph);
            double e = ph - 0.6;
            if (e >= 0.5) e -= 1.0; else if (e < -0.5) e += 1.0;
            if (!p.lock_valid) { p.step_left_s = kBaseS * e; p.lock = 0.0; }
            else if (p.step_left_s == 0.0) p.lock = p.lock * 0.8 + e * 0.2;
            p.lock_valid = true;
            ++p.lock_samples;
        } else if (arrivals > 1) {
            p.lock_valid = false; p.lock = 0.0; p.step_left_s = 0.0;
        }
        if (p.lock_valid) nudge += std::clamp(p.lock * 0.03, -0.015, 0.015);
        // layer C (M5): slower only while the audio queue is at or above
        // its target (the audio-depth correction always wins)
        double ds = 0.0;
        // [L26-FIX] O2: not while the late-fill lag rule runs (net_late.h lagging(); never in a room without late fill)
        const bool allow = (!have_audio || err >= 0.0) && !g_netlate.lagging();
        if (WM_C(pace_nudge)(&ds, allow) && allow) { nudge += ds; if (ds > 0) ++p.ds_nudged; }
    }
    const double base_s = relay ? kBaseS : xd_period(have_audio, queued, target, &nudge);   // [3.7 X-60HZ]
    double step = 0.0;
    if (p.step_left_s != 0.0) {
        step = std::clamp(p.step_left_s, -0.0015, 0.0015);
        p.step_left_s -= step;
        if (std::abs(p.step_left_s) < 1e-6) p.step_left_s = 0.0;
    }
    const auto period = std::chrono::duration_cast<clk::duration>(
        std::chrono::duration<double>((base_s * (1.0 + nudge) + step) / late_factor));
    if (late_factor > 1.0) {   // [B15]
        g_netlate.took_early(late_factor);
        ++g_late_early;
        // [L26-FIX] O1: this shortened period leaves (1 - 1/factor) of a frame's samples undrained
        if (have_audio) g_late_surplus += double(kAudioFrequency) * kBaseS * (1.0 - 1.0 / late_factor);
    }
    p.due += period;
    const clk::time_point planned = p.due;   // [3.7 X-60HZ]
    // audio-led refill (M5 fix round, AIR_AUDIO.md §6.1; P1): below the
    // low-water mark the next frame starts now, keeping at most 30 periods
    // of debt; otherwise the two-period resync ([v22-prio] g_net_catchup periods, 8)
    const double low_water = (!relay && blt2::session::xd::g_hub.engaged() ? kXdLowWater : 0.625) * double(target);   // 1280 of 2048
    if (have_audio && double(queued) < low_water) {
        if (p.due > now) { p.due = now; ++p.refills; }
        if (p.due + 30 * period < now) p.due = now - 30 * period;
    } else if (p.due + g_net_catchup * period < now) {
        p.due = now;   // a slow frame: resync
        ++g_st.late_frames;
    }
    if (!relay && blt2::session::xd::g_hub.locks()) {   // [3.7 X-60HZ]
        if (p.due != planned) blt2::session::xd::g_hub.moved();
        // the host shows the frame that starts now under the number SessionStats::frames has while it is made: g_st.frames
        blt2::session::xd::g_hub.started(g_st.frames, std::chrono::duration<double>(p.due.time_since_epoch()).count());
    }
    const clk::time_point ws = clk::now();
    double wait_svc = 0.0;
    for (;;) {
        process_commands();
        const clk::time_point t = clk::now();
        if (t >= p.due || g_quit) break;
        const double left = std::chrono::duration<double>(p.due - t).count();
        if (relay && left > std::max(0.001, 2.0 * p.service_s) && WM_A(service_wanted)()) {
            service_wm_net();
            const double took = std::chrono::duration<double>(clk::now() - t).count();
            p.service_s += (took - p.service_s) * 0.1;
            wait_svc += took;
        } else if (left > 0.00025) {
            net_sleep_slice();
        } else {
            wmnet::fine_sleep_us(uint32_t(left * 1e6) + 1);
        }
    }
    const clk::time_point we = clk::now();
    g_st.wait_ms_sum += std::chrono::duration<double, std::milli>(we - ws).count();
    p.wait_valid = relay;
    p.wait_s = std::chrono::duration<double>(we - ws).count();
    p.wait_svc_s = wait_svc;
    // a stall that hits the thread while it sleeps makes the wait end late
    p.wait_over_s = we > p.due ? std::chrono::duration<double>(we - p.due).count() : 0.0;
    p.frame_start = p.due;
}

void discard_spu_output() {
    std::array<s16, 2048> buf{};
    while (g_nds->SPU.ReadOutput(buf.data(), 1024) > 0) {}
}

// ── [mac-ses] V35 MAC-SES: the audio device may be missing, stop, change or come back (docs/v35/MAC-SES.md) ────────────
// The game audio is the emulation clock of a single-player or replay session (drain_audio waits for the queue to fall back to
// the pace floor) and the ring the SDL callback empties. Three things used to end the session's sound, or freeze it:
//   * no device at start (CoreAudio refused, "no output device"): silent for the whole session, no second try;
//   * the device stopped consuming (unplugged, a CoreAudio fault, the Mac asleep): drain_audio waited for a queue that never
//     fell, for ever (V32-SEY0 KI-1: the frozen replay);
//   * the default output changed (headphones in or out): SDL reports the lost device and the callback stops.
// Now: a device whose callback does not run for kAudioDeadMs while the session waits for it is dropped (the closing runs on a
// helper thread: a hung HAL must not take the emulation thread with it), the frame timer paces that session as it does with no
// device at all (E6; the emulation, the lockstep and every digest are untouched: only wall-clock waiting changes), and a
// helper thread tries to open the default device again, after 1, 2, 4 ... 30 s and at once on an SDL_AUDIODEVICEADDED.
// The open is on the helper thread (CoreAudio takes 50-200 ms): the emulation thread only picks the result up. BLT2_AUDIO=none
// (tests, the mute lines of the gates) never reopens.
// Mac and Windows only (MAC-SES scope): on the Switch SDL plays through one process-wide audren renderer and the menu sounds' device is
// closed around a session (menu_sfx_sdl.h); a reopen there is a console job (nothing here runs on it, behaviour as before).
#if defined(__SWITCH__)
constexpr bool kAudioHealthOn = false;
#else
constexpr bool kAudioHealthOn = true;
#endif
constexpr uint64_t kAudioDeadMs = 1000;        // a waiting session with no callback for this long: the device is dead
constexpr int kAudioDeadMinPolls = 150;        // ... and at least this many 1 ms polls saw no callback (a stalled PROCESS is no dead device)
constexpr int kAudioRetryFirstMs = 1000, kAudioRetryMaxMs = 30000;

struct AudioHealth {
    bool wanted = false;                       // BLT2_AUDIO is not "none"
    int retry_ms = kAudioRetryFirstMs;
    clk::time_point next_try{};
    clk::time_point t_start{};                 // session start (the test hooks' clock)
    std::atomic<int> open_state{0};            // 0 idle, 1 the helper is opening, 2 its result waits (`opened`)
    std::thread opener;
    AudioOut opened;
    std::thread closer;                        // closes an abandoned device
    std::atomic<bool> closer_done{true};
    // events (SDL event watch, any thread)
    std::atomic<bool> dev_added{false};
    std::atomic<uint32_t> dev_removed{0};
    bool watch_on = false;
    // test hooks (BLT2_AUDIO_TEST="dead_at=FRAMES;open_fail_ms=MS;nowatch": inside our own app only; nothing without the variable)
    uint64_t test_dead_at = 0;                 // emulated frames (g_st.frames) after which the callback stops, once
    int64_t test_open_fail_ms = 0;             // an open before this many ms after the session start fails
    bool test_dead_done = false;
    bool test_nowatch = false;                 // `nowatch`: the dead-device detection off (shows the old freeze, V32-SEY0 KI-1)
    // the per-frame liveness monitor (audio_service): a started device whose callback has not run for kAudioDeadMs while the
    // session stepped kAudioDeadMinPolls frames. A net-paced station never waits for the device (it drops blocks instead),
    // so drain_audio's own watch does not see its device die; this one does.
    uint64_t mon_cb = 0;
    clk::time_point mon_t{};
    int mon_frames = 0;
} g_ah;

int SDLCALL audio_event_watch(void*, SDL_Event* e) {
    if (e->type == SDL_AUDIODEVICEADDED && e->adevice.iscapture == 0) g_ah.dev_added.store(true);
    else if (e->type == SDL_AUDIODEVICEREMOVED && e->adevice.iscapture == 0) g_ah.dev_removed.store(e->adevice.which);
    return 0;
}

// An open as the session does it (also the helper's): the test hook can refuse it for a while.
bool audio_open_now(AudioOut& out) {
    if (g_ah.test_open_fail_ms > 0 &&
        std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - g_ah.t_start).count() < g_ah.test_open_fail_ms) {
        SDL_SetError("test hook: no output device yet");
        return false;
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return false;   // the subsystem itself failed earlier
    return sdl_audio_open(out, g_aq);
}

void audio_health_start() {
    const char* a = std::getenv("BLT2_AUDIO");
    g_ah.wanted = kAudioHealthOn && !(a && !std::strcmp(a, "none"));
    g_ah.t_start = clk::now();
    g_ah.retry_ms = kAudioRetryFirstMs;
    g_ah.next_try = g_ah.t_start + std::chrono::milliseconds(g_ah.retry_ms);
    g_ah.test_dead_at = 0;
    g_ah.test_open_fail_ms = 0;
    g_ah.test_dead_done = false;
    g_ah.test_nowatch = false;
    g_ah.dev_added.store(false);
    g_ah.dev_removed.store(0);
    if (const char* t = std::getenv("BLT2_AUDIO_TEST"); t && *t) {
        std::string v = t;
        for (size_t i = 0; i < v.size();) {
            size_t j = v.find(';', i);   // not ',': BLT2_RUNNER_ENV is split at commas
            if (j == std::string::npos) j = v.size();
            const std::string tok = v.substr(i, j - i);
            if (tok.rfind("dead_at=", 0) == 0) g_ah.test_dead_at = std::strtoull(tok.c_str() + 8, nullptr, 10);
            else if (tok == "nowatch") g_ah.test_nowatch = true;
            else if (tok.rfind("open_fail_ms=", 0) == 0) g_ah.test_open_fail_ms = std::strtoll(tok.c_str() + 13, nullptr, 10);
            i = j + 1;
        }
        std::fprintf(stderr, "[sdl] audio test hooks: dead_at=%llu open_fail_ms=%lld nowatch=%d\n",
                     (unsigned long long)g_ah.test_dead_at, (long long)g_ah.test_open_fail_ms, int(g_ah.test_nowatch));
    }
    if (!g_ah.watch_on) {
        SDL_AddEventWatch(audio_event_watch, nullptr);
        g_ah.watch_on = true;
    }
}

void audio_helpers_join() {   // the end of a session: nothing of ours may outlive the SDL audio subsystem
    if (g_ah.opener.joinable()) g_ah.opener.join();
    if (g_ah.open_state.load() == 2) {
        sdl_audio_close(g_ah.opened);
        g_ah.opened = AudioOut{};
    }
    g_ah.open_state.store(0);
    if (g_ah.closer.joinable()) {
        if (g_ah.closer_done.load()) g_ah.closer.join();
        else g_ah.closer.detach();   // a HAL that never answers: the device is left to the process's exit
    }
    if (g_ah.watch_on) {
        SDL_DelEventWatch(audio_event_watch, nullptr);
        g_ah.watch_on = false;
    }
}

// The device is gone or dead: the session goes on by the frame timer; a reopen is scheduled.
void audio_abandon_device(const char* why) {
    if (!g_audio) return;
    std::fprintf(stderr, "[sdl] audio device lost (%s): frame-timer pacing until a device opens again\n", why);
    const SDL_AudioDeviceID dev = g_audio.dev;
    g_audio = AudioOut{};
    g_aq.started.store(false);
    ++g_st.audio_losses;
    g_late_surplus = 0.0;   // [L26-FIX] its queue is gone
    g_skip.clear();         // [L26-YASTIK-SES] and what was held for it
    if (g_ah.closer.joinable() && g_ah.closer_done.load()) g_ah.closer.join();
    if (!g_ah.closer.joinable()) {
        g_ah.closer_done.store(false);
        g_ah.closer = std::thread([dev] {
            SDL_PauseAudioDevice(dev, 1);
            SDL_CloseAudioDevice(dev);
            g_ah.closer_done.store(true);
        });
    }   // else an earlier close still hangs: this device is left behind (a dead one costs nothing)
    g_ah.retry_ms = kAudioRetryFirstMs;
    g_ah.next_try = clk::now() + std::chrono::milliseconds(g_ah.retry_ms);
}

// While a session waits for the device's queue: true once the callback has been silent for kAudioDeadMs.
struct AudioDeadWatch {
    uint64_t cb = g_aq.cb_count.load(std::memory_order_relaxed);
    clk::time_point t = clk::now();
    int polls = 0;
    bool stalled() {
        if (!kAudioHealthOn || g_ah.test_nowatch) return false;
        const uint64_t now_cb = g_aq.cb_count.load(std::memory_order_relaxed);
        const clk::time_point n = clk::now();
        if (now_cb != cb) {
            cb = now_cb;
            t = n;
            polls = 0;
            return false;
        }
        return ++polls >= kAudioDeadMinPolls && std::chrono::duration_cast<std::chrono::milliseconds>(n - t).count() >= int64_t(kAudioDeadMs);
    }
};

// 1.0 frontend.cpp drain_audio (SDL2 path), on melonDS's SPU output. Moves
// every produced block into the device queue, then paces the frame:
// net relay session -> net_pace_frame; single player -> wait until the
// queue is back at the pace floor (audio is the clock).
uint32_t drain_audio(bool throttle, uint32_t pace_floor, bool relay) {
    // as a net-paced station the frame timer paces, so a device clock that
    // is off by more than the +-0.2 % nudge must not grow the latency
    constexpr uint32_t kMpClientAudioSlackFrames = 4096;
    const bool net_paced = throttle && relay;
    std::array<int16_t, 2048> samples{};
    for (;;) {
        const int got = g_nds->SPU.ReadOutput(samples.data(), 1024);
        if (got <= 0) break;
        uint32_t frames = uint32_t(got);
        note_samples(samples.data(), frames);
        const int16_t* push_s = samples.data();
        if (net_paced && (g_netlate.armed() || g_skip.held() > 0)) {
            // [L26-YASTIK-SES] the catch-up's surplus leaves in a few small skips at quiet points (net_late.h SkipPlanner)
            g_skip_out.clear();
            blt2::session::netlate::SkipCut sc;
            const uint32_t k = g_skip.step(samples.data(), frames, g_netlate.armed() ? g_late_surplus : 0.0,
                                           sdl_audio_count(g_audio, g_aq), pace_floor,
                                           pace_floor + kMpClientAudioSlackFrames, g_skip_out, &sc);
            if (k) g_late_surplus = std::max(0.0, g_late_surplus - double(k));
            if (sc.made && g_late_cutlog)
                std::fprintf(g_late_cutlog, "cut %" PRIu64 " %u %s %.1f\n", g_late_wav_frames + sc.out_pos, sc.len,
                             sc.forced ? "forced" : "planned", sc.db);
            frames = uint32_t(g_skip_out.size() / 2);
            if (frames == 0) continue;   // held for the search window
            push_s = g_skip_out.data();
        } else if (g_skip_out.capacity() > 0 && !net_paced) {
            g_skip_out = std::vector<int16_t>{};
        }
        if (net_paced && sdl_audio_count(g_audio, g_aq) > pace_floor + kMpClientAudioSlackFrames) {
            g_st.audio_dropped += frames;
            if (g_late_surplus > 0.0) g_late_surplus = std::max(0.0, g_late_surplus - double(frames));   // [L26-FIX]
            if (g_late_cutlog) std::fprintf(g_late_cutlog, "drop %" PRIu64 " %u\n", g_late_wav_frames, frames);
            continue;
        }
        if (g_late_wav) {   // [L26-YASTIK-SES] tests: what the device is given
            std::fwrite(push_s, kAudioFrameBytes, frames, g_late_wav);
            g_late_wav_frames += frames;
        }
        AudioDeadWatch dead;   // [mac-ses]
        while (!sdl_audio_try_push(g_audio, g_aq, push_s, frames)) {
            if (!throttle) { ++g_st.audio_queue_errors; break; }
            process_commands();
            SDL_Delay(1);
            if (dead.stalled()) { audio_abandon_device("no callback while the queue is full"); return 0; }
        }
    }
    if (net_paced) {
        // [L26-YASTIK-SES] the frames held for a skip's search are queued audio for the pacer (0 unless armed)
        net_pace_frame(true, true, sdl_audio_count(g_audio, g_aq) + g_skip.held(), pace_floor);
        return sdl_audio_count(g_audio, g_aq);
    }
    if (g_skip.held() > 0) {   // [L26-YASTIK-SES] no longer net-paced: what was held goes out uncut
        g_skip_out.clear();
        g_skip.flush(g_skip_out);
        if (!sdl_audio_try_push(g_audio, g_aq, g_skip_out.data(), uint32_t(g_skip_out.size() / 2))) ++g_st.audio_queue_errors;
    }
    uint32_t queued = sdl_audio_count(g_audio, g_aq);
    if (throttle && !relay && g_sp_timer_pace && pace_floor <= kAudioQueueFrames) {
        // [MAC-60SLOW] after the glide: evenly spaced frames; the queue depth trims the period (never a dropped block)
        net_pace_frame(false, true, queued, pace_floor);
        return sdl_audio_count(g_audio, g_aq);
    }
    g_p.armed = false;
    const clk::time_point ws = clk::now();
    // audio is the host's real-time clock: never drop a block; the sleep
    // only stops the queue rising above the floor
    AudioDeadWatch dead;   // [mac-ses]
    while (throttle && queued > pace_floor && !g_quit) {
        process_commands();
        if (relay) {
            if (WM_A(service_wanted)()) service_wm_net();
            else net_sleep_slice();
        } else {
            SDL_Delay(1);
        }
        queued = sdl_audio_count(g_audio, g_aq);
        if (dead.stalled()) { audio_abandon_device("no callback while the session waits"); return 0; }
    }
    g_st.wait_ms_sum += std::chrono::duration<double, std::milli>(clk::now() - ws).count();
    return queued;
}

void reset_audio(uint32_t& threshold, uint32_t& floor) {
    if (g_audio) {
        sdl_audio_pause(g_audio, true);
        sdl_audio_clear(g_audio, g_aq);
        g_aq.started.store(false);
    }
    threshold = kAudioQueueFrames;
    floor = threshold;
    ++g_st.audio_restarts;
    g_late_surplus = 0.0;   // [L26-FIX] the queue is empty again
    g_skip.clear();         // [L26-YASTIK-SES]
}

// [mac-ses] once per frame (core_after_present): a lost device announced by SDL, a finished open to pick up, a retry due.
void audio_service(uint32_t& start_threshold, uint32_t& pace_floor) {
    if (!kAudioHealthOn) return;
    if (g_ah.test_dead_at && !g_ah.test_dead_done && g_audio && g_st.frames >= g_ah.test_dead_at) {
        g_ah.test_dead_done = true;
        g_aq.test_dead.store(true);   // the callback stops: what a device that stopped consuming looks like
        std::fprintf(stderr, "[sdl] audio test hook: the device's callback stopped at frame %llu\n", (unsigned long long)g_st.frames);
    }
    if (const uint32_t gone = g_ah.dev_removed.exchange(0); gone != 0 && g_audio && gone == uint32_t(g_audio.dev))
        audio_abandon_device("SDL_AUDIODEVICEREMOVED");
    if (g_audio && g_aq.started.load() && !g_ah.test_nowatch) {
        const uint64_t cb = g_aq.cb_count.load(std::memory_order_relaxed);
        const clk::time_point n = clk::now();
        if (cb != g_ah.mon_cb || g_ah.mon_frames == 0) {
            g_ah.mon_cb = cb;
            g_ah.mon_t = n;
            g_ah.mon_frames = 1;
        } else if (++g_ah.mon_frames >= kAudioDeadMinPolls / 3 &&
                   std::chrono::duration_cast<std::chrono::milliseconds>(n - g_ah.mon_t).count() >= int64_t(kAudioDeadMs)) {
            audio_abandon_device("no callback for 1 s while the session runs");
        }
    } else {
        g_ah.mon_frames = 0;
    }
    if (g_audio || !g_ah.wanted) return;
    const int st = g_ah.open_state.load(std::memory_order_acquire);
    if (st == 2) {
        g_ah.opener.join();
        g_ah.open_state.store(0);
        if (g_ah.opened) {
            g_audio = g_ah.opened;
            g_ah.opened = AudioOut{};
            g_aq.test_dead.store(false);
            reset_audio(start_threshold, pace_floor);   // empty ring, paused, prebuffer again
            g_p.armed = false;                          // the pacer re-syncs (timer-paced -> audio-fed)
            ++g_st.audio_reopens;
            g_ah.retry_ms = kAudioRetryFirstMs;
            std::fprintf(stderr, "[sdl] audio device opened again: %s\n", g_audio.driver.c_str());
            return;
        }
        ++g_st.audio_open_fails;
        g_ah.retry_ms = std::min(g_ah.retry_ms * 2, kAudioRetryMaxMs);
        g_ah.next_try = clk::now() + std::chrono::milliseconds(g_ah.retry_ms);
        return;
    }
    if (st == 1) return;
    const clk::time_point now = clk::now();
    const bool added = g_ah.dev_added.exchange(false);
    if (!added && now < g_ah.next_try) return;
    if (g_ah.opener.joinable()) g_ah.opener.join();
    g_ah.open_state.store(1);
    g_ah.opener = std::thread([] {
        AudioOut o;
        if (audio_open_now(o)) g_ah.opened = o;
        else g_ah.opened = AudioOut{};
        g_ah.open_state.store(2, std::memory_order_release);
    });
}

void set_touch_from_mouse(int x, int y, bool down) {
    // logical canvas coordinates (SDL2 maps mouse events to the renderer's
    // logical size); the lower screen is y 192..383
    if (!down || x < 0 || x >= kScreenWidth || y < kScreenHeight || y >= 2 * kScreenHeight) {
        g_mouse_touch = false;
    } else {
        g_mouse_touch = true;
        g_mtx = uint16_t(std::clamp(x, 0, kScreenWidth - 1));
        g_mty = uint16_t(std::clamp(y - kScreenHeight, 0, kScreenHeight - 1));
    }
    publish_input();
}

SDL_GameController* g_controller = nullptr;
SDL_JoystickID g_controller_id = -1;

// [DPAD-1 PAD-NIN] Player 1's pad button -> DS key bit. Real pads on the desktop / Android are Nintendo BY POSITION (right button =
// DS A, as in the menus and in Party Mode); the touch controller keeps its own label map (bomb = SDL "a" = DS A). The Switch keeps
// its own sdl_controller_bit (the player's bindings; SDL already reports positionally there): not swapped twice.
uint16_t p1_pad_bit(SDL_GameController* c, SDL_GameControllerButton b) {
#if defined(__SWITCH__)
    (void)c;
    return sdl_controller_bit(b);
#else
    return sdl_is_touch_pad(c) ? sdl_controller_bit(b) : sdl_controller_bit_by_position(b);
#endif
}

void poll_events() {
    SDL_Event ev{};
    while (SDL_PollEvent(&ev)) {
        if (party_handle_event(ev)) { publish_input(); continue; }   // Y1: per-player keyboard / pads
        switch (ev.type) {
            case SDL_QUIT:
                g_quit = true;
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_CLOSE) g_quit = true;
                if (ev.window.event == SDL_WINDOWEVENT_LEAVE && g_mouse_down) {
                    g_mouse_down = false;
                    if (g_touch_frames_held < 2) g_touch_release_pending = true;
                    else set_touch_from_mouse(0, 0, false);
                }
                break;
            case SDL_KEYDOWN:
                if (ev.key.repeat) break;
                if (ev.key.keysym.scancode == SDL_SCANCODE_F11) {
                    sdl_present_toggle_fullscreen(g_pres);
                } else if (const uint16_t bit = sdl_key_bit(ev.key.keysym.scancode)) {
                    ++g_host_presses;
                    g_kb |= bit;
                    publish_input();
                }
                break;
            case SDL_KEYUP:
                if (const uint16_t bit = sdl_key_bit(ev.key.keysym.scancode)) {
                    g_kb &= uint16_t(~bit);
                    publish_input();
                }
                break;
            case SDL_CONTROLLERDEVICEADDED:
                if (!g_controller) {
                    g_controller = SDL_GameControllerOpen(ev.cdevice.which);
                    if (g_controller) {
                        g_controller_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_controller));
                        std::fprintf(stderr, "[sdl] Player 1 controller: %s\n", SDL_GameControllerName(g_controller));
                    }
                }
                break;
            case SDL_CONTROLLERDEVICEREMOVED:
                if (g_controller && ev.cdevice.which == g_controller_id) {
                    SDL_GameControllerClose(g_controller);
                    g_controller = nullptr;
                    g_controller_id = -1;
                    g_pad = g_stick = 0;
                    publish_input();
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP:
                if (g_controller && ev.cbutton.which == g_controller_id) {
                    const uint16_t bit = p1_pad_bit(g_controller, SDL_GameControllerButton(ev.cbutton.button));
                    if (bit) {
                        if (ev.type == SDL_CONTROLLERBUTTONDOWN) { g_pad |= bit; ++g_host_presses; }
                        else g_pad &= uint16_t(~bit);
                        publish_input();
                    }
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (ev.button.button == SDL_BUTTON_LEFT && ev.button.windowID == g_pres.window_id &&
                    ev.button.y >= kScreenHeight && ev.button.y < 2 * kScreenHeight && ev.button.x >= 0 &&
                    ev.button.x < kScreenWidth) {
                    g_mouse_down = true;
                    ++g_host_presses;
                    g_touch_release_pending = false;
                    g_touch_frames_held = 0;
                    set_touch_from_mouse(ev.button.x, ev.button.y, true);
                }
                break;
            case SDL_MOUSEBUTTONUP:
                if (ev.button.button == SDL_BUTTON_LEFT && g_mouse_down) {
                    g_mouse_down = false;
                    // a click shorter than the ARM7's touch polling must still
                    // be seen: keep it for at least 2 frames (1.0)
                    if (g_touch_frames_held < 2) g_touch_release_pending = true;
                    else set_touch_from_mouse(0, 0, false);
                }
                break;
            case SDL_MOUSEMOTION:
                if (g_mouse_down && ev.motion.windowID == g_pres.window_id)
                    set_touch_from_mouse(ev.motion.x, ev.motion.y, true);
                break;
            default:
                break;
        }
    }
    if (g_controller) {
        // left stick -> D-pad with hysteresis (1.0)
        const float lx = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0f;
        const float ly = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0f;
        bool changed = false;
        auto dir = [&](float value, uint16_t bit, bool positive) {
            const float v = positive ? value : -value;
            const bool held = (g_stick & bit) != 0;
            const bool next = v > (held ? 0.35f : 0.5f);
            if (next != held) {
                if (next) g_stick |= bit; else g_stick &= uint16_t(~bit);
                changed = true;
            }
        };
        dir(lx, 1u << 4, true);
        dir(lx, 1u << 5, false);
        dir(ly, 1u << 6, false);
        dir(ly, 1u << 7, true);
        if (changed) publish_input();
    }
}

// SIGTERM / SIGINT (a launcher closing the game, Ctrl-C): leave the frame
// loop normally, so the pending save is written
void on_term_signal(int) { g_quit = true; }

uint64_t now_ms() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(clk::now().time_since_epoch()).count());
}

// ═════════════════════════ U3 A1: the session core ═════════════════════════
// Today's main() after parse(), split at the two seams of U3_PLAN 2 (frame order): the host presents between
// core_step() and core_after_present(). One core per process at a time (layer A/C, party and the adapter are
// process-wide); core_destroy() puts every static back so the next core starts as a fresh process (R1).

// EU YB2P "Bomberman Land Touch! 2 (Europe) (En,Fr,De,Es,It)", SHA-1 of the whole image: the key of the ram_view
// addresses (U3_RAM 6, last row). Any other image -> rom_known false -> no tags.
constexpr const char* kYb2pRomSha1 = "a6818fae967e9b9651e52d2a3ffa71d048f8a0e1";

struct Core {
    Options o;
    bool cli = false;
    bool room = false;
    bool jit = false;
    const char* engine_why = "";
    NDSArgs args;
    blt2id::GuestConfig cfg;
    std::string id;
    NdsPtr nds;
    bool rom_known = false;
    uint64_t max_frames = 0;
    bool turbo_active = false, turbo_block_logged = false;
    uint32_t audio_start_threshold = kAudioStartFrames;
    uint32_t audio_pace_floor = kAudioQueueFrames;
    // one frame, core_step -> core_after_present
    bool relay = false;
    bool stepped = false;
    double ms = 0.0;
    uint64_t loop_us = 0;
    // app mode
    bool app_sdl = false;           // SDL_InitSubSystem done by the core (app mode)
    bool paused = false;
    clk::time_point pause_due{};
    int frame_hashes_wanted = 0;
    std::vector<uint64_t> frame_hashes;
    // [v22-replay] a replay at 2x / 4x or fast-forwarding: its audio is dropped and presents are paced at 60 Hz (or not
    // at all while seeking)
    bool replay_fast = false, replay_seeking = false;
    clk::time_point replay_due{};
};
Core* g_core = nullptr;
constexpr uint32_t kGlideStepFrames = 300;

#if BLT2_RENDERER_GL
// ── [sw2d-s2] the GL 2D renderer ─────────────────────────────────────────────────────────────────────────────────────
SDL_Window* g_gl_own_window = nullptr;   // no host context (CLI mode, session tests): a hidden window of our own,
SDL_GLContext g_gl_own_ctx = nullptr;    // created once and kept for the process (one GL context per process)
bool g_gl_tripped = false;               // the capture tripwire fired (app mode handler); the session stops
bool g_gl_slow_logged = false;
std::vector<u32> g_gl_px;                // readback buffer: top screen then bottom screen

void gl_tripwire(void*) { g_gl_tripped = true; }

// Replaces the console's software renderer with GLRenderer on the current GL context, or on a hidden context of our
// own when there is none. Fail closed: false (and `err`) whenever the console would draw with anything but the GL 2D
// renderer its identity (renderer=gl) claims. CPU framebuffers only for CLI mode, whose presenter wants CPU pixels.
bool gl_attach(bool cli, std::string* err) {
    if (SDL_GL_GetCurrentContext() == nullptr) {
        if (g_gl_own_ctx == nullptr) {
            if (SDL_WasInit(SDL_INIT_VIDEO) == 0) {
                SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");   // a context holder only: never take the focus
                if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
                    *err = std::string("[gl] SDL video init failed (the GL renderer needs a GL context): ") + SDL_GetError();
                    return false;
                }
            }
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
            g_gl_own_window = SDL_CreateWindow("blt2 GL renderer", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 16, 16,
                                               SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
            if (g_gl_own_window) g_gl_own_ctx = SDL_GL_CreateContext(g_gl_own_window);
            if (!g_gl_own_ctx) {
                *err = std::string("[gl] no OpenGL 3.3 core context: ") + SDL_GetError();
                return false;
            }
        }
        if (SDL_GL_MakeCurrent(g_gl_own_window, g_gl_own_ctx) != 0) {
            *err = std::string("[gl] SDL_GL_MakeCurrent failed: ") + SDL_GetError();
            return false;
        }
    }
    if (!gladLoadGLLoader((GLADloadproc)SDL_GL_GetProcAddress)) { *err = "[gl] gladLoadGL failed"; return false; }
    const clk::time_point t0 = clk::now();   // GLRenderer::Init compiles its programs (no shader cache yet)
    auto rend = std::make_unique<GLRenderer>(*g_nds);
    rend->SetCPUFramebuffers(cli);
    g_nds->SetRenderer(std::move(rend));
    const double init_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    // GPU::SetRenderer falls back to the software renderer when Init fails: never run like that under renderer=gl
    auto* gl = dynamic_cast<GLRenderer*>(&g_nds->GetRenderer());
    if (!gl) { *err = "[gl] GLRenderer::Init failed (see the log); refusing to run the soft renderer under renderer=gl"; return false; }
    RendererSettings rs{};
    rs.ScaleFactor = 1;
    rs.Threaded = false;   // ruling 30
    g_nds->GetRenderer().SetRenderSettings(rs);
    if (gl->ThreadedRefused() || !g_nds->GPU.IsCaptureTripwireArmed()) { *err = "[gl] renderer state check failed"; return false; }
    // app mode: the session stops itself (RendererStopped); CLI mode keeps the core's default (message, exit 70)
    g_gl_tripped = false;
    g_nds->GPU.ArmCaptureTripwire(true, cli ? nullptr : gl_tripwire, nullptr);
    g_gl_slow_logged = false;
    std::fprintf(stderr, "[gl] GL 2D renderer + soft 3D (%s): GL_VENDOR=%s GL_RENDERER=%s GL_VERSION=%s; init %.1f ms; "
                         "capture tripwire armed (%s)\n", g_gl_own_ctx ? "own hidden context" : "the host's window context",
                 (const char*)glGetString(GL_VENDOR), (const char*)glGetString(GL_RENDERER),
                 (const char*)glGetString(GL_VERSION), init_ms, cli ? "exit 70" : "stops the session");
    return true;
}

// Both screens as the soft renderer's words: CPU framebuffers (CLI mode) as they are, else one readback of the output
// texture (session/gl_readback.h). Off the play path: the first one during a room session is logged.
bool gl_screen_words(const u32** top, const u32** bot) {
    void* t = nullptr; void* b = nullptr;
    if (g_nds->GPU.GetFramebuffers(&t, &b) && t && b) { *top = (const u32*)t; *bot = (const u32*)b; return true; }
    auto* gl = dynamic_cast<GLRenderer*>(&g_nds->GetRenderer());
    if (!gl) return false;
    g_gl_px.resize(size_t(kScreenWidth) * kScreenHeight * 2);
    if (!blt2::glrb::read_ds_screens(gl->GetOutputTexture(), g_gl_px.data(), g_gl_px.data() + size_t(kScreenWidth) * kScreenHeight))
        return false;
    if (!g_gl_slow_logged && WM_A(relay_session_active)()) {
        g_gl_slow_logged = true;
        std::fprintf(stderr, "[gl] slow path: a screen readback during a room session (tests / debug only)\n");
    }
    *top = g_gl_px.data();
    *bot = g_gl_px.data() + size_t(kScreenWidth) * kScreenHeight;
    return true;
}
#endif

uint64_t hash_screens() {
#if BLT2_RENDERER_GL
    const u32* top = nullptr; const u32* bot = nullptr;
    if (!gl_screen_words(&top, &bot)) return 0;
#else
    void* top = nullptr; void* bot = nullptr;
    if (!g_nds->GPU.GetFramebuffers(&top, &bot) || !top || !bot) return 0;
#endif
    uint64_t h = 1469598103934665603ull;   // FNV-1a 64 over both screens, 32-bit words
    for (const void* p : {(const void*)top, (const void*)bot}) {
        const uint32_t* w = (const uint32_t*)p;
        for (size_t i = 0; i < size_t(kScreenWidth) * kScreenHeight; ++i) { h ^= w[i]; h *= 1099511628211ull; }
    }
    h ^= g_nds->NumFrames;
    h *= 1099511628211ull;
    return h;
}

// ── [v22-s1] per-frame work of the app session (docs/V22_S1.md) ───────────────────────────────────────────────────
v22::OkTracker g_ok;                 // V21-OK
karne::Tracker g_karne;              // [v3.1 KARNE] the Maç Karnesi (read-only tally of the emulated RAM, one update per frame)
v22::OkMode g_ok_mode = v22::OkMode::Single;
v22::ProfileNamer g_namer;           // U3I-5 decision 1b
bool v22_namer_waiting() { return g_namer.pending(); }   // [v3.5 AUTOWALK REV-1] Waiting AND a valid record about to be written   // [v3.1 SWBOOT-C1]
struct V22Profile {
    bool enabled = false;
    std::string want;                // the app's ASCII name (SessionConfig::player_name)
    std::string save_name;           // the name the save file holds ("" = no profile in it)
    std::string backup;              // the backup of the save (made now or by an earlier run)
    bool backup_made = false;
    std::string why_off;             // why the rule is off this session
    int card_copies = 0;             // profile copies patched in the cartridge's backup memory
} g_v22p;

double v22_now() { return std::chrono::duration<double>(clk::now().time_since_epoch()).count(); }

void v22_reset() {
    g_guard = V22Guard{};
    g_published_pressed = 0;
    g_human_pressed = 0;
    g_v22_prev_human = 0;
    g_v22_local_a = false;
    g_ok.reset();
    g_ok_mode = v22::OkMode::Single;
    g_namer = v22::ProfileNamer{};
    g_v22p = V22Profile{};
    g_karne.reset();
    {   // [v3.1 KARNE] BLT2_KARNE=0 switches the tally off (the frame-hash A/B of the report; on by default)
        const char* ke = std::getenv("BLT2_KARNE");
        g_karne.set_enabled(!(ke && (!std::strcmp(ke, "0") || !std::strcmp(ke, "off"))));
    }
}

std::string karne_json() { return g_karne.json(); }
std::string karne_card_json() { return blt2::karne_card_json(g_karne.view()); }   // [3.6 D-KARNE] ui/karne_card.h

// app mode, once after create: the OK mode, the guard's switch, the profile-name rule and the save's one backup
void v22_setup(const Core& c, bool room, bool party) {
    v22_reset();
    g_ok_mode = party ? v22::OkMode::Party : (room ? v22::OkMode::Room : v22::OkMode::Single);
    const char* ge = std::getenv("BLT2_LEAVE_GUARD");
    g_guard.enabled = c.rom_known && (room || party) && !(ge && !std::strcmp(ge, "off"));
    // U3I-5 decision 1b (PLAN 8.1 ruling 50): the app's name replaces the in-game profile name; the save is backed up
    // once, before the first session in which the two differ (the game's next own save -- a room start -- writes it)
    const v22::NameUnits want = v22::name_units(c.o.player);
    g_v22p.want = v22::name_text(want);
    const char* pe = std::getenv("BLT2_PROFILE_NAME");
    bool on = true;
    if (!c.rom_known) on = false, g_v22p.why_off = "unknown ROM";
    else if (pe && !std::strcmp(pe, "off")) on = false, g_v22p.why_off = "BLT2_PROFILE_NAME=off";
    else if (want[0] == 0) on = false, g_v22p.why_off = "empty name";
    if (on && !c.o.save.empty()) {
        blt2_save_flush_sync();   // [v3.1 SAVEWRITE] a reader of the file: nothing noted may still be on its way to it
        const v22::SaveProfile sp = v22::read_save_profile(read_file(c.o.save));
        if (sp.present) g_v22p.save_name = v22::name_text(sp.name);
        if (sp.present && !v22::same_name(sp.name, want) && !c.o.save_readonly) {
            std::string err;
            if (!v22::backup_save_once(c.o.save, &g_v22p.backup, &g_v22p.backup_made, &err)) {
                on = false;   // never change a save we could not keep a copy of
                g_v22p.why_off = "backup failed: " + err;
                std::fprintf(stderr, "[v22] profile name: the save could not be backed up (%s): the name is NOT changed\n",
                             err.c_str());
            } else {
                std::fprintf(stderr, "[v22] profile name: save '%s' != app '%s'; backup %s: %s\n", g_v22p.save_name.c_str(),
                             g_v22p.want.c_str(), g_v22p.backup_made ? "made" : "kept (an earlier run)", g_v22p.backup.c_str());
            }
        }
    }
    g_v22p.enabled = on;
    g_namer.configure(want, on);
    std::fprintf(stderr, "[v22] session: ok_mode=%d leave_guard=%d profile_name=%s%s%s\n", int(g_ok_mode),
                 g_guard.enabled ? 1 : 0, on ? "on" : "off", on ? "" : " ", on ? "" : g_v22p.why_off.c_str());
}

// [BOT-1; docs/v35/BOT-1.md, research docs/v35/BOT-0.md] a newcomer takes a computer player's seat at a round start. On in a
// player's session with SessionConfig::takeover (the app's BLT2_TAKEOVER) and ALWAYS in a rebuild of a match (spectators,
// returning stations, newcomers, replays, server replays: see below why that is safe); off = this function returns at once,
// nothing read, nothing written (BOT-2: BOT1-R5). After every emulated
// frame, keyed only on emulated state, so every station writes the same bytes at the same point of the game:
//  A. on a Results screen (scene 0x13), a computer seat s (player kind 4/5) that is not in the member byte WLWork[0] and
//     whose record in the last consumed set (WLWork's copy) carries the relay's takeover mark (+0x0A bit3 present, +0x0B
//     0xB1; net/blt2-net dsseq TAKEOVER_MARK) becomes a human seat: kind := 1; the parent (WLWork+0x136 == 0) also puts
//     s into its connected / frozen sets (+0x405 / +0x407), which its records then carry as flag2;
//  B. (any scene) a human seat s that is not in WLWork[0] while the last consumed set's parent record (flag2, aid 0's
//     +0x0B) names s and s's record still carries the mark (the relay keeps it for TAKEOVER_TAIL sets after the parent
//     named the seat): s joins WLWork[0] (never before the parent's flag2 has it: the game's link check, BOT-0 trial
//     `member`).
// The next round then loads the seat as a human one and takes its keys from the newcomer's records. A room without BOT-1
// never carries the mark (a child's record has 0 at +0x0B: only the parent's carries flag2), so neither A nor B can fire:
// the rule is inert, which is why rebuilds of a match (spectators, returning stations, replays) always run it whatever
// the local switch. Writes are bus writes between frames (JIT-safe). The com mask (read only) feeds the match parent's
// PollRoom.com for the room list.
// [GEC-1; docs/v35/GEC-1.md, GEC-0 §7] rule A also takes an EMPTY seat (kind 0) the same way (kind 0 -> 1), except in a
// team match (gec_seats.h team_match: owner, 24 Nov 2026), where an empty seat stays empty on every station even if the
// stream marks it. Inert without the mark exactly like the computer-seat case, so rebuilds run it as before; the build pin
// of a room (identity) makes every station run the same rule. The empty-seat mask (read only, none in a team match) feeds
// the parent's PollRoom.free.
bool g_round_points = false;   // [3.7 P-ANLAR] SessionConfig::round_points: a stored replay's rebuild takes the round starts' states
bool g_botseat = false;
bool g_botseat_events = false;   // SessionConfig::takeover: the TakeOver events for app/ (off in a rebuild without the switch)
std::atomic<uint8_t> g_botseat_com{0};
std::atomic<uint8_t> g_botseat_free{0};   // [GEC-1] the empty seats (aids 1..7, kind 0, not members; 0 in a team match)
uint64_t g_botseat_writes = 0;
constexpr uint32_t kBsKinds = 0x0210E0ACu, kBsRecs = 0x1CCu, kBsRole = 0x136u, kBsConn = 0x405u, kBsFrozen = 0x407u;
constexpr uint8_t kBsMark = 0xB1u;
void botseat_after_frame() {
    if (!g_botseat || !g_nds || !g_core || g_core->cli || !g_core->rom_known) return;
    const uint8_t* ram = g_nds->MainRAM;
    const uint32_t mask = g_nds->MainRAMMask;
    auto r8 = [&](uint32_t a) { return ram[a & mask]; };
    auto r32 = [&](uint32_t a) {
        return uint32_t(r8(a)) | (uint32_t(r8(a + 1)) << 8) | (uint32_t(r8(a + 2)) << 16) | (uint32_t(r8(a + 3)) << 24);
    };
    const uint32_t scene = r32(v22::kSceneCur), wl = r32(v22::kWlWorkPtr);
    const bool wl_ok = v22::ram_pointer(wl) && wl + 0x40Cu <= 0x02400000u;
    uint8_t com = 0;
    for (uint32_t a = 1; a < 8; ++a) {
        const uint8_t k = r8(kBsKinds + a);
        if ((k == 4 || k == 5) && !(wl_ok && (r8(wl) & (1u << a)))) com |= uint8_t(1u << a);
    }
    g_botseat_com.store(com, std::memory_order_relaxed);
    const bool team = blt2::session::gec::team_match(r8);   // [GEC-1]
    g_botseat_free.store(wl_ok ? blt2::session::gec::free_seats(r8, r8(wl)) : uint8_t(0), std::memory_order_relaxed);
    if (!wl_ok) return;
    const uint8_t flag2 = r8(wl + kBsRecs + 0x0Bu);
    for (uint32_t a = 1; a < 8; ++a) {
        const uint8_t members = r8(wl), kind = r8(kBsKinds + a);
        if (members & (1u << a)) continue;
        const uint32_t rec = wl + kBsRecs + 0x20u * a;
        if (!(r8(rec + 0x0Au) & 0x08u) || r8(rec + 0x0Bu) != kBsMark) continue;   // no marked record of the seat
        if ((kind == 4 || kind == 5 || (kind == 0 && !team)) && scene == v22::kSceneResults) {   // [GEC-1] kind 0
            g_nds->ARM9Write8(kBsKinds + a, 1);
            const bool parent = r8(wl + kBsRole) == 0;
            if (parent) {
                g_nds->ARM9Write8(wl + kBsConn, uint8_t(r8(wl + kBsConn) | (1u << a)));
                g_nds->ARM9Write8(wl + kBsFrozen, uint8_t(r8(wl + kBsFrozen) | (1u << a)));
            }
            ++g_botseat_writes;
            std::fprintf(stderr, "[botseat] seat %u: %s (kind %u) -> human at frame %u (parent %d, members %02X)\n", a,
                         kind == 0 ? "empty" : "computer", unsigned(kind), g_nds->NumFrames, parent ? 1 : 0, unsigned(members));
        } else if (kind == 1 && (flag2 & (1u << a))) {
            g_nds->ARM9Write8(wl, uint8_t(members | (1u << a)));
            ++g_botseat_writes;
            std::fprintf(stderr, "[botseat] seat %u: joins the member byte (%02X -> %02X) at frame %u (flag2 %02X)\n", a,
                         unsigned(members), unsigned(r8(wl)), g_nds->NumFrames, unsigned(flag2));
        }
    }
}

// app mode, after every step: the OK reads, the guard's screen and its one passed B, the profile-name write
void v22_after_frame() {
    if (!g_nds || !g_core || g_core->cli || !g_core->rom_known) return;
    const uint8_t* ram = g_nds->MainRAM;
    const uint32_t size = g_nds->MainRAMMask + 1u;
    g_ok.update(v22::read_ok(ram, size), g_ok_mode, v22_now(), g_v22_local_a);
    g_v22_local_a = false;
    g_durum_ok_screen = g_ok.view(v22_now()).active;   // [3.6 DURUM-UYGULAMA]
    if (g_guard.enabled) {
        V22Guard& g = g_guard;
        const v22::GuardScreen gs = v22::read_guard(ram, size);
        bool republish = false;
        if (gs.active != g.screen) {
            g.screen = gs.active;
            if (gs.active && (g.prev & v22::kKeyB)) g.swallow = true;   // a B held into the screen never leaves the room
            if (!gs.active && g.asking) {
                g.asking = false;   // the screen went by itself (the host started, the room closed): nothing to ask
                ++g.cancels;
                std::fprintf(stderr, "[v22] leave guard: the screen changed while asking; the held B is dropped\n");
            }
            republish = true;
        }
        g.host = gs.host;
        if (g.pass > 0) {
            ++g.pass_age;
            --g.pass;
            if (!g.screen && g.pass_age >= 2) g.pass = 0;   // the game took it (it left the screen)
            if (g.pass == 0) republish = true;
        }
        if (republish) publish_input();
    }
    const auto writes = g_namer.step(ram, size);
    if (!writes.empty()) {
        for (const auto& w : writes) g_nds->ARM9Write16(w.first, w.second);   // the bus write (JIT-safe), between frames
        // the same name into the cartridge's own copies (its backup memory, not the file): the game's later saves
        // write only what they changed, so RAM and card must agree for both copies to stay valid (v22_ram.h)
        const int card = v22::save_name_patch(g_nds->GetNDSSave(), g_nds->GetNDSSaveLength(), g_namer.want());
        g_v22p.card_copies += card;
        const v22::ProfileRef p = v22::read_profile(ram, size);
        std::fprintf(stderr, "[v22] profile name: '%s' -> '%s' (record %c at %08X, %zu halfwords incl. the CRC; now '%s', "
                             "crc %s; card copies patched: %d) at frame %u\n",
                     v22::name_text(g_namer.old_name()).c_str(), g_v22p.want.c_str(), p.copy_b ? 'B' : 'A', g_namer.record(),
                     writes.size(), v22::name_text(p.name).c_str(), p.crc_ok ? "ok" : "BAD", card, g_nds->NumFrames);
    }
}

void v22_answer(bool leave) {
    V22Guard& g = g_guard;
    if (!g.asking) return;
    g.asking = false;
    if (leave && g.screen) {
        g.pass = 6;   // held up to 6 frames, released as soon as the game has left the screen (>= 2 frames)
        g.pass_age = 0;
        ++g.passes;
        std::fprintf(stderr, "[v22] leave guard: Evet -> one B to the game\n");
    } else {
        ++g.drops;
        std::fprintf(stderr, "[v22] leave guard: %s -> the B is dropped\n", leave ? "Evet, but the screen is gone" : "Hayır");
    }
    if (g_nds) publish_input();
}

std::string v22_json() {
    const double now = v22_now();
    const blt2::UiOkWait ok = g_ok.view(now);
    const v22::OkFrame& of = g_ok.last();
    std::string marks;
    for (size_t i = 0; i < ok.mark.size(); ++i)
        marks += std::string(i ? "," : "") + (ok.mark[i] == blt2::OkMark::Pressed ? "\"pressed\"" : ok.mark[i] == blt2::OkMark::Waiting ? "\"waiting\"" : "\"none\"");
    blt2::UiTeams teams;
    std::string ram_name, rec = "null";
    int wl_phase = -1;
    if (g_nds && g_core && g_core->rom_known) {
        v22::read_teams(g_nds->MainRAM, g_nds->MainRAMMask + 1u, teams);
        const v22::ProfileRef p = v22::read_profile(g_nds->MainRAM, g_nds->MainRAMMask + 1u);
        if (p.valid) {
            ram_name = v22::name_text(p.name);
            rec = std::string("{\"copy\":\"") + (p.copy_b ? "B" : "A") + "\",\"addr\":" + std::to_string(p.record) +
                  ",\"crc_ok\":" + (p.crc_ok ? "true" : "false") + "}";
        }
        wl_phase = p.wl_phase;
    }
    std::string team;
    for (size_t i = 0; i < teams.team.size(); ++i) team += std::string(i ? "," : "") + std::to_string(int(teams.team[i]));
    const V22Guard& g = g_guard;
    char b[6144];
    std::snprintf(b, sizeof b,
                  "{\"ok\":{\"active\":%s,\"seconds\":%.2f,\"marks\":[%s],\"mode\":%d,\"waiting\":%s,\"room\":%s,"
                  "\"members\":%u,\"pressed\":%u,\"sticky\":%u,\"own\":%d,\"local\":%s},"
                  "\"guard\":{\"enabled\":%s,\"screen\":%s,\"host\":%s,\"asking\":%s,\"swallow\":%s,\"pass\":%d,"
                  "\"asks\":%llu,\"touch_asks\":%llu,\"passes\":%llu,\"drops\":%llu,\"cancels\":%llu},"
                  "\"teams\":{\"on\":%s,\"team\":[%s]},"
                  "\"profile\":{\"enabled\":%s,\"state\":\"%s\",\"want\":\"%s\",\"save_name\":\"%s\",\"ram_name\":\"%s\","
                  "\"record\":%s,\"writes\":%d,\"card_copies\":%d,\"backup\":\"%s\",\"backup_made\":%s,\"why_off\":\"%s\","
                  "\"wl_phase\":%d},\"round_ok\":%s}",
                  ok.active ? "true" : "false", double(ok.seconds), marks.c_str(), int(g_ok_mode), of.waiting ? "true" : "false",
                  of.room ? "true" : "false", unsigned(of.members), unsigned(of.pressed), unsigned(g_ok.sticky()), of.own_aid,
                  of.local_pressed ? "true" : "false", g.enabled ? "true" : "false", g.screen ? "true" : "false",
                  g.host ? "true" : "false", g.asking ? "true" : "false", g.swallow ? "true" : "false", g.pass,
                  (unsigned long long)g.asks, (unsigned long long)g.touch_asks, (unsigned long long)g.passes,
                  (unsigned long long)g.drops, (unsigned long long)g.cancels, teams.on ? "true" : "false", team.c_str(),
                  g_v22p.enabled ? "true" : "false", v22::to_string(g_namer.state()), json_escape(g_v22p.want).c_str(),
                  json_escape(g_v22p.save_name).c_str(), json_escape(ram_name).c_str(), rec.c_str(), g_namer.writes(), g_v22p.card_copies,
                  json_escape(g_v22p.backup).c_str(), g_v22p.backup_made ? "true" : "false",
                  json_escape(g_v22p.why_off).c_str(), wl_phase, rok_json().c_str());
    return b;
}

// ── [v3-t1] F1 (ruling 69; docs/V3_T1.md): the consumed-set counter and BLT2_ROUND_OK_TRACE ─────────────────────────
// The session's own set index: the Steps of the game that consumed a DataSharing set (WM_StepDataSharing result 0),
// counted by the adapter's second Step observer (the replay keeps the first). It stops in lockstep stalls exactly as
// the game tick does. E-ROUNDOK E9: it equals layer C's sets_consumed on every frame, while WLWork +0x139 differs on
// 1-2 % of the frames (frames without a Step), so +0x139 is never used. Every station counts the same sets; a client's
// count starts L sets later than the host's, which cancels in every difference of two counts (deadline - consumed).
// Both modes, every session: a function call per Step, nothing else.
struct DsSetCounter {
    uint64_t consumed = 0;       // Steps that consumed a set, since the session started
    uint64_t steps = 0;          // Steps the game made (entries)
    uint64_t nodata = 0;         // handled Steps without a set (NO_DATASET or an error)
    uint32_t last_result = 0xFFu;
} g_sets;

void karne_step_entry();               // [3.6 D-KARNE] below, next to the RAM readers
void karne_step_result(uint32_t result);

void ds_set_observer(bool entry, uint32_t result) {
    if (entry) {
        ++g_sets.steps;
        karne_step_entry();   // [3.6 D-KARNE] the Maç Karnesi: one update per game tick
        return;
    }
    g_sets.last_result = result & 0xFFu;
    if (result == 0) ++g_sets.consumed;
    else ++g_sets.nodata;
    karne_step_result(result);
}

// BLT2_ROUND_OK_TRACE=FILE (tests): one line per emulated frame, after it ran, appended to FILE (a header line per
// session). Unset (every real session): nothing is read or written. The fields (hex where marked):
//   f   frame number before the frame ran           c   consumed sets after it      d  sets this frame
//   st  Steps this frame                            r   last Step result (255 none)
//   k   keys the frame ran with (hex)               dm  debug-port keys (hex)       au auto walk / key script (hex)
//   sc  scene,previous,pending (hex)                ph sub cm er rl l9 ba bd own: WLWork +0x12F +0x130 +0x131 +0x134
//       +0x136 +0x139 +0x13A +0x13D +0x12E          mem WLWork +0 (hex)
//   fl  per-aid shared record flag (WLWork +0x1CC +0x20*aid +0x0A, 8 x 2 hex)
//   bt  per-aid shared record buttons (+0x08, 8 x 4 hex)   ky per-aid lockstep keys (WLWork +0xBA +2*aid, 8 x 4 hex)
//   ob of  the own record being built (*(WLWork +0x1A0) +0x08 buttons, +0x0A flag; hex)
//   nn lc  layer C next_n and sets_consumed
struct RokTrace {
    FILE* f = nullptr;
    uint64_t c0 = 0, s0 = 0;     // the counter before the frame
    uint32_t frame = 0;          // the frame number before the frame ran
    uint16_t keys = 0;           // the keys the frame ran with
} g_rok_trace;

inline uint8_t rok_u8(uint32_t a) { return g_nds->MainRAM[a & g_nds->MainRAMMask]; }
inline uint16_t rok_u16(uint32_t a) { return uint16_t(rok_u8(a) | (rok_u8(a + 1) << 8)); }
inline uint32_t rok_u32(uint32_t a) { return uint32_t(rok_u16(a)) | (uint32_t(rok_u16(a + 2)) << 16); }

// ── [3.6 D-KARNE, H-137] the Maç Karnesi counts game ticks, not emulated frames ─────────────────────────────────────────────────
// In a room the game ticks only in a loop iteration whose previous DataSharing Step consumed a set (the game's main loop runs
// the scene only while a flag is clear; a Step sets it and clears it again when a set was consumed). A lockstep stall frame
// (NO_DATASET) leaves RAM as it was, and every station stalls at its own moments, so a tally that counts emulated frames counts each
// device's own waits (the time rows) and lets its short windows (pending killer, flame, steal) expire in a stall burst. And a frame
// boundary can cut a tick in two at a phase that depends on the engine (JIT / interpreter) and on the stalls.
// So while DataSharing runs the tally is updated at the ENTRY of every Step whose loop iteration ticked: there the previous tick is
// complete (tick, frame counter, VBlank wait, then the Step), and its RAM is the same lockstep state on every station; the decision is
// read from the game's own flag in emulated RAM (also right after a state load or in a rebuild). Outside DataSharing (single player,
// menus, the lobby) no Step comes and the tally is updated once per emulated frame as before; kKarneStepIdle frames without a Step
// switch back to that. Read-only: nothing here writes emulated state.
constexpr uint32_t kKarneSysFlags = 0x0210DF9Cu;   // u16 SysWork+4 (SysWork = 0x0210DF98, BBP_SysStopMain ORs 0x10 here)
constexpr uint16_t kKarneNoTick = 0x10u;
constexpr uint32_t kKarneStepIdle = 8;             // emulated frames without a Step before the per-frame updates resume
struct KarneFeed {
    bool on = false;                 // this session tallies (app mode, known ROM): set before the frames run
    uint32_t idle = kKarneStepIdle;  // emulated frames since the last Step
    bool have_prev = false;          // a Step result was seen (the flag check below)
    bool prev_consumed = false;      // ... and it consumed a set
    uint64_t step_updates = 0;       // updates at a Step (the game ticked since the previous one)
    uint64_t stall_steps = 0;        // Steps whose iteration did not tick (no update)
    uint64_t frame_updates = 0;      // updates at a frame end (no DataSharing)
    uint64_t flag_mismatch = 0;      // Steps where the game's flag and the previous Step's result disagree (diagnostic)
    bool stepped = false;            // a DataSharing Step ran in this session (a room, a party, a replay of one)
    bool shown = false;              // the card was up after the last update (the BLT2_KARNE_DUMP edge)
    FILE* dump = nullptr;            // BLT2_KARNE_DUMP (tests and tools/b5r_karne.py only): one line per card shown
    FILE* trace = nullptr;           // BLT2_KARNE_TRACE (tests only): one line per round open / close / seat count change
    bool t_open = false;
    int t_n = 0, t_ram_n = -1;
    uint32_t t_scene = 0;
} g_kf;

// one update of the tally; BLT2_KARNE_DUMP=FILE (tests only; unset in every real session: nothing is written) appends the tally and the
// card as JSON at the first tick of every The Result, so stations and a replay compare the card at the same game tick (no names in it)
void karne_feed_update(char mode) {
    // a frame-end sample of a session that has run DataSharing Steps is not a game tick of the battle (karne_ram.h update())
    g_karne.update(g_nds->MainRAM, g_nds->MainRAMMask + 1u, g_nds->NumFrames, mode == 'S' || !g_kf.stepped);
    if (g_kf.trace) {   // BLT2_KARNE_TRACE: aligned across stations by the consumed set count c (the room's lockstep index)
        const blt2::UiKarne v = g_karne.view();
        const uint32_t m = g_nds->MainRAMMask;
        const uint32_t sc = uint32_t(g_nds->MainRAM[karne::kSceneCur & m]);
        const int rn = g_nds->MainRAM[karne::kPlayerCount & m];
        if (v.round_open != g_kf.t_open || v.n_players != g_kf.t_n || sc != g_kf.t_scene || (v.round_open && rn != g_kf.t_ram_n)) {
            std::fprintf(g_kf.trace, "K %c c=%llu s=%llu f=%llu scene=%02x ram_n=%d open=%d n=%d rounds=%d alive=", mode,
                         (unsigned long long)g_sets.consumed, (unsigned long long)g_sets.steps, (unsigned long long)g_nds->NumFrames, sc, rn,
                         v.round_open ? 1 : 0, v.n_players, v.rounds);
            for (int s = 0; s < 8; ++s) std::fprintf(g_kf.trace, "%s%u", s ? "," : "", unsigned(v.seat[size_t(s)].alive_frames));
            std::fprintf(g_kf.trace, "\n");
            std::fflush(g_kf.trace);
        }
        g_kf.t_open = v.round_open, g_kf.t_n = v.n_players, g_kf.t_scene = sc, g_kf.t_ram_n = rn;
    }
    if (!g_kf.dump) return;
    const blt2::UiKarne v = g_karne.view();
    if (v.show && !g_kf.shown) {
        std::fprintf(g_kf.dump, "{\"karne\":%s,\"card\":%s}\n", g_karne.json().c_str(), blt2::karne_card_json(v).c_str());
        std::fflush(g_kf.dump);
    }
    g_kf.shown = v.show;
}

void karne_step_entry() {
    if (!g_kf.on || !g_nds) return;
    g_kf.idle = 0;
    g_kf.stepped = true;
    const uint16_t f = uint16_t(g_nds->MainRAM[kKarneSysFlags & g_nds->MainRAMMask] |
                                (g_nds->MainRAM[(kKarneSysFlags + 1u) & g_nds->MainRAMMask] << 8));
    const bool ticked = (f & kKarneNoTick) == 0;
    if (g_kf.have_prev && ticked != g_kf.prev_consumed) ++g_kf.flag_mismatch;
    if (!ticked) {
        ++g_kf.stall_steps;
        return;
    }
    ++g_kf.step_updates;
    karne_feed_update('S');
}

void karne_step_result(uint32_t result) {
    g_kf.have_prev = true;
    g_kf.prev_consumed = result == 0;
}

// after every emulated frame (app mode, known ROM): the per-frame update while no DataSharing Step runs
void karne_after_frame() {
    if (g_kf.idle >= kKarneStepIdle) {
        ++g_kf.frame_updates;
        karne_feed_update('F');
    }
    if (g_kf.idle < kKarneStepIdle) ++g_kf.idle;
}

// the `karne_feed` debug command: how the tally was fed this session (the gates check flag_mismatch == 0)
std::string karne_feed_json() {
    char b[320];
    std::snprintf(b, sizeof b,
                  "{\"on\":%s,\"idle\":%u,\"step_updates\":%llu,\"stall_steps\":%llu,\"frame_updates\":%llu,\"flag_mismatch\":%llu,"
                  "\"n_short\":%u,\"n_grow\":%u}",
                  g_kf.on ? "true" : "false", g_kf.idle, (unsigned long long)g_kf.step_updates, (unsigned long long)g_kf.stall_steps,
                  (unsigned long long)g_kf.frame_updates, (unsigned long long)g_kf.flag_mismatch, g_karne.n_short(), g_karne.n_grow());
    return b;
}

uint64_t rok_json_u64(const std::string& j, const char* key) {
    const size_t p = j.find(key);
    return p == std::string::npos ? 0 : std::strtoull(j.c_str() + p + std::strlen(key), nullptr, 10);
}

// The F1 rule in the session (v22::RoundOk; docs/V3_T1.md). Every frame: the terms of RoundOk go into publish_input
// before the frame (input only, never a RAM write); after it, the RAM reads and the consumed count go into RoundOk.
// On in app rooms (RoomHost / RoomClient, also online party rooms) unless BLT2_ROUND_OK=off; off in Single, local
// Party (Y1) and Replay; off in the CLI unless BLT2_ROUND_OK=on. BLT2_ROUND_OK_SETS=N (tests) replaces the 598 sets.
// Off: RoundOk never acts, no RAM is read for it, the terms stay 0 and the key mask is exactly what it was.
// Online party rooms: the device's own station is the only one pressed for here. The virtual stations of its party
// guests are driven by the relay with flag 0x09 | aid 0's bits 1-2 (dsseq party_record), so they carry aid 0's bit 2
// from the set that armed the countdown on and never hold the round up (Y1's virtual players do the same).
struct RokRun {
    v22::RoundOk sm;
    std::string why_off = "not configured";
    uint16_t human = 0;           // the human keys the frame ran with
    uint32_t last_try_frame = 0;  // the emulated frame of the last try's start
    v22::RoundOkRead last;        // the reads after the last frame
} g_rok;

// core_start, after e6_attach (both modes): a fresh counter in the second observer slot, RoundOk off until it is
// configured, and the trace file
void rok_session_start() {
    g_sets = DsSetCounter{};
    if (g_kf.dump) std::fclose(g_kf.dump);
    if (g_kf.trace) std::fclose(g_kf.trace);
    g_kf = KarneFeed{};   // [3.6 D-KARNE]
    if (const char* kt = std::getenv("BLT2_KARNE_TRACE"); kt && *kt) g_kf.trace = std::fopen(kt, "a");
    if (const char* kd = std::getenv("BLT2_KARNE_DUMP"); kd && *kd) {
        g_kf.dump = std::fopen(kd, "a");
        if (!g_kf.dump) std::fprintf(stderr, "[karne] cannot write BLT2_KARNE_DUMP %s\n", kd);
    }
    g_rok = RokRun{};
    g_rok_release = g_rok_press = 0;
    e6_set_ds_step_observer(ds_set_observer);   // e6_detach clears the slot
    if (const char* t = std::getenv("BLT2_ROUND_OK_TRACE"); t && *t) {
        g_rok_trace.f = std::fopen(t, "a");
        if (!g_rok_trace.f) {
            std::fprintf(stderr, "[round_ok] cannot write BLT2_ROUND_OK_TRACE %s\n", t);
        } else {
            std::setvbuf(g_rok_trace.f, nullptr, _IOFBF, 1 << 16);
            std::fprintf(g_rok_trace.f, "# round_ok trace v1 (docs/V3_T1.md): f c d st r k dm au sc ph sub cm er rl l9 ba "
                                        "bd own mem fl bt ky ob of nn lc hu rr rp ok nr dl rm tr\n");
            std::fprintf(stderr, "[round_ok] trace: %s\n", t);
        }
    }
}

// app mode: Session::create (room = RoomHost / RoomClient); CLI: core_start (room = layer A net without Y1 party)
void rok_configure(const Core& c, bool room) {
    const char* e = std::getenv("BLT2_ROUND_OK");
    const bool env_on = e && !std::strcmp(e, "on"), env_off = e && !std::strcmp(e, "off");
    bool on = false;
    std::string why;
    if (!c.rom_known) why = "unknown ROM";
    else if (!room) why = c.cli ? "not a room" : "not a room (Single, local Party or Replay)";
    else if (c.cli && !env_on) why = "CLI (BLT2_ROUND_OK=on enables it)";
    else if (!c.cli && env_off) why = "BLT2_ROUND_OK=off";
    else on = true;
    uint32_t sets = v22::kRoundOkSets;
    if (const char* n = std::getenv("BLT2_ROUND_OK_SETS"); n && *n) {
        char* endp = nullptr;
        const unsigned long v = std::strtoul(n, &endp, 10);
        if (endp && *endp == 0 && v >= 1 && v <= 1000000) sets = uint32_t(v);
        else std::fprintf(stderr, "[round_ok] BLT2_ROUND_OK_SETS=%s ignored (1..1000000)\n", n);
    }
    g_rok.sm.configure(on, sets);
    g_rok.why_off = why;
    if (on) std::fprintf(stderr, "[round_ok] on: the waiting stations are pressed for %u sets (%.2f s) after the host's OK\n",
                         sets, double(sets) / v22::kDsSetsPerSecond);
    else std::fprintf(stderr, "[round_ok] off: %s\n", why.c_str());
}

// core_teardown (both modes)
void rok_session_end() {
    if (g_rok_trace.f) std::fclose(g_rok_trace.f);
    g_rok_trace = RokTrace{};
    g_sets = DsSetCounter{};
    if (g_kf.dump) std::fclose(g_kf.dump);
    if (g_kf.trace) std::fclose(g_kf.trace);
    g_kf = KarneFeed{};   // [3.6 D-KARNE]
    g_rok = RokRun{};
    g_rok_release = g_rok_press = 0;
}

// core_step, before every emulated frame (after the walk, the key script and the party players set their keys):
// RoundOk's terms for this frame, and what the frame runs with
void rok_before_frame() {
    const v22::RoundOkTerms t = g_rok.sm.terms();
    if (t.release != g_rok_release || t.press != g_rok_press) {
        g_rok_release = t.release;
        g_rok_press = t.press;
        publish_input();
    }
    g_rok.human = g_human_pressed;
    g_rok_trace.c0 = g_sets.consumed;
    g_rok_trace.s0 = g_sets.steps;
    g_rok_trace.frame = g_nds->NumFrames;
    g_rok_trace.keys = g_published_pressed;
    g_sets.last_result = 0xFFu;
}

void rok_trace_line() {
    char fl[8 * 2 + 1] = "-", bt[8 * 4 + 1] = "-", ky[8 * 4 + 1] = "-";
    unsigned ph = 0, sub = 0, cm = 0, er = 0, rl = 0, l9 = 0, ba = 0, bd = 0, own = 0, mem = 0, ob = 0, of = 0;
    const uint32_t wl = rok_u32(v22::kWlWorkPtr);
    if (v22::ram_pointer(wl)) {
        ph = rok_u8(wl + 0x12F); sub = rok_u8(wl + 0x130); cm = rok_u8(wl + 0x131); er = rok_u8(wl + 0x134);
        rl = rok_u8(wl + 0x136); l9 = rok_u8(wl + 0x139); ba = rok_u8(wl + 0x13A); bd = rok_u8(wl + 0x13D);
        own = rok_u8(wl + 0x12E); mem = rok_u8(wl + 0x000);
        const uint32_t rp = rok_u32(wl + 0x1A0);   // a pointer to the own record being built (E-ROUNDOK)
        if (v22::ram_pointer(rp)) { ob = rok_u16(rp + 0x08); of = rok_u8(rp + 0x0A); }
        for (uint32_t a = 0; a < 8; ++a) {
            std::snprintf(fl + 2 * a, 3, "%02x", unsigned(rok_u8(wl + 0x1CC + 0x20 * a + 0x0A)));
            std::snprintf(bt + 4 * a, 5, "%04x", unsigned(rok_u16(wl + 0x1CC + 0x20 * a + 0x08)));
            std::snprintf(ky + 4 * a, 5, "%04x", unsigned(rok_u16(wl + 0xBA + 2 * a)));
        }
    }
    const std::string lj = WM_C(stats_json)();
    const v22::RoundOk& m = g_rok.sm;
    std::fprintf(g_rok_trace.f,
                 "f=%u c=%llu d=%llu st=%llu r=%u k=%03x dm=%03x au=%03x sc=%x,%x,%x ph=%u sub=%u cm=%u er=%u rl=%u "
                 "l9=%u ba=%u bd=%u own=%u mem=%02x fl=%s bt=%s ky=%s ob=%04x of=%02x nn=%llu lc=%llu "
                 "hu=%03x rr=%03x rp=%03x ok=%s nr=%lld dl=%lld rm=%lld tr=%d\n",
                 g_rok_trace.frame, (unsigned long long)g_sets.consumed,
                 (unsigned long long)(g_sets.consumed - g_rok_trace.c0), (unsigned long long)(g_sets.steps - g_rok_trace.s0),
                 g_sets.last_result, unsigned(g_rok_trace.keys), unsigned(~g_debug_mask & 0xFFFu), unsigned(g_auto_pressed),
                 rok_u32(v22::kSceneCur), rok_u32(v22::kSceneCur + 4), rok_u32(v22::kScenePending), ph, sub, cm, er, rl,
                 l9, ba, bd, own, mem, fl, bt, ky, ob, of, (unsigned long long)rok_json_u64(lj, "\"next_n\":"),
                 (unsigned long long)rok_json_u64(lj, "\"sets_consumed\":"), unsigned(g_rok.human), unsigned(g_rok_release),
                 unsigned(g_rok_press), m.on() ? v22::to_string(m.phase()) : "off",
                 m.have_rise() ? (long long)m.n_rise() : -1LL, m.armed() ? (long long)m.deadline() : -1LL,
                 (long long)m.remaining_sets(), m.tries());
    if ((g_rok_trace.frame & 63u) == 0) std::fflush(g_rok_trace.f);
}

// core_step, after every emulated frame: RoundOk, its log lines, the trace
void rok_after_frame() {
    v22::RoundOk& m = g_rok.sm;
    if (m.on()) {
        const bool was_armed = m.armed(), was_deferred = m.deferred();
        const int was_tries = m.tries();
        const v22::RoundOk::Phase was = m.phase();
        v22::RoundOkFrame f;
        f.consumed = g_sets.consumed;
        f.r = v22::read_round_ok(g_nds->MainRAM, g_nds->MainRAMMask + 1u);
        f.human = g_rok.human;
        m.frame(f);
        g_rok.last = f.r;
        const unsigned fr = g_rok_trace.frame;
        const unsigned long long c = (unsigned long long)f.consumed;
        if (!was_armed && m.armed())
            std::fprintf(stderr, "[round_ok] armed at set %llu (frame %u): aid 0's OK at set %llu, deadline set %llu "
                                 "(%u sets); own aid %d%s\n", c, fr, (unsigned long long)m.n_rise(),
                         (unsigned long long)m.deadline(), m.sets(), f.r.own_aid, f.r.own_aid == 0 ? " (never presses)" : "");
        if (!was_deferred && m.deferred())
            std::fprintf(stderr, "[round_ok] a local A shortly before set %llu: the press waits until set %llu\n", c,
                         (unsigned long long)m.due());
        if (m.tries() != was_tries && m.tries() > 0) {
            g_rok.last_try_frame = fr;
            std::fprintf(stderr, "[round_ok] try %d at set %llu (frame %u): %s\n", m.tries(), c, fr,
                         m.tries() == 1 ? "A, LEFT and RIGHT released, then A" : "RIGHT, then A");
        }
        if (was != v22::RoundOk::Phase::Done && m.phase() == v22::RoundOk::Phase::Done)
            std::fprintf(stderr, "[round_ok] done at set %llu (frame %u): %s, %d tries\n", c, fr, v22::to_string(m.end()),
                         m.tries());
        if (was_armed && !m.armed()) std::fprintf(stderr, "[round_ok] the waiting ended at set %llu (frame %u)\n", c, fr);
    }
    if (g_rok_trace.f) rok_trace_line();
}

// the `round_ok` debug command, also the "round_ok" block of `v22` (gates read it)
std::string rok_json() {
    const v22::RoundOk& m = g_rok.sm;
    const v22::RoundOkRead& r = g_rok.last;
    char b[1400];
    std::snprintf(b, sizeof b,
                  "{\"on\":%s,\"why_off\":\"%s\",\"sets\":%u,\"phase\":\"%s\",\"end\":\"%s\",\"armed\":%s,\"have_rise\":%s,"
                  "\"n_rise\":%llu,\"deadline\":%llu,\"due\":%llu,\"consumed\":%llu,\"remaining\":%lld,\"countdown_s\":%.3f,"
                  "\"try\":%d,\"deferred\":%s,\"presses\":%llu,\"episodes\":%llu,"
                  "\"last_press\":{\"try\":%d,\"consumed\":%llu,\"frame\":%u},\"terms\":{\"release\":%u,\"press\":%u},"
                  "\"read\":{\"waiting\":%s,\"own_aid\":%d,\"aid0_flag\":%u,\"own_bit2\":%s,\"barrier\":%s},"
                  "\"counter\":{\"consumed\":%llu,\"steps\":%llu,\"nodata\":%llu}}",
                  m.on() ? "true" : "false", json_escape(g_rok.why_off).c_str(), m.sets(), v22::to_string(m.phase()),
                  v22::to_string(m.end()), m.armed() ? "true" : "false", m.have_rise() ? "true" : "false",
                  (unsigned long long)m.n_rise(), (unsigned long long)m.deadline(), (unsigned long long)m.due(),
                  (unsigned long long)m.consumed(), (long long)m.remaining_sets(), double(m.countdown_s()), m.tries(),
                  m.deferred() ? "true" : "false", (unsigned long long)m.presses(), (unsigned long long)m.episodes_armed(),
                  m.last_try(), (unsigned long long)m.last_try_consumed(), g_rok.last_try_frame, unsigned(g_rok_release),
                  unsigned(g_rok_press), r.waiting ? "true" : "false", r.own_aid, unsigned(r.aid0_flag),
                  r.own_bit2 ? "true" : "false", r.barrier ? "true" : "false", (unsigned long long)g_sets.consumed,
                  (unsigned long long)g_sets.steps, (unsigned long long)g_sets.nodata);
    return b;
}

// main() from the engine choice to the identity install. 0 = go on, else the process exit code (CLI)
int core_prepare(Core& c, std::string* err) {
    Options& o = c.o;
    Platform::g_LogLevel = o.log;
    if (o.layout != "stacked")
        std::fprintf(stderr, "[blt2] --screen-layout %s: only the stacked layout exists in the 2.0 runner; using it\n",
                     o.layout.c_str());
    g_role = 0;
    if (const char* r = std::getenv("NDS_AUTO_BATTLE_ROLE")) {
        if (!std::strcmp(r, "host")) g_role = 1;
        else if (!std::strcmp(r, "client")) g_role = 2;
        else if (!std::strcmp(r, "menu")) g_role = 3;   // [KUCUK-4] SessionConfig::skip_intro (single player)
    }
    walk_configure();   // [v3.1 REC-AUTO]
    // engine (ruling 22): the CLI, then BLT2_ENGINE / BLT2_E6_ENGINE (flows
    // that pass a fixed runner command line), then auto
    if (o.engine == EngineSel::Auto) {
        const char* e = std::getenv("BLT2_ENGINE");
        if (!e) e = std::getenv("BLT2_E6_ENGINE");
        if (e && !std::strcmp(e, "jit")) o.engine = EngineSel::Jit;
        else if (e && !std::strcmp(e, "interp")) o.engine = EngineSel::Interp;
    }
    // Y1 party mode: layer A runs against the in-process peer (backend net,
    // no relay, no network); one device, so --engine auto = JIT (ruling 22)
    {
        std::string pe;
        if (!party_finish_options(&pe)) { *err = "[party] " + pe; return 2; }
        if (party_enabled()) o.wm_backend = "net";
    }
    const char* be = std::getenv("NDS_WM_BACKEND");
    c.room = !party_enabled() &&
             (o.wm_backend == "net" || (o.wm_backend.empty() && be && !std::strcmp(be, "net")));
    switch (o.engine) {
        case EngineSel::Jit: c.jit = true; c.engine_why = "requested"; break;
        case EngineSel::Interp: c.jit = false; c.engine_why = "requested"; break;
        case EngineSel::Auto:
#ifdef JIT_ENABLED
            c.jit = !c.room;
            c.engine_why = c.room ? "auto: network room -> interpreter (desktop Shape S)" : "auto: single device -> JIT (ruling 22)";
#else
            c.jit = false;
            c.engine_why = "auto: this build has no JIT -> interpreter";
#endif
            break;
    }
    // network identity v3 (E6-1): fixed before layer A builds its HELLO
    if (!make_args(o, c.jit, c.args, c.cfg)) { *err = "console arguments refused (BIOS/firmware/JIT)"; return 1; }
    c.id = blt2id::install(c.cfg);
    return 0;
}

// U3 A1 (app mode, PLAN 8.1 ruling 38): a room with EngineChoice::Auto uses the JIT when this build's JIT is a
// lockstep-class member (M1 jit-a64 fm0, Windows x64 fm1, Air x64 fm0), else the interpreter.
int core_prepare_app_room_auto(Core& c, std::string* err) {
    c.o.engine = EngineSel::Jit;
    if (int rc = core_prepare(c, err)) {
#ifdef JIT_ENABLED
        return rc;
#else
        c.o.engine = EngineSel::Interp;
        return core_prepare(c, err);
#endif
    }
    if (blt2id::canonical().find("engine=class:") == std::string::npos) {
        c.args = NDSArgs{};
        c.o.engine = EngineSel::Interp;
        if (int rc = core_prepare(c, err)) return rc;
        c.engine_why = "app room: this JIT is not a lockstep-class member -> interpreter";
    } else {
        c.engine_why = "app room: JIT on a lockstep-class member (ruling 38)";
    }
    return 0;
}

// main() from the identity log line to the first frame. 0 = running
int core_start(Core& c, std::string* err) {
    Options& o = c.o;
    {
        std::string t = blt2id::canonical();
        for (char& ch : t) if (ch == '\n') ch = ' ';
        std::fprintf(stderr, "[blt2] identity v3 %s (bios=%s firmware=%s; static %s, %d files, core %s %s, "
                             "verified %s): %s\n", c.id.c_str(), c.cfg.bios_source.c_str(),
                     c.cfg.firmware_source.c_str(), BLT2_STATIC_IDENTITY, BLT2_STATIC_IDENTITY_FILES,
                     BLT2_CORE_NAME, BLT2_CORE_COMMIT, BLT2_CORE_VERIFIED, t.c_str());
    }
    bool fs_ok = true;
    const FullscreenMode fs = parse_fullscreen(o.fullscreen, &fs_ok);
    if (!fs_ok) { *err = "--fullscreen must be off, borderless or exclusive"; return 2; }
    std::vector<u8> rom = read_file(o.rom);
    if (rom.empty()) { *err = "cannot read ROM " + o.rom; return 1; }
    if (const size_t was = untrim_rom(rom)) {
        std::fprintf(stderr, "[blt2] ROM: a trimmed copy (%zu bytes); the 0xFF tail restored to %zu bytes\n", was, rom.size());
    }
    c.rom_known = gba::sha1(rom.data(), rom.size()).hex() == kYb2pRomSha1;
    if (o.require_known_rom && !c.rom_known) {   // [v3 app polish, V2-2] the Kurulum's ROM changed since it was accepted
        *err = "rom_unknown: the ROM file is not the European image the Kurulum accepted (it changed since)";
        return 1;
    }
    blt2_save_flush_sync();   // [v3.1 SAVEWRITE] a reader of the file (nothing is pending here: the last session's teardown reset it)
    std::vector<u8> sav = o.save.empty() ? std::vector<u8>{} : read_file(o.save);
    blt2_save_configure(o.save, o.save_readonly);
    {
        // [v3.1 SAVEWRITE] ruling 128: the app sessions write the save by the debounce, on the writer thread (save_file.h).
        // The CLI runner keeps 1.0's write-through. BLT2_SAVE_WRITE=through brings it back in an app session (the A/B of the
        // report, and a rollback that needs no new build); BLT2_SAVE_WRITE=debounce turns the debounce on in the CLI (the
        // digest A/B of the gates: the same deterministic run in both modes).
        const char* sw = std::getenv("BLT2_SAVE_WRITE");
        const bool through = sw && (!std::strcmp(sw, "through") || !std::strcmp(sw, "0"));
        const bool debounce_sync = sw && !std::strcmp(sw, "debounce-sync");   // the debounce on the calling thread (A/B of the writer thread)
        const bool debounce = debounce_sync || (sw && (!std::strcmp(sw, "debounce") || !std::strcmp(sw, "1")));
        if (!c.cli || debounce) {
            blt2_save_set_write_through(through);
            blt2_save_set_async(!through && !debounce_sync);
        }
    }
    e6_register_title();
    std::string e;
    if (!party_install(&e)) { *err = "[party] " + e; return 1; }   // Y1
    if (!blt2::session::spect_rt::install(&e)) { *err = e; return 1; }   // [SEY-8] wraps the party peer
#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
    // [CLEAN-35 P2-4 b] the clean station takes the MAC the session put into the firmware (P2-2 review ruling 02)
    WM_A(set_mac)(c.args.Firmware.GetHeader().MacAddr.data());
#endif
    if (!WM_A(configure)(rom, o.wm_backend, o.dev_room, &e)) {
        *err = "[blt2] layer A configuration refused: " + e;
        return 1;
    }
    c.nds = make_console(std::move(c.args), rom, sav);
    if (!c.nds) { *err = "ParseROM failed"; return 1; }
    if (!verify_console(*c.nds, c.cfg)) { *err = "identity check failed (console differs from its identity)"; return 1; }
    g_nds = c.nds.get();
    e6_attach(g_nds);
    seam_tap::open_from_env(g_nds, party_enabled() ? party_players() : 0);   // debug tap (tests only)
    rok_session_start();   // [v3-t1] F1: the consumed-set counter (second Step observer) and BLT2_ROUND_OK_TRACE
    WM_A(reset)();

    if (c.cli) {
        // ── host side: SDL (window unless --headless; audio device unless
        // BLT2_AUDIO=none or no device) ──
        if (const char* bg = std::getenv("BLT2_TEST_NOFOCUS"); bg && *bg == '1')
            SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");   // tests: never steal the user's focus
        SDL_SetMainReady();
        party_sdl_hints();   // INTEG (U2-1): party mode, the launcher's joystick hints, before SDL_Init
        const Uint32 sdl_flags = SDL_INIT_AUDIO | SDL_INIT_TIMER | SDL_INIT_EVENTS |
                                 (o.headless ? 0u : (SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER));
        if (SDL_Init(sdl_flags) != 0) {
            // [mac-ses] a failing audio subsystem (no CoreAudio in this login session) must not end the session
            const std::string first = SDL_GetError();
            if (SDL_Init(sdl_flags & ~Uint32(SDL_INIT_AUDIO)) != 0) {
                *err = std::string("[sdl] init failed: ") + SDL_GetError();
                return 1;
            }
            std::fprintf(stderr, "[sdl] audio subsystem unavailable: %s (silent; it is tried again later)\n", first.c_str());
        }
        blt2::session::emu_prio::apply();   // [v22-prio] was SDL_SetThreadPriority(HIGH) (docs/V22_PRIO.md)
        if (!o.headless) {
#if BLT2_RENDERER_GL
            // [sw2d-s2] the CLI presenter's SDL_Renderer must not be an OpenGL one: it would make its own context
            // current under the core (as blt2_runner_gl); CLI mode presents the CPU framebuffers
            SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
#endif
            if (!sdl_present_create(g_pres, o.instance, fs)) { SDL_Quit(); *err = "window"; return 1; }
            if (party_local_input()) party_open_controllers();   // Y1 / V22 room party: pads in connection order -> P1..P8
            else g_controller = sdl_open_first_controller();
            if (g_controller) g_controller_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_controller));
            std::fprintf(stderr, "[sdl] layout=stacked fullscreen=%s | controls: gamepad=Player 1 | lower screen "
                                 "mouse=touch | arrows=D-pad | Z=A X=B | A=Y S=X | Q=L W=R | Enter=Start "
                                 "Backspace=Select | F11=fullscreen\n", fullscreen_name(fs));
        }
    } else {
        // app mode: the host initialised SDL (video, pads) and owns the window; the session adds what it uses
        if (SDL_InitSubSystem(SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
            *err = std::string("[sdl] timer init failed: ") + SDL_GetError();
            return 1;
        }
        // [mac-ses] a failing audio subsystem must not end the session: silent, tried again by the retry
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
            std::fprintf(stderr, "[sdl] audio subsystem unavailable: %s (silent; it is tried again later)\n", SDL_GetError());
        c.app_sdl = true;
        blt2::session::emu_prio::apply();   // [v22-prio] was SDL_SetThreadPriority(HIGH) (docs/V22_PRIO.md)
        if (SDL_WasInit(SDL_INIT_GAMECONTROLLER)) {
            if (party_local_input()) party_open_controllers();   // Y1 / V22 room party
            else g_controller = sdl_open_first_controller();
            if (g_controller) g_controller_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_controller));
        }
    }
    if (const char* nc = std::getenv("BLT2_NET_CATCHUP"); nc && *nc)   // [v22-prio] measurements (see g_net_catchup)
        g_net_catchup = std::clamp(std::atoi(nc), 1, 30);
#if BLT2_RENDERER_GL
    if (!gl_attach(c.cli, err)) return 1;   // [sw2d-s2] fail closed, before the first frame
#endif
    if (const char* ks = std::getenv("BLT2_KEY_SCRIPT"); ks && *ks) {   // [sw2d-s2] test input (see load_key_script)
        if (!load_key_script(ks, err)) return 1;
        g_test_input_only = true;   // [v22-polish-1] devices off for the game (P1 and the party players)
        party_set_devices_ignored(true);
        std::fprintf(stderr, "[blt2] key script: keyboard, pads and mouse do not reach the game (test input only)\n");
    }
    if (const char* hl = std::getenv("BLT2_SCREEN_HASH_LOG"); hl && *hl) {   // [sw2d-s2] per-frame screen hashes
        g_hash_log = std::fopen(hl, "w");
        if (!g_hash_log) { *err = std::string("cannot write BLT2_SCREEN_HASH_LOG ") + hl; return 1; }
    }
    if (const char* kl = std::getenv("BLT2_KEY_LOG"); kl && *kl) {   // [sw2d-s2] per-frame P1 input (replayable)
        g_key_log = std::fopen(kl, "w");
        if (!g_key_log) { *err = std::string("cannot write BLT2_KEY_LOG ") + kl; return 1; }
        std::setvbuf(g_key_log, nullptr, _IOLBF, 0);   // [MUI-2] one line per frame, readable while the run goes on (the phone gate reads it live)
        publish_input();   // the touch state as of now
    }
    {
        const char* a = std::getenv("BLT2_AUDIO");
        audio_health_start();   // [mac-ses] the retry state, the SDL device events, the test hooks
        if (!(a && !std::strcmp(a, "none"))) {
            if (!audio_open_now(g_audio))
                std::fprintf(stderr, "[sdl] audio unavailable: %s (frame-timer pacing; a new try every %d-%d s)\n",
                             SDL_GetError(), kAudioRetryFirstMs / 1000, kAudioRetryMaxMs / 1000);
        }
        if (const char* m = std::getenv("BLT2_AUDIO_MUTE"); m && *m == '1') g_aq.mute = true;
        if (const char* w = std::getenv("BLT2_AUDIO_DUMP"); w && *w) {
            g_wav = std::fopen(w, "wb");
            if (g_wav) wav_header(g_wav, 0);
        }
        if (const char* w = std::getenv("BLT2_LATE_AUDIO_OUT"); w && *w) {   // [L26-YASTIK-SES] tests only
            g_late_wav = std::fopen(w, "wb");
            if (g_late_wav) wav_header(g_late_wav, 0);
            g_late_cutlog = std::fopen((std::string(w) + ".cuts.txt").c_str(), "w");
            g_late_wav_frames = 0;
        }
        std::fprintf(stderr, "[sdl] audio: %s%s\n", g_audio ? g_audio.driver.c_str() : "none",
                     g_aq.mute ? " (muted: consumed, silent)" : "");
    }

    std::fprintf(stderr, "[blt2] melonDS 906e9eb + patches %s, engine=%s (%s), instance=%d, role=%d, save=%s%s, "
                         "layer A net=%d, window=%d\n",
#if BLT2_RENDERER_GL
                 "0001-0005 (renderer gl)",
#else
                 "0001-0004",
#endif
                 g_nds->IsJITEnabled() ? "jit" : "interp", c.engine_why, o.instance, g_role, o.save.c_str(),
                 o.save_readonly || o.save.empty() ? " (read-only)" : "", WM_A_NET ? 1 : 0, g_pres ? 1 : 0);
    if (o.port) blt2_debug_start(o.port);
    if (c.cli) rok_configure(c, WM_A_NET && !party_enabled());   // [v3-t1] F1: off unless BLT2_ROUND_OK=on
    publish_input();

    c.max_frames = uint64_t(o.frames);
    if (const char* mf = std::getenv("NDS_FRONTEND_MAX_FRAMES")) c.max_frames = std::strtoull(mf, nullptr, 10);
    c.turbo_active = false;
    c.turbo_block_logged = false;
    c.audio_start_threshold = kAudioStartFrames;
    c.audio_pace_floor = kAudioQueueFrames;
    {   // [MAC-60SLOW] BLT2_SP_PACE=timer|audio (unset = kSpTimerPaceDefault)
        const char* sp = std::getenv("BLT2_SP_PACE");
        g_sp_timer_pace = sp == nullptr || *sp == '\0' ? kSpTimerPaceDefault : std::strcmp(sp, "timer") == 0;
        g_sp_timer_pace |= blt2::session::xd::g_hub.locks();   // [3.7 X-60HZ] the lock is a frame timer
        std::fprintf(stderr, "[sdl] frames without the relay paced by: %s\n",
                     g_sp_timer_pace ? "the frame timer + audio trim" : "the audio queue wait");
    }
    return 0;
}

// The loop body up to the presentation. `poll` = the CLI's poll_events (app mode: the host forwarded its events
// before calling step). False = quit requested (the loop's `break`).
bool core_step(Core& c, void (*poll)()) {
    const clk::time_point tl = clk::now();
    blt2::session::emu_prio::frame_check();   // [v22-prio] priority drops of the emulation thread (macOS)
    process_commands();
    if (poll) poll();
    c.loop_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(clk::now() - tl).count());
    c.stepped = false;
    if (g_quit) return false;
    // [v22-replay] a playing replay decides how many frames run now: paused / ended (none), 1x, 2x, 4x, fast-forward
    namespace rr = blt2::session::replay_rt;
    rr::StepPlan rplan;
    namespace sr = blt2::session::spect_rt;
    const bool spect = sr::active();   // [SEY-8] a spectator's rebuild is paced by its stream
    const bool rplay = rr::playing() || spect;
    if (rplay) {
        rplan = spect ? sr::plan() : rr::play_plan();
        c.paused = rplan.paused;
        if (rr::take_state_loaded()) g_state_loaded = true;   // a seed jump: the queued samples are of another timeline
        if (rplan.fast != c.replay_fast) {
            c.replay_fast = rplan.fast;
            reset_audio(c.audio_start_threshold, c.audio_pace_floor);
            g_p.armed = false;
        }
        c.replay_seeking = rplan.seeking;
    }
    if (c.paused) return true;   // app mode only (single/party behind the Tab menu, a paused replay): no frame
    if (g_state_loaded) {
        // the buffered samples belong to the abandoned timeline (1.0:
        // presentation epoch): restart with the short prebuffer
        g_state_loaded = false;
        reset_audio(c.audio_start_threshold, c.audio_pace_floor);
        discard_spu_output();
        g_p.armed = false;
    }
    c.relay = WM_A_NET && WM_A(relay_session_active)();
    // research/cleanroom-net (tests only): BLT2_IFTRACE_DET=1 in party mode = no mid-sleep service slices, so the
    // emulation advances in whole frames only and a re-run with the same key script is cycle-identical (the
    // in-process peer answers synchronously; nothing waits for a network).
    if (c.relay && party_enabled()) {
        static const bool det = [] { const char* d = std::getenv("BLT2_IFTRACE_DET"); return d && *d == '1'; }();
        if (det) c.relay = false;
    }

    // auto boot fast-forward (NDS_AUTO_BATTLE_ROLE, 1.0); never while a
    // WM network session is active (S10). [v3.1 SWBOOT-C1] C1: while the walk's latch wants it (off for good once the WM
    // session started or the walk is over), never past 1.0's frame 2320; the WM session start that ended the last batch
    // (the per-frame check below) is the latch's own end, not an ignored request
    const bool walk_c1 = g_walk.version() == walk::Version::C1;
    bool turbo_requested = g_role && g_nds->NumFrames < 2320 && g_walk.turbo_wanted();
    if (turbo_requested && walk_c1 && WM_A(blocks_turbo)()) turbo_requested = false;
    const bool turbo_blocked = turbo_requested && WM_A(blocks_turbo)();
    if (turbo_blocked && !c.turbo_block_logged) {
        std::fprintf(stderr, "[wm_hle] turbo request ignored: WM network session active\n");
        c.turbo_block_logged = true;
    } else if (!turbo_blocked) {
        c.turbo_block_logged = false;
    }
    const bool turbo_want = turbo_requested && !turbo_blocked;
    if (turbo_want != c.turbo_active) {
        c.turbo_active = turbo_want;
        reset_audio(c.audio_start_threshold, c.audio_pace_floor);
        g_p.armed = false;
        std::fprintf(stderr, "[sdl] turbo %s\n", c.turbo_active ? "on" : "off");
    }

    mix_split_apply();   // [3.5 SES-AYRI-1] the music / effects gains (host state; before the frames run)

    // emulate: one frame (24 per present in the boot fast-forward, as 1.0)
    const clk::time_point t0 = clk::now();
    // [DURUM-CEKIRDEK] after a state load the sets handed again run at once (a few frames per present; 0 when off)
    const uint32_t frames_to_advance = c.turbo_active ? 24u : (rplay ? rplan.frames : 1u + blt2::session::durum_rt::extra_frames());
    for (uint32_t ff = 0; ff < frames_to_advance && !g_quit; ++ff) {
        bturbo_before_frame();   // [3.6 TURBO-BOMBA]
        step_auto_battle();
        step_key_script();   // [sw2d-s2] BLT2_KEY_SCRIPT (test input; nothing without it)
        party_on_frame(g_nds->NumFrames);   // Y1
        rok_before_frame();   // [v3-t1] F1 (the counter before the frame)
        g_kf.on = !c.cli && c.rom_known;   // [3.6 D-KARNE] the Maç Karnesi is fed at the Steps of this frame (karne_step_entry)
        const bool sp_stream = rr::stream_active();
        if (sp_stream) {   // [REPLAY-SP] single-player match: record this frame's input / play the recorded one
            blt2::session::replay_rt::InputNow in = current_input();
            if (!rr::frame_input(&in)) break;   // a replay with nothing left to play: no frame
            if (rplay) {
                g_replay_in = ReplayIn{true, in.keys, in.touch, in.x, in.y};
                publish_input();
            }
        }
        log_frame_input();   // [sw2d-s2] BLT2_KEY_LOG (test only)
        e6_service_rearm();
        // one frame: whole iterations until the frame ends (state-neutral)
        if (sp_stream) {
            // [Y-X64TEKRAR R4] a recorded / played single-player frame runs in two slices around its VBlank point (scanline 192
            // starts; the interrupt is handled in the second slice): the tick takes the game's iteration counter there and a replay
            // on another engine switches to the input the game reads after that VBlank (replay.h frame_vblank). Slicing is
            // state-neutral (RunSlice stops between scheduler iterations only).
            bool done = g_nds->RunSlice(0) != 0;   // the frame's prologue (FrameStartTimestamp), or the whole frame of a sleeping console
            if (!done) done = g_nds->RunSlice(g_nds->Blt2FrameStart() + kVblankCycles) != 0;
            if (!done) {
                blt2::session::replay_rt::InputNow in;
                if (rr::frame_vblank(&in) && rplay) {
                    g_replay_in = ReplayIn{true, in.keys, in.touch, in.x, in.y};
                    publish_input();
                }
                while (!g_nds->RunSlice(UINT64_MAX)) {}
            }
        } else {
            while (!g_nds->RunSlice(UINT64_MAX)) {}
        }
        ++g_st.slices;
        e6_h1_poll();
        mix_split_after_frame();   // [3.5 SES-AYRI-1] tests only (BLT2_MIX_SPLIT_LOG)
        rok_after_frame();    // [v3-t1] F1 (BLT2_ROUND_OK_TRACE)
        if (!c.cli && c.rom_known)   // [v3.1 KARNE] the Maç Karnesi, also in the 2x / 4x / fast-forward frames; read-only. [3.6 D-KARNE] once
            karne_after_frame();     // per game tick: at the Steps (above) while DataSharing runs, else once per emulated frame
        botseat_after_frame();   // [BOT-1] every emulated frame (catch-up and replay frames too); off unless SessionConfig::takeover
        if (rr::recording() || (rplay && !spect)) rr::frame_end(rr::Env{g_nds, c.rom_known});   // [v22-replay] seeds, marks, playback
        if (spect) {
            sr::frame_end(rr::Env{g_nds, c.rom_known});   // [SEY-8]
            if (g_round_points) blt2::session::durum_rt::frame_end(rr::Env{g_nds, c.rom_known});   // [3.7 P-ANLAR] the round starts' states (read only)
        }
        else if (!rplay) blt2::session::durum_rt::frame_end(rr::Env{g_nds, c.rom_known});   // [DURUM-CEKIRDEK] off unless BLT2_DURUM
        if (int(c.frame_hashes.size()) < c.frame_hashes_wanted) c.frame_hashes.push_back(hash_screens());   // U3 A1 (tests)
        if (g_hash_log) std::fprintf(g_hash_log, "%u %016llx\n", g_nds->NumFrames, (unsigned long long)hash_screens());   // [sw2d-s2]
        if (seam_tap::g_on) seam_tap::frame_digest(hash_screens());   // debug tap (tests only)
#if BLT2_RENDERER_GL
        if (g_gl_tripped) break;   // [sw2d-s2] the capture tripwire fired: not one more frame
#endif
        if (c.turbo_active) {
            ++g_st.turbo_frames;
            discard_spu_output();
            if (g_nds->NumFrames >= 2320u) break;
            // [v3.1 SWBOOT-C1] the WM session started inside the 24-frame batch (C1 reaches INITIALIZE before 2320): not
            // one more frame at turbo speed (S10)
            if (walk_c1 && (WM_A(blocks_turbo)() || !g_walk.turbo_wanted())) break;
        }
        if (rplay) {   // [v22-replay] 2x / 4x / fast-forward drop their audio; a fast-forward stops at its target or budget
            if (c.replay_fast) discard_spu_output();
            const double el = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
            if (spect ? sr::stop_early(el) : rr::play_stop_early(el)) break;
        }
    }
    c.ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    ++g_st.frames;
    if (!c.turbo_active) {
        // per-frame emulation time (a boot fast-forward iteration runs up
        // to 24 frames and is left out)
        ++g_st.emu_frames;
        g_st.emu_ms_sum += c.ms;
        g_st.emu_ms_max = std::max(g_st.emu_ms_max, c.ms);
        g_st.emu_ms_ring[g_st.emu_frames % g_st.emu_ms_ring.size()] = float(c.ms);
    }

    if (g_mouse_down || g_touch_release_pending) ++g_touch_frames_held;
    if (g_touch_release_pending && g_touch_frames_held >= 2) {
        set_touch_from_mouse(0, 0, false);
        g_touch_release_pending = false;
    }
    c.stepped = true;
    return true;
}

// The loop body after the presentation (`present_ms`: what the host spent presenting; the hitch log's pres=).
// False = the --frames / NDS_FRONTEND_MAX_FRAMES limit was reached (the loop's last `break`).
bool core_after_present(Core& c, double present_ms) {
    if (!c.stepped) {
        // paused (app mode): no frame, no audio; keep the debug port alive at ~60 Hz
        const clk::time_point now = clk::now();
        if (c.pause_due < now - std::chrono::milliseconds(100)) c.pause_due = now;
        c.pause_due += std::chrono::microseconds(16715);
        while (clk::now() < c.pause_due && !g_quit) { process_commands(); SDL_Delay(1); }
        return true;
    }
    if (g_pres || !c.cli) g_st.present_ms_sum += present_ms;
    const clk::time_point td = clk::now();
    audio_service(c.audio_start_threshold, c.audio_pace_floor);   // [mac-ses] a lost device, a reopen to pick up, a retry due

    // pace: glide the floor down after the prebuffered start (1.0)
    if (c.audio_pace_floor > kAudioQueueFrames + kGlideStepFrames) c.audio_pace_floor -= kGlideStepFrames;
    else c.audio_pace_floor = kAudioQueueFrames;
    uint32_t queued = 0;
    if (c.turbo_active) {
        process_commands();
        g_p.armed = false;
    } else if (c.replay_fast) {
        // [v22-replay] 2x / 4x: 60 presents per second (their audio was dropped); a fast-forward runs unpaced
        process_commands();
        g_p.armed = false;
        const clk::time_point now = clk::now();
        if (c.replay_seeking || c.replay_due < now - std::chrono::milliseconds(100)) c.replay_due = now;
        if (!c.replay_seeking) {
            c.replay_due += std::chrono::microseconds(16715);
            while (clk::now() < c.replay_due && !g_quit) { process_commands(); SDL_Delay(1); }
        }
    } else if (g_audio) {
        queued = drain_audio(g_aq.started.load(), c.audio_pace_floor, c.relay);
        if (!g_audio) {   // [mac-ses] the device was dropped inside the drain: this frame is paced by the timer, as the next ones
            discard_spu_output();
            net_pace_frame(c.relay, false, 0, kAudioQueueFrames);
        } else if (g_aq.started.load()) {
            g_st.aq_min = std::min(g_st.aq_min, queued);
            g_st.aq_max = std::max(g_st.aq_max, queued);
        }
        if (!g_aq.started.load() && queued >= c.audio_start_threshold) {
            // opening paused and prebuffering avoids the guaranteed
            // startup underrun of an empty queue (1.0)
            g_aq.started.store(true);
            sdl_audio_pause(g_audio, false);
            c.audio_pace_floor = c.audio_start_threshold;
        }
    } else {
        // no device: the samples are still produced (stats / dump), the
        // frame timer paces every frame (E6)
        std::array<int16_t, 2048> buf{};
        for (;;) {
            const int got = g_nds->SPU.ReadOutput(buf.data(), 1024);
            if (got <= 0) break;
            note_samples(buf.data(), uint32_t(got));
        }
        net_pace_frame(c.relay, false, 0, kAudioQueueFrames);
    }
    {
        // frame-loop hitch log next to the underrun counter (net relay
        // frames only) and the per-frame timing log (1.0)
        const clk::time_point te = clk::now();
        const uint64_t end_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                             te.time_since_epoch()).count());
        const uint64_t drain_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(te - td).count());
        Blt2HitchWait w;
        w.valid = g_p.wait_valid && g_audio;
        w.wait_s = g_p.wait_s;
        w.svc_s = g_p.wait_svc_s;
        w.over_s = g_p.wait_over_s;
        g_p.wait_valid = false;
        blt2_hitch_note(uint32_t(c.o.instance), g_st.frames, end_us, uint64_t(c.ms * 1000.0),
                        uint64_t(present_ms * 1000.0), drain_us, w, g_audio ? g_aq.underruns.load() : 0,
                        queued, c.loop_us);
        blt2_frame_log_write(uint32_t(c.o.instance), g_st.frames, g_nds->NumFrames, end_us, uint64_t(c.ms * 1000.0),
                             drain_us);
    }
    blt2_save_tick(now_ms());   // [v3.1 SAVEWRITE] app: a burst's one write, once it is quiet (CLI: write-through's retry, as before)
    if (c.max_frames && g_nds->NumFrames >= c.max_frames) return false;
    return true;
}

// main() after the loop up to SDL_Quit (CLI) / the R1 teardown (app mode)
void core_finish(Core& c) {
    blt2_save_flush_sync();   // [v3.1 SAVEWRITE] session end: every noted image is in the file before anything else goes
    blt2_hitch_summary();
    if (g_audio) sdl_audio_pause(g_audio, true);
    std::fprintf(stderr, "[blt2] exit: %s\n[blt2] h1: %s\n", frontend_stats_json().c_str(), e6_h1_json().c_str());
    std::fprintf(stderr, "[blt2] wm_hle: %s\n", WM_A(stats_json)().c_str());
    if (g_wav) {
        wav_header(g_wav, g_wav_frames);
        std::fclose(g_wav);
        g_wav = nullptr;
    }
    audio_helpers_join();   // [mac-ses]
    sdl_audio_close(g_audio);
    if (g_controller) SDL_GameControllerClose(g_controller);
    g_controller = nullptr;
    g_controller_id = -1;
    if (party_local_input()) {   // Y1 / V22 room party
        std::fprintf(stderr, "[blt2] party: %s\n", party_stats_json().c_str());
        party_close_controllers();
    }
    (void)c;
}

// U3 A1 (R1): everything a fresh process would have, except the debug listener (one per process).
void core_teardown(Core& c) {
    g_round_points = false;   // [3.7 P-ANLAR]
    blt2::session::durum_rt::reset();    // [DURUM-CEKIRDEK] its worker; before the replay tap it observes
    blt2::session::replay_rt::reset();   // [v22-replay] tap, Step hook, replay peers and client, digest file
    blt2::session::spect_rt::reset();    // [SEY-8] (before party_reset frees the party peer)
    g_replay_in = ReplayIn{};   // [REPLAY-SP]
    // layer A: the relay learns that this station left (ENDED / disassoc, as a debug reset does), then layer A is
    // reconfigured to lle, which drops its Engine and with it the wmnet client (stop(true): BYE, thread joined)
    WM_A(reset)();
    {
        std::string e;
        WM_A(configure)(std::vector<uint8_t>{}, "lle", false, &e);
    }
    party_reset();   // the in-process peer is unregistered and freed, pads closed
    rok_session_end();   // [v3-t1] F1
    mix_split_summary();   // [3.5 SES-AYRI-1] tests only
    if (g_mix.log) { std::fclose(g_mix.log); g_mix.log = nullptr; }
    g_mix.nds = nullptr;
    g_nds = nullptr;
    c.nds.reset();
    seam_tap::close();   // debug tap
    e6_detach();
    blt2_save_reset();
    blt2_frame_logs_reset();
    sdl_keymap_reload();
    sdl_audio_queue_reset(g_aq);
    g_audio = AudioOut{};
    g_quit = false;
    g_role = 0;
    g_walk.configure(walk::Role::Off);   // [v3.1 REC-AUTO]
    g_debug_mask = 0xFFF;
    g_kb = g_pad = g_stick = g_auto_pressed = 0;
    g_debug_touch = g_auto_touch = g_mouse_touch = false;
    g_dtx = g_dty = g_atx = g_aty = g_mtx = g_mty = 0;
    g_mouse_down = g_touch_release_pending = false;
    g_touch_frames_held = 0;
    g_host_presses = 0;
    g_state_loaded = false;
    g_input_blocked = false;
    g_ui_input_blocked = false;   // [3.5 RJ-KEYS]
    g_wav_frames = 0;
    g_st = Stats{};
    g_bt_rule.reset();   // [3.7 T-CILA6] a new session: its key delay is learned again
    g_bt_pass = false;
    g_p = Pacer{};
    g_net_catchup = kNetCatchupPeriods;   // [v22-prio]
    g_netlate = blt2::session::netlate::Tracker{};   // [B15]
    g_late_surplus = 0.0;                             // [L26-FIX]
    g_skip.clear();                                   // [L26-YASTIK-SES]
    if (g_late_wav) { wav_header(g_late_wav, g_late_wav_frames); std::fclose(g_late_wav); g_late_wav = nullptr; }
    if (g_late_cutlog) { std::fclose(g_late_cutlog); g_late_cutlog = nullptr; }
    g_late_wav_frames = 0;
    g_late_early = 0;
    blt2::session::emu_prio::revert();    // [v22-prio] macOS rt: the old fixed 45; Windows: MMCSS off, process class back
    if (c.app_sdl) SDL_QuitSubSystem(SDL_INIT_AUDIO | SDL_INIT_TIMER | SDL_INIT_EVENTS);
    c.app_sdl = false;
    v22_reset();   // [v22-s1]
    g_kscript.clear();   // [sw2d-s2]
    g_test_input_only = false;   // [v22-polish-1]
    if (g_hash_log) std::fclose(g_hash_log);
    g_hash_log = nullptr;
    if (g_key_log) std::fclose(g_key_log);
    g_key_log = nullptr;
    g_key_log_touch = false;
#if BLT2_RENDERER_GL
    g_gl_tripped = false;
#endif
    // requests that arrived after the last frame: answered, never left waiting
    blt2_debug_pump([](const std::string&) { return std::string("{\"error\":\"no session\"}"); });
}

// CLI mode: SDL events of the runner's own window (today's poll_events)
void cli_poll() { if (g_pres) poll_events(); }

// app mode: one event forwarded by the host. Mouse coordinates must already be in the stacked 256x384 DS picture
// (the host maps them from its DS rect); window events, F11 and quit stay with the host.
bool app_handle_event(const SDL_Event& ev) {
    if (party_handle_event(ev)) { publish_input(); return true; }   // Y1: per-player keyboard / pads
    switch (ev.type) {
        case SDL_WINDOWEVENT:
            if (ev.window.event == SDL_WINDOWEVENT_LEAVE && g_mouse_down) {
                g_mouse_down = false;
                if (g_touch_frames_held < 2) g_touch_release_pending = true;
                else set_touch_from_mouse(0, 0, false);
            }
            return false;
        case SDL_KEYDOWN:
            if (ev.key.repeat) return true;
            if (const uint16_t bit = sdl_key_bit(ev.key.keysym.scancode)) {
                ++g_host_presses;
                g_kb |= bit;
                publish_input();
                return true;
            }
            return false;
        case SDL_KEYUP:
            if (const uint16_t bit = sdl_key_bit(ev.key.keysym.scancode)) {
                g_kb &= uint16_t(~bit);
                publish_input();
                return true;
            }
            return false;
        case SDL_CONTROLLERDEVICEADDED: {
            // [MUI-2] the touch controller's pad takes player 1's slot from a real pad (touch is always P1)
            const char* an = SDL_JoystickNameForIndex(ev.cdevice.which);
            if (g_controller && an && std::strcmp(an, kTouchPadName) == 0 && !sdl_is_touch_pad(g_controller)) {
                SDL_GameControllerClose(g_controller);
                g_controller = nullptr;
                g_controller_id = -1;
                g_pad = g_stick = 0;
            }
            if (!g_controller) {
                g_controller = SDL_GameControllerOpen(ev.cdevice.which);
                if (g_controller) {
                    g_controller_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_controller));
                    std::fprintf(stderr, "[sdl] Player 1 controller: %s\n", SDL_GameControllerName(g_controller));
                }
            }
            return false;
        }
        case SDL_CONTROLLERDEVICEREMOVED:
            if (g_controller && ev.cdevice.which == g_controller_id) {
                const bool was_touch = sdl_is_touch_pad(g_controller);
                SDL_GameControllerClose(g_controller);
                g_controller = nullptr;
                g_controller_id = -1;
                g_pad = g_stick = 0;
                publish_input();
                if (was_touch) {   // [MUI-2] the touch pad left (a real pad came / the mode changed): a pad that was waiting takes over
                    g_controller = sdl_open_first_controller();
                    if (g_controller) g_controller_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_controller));
                }
            }
            return false;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            if (g_controller && ev.cbutton.which == g_controller_id) {
                const uint16_t bit = p1_pad_bit(g_controller, SDL_GameControllerButton(ev.cbutton.button));
                if (bit) {
                    if (ev.type == SDL_CONTROLLERBUTTONDOWN) { g_pad |= bit; ++g_host_presses; }
                    else g_pad &= uint16_t(~bit);
                    publish_input();
                    return true;
                }
            }
            return false;
        case SDL_MOUSEBUTTONDOWN:
            if (ev.button.button == SDL_BUTTON_LEFT && ev.button.y >= kScreenHeight && ev.button.y < 2 * kScreenHeight &&
                ev.button.x >= 0 && ev.button.x < kScreenWidth) {
                if (guard_touch(ev.button.x, ev.button.y - kScreenHeight)) return true;   // [v22-s1] V22-BGUARD: Back
                g_mouse_down = true;
                ++g_host_presses;
                g_touch_release_pending = false;
                g_touch_frames_held = 0;
                set_touch_from_mouse(ev.button.x, ev.button.y, true);
                return true;
            }
            return false;
        case SDL_MOUSEBUTTONUP:
            if (ev.button.button == SDL_BUTTON_LEFT && g_mouse_down) {
                g_mouse_down = false;
                // a click shorter than the ARM7's touch polling must still
                // be seen: keep it for at least 2 frames (1.0)
                if (g_touch_frames_held < 2) g_touch_release_pending = true;
                else set_touch_from_mouse(0, 0, false);
                return true;
            }
            return false;
        case SDL_MOUSEMOTION:
            if (g_mouse_down) { set_touch_from_mouse(ev.motion.x, ev.motion.y, true); return true; }
            return false;
        default:
            return false;
    }
}

// the left stick -> D-pad part of poll_events, once per frame in app mode
void app_poll_stick() {
    if (!g_controller) return;
    const float lx = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0f;
    const float ly = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0f;
    bool changed = false;
    auto dir = [&](float value, uint16_t bit, bool positive) {
        const float v = positive ? value : -value;
        const bool held = (g_stick & bit) != 0;
        const bool next = v > (held ? 0.35f : 0.5f);
        if (next != held) {
            if (next) g_stick |= bit; else g_stick &= uint16_t(~bit);
            changed = true;
        }
    };
    dir(lx, 1u << 4, true);
    dir(lx, 1u << 5, false);
    dir(ly, 1u << 6, false);
    dir(ly, 1u << 7, true);
    if (changed) publish_input();
}

// runner flags (parse()) that mark a blt2_runner command line
bool is_runner_flag(const std::string& a) {
    static const char* kFlags[] = {"--rom", "--save-path", "--save", "--save-readonly", "--instance-index",
        "--player-name", "--identity-mac", "--port", "--engine", "--frames", "--wm-backend", "--dev-room", "--log",
        "--bios-dir", "--bios7", "--bios9", "--headless", "--screen-layout", "--fullscreen", "--jit-max-block", "--jit-literal",
        "--jit-branch", "--jit-fastmem", "--party", "--input-config", "--party-config", "--party-script",
        "--print-identity", "--boot", "--local-wireless", "--local-wireless-port", "--internal-resolution",
        "--texture-upscale", "--antialiasing", "--frame-interpolation", "--renderer", "--audio", "--interactive",
        "--freebios", "--generated-firmware", "--no-coverage-manifest", nullptr};
    for (const char** p = kFlags; *p; ++p) if (a == *p) return true;
    return false;
}

}  // namespace

// ═════════════════════════════════ public API ══════════════════════════════
namespace blt2::session {

namespace {

const char* const kManagedEnv[] = {"NDS_WM_BACKEND", "NDS_WMNET_SERVER", "NDS_WMNET_TICKET", "NDS_WMNET_SLOT",
    "NDS_WMNET_DS", "NDS_WMNET_NAME", "NDS_AUTO_BATTLE_ROLE", "NDS_KEYMAP", "BLT2_INPUT_CONFIG", "BLT2_PARTY",
    "BLT2_PARTY_CONFIG", "BLT2_PARTY_SCRIPT", "BLT2_AUDIO", "BLT2_AUDIO_MUTE", "BLT2_ENGINE", "BLT2_E6_ENGINE",
    nullptr};

void env_set(const std::string& k, const std::string* v) {
#ifdef _WIN32
    _putenv_s(k.c_str(), v ? v->c_str() : "");
#else
    if (v) setenv(k.c_str(), v->c_str(), 1);
    else unsetenv(k.c_str());
#endif
}

class Session final : public EngineSession {
 public:
  Core core;
  SessionKind kind = SessionKind::Single;
  SessionStats st;
  SessionPhase ph = SessionPhase::Booting;
  std::vector<SessionEvent> events;
  std::vector<std::pair<std::string, std::optional<std::string>>> env_saved;
  clk::time_point step_end{};
  clk::time_point win_start{};
  uint64_t win_frames = 0;
  clk::time_point timer_win_start{};   // [FROZEN-NET A1-3] the match timer window (SessionStats::match_timer_ratio)
  uint32_t timer_win_ticks = 0;
  bool timer_win_ok = false;
  clk::time_point last_net_poll{};
  bool wm_was_active = false;
  // [3.7 N-DONUS] why the game left its match by itself (GameQuit's text): the run of frames without a consumed set before it,
  // the longest such run of the session, and the wireless layer's MP lifetime timeouts (~4 s without a round: the original
  // in-match drop tolerance; 16 Dec live: a slow seat's relay silence ended its match this way, "timeouts":1)
  uint64_t gq_last_c = 0;
  uint32_t gq_idle = 0, gq_idle_max = 0;
  bool rejected_reported = false;
  long long base_ds_epoch = -1;
  bool replay_booted = false;     // [v22-replay] the Replay kind's first step (frame 0 + the first seed) ran
  bool replay_stop_seen = false;  // [v22-replay] a playback error was raised as an event
  uint8_t bs_com_seen = 0;   // [BOT-1] the last computer seats / newcomer state raised as SessionEventKind::TakeOver
  uint8_t bs_free_seen = 0;   // [GEC-1] the last empty seats raised the same way
  int bs_state_seen = -1, bs_aid_seen = -1;
  std::shared_ptr<AvSink> av_sink;   // [h265] video export: every emulated frame and its audio go here (SessionConfig::av_sink)
  // [v3 T2] ruling 69 F2 (SessionConfig::hostmig room sessions only)
  bool hostmig = false;
  bool was_established = false;   // the relay welcomed this station once (a later REJECT = its ticket was retired)
  std::string last_link;          // the relay link state last reported (RelayLink)
  v22::HostGoneWatch hostgone;
  uint64_t hostgone_sets = 0;     // g_sets.consumed at the last frame the watch saw

  static long long json_field(const std::string& j, const char* key) {
    const size_t p = j.find(key);
    return p == std::string::npos ? -1 : std::atoll(j.c_str() + p + std::strlen(key));
  }

  void save_env(const std::string& k) {
    for (auto& e : env_saved) if (e.first == k) return;
    const char* v = std::getenv(k.c_str());
    env_saved.emplace_back(k, v ? std::optional<std::string>(v) : std::nullopt);
  }
  void put_env(const std::string& k, const std::string* v) { save_env(k); env_set(k, v); }
  void restore_env() {
    for (auto it = env_saved.rbegin(); it != env_saved.rend(); ++it)
      env_set(it->first, it->second ? &*it->second : nullptr);
    env_saved.clear();
  }

  void set_phase(SessionPhase p) {
    if (p == ph) return;
    ph = p;
    SessionEvent e;
    e.kind = SessionEventKind::PhaseChanged;
    e.phase = p;
    events.push_back(e);
  }

  void after_frame_checks() {
    if (ph == SessionPhase::Booting && g_nds) {
      // [v3.1 SWBOOT-C1] C1: the boot is over when the walk's fast-forward latch is off (the WM session started, the walk
      // is over) or at 1.0's frame 2320, whichever comes first; Walk10's latch never turns off (1.0: 2320)
      if (g_role == 0 ? g_nds->NumFrames > 0
                      : ((g_nds->NumFrames >= 2320u || !g_walk.turbo_wanted()) && !core.turbo_active))
        set_phase(SessionPhase::InGame);
    }
    if (kind == SessionKind::RoomHost || kind == SessionKind::RoomClient || kind == SessionKind::Party) {
      const bool active = WM_A(session_active)();
      if (g_sets.consumed != gq_last_c) {
        gq_last_c = g_sets.consumed;
        gq_idle = 0;
      } else if (active) {
        gq_idle_max = std::max(gq_idle_max, ++gq_idle);
      }
      if (wm_was_active && !active && ph != SessionPhase::Ended) {
        SessionEvent e;
        e.kind = SessionEventKind::GameQuit;
        e.phase = ph;
        char t[160];   // [3.7 N-DONUS] information only (app/ logs it)
        std::snprintf(t, sizeof t, "wm_timeouts=%lld idle_frames=%u idle_max=%u sets=%llu",
                      json_field(WM_A(stats_json)(), "\"timeouts\":"), gq_idle, gq_idle_max, (unsigned long long)g_sets.consumed);
        e.text = t;
        events.push_back(e);
      }
      wm_was_active = active;
    }
  }

  // [v3 T2] ruling 69 F2: after the lobby said the host is a statue, end the match at its first host-driven screen (or the
  // watchdog). Reads RAM only; app/ stops the session.
  void hostgone_after_frame() {
    if (!hostgone.armed() || hostgone.ended() || !g_nds || !core.rom_known) return;
    const uint64_t d = g_sets.consumed - hostgone_sets;
    hostgone_sets = g_sets.consumed;
    const v22::HostGoneVerdict v = hostgone.step(rok_u32(v22::kSceneCur), d, v22_now());
    if (!v.end) return;
    char t[64];
    if (std::strcmp(v.why, "scene") == 0) std::snprintf(t, sizeof t, "scene 0x%02X", unsigned(v.scene));
    else std::snprintf(t, sizeof t, "%s (scene 0x%02X)", v.why, unsigned(v.scene));
    std::fprintf(stderr, "[hostmig] the match's host left: %s at frame %u, %llu sets consumed: the session ends here\n", t,
                 g_nds->NumFrames, (unsigned long long)g_sets.consumed);
    SessionEvent e;
    e.kind = SessionEventKind::MatchOverHostGone;
    e.phase = ph;
    e.text = t;
    events.push_back(e);
  }

  void poll_net_stats() {
    if (kind != SessionKind::RoomHost && kind != SessionKind::RoomClient) return;
    wmnet::Client* cl = WM_A(relay_client)();
    if (!cl) return;
    const wmnet::ClientStats cs = cl->stats();
    if (cs.state == wmnet::LinkState::Established) was_established = true;
    switch (cs.state) {
      case wmnet::LinkState::Idle: st.relay_state = ""; break;
      case wmnet::LinkState::Connecting: st.relay_state = "connecting"; break;
      case wmnet::LinkState::Established: st.relay_state = "connected"; break;
      case wmnet::LinkState::Stalled: st.relay_state = "stalled"; break;
      case wmnet::LinkState::Disconnected:
      case wmnet::LinkState::Closed: st.relay_state = "gone"; break;
      case wmnet::LinkState::Rejected: st.relay_state = "rejected"; break;
    }
    st.own_rtt_ms = cs.rtt_samples ? int((cs.srtt_us + 500) / 1000) : -1;
    if (cs.state == wmnet::LinkState::Rejected && !rejected_reported) {
      // [FROZEN-NET A1-2] the relay's own reason, kept by the wmnet client (ClientStats::reject_reason): BUILD_MISMATCH
      // (4) -> app/ raises ProblemCode::BuildMismatch, any other reason the connection card.
      // [v3 T2] in a host-migration room a REJECT after a WELCOME means the relay retired this station's ticket (the old
      // host coming back after its host statue, stage 2 S2-5): ROOM_CLOSED (6), and app/ ends the stale session quietly.
      // The old inference (6 there, 4 everywhere else) stays only for a client that reports no reason (0)
      rejected_reported = true;
      const int reason = cs.reject_reason ? int(cs.reject_reason) : hostmig && was_established ? 6 : 4;
      st.relay_reject_reason = reason;
      SessionEvent e;
      e.kind = SessionEventKind::Rejected;
      e.phase = ph;
      e.reason = reason;
      events.push_back(e);
    }
    if (hostmig && st.relay_state != last_link) {   // [v3 T2] the LAN re-home rule reads "gone" (app/)
      last_link = st.relay_state;
      SessionEvent e;
      e.kind = SessionEventKind::RelayLink;
      e.phase = ph;
      e.text = st.relay_state;
      events.push_back(e);
    }
    // DS_OPEN L of the running DataSharing session (layer C). Layer C's stats outlive a session in this process
    // (diagnostic counters), so L counts only once a DS_OPEN of THIS session changed ds_epoch
    const std::string j = WM_C(stats_json)();
    const long long ep = json_field(j, "\"ds_epoch\":");
    const long long l = json_field(j, "\"L\":");
    if (ep >= 0 && ep != base_ds_epoch && l > 0) st.input_delay_L = int(l);
  }

  void update_stats() {
    st.frames = g_st.frames;
    st.com_seats = g_botseat ? g_botseat_com.load(std::memory_order_relaxed) : uint8_t(0);   // [BOT-1]
    st.free_seats = g_botseat ? g_botseat_free.load(std::memory_order_relaxed) : uint8_t(0);   // [GEC-1]
    st.take_state = spect_rt::take_state();
    st.take_aid = spect_rt::take_aid();
    if (const int r = spect_rt::own_rtt_ms(); r >= 0) st.own_rtt_ms = r;   // [3.6 A-YERINE-GEC H-120] a returned / taking station
    // [B15] the late player's own network icon (net_late.h): while this station's records are being substituted
    st.net_late = (kind == SessionKind::RoomHost || kind == SessionKind::RoomClient) &&
                  g_netlate.icon(std::chrono::duration<double>(clk::now().time_since_epoch()).count());
    st.audio_underruns = g_audio ? uint32_t(g_aq.underruns.load()) : 0;
    st.audio_open_fails = uint32_t(g_st.audio_open_fails);   // [3.6 PS4-MIK-YOK-YAZI] statistics only
    st.audio_device_missing = !g_audio && g_ah.wanted;
    const clk::time_point now = clk::now();
    if (win_start.time_since_epoch().count() == 0) { win_start = now; win_frames = g_st.emu_frames; }
    const double secs = std::chrono::duration<double>(now - win_start).count();
    if (secs >= 1.0) {
      const uint64_t n = g_st.emu_frames - win_frames;
      st.present_fps = float(double(n) / secs);
      std::vector<float> v;
      const size_t ring = g_st.emu_ms_ring.size();
      for (uint64_t i = 0; i < n && i < ring; ++i) v.push_back(g_st.emu_ms_ring[(g_st.emu_frames - i) % ring]);
      if (!v.empty()) {
        double sum = 0;
        for (float x : v) sum += x;
        st.emu_ms_avg = float(sum / double(v.size()));
        std::sort(v.begin(), v.end());
        st.emu_ms_p99 = v[std::min(v.size() - 1, size_t(0.99 * double(v.size())))];
      }
      win_start = now;
      win_frames = g_st.emu_frames;
      poll_net_stats();
      update_timer_ratio(now);
    }
  }

  // [FROZEN-NET A1-3] the match timer (WLWork +0x14C, the game's match tick, 59.8261 per real second while the room keeps
  // real time) against the wall clock over windows of at least 5 s, as the flows compute it from RAM; rooms and party
  // only, 0 while WLWork is not set up and until the first window closes. Read-only: emulated RAM is never written.
  void update_timer_ratio(clk::time_point now) {
    if (!g_nds || (kind != SessionKind::RoomHost && kind != SessionKind::RoomClient && kind != SessionKind::Party)) return;
    const uint32_t wl = rok_u32(v22::kWlWorkPtr);
    if (!v22::ram_pointer(wl)) {
      timer_win_ok = false;
      st.match_timer_ratio = 0;
      return;
    }
    const uint32_t t = rok_u32(wl + 0x14Cu);
    if (!timer_win_ok) {
      timer_win_ok = true;
      timer_win_start = now;
      timer_win_ticks = t;
      return;
    }
    const double secs = std::chrono::duration<double>(now - timer_win_start).count();
    if (secs < 5.0) return;
    st.match_timer_ratio = t >= timer_win_ticks ? double(t - timer_win_ticks) / secs / 59.8261 : 0.0;
    timer_win_start = now;
    timer_win_ticks = t;
  }

#if BLT2_RENDERER_GL
  // [sw2d-s2] the capture tripwire fired during the last frame: no further frame runs (phase Crashed without a
  // PhaseChanged event, so app/ shows this card, not the crash card); app/ leaves the room and destroys the session
  void renderer_stopped() {
    char t[256];
    std::snprintf(t, sizeof t, "SW2D capture tripwire: the game started a display capture (DISPCAPCNT %08X) under the "
                  "GL renderer at DS frame %u; the session stopped (fail closed)", g_nds ? g_nds->GPU.CaptureCnt : 0u,
                  g_nds ? g_nds->NumFrames : 0u);
    std::fprintf(stderr, "[gl] %s\n", t);
    ph = SessionPhase::Crashed;
    SessionEvent e;
    e.kind = SessionEventKind::RendererStopped;
    e.phase = ph;
    e.text = t;
    events.push_back(e);
  }
#endif

  // EngineSession
  // [v22-replay] the Replay kind's first step: frame 0 of the fresh boot, then the first seed (state + layer C session)
  void replay_boot() {
    replay_booted = true;
    if (!core_step(core, nullptr)) {
      set_phase(SessionPhase::Ended);
      return;
    }
    std::string e;
    if (!replay_rt::play_start(replay_rt::Env{g_nds, core.rom_known}, &e)) {
      replay_stop_seen = true;
      SessionEvent ev;
      ev.kind = SessionEventKind::Error;
      ev.phase = ph;
      ev.text = "replay: " + e;
      events.push_back(ev);
      set_phase(SessionPhase::Ended);
      return;
    }
    set_phase(SessionPhase::InGame);
  }

  // [h265] the export: the audio the last step produced, then the frame when one ran (NumFrames moved). The SPU output is
  // drained here because the export's after_present() paces and drains nothing. The first drain after the seed loaded was
  // already thrown away by core_step (take_state_loaded), so the first sample is the first frame's.
  void av_deliver(uint32_t frames_before) {
    if (!av_sink || !g_nds) return;
    std::array<int16_t, 2048> buf{};
    for (;;) {
      const int got = g_nds->SPU.ReadOutput(buf.data(), 1024);
      if (got <= 0) break;
      note_samples(buf.data(), uint32_t(got));
      av_sink->audio(buf.data(), uint32_t(got));
    }
    if (g_nds->NumFrames == frames_before) return;
    void* top = nullptr; void* bot = nullptr;
    if (g_nds->GPU.GetFramebuffers(&top, &bot)) av_sink->video((const uint32_t*)top, (const uint32_t*)bot);
  }

  void step() override {
    if (ph == SessionPhase::Ended || ph == SessionPhase::Crashed) return;
    app_poll_stick();
    if (kind == SessionKind::Replay && !replay_booted) {
      replay_boot();
      step_end = clk::now();
      return;
    }
    if (kind == SessionKind::Replay && !replay_stop_seen && !replay_rt::play_error().empty()) {
      // a later seed failed to load: the picture stays on the last frame (the bar says "Tekrar bitti"); the app is told
      replay_stop_seen = true;
      SessionEvent ev;
      ev.kind = SessionEventKind::Error;
      ev.phase = ph;
      ev.text = "replay: " + replay_rt::play_error();
      events.push_back(ev);
    }
    if (g_botseat && g_botseat_events) {   // [BOT-1] the computer seats / a newcomer's state changed: one event for app/
      const uint8_t com = g_botseat_com.load(std::memory_order_relaxed);
      const uint8_t fr = g_botseat_free.load(std::memory_order_relaxed);   // [GEC-1]
      const int ts = spect_rt::take_state(), ta = spect_rt::take_aid();
      if (com != bs_com_seen || fr != bs_free_seen || ts != bs_state_seen || ta != bs_aid_seen) {
        bs_com_seen = com;
        bs_free_seen = fr;
        bs_state_seen = ts;
        bs_aid_seen = ta;
        update_stats();
        SessionEvent ev;
        ev.kind = SessionEventKind::TakeOver;
        ev.phase = ph;
        ev.reason = ts;
        ev.text = "com=" + std::to_string(com) + " aid=" + std::to_string(ta) + " free=" + std::to_string(fr);
        events.push_back(ev);
      }
    }
    if (std::string why; spect_rt::take_end(&why)) {   // [SEY-8] the spectator's view ended (the card when it diverged)
      SessionEvent ev;
      ev.kind = SessionEventKind::SpectateEnd;
      ev.phase = ph;
      ev.text = why;
      events.push_back(ev);
    }
    const uint32_t frames_before = g_nds ? g_nds->NumFrames : 0u;   // [h265]
    if (!core_step(core, nullptr)) set_phase(SessionPhase::Ended);
    else {
      after_frame_checks();
      v22_after_frame();   // [v22-s1] OK marks, the leave guard's screen, the profile name
      hostgone_after_frame();   // [v3 T2]
      av_deliver(frames_before);   // [h265]
    }
#if BLT2_RENDERER_GL
    if (g_gl_tripped) renderer_stopped();
#endif
    step_end = clk::now();
  }
  void after_present() override {
    if (ph == SessionPhase::Ended || ph == SessionPhase::Crashed) return;
    if (av_sink) {   // [h265] the export runs unpaced and has no device: step() already drained the audio
      update_stats();
      return;
    }
    const double present_ms = step_end.time_since_epoch().count()
                                  ? std::chrono::duration<double, std::milli>(clk::now() - step_end).count() : 0.0;
    if (!core_after_present(core, present_ms)) set_phase(SessionPhase::Ended);
    if (g_quit) set_phase(SessionPhase::Ended);
    update_stats();
  }
  FrameView frame() const override {
    FrameView f;
#if BLT2_RENDERER_GL
    // [sw2d-s2] the GL renderer's output texture array, drawn by the host as it is (no readback)
    if (g_nds) {
      if (auto* gl = dynamic_cast<GLRenderer*>(&g_nds->GetRenderer())) {
        f.kind = FrameView::Kind::GlTextureArray;
        f.gl_texture = gl->GetOutputTexture();
        return f;
      }
    }
#endif
    void* top = nullptr; void* bot = nullptr;
    if (g_nds && g_nds->GPU.GetFramebuffers(&top, &bot)) {
      f.top = (const uint32_t*)top;
      f.bottom = (const uint32_t*)bot;
    }
    return f;
  }
  const SessionStats& stats() const override { return st; }
  SessionPhase phase() const override { return ph; }
  std::vector<SessionEvent> take_events() override { std::vector<SessionEvent> e; e.swap(events); return e; }
  bool handle_sdl_event(const SDL_Event& e) override { return g_nds ? app_handle_event(e) : false; }
  void set_input_blocked(bool b) override {
    g_ui_input_blocked = b;   // [3.5 RJ-KEYS] a returning player's keys follow the Tab menu, not the force below
    if (kind == SessionKind::Replay || spect_rt::active()) b = true;   // [v22-replay] the recorded sets carry every input; local keys never play
    g_input_blocked = b;
    party_set_input_blocked(b);
    if (g_nds) publish_input();
  }
  void set_paused(bool p) override {
    if (kind != SessionKind::Single && kind != SessionKind::Party) return;   // multiplayer never pauses
    if (p == core.paused) return;
    core.paused = p;
    if (p) blt2_save_flush_sync();   // [v3.1 SAVEWRITE] no step runs while paused, so no tick: the pending image goes now
    if (p) { if (g_audio) sdl_audio_pause(g_audio, true); }
    else g_state_loaded = true;   // resume: restart the audio queue with the short prebuffer (as a state load)
  }
  void set_sound_on(bool on) override { g_aq.mute = !on; }
  void set_volume(int percent) override { g_aq.gain_q15.store(volume_to_q15(percent), std::memory_order_relaxed); }   // task E
  void set_mix_volumes(int music_percent, int effects_percent) override {   // [3.5 SES-AYRI-1] applied before the next frame
    g_mix_music_q15.store(volume_to_q15(music_percent), std::memory_order_relaxed);
    g_mix_effects_q15.store(volume_to_q15(effects_percent), std::memory_order_relaxed);
  }
  // [v3 T2] ruling 69 F2: the lobby's host statue for this match (SessionConfig::hostmig room sessions only)
  void set_match_host_gone(bool gone) override {
    if (!hostmig || (kind != SessionKind::RoomHost && kind != SessionKind::RoomClient) || gone == hostgone.armed()) return;
    hostgone.arm(gone, v22_now());
    hostgone_sets = g_sets.consumed;
    std::fprintf(stderr, "[hostmig] match host gone: %s (scene 0x%02X, %llu sets consumed)\n", gone ? "yes" : "no",
                 g_nds ? unsigned(rok_u32(v22::kSceneCur)) : 0u, (unsigned long long)g_sets.consumed);
  }
  // [v22-s1] V21-OK from the RAM reads of every step (v22::OkTracker; contract at UiOkWait)
  bool read_ok_wait(UiOkWait& out) const override {
    out = g_ok.view(v22_now());
    if (out.active) out.countdown_s = g_rok.sm.countdown_s();   // [v3-t1] F1 (-1 unless armed)
    return out.active;
  }
  // [v3.1 KARNE] the Maç Karnesi (contract at UiKarne)
  bool read_karne(UiKarne& out) const override {
    out = g_karne.view();
    return out.show;
  }
  // [v22-s1] V22-BGUARD (contract at UiLeaveGuard)
  bool read_leave_guard(UiLeaveGuard& out) const override {
    out = UiLeaveGuard{};
    out.screen = g_guard.enabled && g_guard.screen;
    out.asking = g_guard.asking;
    out.host = g_guard.host;
    return out.asking;
  }
  void answer_leave_guard(bool leave) override { v22_answer(leave); }
  // [v3.1 BAHIS2] the devices' DS keys of this machine's players (contract at UiLocalKeys); a room match only. The Tab menu
  // blocks the devices (g_input_blocked), a key-scripted test run ignores them (g_test_input_only): those read as idle.
  bool read_local_keys(UiLocalKeys& out) const override {
    out = UiLocalKeys{};
    if (kind != SessionKind::RoomHost && kind != SessionKind::RoomClient) return false;
    out.n = std::max(1, party_local_players());
    if (!g_input_blocked && !g_test_input_only) {
      out.keys[0] = uint16_t((g_kb | g_pad | g_stick | party_p1_keys()) & 0x0FFF);
      for (int p = 2; p <= out.n && p <= kMaxPlayers; ++p) out.keys[size_t(p - 1)] = party_guest_keys(p);
    }
    return true;
  }
  const uint8_t* main_ram() const override { return g_nds ? g_nds->MainRAM : nullptr; }
  uint32_t main_ram_size() const override { return g_nds ? g_nds->MainRAMMask + 1u : 0u; }
  bool rom_known() const override { return core.rom_known; }
  std::string identity() const override { return core.id; }
  std::string identity_text() const override { return blt2id::canonical(); }
  bool jit() const override { return g_nds && g_nds->IsJITEnabled(); }
  const std::vector<uint64_t>& frame_hashes() const override { return core.frame_hashes; }
  std::string debug_command(const std::string& line) override {
    return g_nds ? handle(line) : std::string("{\"error\":\"no session\"}");
  }

  ~Session() override {
    xd::g_hub.end();   // [3.7 X-60HZ]
    if (g_core == &core) {
      core_finish(core);
      core_teardown(core);
      g_core = nullptr;
    }
    restore_env();
  }
};

}  // namespace

bool session_alive() { return g_core != nullptr; }

bool replay_playback_supported() {   // [v22-replay] layer C carries the replay hook (request R1; CMake BLT2_LAYERC_REPLAY)
#if BLT2_LAYERC_REPLAY
  return true;
#else
  return false;
#endif
}

void sdl_hints_before_init() {
  // the party pad hints (party.cpp kPadSdlHints), every mode: the app's UI and the game share one SDL now
  SDL_SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
  SDL_SetHint("SDL_JOYSTICK_MFI", "0");
  SDL_SetHint("SDL_JOYSTICK_IOKIT", "1");
  SDL_SetHint("SDL_JOYSTICK_HIDAPI", "1");
  // [PAD-NIN] report the face buttons BY POSITION for every pad (A = south, B = east, X = west, Y = north), as the Switch host
  // does (main_switch.cpp): with SDL's default "by label" a Nintendo pad (Switch Pro, Joy-Con) reports its east button, labelled A,
  // as SDL's "a", so the default layout (DS A = SDL "b" = the right button, menus confirm = the right button) would land on the
  // wrong key there. Not part of the shared party list: that one is frozen with the runner (kPadSdlHints).
  SDL_SetHint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0");
}

std::unique_ptr<EngineSession> EngineSession::create(const SessionConfig& cfg, std::string* error) {
  std::string scratch;
  std::string& err = error ? *error : scratch;
  if (g_core) { err = "an EngineSession is already running (one per process)"; return nullptr; }
  if (cfg.av_sink && cfg.kind != SessionKind::Replay && !(cfg.kind == SessionKind::Party && cfg.spectator)) { err = "an AvSink needs a replay session"; return nullptr; }   // [h265]
  auto s = std::make_unique<Session>();
  s->kind = cfg.kind;
  s->av_sink = cfg.av_sink;   // [h265]
  s->hostmig = cfg.hostmig && (cfg.kind == SessionKind::RoomHost || cfg.kind == SessionKind::RoomClient);   // [v3 T2]
  Options& o = s->core.o;
  o.rom = cfg.rom_path;
  o.save = cfg.save_path;
  o.require_known_rom = cfg.require_known_rom;   // [v3 app polish, V2-2]
  if (!cfg.player_name.empty()) o.player = cfg.player_name;
  o.identity_mac = cfg.identity_mac;
  o.instance = cfg.instance;
  o.port = cfg.debug_port;
  o.headless = true;   // app mode never creates the runner's own window
  o.frames = int(cfg.max_frames);
  const bool room = cfg.kind == SessionKind::RoomHost || cfg.kind == SessionKind::RoomClient;
  // every variable the session manages starts from "unset", then gets this session's value
  for (const char* const* k = kManagedEnv; *k; ++k) s->put_env(*k, nullptr);
  auto put = [&](const char* k, const std::string& v) { s->put_env(k, &v); };
  if (!cfg.keymap.empty()) put("NDS_KEYMAP", cfg.keymap);
  if (cfg.audio_mute) put("BLT2_AUDIO_MUTE", "1");
  if (!cfg.audio_device || cfg.av_sink) put("BLT2_AUDIO", "none");   // [h265] the export has no sound device
  // [BOT-1] the takeover rule (docs/v35/BOT-1.md): the switch for a player's session; a rebuild of a match (spectator,
  // returning station, newcomer, replay) always runs it (inert without the relay's mark), so it plays the match the same
  g_botseat = cfg.takeover || static_cast<bool>(cfg.spectator) || cfg.kind == SessionKind::Replay;
  g_botseat_events = cfg.takeover;
  g_botseat_com.store(0);
  g_botseat_free.store(0);   // [GEC-1]
  g_botseat_writes = 0;
  if (g_botseat_events) std::fprintf(stderr, "[botseat] on: computer seats may become human seats at a round start\n");
  EngineSel spect_engine = EngineSel::Auto;   // [SEY-8]
  switch (cfg.kind) {
    case SessionKind::Single:
      o.wm_backend = "lle";
      if (cfg.skip_intro) put("NDS_AUTO_BATTLE_ROLE", "menu");   // [3.5 KUCUK-4, ruling 255] to Select Mode under the fast-forward
      break;
    case SessionKind::Party: {
      int np = cfg.party_players;
      if (cfg.spectator) {   // [SEY-8] the spectator's rebuild: its party is the recorded room's, its engine the host's
        bool interp = false;
        std::string host;
        if (!spect_rt::prepare(cfg.spectator, cfg.take_seat ? spect_rt::kTakeAid : cfg.rejoin_aid, &np, &interp, &host, &err))
          return nullptr;   // [BOT-1] a newcomer for a computer seat
#ifdef JIT_ENABLED
        spect_engine = interp ? EngineSel::Interp : EngineSel::Jit;
#else   // [3.7 Q-IOS2] no JIT in this build (iOS): the interpreter rebuilds a JIT host's match too (one lockstep class, equal digests)
        spect_engine = EngineSel::Interp;
#endif
        o.save_readonly = true;   // nothing of a spectator session reaches the .sav
        if (!host.empty()) o.player = host;
      }
      if (np < 2 || np > 8) { spect_rt::reset(); err = "party needs 2..8 players"; return nullptr; }
      std::string pe;
      if (!party_option("--party", std::to_string(np), &pe)) { spect_rt::reset(); err = pe; return nullptr; }
      if (!cfg.input_config_path.empty()) {
        if (!party_option("--input-config", cfg.input_config_path, &pe)) { party_reset(); err = pe; return nullptr; }
        put("BLT2_INPUT_CONFIG", cfg.input_config_path);
      }
      if (cfg.auto_battle_walk) put("NDS_AUTO_BATTLE_ROLE", "host");
      break;
    }
    case SessionKind::Replay:   // [v22-replay] layer A net (dormant, an inert local peer) so that layer C runs in seq mode
      if (!cfg.replay_source) { err = "a replay session needs SessionConfig::replay_source"; return nullptr; }
      if (cfg.replay_source->input_stream()) {   // [REPLAY-SP] a single-player recording: a single-player console, no net
        o.wm_backend = "lle";
        break;
      }
      o.wm_backend = "net";
      put("NDS_WM_BACKEND", "net");
      put("NDS_WMNET_DS", "seq");
      break;
    case SessionKind::RoomHost:
    case SessionKind::RoomClient:
      o.wm_backend = "net";
      put("NDS_WM_BACKEND", "net");
      if (!cfg.relay_addr.empty()) put("NDS_WMNET_SERVER", cfg.relay_addr);
      if (!cfg.ticket.empty()) put("NDS_WMNET_TICKET", cfg.ticket);
      put("NDS_WMNET_SLOT", std::to_string(cfg.slot));
      if (cfg.room_party_players > 0) {   // [v22-party] V22_PARTY_NET.md 8b: this device's virtual players (pads P2..)
        std::string pe;
        if (!party_room_option(cfg.room_party_players, cfg.input_config_path, &pe)) { party_reset(); err = pe; return nullptr; }
      }
      put("NDS_WMNET_DS", "seq");
      put("NDS_WMNET_NAME", cfg.room_name_label.empty() ? o.player : cfg.room_name_label);
      if (cfg.auto_battle_walk)
        put("NDS_AUTO_BATTLE_ROLE", (cfg.role == "child" || cfg.kind == SessionKind::RoomClient) ? "client" : "host");
      break;
  }
  for (const auto& kv : cfg.extra_env) put(kv.first.c_str(), kv.second);
  // key bindings per session (main-session ruling for A1): NDS_KEYMAP is re-read at every create, so a Kontroller
  // rebind applies to the next match without restarting the app (wp2 read it once per process)
  sdl_keymap_reload();
  s->core.frame_hashes_wanted = cfg.frame_hashes;
  int rc = 0;
  if (cfg.engine == EngineChoice::Jit) o.engine = EngineSel::Jit;
  else if (cfg.engine == EngineChoice::Interp) o.engine = EngineSel::Interp;
  if (cfg.spectator && cfg.kind == SessionKind::Party) o.engine = spect_engine;   // [SEY-8] ruling 140 item 2: the host's engine
  xd::g_hub.begin(cfg, xd::mode_from_env());   // [3.7 X-60HZ] off unless BLT2_XD_LOCK is set; only Single and a local Party may
  g_xd_skew = 1.0;                             // a new console
  const bool replay = cfg.kind == SessionKind::Replay;
  const bool replay_stream = replay && cfg.replay_source->input_stream();   // [REPLAY-SP]
  if (replay_stream) replay_rt::play_prepare_single(cfg.replay_source);
  else if (replay) replay_rt::play_prepare(cfg.replay_source);   // [v22-replay] before layer A's configure (core_start)
  // [3.7 Y-X64TEKRAR] A replay on Auto runs the room's engine on every architecture, x86_64 too (PS4, Windows, Intel Mac).
  // The v22 x86_64 interpreter clamp (E13-1: the x64 JIT with the real BIOS hung in CompileBlock on a savestate resume) is
  // gone: core patches 0003/0004 fixed E13-1 (docs/E13_FIX_ADOPTION.md) and 3.6 boots FreeBIOS only (E-FREEBIOS, ruling
  // 283). BLT2_REPLAY_ENGINE=interp keeps the interpreter for replays (fallback / debug), on any architecture.
  if (replay && cfg.engine == EngineChoice::Auto) {
    const char* re = std::getenv("BLT2_REPLAY_ENGINE");
    if (re && !std::strcmp(re, "interp")) o.engine = EngineSel::Interp;
  }
  // a replay presents the class identity of a room (ruling 38: JIT on a lockstep-class member, else the interpreter)
  const bool replay_interp_forced = replay && o.engine == EngineSel::Interp && cfg.engine == EngineChoice::Auto;
  if (cfg.engine == EngineChoice::Auto && (room || replay) && !replay_interp_forced) rc = core_prepare_app_room_auto(s->core, &err);
  else {
    if (cfg.engine == EngineChoice::Auto && !replay_interp_forced) o.engine = EngineSel::Auto;
    rc = core_prepare(s->core, &err);
  }
  s->core.cli = false;
  g_core = &s->core;
  if (rc == 0) rc = core_start(s->core, &err);
  if (rc != 0) {
    std::fprintf(stderr, "[session] create failed: %s\n", err.c_str());
    xd::g_hub.end();
    spect_rt::reset();   // [SEY-8]
    // nothing of the half-built session may survive: same teardown as a destroy
    if (g_nds) core_finish(s->core);
    core_teardown(s->core);
    g_core = nullptr;
    s->restore_env();
    return nullptr;
  }
  s->base_ds_epoch = Session::json_field(WM_C(stats_json)(), "\"ds_epoch\":");
  if (replay) {
    // [v22-replay] nothing of a replay reaches the .sav; no profile-name write, no leave guard; the OK marks are read-only
    blt2_save_detach();
    v22_reset();
    g_ok_mode = v22::OkMode::Room;
    g_input_blocked = true;
    publish_input();
  } else if (spect_rt::active()) {
    // [SEY-8] a spectator's rebuild: its save is read-only and detached (nothing reaches the .sav), its own pad never plays;
    // the profile name in RAM is the recorded host's (o.player), as the host's own session wrote it (U3I-5): the host
    // seat's lobby-table entry 0 holds it. The leave guard is off (no input).
    v22_setup(s->core, false, true);
    g_guard.enabled = false;
    blt2_save_detach();
    g_input_blocked = true;
    publish_input();
  } else {
    v22_setup(s->core, room, cfg.kind == SessionKind::Party);   // [v22-s1] after the save is loaded, before the first frame
  }
  rok_configure(s->core, room);   // [v3-t1] F1: app rooms only (never Single, local Party or Replay)
  {
    // [v22-replay] recording (room and party matches), the test digest log
    const replay_rt::Env env{g_nds, s->core.rom_known};
    // [REPLAY-SIMID] the simulation identity first (the header is written at identity()); none for an unknown ROM
    if (cfg.replay_sink && s->core.rom_known) {
      const SimIds si = sim_ids_of(s->core.id, blt2id::canonical(), kYb2pRomSha1);
      cfg.replay_sink->sim_identity(si.sim_static, si.sim_class);
    }
    if (cfg.replay_sink && !spect_rt::active() && (room || cfg.kind == SessionKind::Party))   // [SEY-8] a spectator records nothing
      replay_rt::record_begin(cfg.replay_sink, env, BLT2_STATIC_IDENTITY, s->core.id, g_nds->IsJITEnabled());
    else if (cfg.replay_sink && cfg.kind == SessionKind::Single)   // [REPLAY-SP] the console's own input, frame by frame
      replay_rt::record_begin_single(cfg.replay_sink, env, BLT2_STATIC_IDENTITY, s->core.id, g_nds->IsJITEnabled());
    if (cfg.kind != SessionKind::Single && !replay) {   // [3.6 H-IZ-GUNLUK] the clean layer's NDS_WMNET_DS_TRACE (inert in old-layer builds); a playback never rewrites the live match's file
      std::string te;
      if (!replay_rt::trace_open(env, &te)) std::fprintf(stderr, "[replay] %s\n", te.c_str());
    }
    std::string dl = cfg.replay_digest_log;
    if (const char* d = std::getenv("BLT2_REPLAY_DIGEST"); d && *d) dl = d;
    if (!dl.empty()) {
      static int seq = 0;   // "{kind}" / "{seq}": a live run and its replay in one app write different files
      const char* kn = replay ? "replay" : spect_rt::active() ? "spectate" : (room ? "room" : (cfg.kind == SessionKind::Party ? "party" : "single"));
      for (size_t at; (at = dl.find("{kind}")) != std::string::npos;) dl.replace(at, 6, kn);
      for (size_t at; (at = dl.find("{seq}")) != std::string::npos;) dl.replace(at, 5, std::to_string(seq));
      ++seq;
      std::string de;
      if (!replay_rt::digest_open(dl, env, &de)) std::fprintf(stderr, "[replay] %s\n", de.c_str());
    }
    // [3.6 DURUM-UYGULAMA] SessionConfig::durum is the same switch as BLT2_DURUM=1 (either turns it on for this session)
    {
      const char* de = std::getenv("BLT2_DURUM");
      durum_rt::set_enabled(cfg.durum || cfg.round_points || (de && *de == '1'));
    }
    // [DURUM-CEKIRDEK] round-start state transfer (off unless BLT2_DURUM): live room members and Party only
    // [DURUM-YOLLAR] and the rebuild of a returning player / a newcomer for a seat whose link is a seed agent: it loads the
    // room host's J into its host-seat copy (spect_session.cpp holds the open for it); it captures nothing (not the host)
    const bool seed_rebuild = !replay && spect_rt::seed_session();
    // [3.7 P-ANLAR] the rebuild of a stored replay that takes the round starts' states: the host-seat console of the file, so the core
    // runs as the host that captures them
    g_round_points = !replay && spect_rt::active() && !seed_rebuild && cfg.round_points;
    if (!replay && ((!spect_rt::active() && (room || cfg.kind == SessionKind::Party)) || seed_rebuild || g_round_points)) {
      durum_rt::Begin db;
      db.live = true;
      db.host = !seed_rebuild && (g_round_points || cfg.kind == SessionKind::RoomHost || cfg.kind == SessionKind::Party);
      db.static_id = BLT2_STATIC_IDENTITY;
      db.class_id = s->core.id;
      db.game_sha1 = kYb2pRomSha1;
      Core* core = &s->core;
      db.set_engine = [core](bool jit) {   // the engine fallback after a load (design §2.5); between frames
        if (!g_nds) return;
        if (jit) {   // the session's JIT; a station that started on the interpreter: its options' JIT (tests, rule "flip")
          JITArgs j;
          j.MaxBlockSize = core->o.jit_max_block;
          j.LiteralOptimizations = core->o.jit_literal;
          j.BranchOptimizations = core->o.jit_branch;
          j.FastMemory = want_fastmem(core->o.jit_fastmem);
          g_nds->SetJITArgs(core->args.JIT ? core->args.JIT : std::optional<JITArgs>(j));
        } else {
          g_nds->SetJITArgs(std::nullopt);
        }
        std::fprintf(stderr, "[durum] engine now %s\n", g_nds->IsJITEnabled() ? "jit" : "interp");
      };
      db.before_load = [core] {   // design §3.6 item 5: the host's save never reaches this file; no profile-name write
        blt2_save_detach();
        g_namer.configure(v22::name_units(core->o.player), false);
        g_v22p.enabled = false;
        g_v22p.why_off = "a state was loaded";
      };
      // [3.6 DURUM-UYGULAMA] H-146: the Maç Karnesi travels in the J's app blob and comes back on a loading station
      db.karne_save = [] { return g_karne.save(); };
      db.karne_restore = [](const uint8_t* p, size_t n) { return g_karne.restore(p, n); };
      db.karne_fnv = [] { return g_karne.card_fnv(); };
      db.karne_serial = [] { return g_karne.serial(); };
      durum_rt::begin(env, db);
    }
  }
  std::fprintf(stderr, "[session] created: kind=%d engine=%s identity=%s rom_known=%d\n", int(cfg.kind),
               g_nds->IsJITEnabled() ? "jit" : "interp", s->core.id.c_str(), s->core.rom_known ? 1 : 0);
  return s;
}

bool probe_identity(IdentityProbe* out, std::string* error) {
  std::string scratch;
  std::string& err = error ? *error : scratch;
  if (!out) return false;
  *out = IdentityProbe{};
  out->static_id = BLT2_STATIC_IDENTITY;
#ifdef JIT_ENABLED
  out->jit_available = true;
#endif
  if (g_core) {   // a live session owns the installed identity: report it, change nothing
    out->id = g_core->id;
    out->text = blt2id::canonical();
    out->watch = watch_identity_of(out->text);   // [SEY-8]
    sim_ids_of(out->id, out->text, kYb2pRomSha1);   // [REPLAY-SIMID] remembered for sim_identity_for (the app's lists)
    out->room_jit = g_core->jit;
    return true;
  }
  Core c;
  if (core_prepare_app_room_auto(c, &err) != 0) return false;
  out->id = c.id;
  out->text = blt2id::canonical();
  out->watch = watch_identity_of(out->text);   // [SEY-8]
  sim_ids_of(out->id, out->text, kYb2pRomSha1);   // [REPLAY-SIMID] remembered for sim_identity_for (the app's lists)
  out->room_jit = c.jit;
  return true;
}

bool is_cli_invocation(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--cli" || is_runner_flag(a)) return true;
  }
  return false;
}

int cli_main(int argc, char** argv) {
  // "--cli" is the explicit marker; the rest is blt2_runner's command line, unchanged
  std::vector<char*> av;
  for (int i = 0; i < argc; ++i)
    if (i == 0 || std::strcmp(argv[i], "--cli") != 0) av.push_back(argv[i]);
  argc = int(av.size());
  argv = av.data();
#ifndef _WIN32
  signal(SIGPIPE, SIG_IGN);
#endif
  signal(SIGTERM, on_term_signal);
  signal(SIGINT, on_term_signal);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  static Core c;   // lives until _Exit
  c.cli = true;
  Options& o = c.o;
  if (!parse(argc, argv, o)) {
    std::fprintf(stderr, "usage: blt2 [--cli] --rom ROM [--save-path SAV] [--save-readonly] [--instance-index N] "
                         "[--player-name NAME] [--identity-mac MAC] [--port DEBUGPORT] [--engine interp|jit|auto] "
                         "[--headless] [--fullscreen off|borderless|exclusive] [--frames N] [--print-identity] "
                         "[--party 2..8 [--input-config FILE] [--party-script FILE]]\n");
    return 2;
  }
  std::string err;
  if (int rc = core_prepare(c, &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return rc; }
  if (o.print_identity) {
    // relay build hash = first 8 bytes, byte 7 XOR the layer-C salt
    // (wm_hle.cpp; seq = 0x5C is the default with the H1 seam, native = 0)
    const std::string& id = c.id;
    char seq[17], nat[17];
    std::snprintf(nat, sizeof nat, "%s", id.substr(0, 16).c_str());
    std::snprintf(seq, sizeof seq, "%s%02x", id.substr(0, 14).c_str(),
                  unsigned(std::strtoul(id.substr(14, 2).c_str(), nullptr, 16) ^ 0x5Cu));
#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
    // the clean layers (BLT2_WM_LAYER=clean): their own salt for byte 7, so an old and a
    // clean station never share a build hash; the canonical text above carries wm=clean
    char cln[17];
    std::snprintf(cln, sizeof cln, "%s%02x", id.substr(0, 14).c_str(),
                  unsigned(std::strtoul(id.substr(14, 2).c_str(), nullptr, 16) ^ blt2_clean::kBuildHashSalt));
    std::printf("%sidentity=%s\nbuild_hash_clean=%s\n", blt2id::canonical().c_str(), id.c_str(), cln);
    (void)seq; (void)nat;
    // party mode only as far as the clean layers have it (the skeleton refuses it: party=0, party_max=0)
    std::printf("party=%d\nparty_max=%d\ninput_schema=blt2-input/1\n", blt2_clean::kPartyMax > 0 ? 1 : 0,
                blt2_clean::kPartyMax);
#else
    std::printf("%sidentity=%s\nbuild_hash_seq=%s\nbuild_hash_native=%s\n",
                blt2id::canonical().c_str(), id.c_str(), seq, nat);
    // Y1: this runner has party mode (the launcher reads it, WP4_Y1.md §4)
    std::printf("party=1\nparty_max=8\ninput_schema=blt2-input/1\n");
#endif
    // U3 A1: the app20 static identity scope (option R / F) and file count
    std::printf("app=blt2-app20\nidentity_scope=%s\n", BLT2_IDENTITY_SCOPE);
    {   // [REPLAY-SIMID] the simulation identity recordings carry (docs/v35/REPLAY-SIMID.md); build facts, not the room identity
      const blt2::session::SimIds si = blt2::session::sim_ids_of(id, blt2id::canonical(), kYb2pRomSha1);
      std::printf("sim_static=%s\nsim=%s\nsim_watch=%s\n", si.sim_static.empty() ? "-" : si.sim_static.c_str(),
                  si.sim_class.empty() ? "-" : si.sim_class.c_str(), si.sim_watch.empty() ? "-" : si.sim_watch.c_str());
    }
    return 0;
  }
  g_core = &c;
  if (int rc = core_start(c, &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return rc; }
  while (!g_quit) {
    if (!core_step(c, cli_poll)) break;
    double present_ms = 0.0;
    if (g_pres) {
      const clk::time_point tp = clk::now();
      void* top = nullptr; void* bot = nullptr;
      if (g_nds->GPU.GetFramebuffers(&top, &bot))
        sdl_present_frame(g_pres, (const uint32_t*)top, (const uint32_t*)bot);
      present_ms = std::chrono::duration<double, std::milli>(clk::now() - tp).count();
    }
    if (!core_after_present(c, present_ms)) break;
  }
  core_finish(c);
  sdl_present_destroy(g_pres);
  SDL_Quit();
  // answer what is queued, then leave without static destructors: a debug
  // client thread still waiting on its reply must not see a broken promise
  // (std::terminate) while the process exits
  process_commands();
  std::fflush(nullptr);
  std::_Exit(0);
}

// [3.6 TURBO-BOMBA, TURBO-AYAR] the turbo in force (bturbo_before_frame reads it before every frame)
void bomb_turbo_allow(int half) { g_bt_half.store(half >= 1 && half <= 4 ? half : 0, std::memory_order_relaxed); }

}  // namespace blt2::session
