// app20/session copy of wp2/src/net_identity.cpp (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// net_identity.cpp -- the 2.0 network identity v3 (see net_identity.h and
// blt2-2.0/docs/E12_IDENTITY.md).
#include "net_identity.h"

#include "blt2_static_identity.h"   // generated: e6/cmake/blt2_identity.cmake
#include "wm_net_crypto.h"

#include "SPI_Firmware.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

namespace blt2id {

// ═══ ENGINE IDENTITY POLICY: the one switch ════════════════════════════════
//
// BLT2_ENGINE_POLICY (CMake cache variable in e6/CMakeLists.txt, default
// "strict") selects how the engine enters the identity:
//
//   strict    (default until E7 passes) every engine is its own class:
//             "interp" (one class on every host: E3 showed the interpreter
//             bit-identical arm64 = x86_64), "jit-a64", "jit-x64" (D1-D4:
//             the two JITs count cycles differently), and a JIT station's
//             effective settings are part of its class. Interpreter and JIT
//             stations, or JITs with different settings, are refused.
//   lockstep  the configurations listed in kLockstepClass below share one
//             token (kLockstepClassName), so they can meet in one room. A
//             configuration that is not listed keeps its strict token (fail
//             closed). Does not compile while a row is still marked
//             "pending" (static_assert below), so the switch cannot be
//             flipped before E7 has proven every listed row.
//   lockstep-test  as lockstep, but pending rows are admitted: TEST builds
//             only (the E11 "test-only override", the E12 demonstration).
//             Its policy name differs, so it never meets a release build.
//
// The policy name is also hashed into the STATIC identity, so builds with
// different policies never share a room even for the same engine.
// Relaxing after E7: keep exactly the rows E7 proved tick-equivalent (engine
// + effective JIT settings), replace "pending" in their evidence by the E7
// run, set BLT2_ENGINE_POLICY=lockstep, rebuild every platform. Nothing else
// changes.
// ═══════════════════════════════════════════════════════════════════════════

#if defined(BLT2_ENGINE_POLICY_LOCKSTEP) && BLT2_ENGINE_POLICY_LOCKSTEP
constexpr EnginePolicy kEnginePolicy = EnginePolicy::LockstepClass;
#else
constexpr EnginePolicy kEnginePolicy = EnginePolicy::Strict;
#endif
#if defined(BLT2_ENGINE_POLICY_TEST) && BLT2_ENGINE_POLICY_TEST
constexpr bool kAdmitPending = true;
#else
constexpr bool kAdmitPending = false;
#endif

constexpr const char* kLockstepClassName = "lockstep-1";

struct ClassMember {
    EngineKind engine;
    JitSettings jit;       // ignored for the interpreter
    const char* evidence;  // the experiment that admits it ("pending" = not yet)
};

// Members = the configurations E7 + WP0 proved game-tick identical (melonDS
// JITArgs defaults with the effective FastMemory of each platform):
// docs/E7_SET_REPLAY.md (5 streams, 305,638 ticks, 2 and 4 stations) and
// docs/WP0_E7_CLOSEOUT.md (rec8: 8 stations, real play on all 8). Same seed,
// same set stream, six setups (interp arm64/x86_64, A64 JIT, x64 JIT and the
// D-patched JITs): RNG word, match tick, own record and WLWork digest equal on
// every tick in all 15 pairs. x86_64 ran under Windows-on-ARM x64 emulation.
// Rows that are not proven stay out (fail closed: their strict token is kept).
// Phase 5a (INTEG, PLAN §8.1 ruling 33): {JitX64, {32, true, true, false}}
// (macOS x64 JIT, fastmem off, the 2015 Air) is now a member: its own rec8
// replay on the Air (native i5-5350U, macOS 12.7.6, core 906e9eb + 0001 +
// 0002, unthreaded soft 3D; docs/evidence/air1/fm0/, docs/coord/AIR.md
// FM0_VERDICT=identical) gave game=00d8d011a3f6b474 over 89,515 ticks, equal
// to all six WP0 columns; its timing digests (ts, m) equal win_jit (fm1).
// The x64jit mmap patch is patches/0002 (WP4); the x86_64 macOS slice keeps
// unthreaded 3D (ruling 30).
// The Switch row is added only after its own E7 replay (E10, ruling 31).
// Policy: TEST builds use -DBLT2_ENGINE_POLICY=lockstep (ruling 31, WP4; the
// wp2/CMakeLists.txt default); "strict" stays available for comparisons.
constexpr ClassMember kLockstepClass[] = {
    {EngineKind::Interp, {},
     "E3 (interp arm64 = x86_64, 20,000 frames) + E7 (305,638 ticks) + WP0 rec8 (8 stations): "
     "game-tick identical, arm64 and x86_64 (x86_64 emulated on Windows-on-ARM)"},
    {EngineKind::JitA64, {32, true, true, false},
     "E7 + WP0 rec8 on the M1 (A64 JIT defaults, fastmem off on Apple): game-tick identical "
     "to interp; the Switch build must repeat the replay (E10)"},
    {EngineKind::JitX64, {32, true, true, true},
     "E7 + WP0 rec8 in the Windows 11 VM (x64 JIT defaults, fastmem on: VirtualAlloc2 "
     "present, WP0 fm_probe): game-tick identical to interp; native Intel/AMD still due"},
    {EngineKind::JitX64, {32, true, true, false},
     "Air rec8 replay (2015 Air, native Intel, macOS x64 JIT with core patch 0002, fastmem off, "
     "unthreaded 3D; docs/evidence/air1/fm0): 89,515 ticks game-tick identical to all six WP0 "
     "columns, timing digests equal to the Windows x64 JIT (phase 5a, ruling 33)"},
};

constexpr bool row_pending(const ClassMember& m) {
    return std::string_view(m.evidence).find("pending") != std::string_view::npos;
}
constexpr bool any_pending() {
    for (const auto& m : kLockstepClass)
        if (row_pending(m)) return true;
    return false;
}
static_assert(kEnginePolicy == EnginePolicy::Strict || kAdmitPending || !any_pending(),
              "BLT2_ENGINE_POLICY=lockstep while kLockstepClass still has rows marked 'pending': "
              "keep only rows E7 proved (or use lockstep-test for a TEST build)");

EnginePolicy engine_policy() { return kEnginePolicy; }
const char* policy_name() {
    if (kEnginePolicy == EnginePolicy::Strict) return "strict";
    return kAdmitPending ? "lockstep-test" : "lockstep";
}

static_assert(sizeof(BLT2_ENGINE_POLICY_NAME) > 1, "generated header without policy");

const char* engine_token(EngineKind e) {
    switch (e) {
    case EngineKind::Interp: return "interp";
    case EngineKind::JitA64: return "jit-a64";
    case EngineKind::JitX64: return "jit-x64";
    }
    return "?";
}

EngineKind host_jit_kind() {
#if defined(__aarch64__) || defined(_M_ARM64)
    return EngineKind::JitA64;
#elif defined(__x86_64__) || defined(_M_X64)
    return EngineKind::JitX64;
#else
#error "unknown JIT architecture"
#endif
}

std::array<uint8_t, 32> sha256(const void* data, size_t len) {
    std::array<uint8_t, 32> out{};
    wmnet::sha256(data, len, out.data());
    return out;
}

std::string hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (size_t i = 0; i < n; ++i) {
        s.push_back(d[p[i] >> 4]);
        s.push_back(d[p[i] & 15]);
    }
    return s;
}

std::array<uint8_t, 32> firmware_code_hash(const melonDS::Firmware& fw) {
    std::vector<uint8_t> b(fw.Buffer(), fw.Buffer() + fw.Length());
    auto zero = [&](size_t off, size_t n) {
        if (off < b.size()) std::memset(b.data() + off, 0, std::min(n, b.size() - off));
    };
    const auto& hdr = fw.GetHeader();
    const auto* base = reinterpret_cast<const uint8_t*>(&hdr);
    // per instance: the MAC and the Wi-Fi config CRC (0x2A) that covers it
    zero(size_t(reinterpret_cast<const uint8_t*>(&hdr.MacAddr) - base), sizeof(hdr.MacAddr));
    zero(size_t(reinterpret_cast<const uint8_t*>(&hdr.WifiConfigChecksum) - base),
         sizeof(hdr.WifiConfigChecksum));
    // per player, both user-data copies (the launcher sets them)
    const size_t ud_off = fw.GetUserDataOffset();
    const auto& uds = fw.GetUserData();
    for (size_t c = 0; c < 2; ++c) {
        const auto& ud = uds[c];
        const auto* u0 = reinterpret_cast<const uint8_t*>(&ud);
        const size_t o = ud_off + c * sizeof(ud);
        auto field = [&](const void* f, size_t n) {
            zero(o + size_t(reinterpret_cast<const uint8_t*>(f) - u0), n);
        };
        field(&ud.FavoriteColor, sizeof(ud.FavoriteColor));
        field(&ud.BirthdayMonth, sizeof(ud.BirthdayMonth));
        field(&ud.BirthdayDay, sizeof(ud.BirthdayDay));
        field(&ud.Nickname, sizeof(ud.Nickname));
        field(&ud.NameLength, sizeof(ud.NameLength));
        field(&ud.Message, sizeof(ud.Message));
        field(&ud.MessageLength, sizeof(ud.MessageLength));
        field(&ud.Checksum, sizeof(ud.Checksum));
    }
    // user-entered Wi-Fi (WFC) access points, 3 x 256 bytes + reserved
    zero(fw.GetWifiAccessPointOffset(), 0x400);
    return sha256(b.data(), b.size());
}

namespace {

std::string g_id, g_text;

bool class_member(const GuestConfig& c) {
    for (const auto& m : kLockstepClass) {
        if (m.engine != c.engine) continue;
        if (row_pending(m) && !kAdmitPending) continue;
        if (c.engine == EngineKind::Interp || m.jit == c.jit) return true;
    }
    return false;
}

}  // namespace

std::string canonical_text(const GuestConfig& c) {
    std::string t = "blt2-2.0 network identity v3\n";
    t += std::string("static=") + BLT2_STATIC_IDENTITY + "\n";
    t += std::string("policy=") + policy_name() + "\n";
    if (kEnginePolicy == EnginePolicy::LockstepClass && class_member(c)) {
        t += std::string("engine=class:") + kLockstepClassName + "\n";
        t += "jit=class\n";
    } else {
        t += std::string("engine=") + engine_token(c.engine) + "\n";
        if (c.engine == EngineKind::Interp) {
            t += "jit=-\n";
        } else {
            char buf[96];
            std::snprintf(buf, sizeof buf, "jit=mbs%u,lit%d,br%d,fm%d\n", c.jit.max_block,
                          c.jit.literal ? 1 : 0, c.jit.branch ? 1 : 0, c.jit.fastmem ? 1 : 0);
            t += buf;
        }
    }
    t += "renderer=" + c.renderer + "\n";
    t += "audio_interp=" + c.audio_interp + "\n";
    t += "console=" + c.console + "\n";
    t += "boot=" + c.boot + "\n";
    t += "rtc=" + c.rtc + "\n";
    t += "mp=" + c.mp + "\n";
#if defined(BLT2_WM_LAYER_CLEAN) && BLT2_WM_LAYER_CLEAN
    t += "wm=clean\n";   // BLT2_WM_LAYER=clean; an old build's text has no wm= line
#endif
    t += "bios9=" + hex(c.bios9.data(), 32) + "\n";
    t += "bios7=" + hex(c.bios7.data(), 32) + "\n";
    t += "firmware=" + hex(c.firmware.data(), 32) + "\n";
    return t;
}

const std::string& install(const GuestConfig& c) {
    if (std::strcmp(BLT2_ENGINE_POLICY_NAME, policy_name()) != 0) {
        std::fprintf(stderr, "[identity] policy mismatch: header %s, code %s\n",
                     BLT2_ENGINE_POLICY_NAME, policy_name());
        std::abort();
    }
    g_text = canonical_text(c);
    const auto h = sha256(g_text.data(), g_text.size());
    g_id = hex(h.data(), h.size());
    return g_id;
}

bool installed() { return !g_id.empty(); }
const std::string& canonical() { return g_text; }

}  // namespace blt2id

const char* blt2_net_identity() {
    if (!blt2id::installed()) {
        std::fprintf(stderr, "[identity] network identity requested before it was installed\n");
        std::abort();
    }
    return blt2id::g_id.c_str();
}
