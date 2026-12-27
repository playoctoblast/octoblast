// app20/session copy of wp2/src/net_identity.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// net_identity.h -- the 2.0 network identity v3 (E6-1 fix;
// blt2-2.0/docs/E12_IDENTITY.md).
//
// The relay admits only room members whose 8-byte build hash and ROM SHA-1
// are equal (REJECT 4 = BUILD_MISMATCH). Layer A (wm_hle.cpp, byte-identical
// to 1.0) takes the build hash from the first 8 bytes of NDS_WM_NET_IDENTITY
// (byte 7 XOR the layer-C mode salt). In 2.0 that macro is the runtime
// identity below (e6/src/wm_net_identity.h), the SHA-256 of a canonical text:
//
//   static     SHA-256 of the 2.0 sources (network layers, adapter,
//              frontend, shims, core patch series, CMake) + the pinned
//              melonDS commit + the engine policy (e6/cmake/blt2_identity.cmake)
//   engine     interp | jit-a64 | jit-x64 (strict policy), or the lockstep
//              class token for configurations listed in kLockstepClass
//   jit        effective MaxBlockSize, LiteralOptimizations,
//              BranchOptimizations, FastMemory ("-" for the interpreter)
//   renderer, audio_interp, console, boot, rtc, mp   guest-visible pins
//   bios9, bios7, firmware   SHA-256 of the loaded images; the firmware with
//              its per-player fields masked (ruling 20: one shared file,
//              player name etc. from the launcher)
//
// Every input is fixed before the console exists, and the frontend checks
// the constructed console against it (fail closed).
#pragma once
#include <array>
#include <cstdint>
#include <string>

namespace melonDS { class Firmware; }

namespace blt2id {

enum class EngineKind : uint8_t { Interp, JitA64, JitX64 };

// effective values (after the core's clamp / platform support)
struct JitSettings {
    unsigned max_block = 32;
    bool literal = true;
    bool branch = true;
    bool fastmem = false;
    bool operator==(const JitSettings&) const = default;
};

struct GuestConfig {
    EngineKind engine = EngineKind::Interp;
    JitSettings jit;                       // ignored for the interpreter
    std::string renderer = "soft";         // GL/compute write display capture into VRAM
    std::string audio_interp = "none";     // SPU capture feeds ARM7 RAM
    std::string console = "ds";
    std::string boot = "direct";
    std::string rtc = "2026-01-01T12:00:00";
    std::string mp = "null";               // MP/Net interface stubbed (layer A owns WM)
    std::array<uint8_t, 32> bios9{}, bios7{}, firmware{};
    std::string bios_source = "freebios";  // log only (the hashes carry the content)
    std::string firmware_source = "generated";
};

enum class EnginePolicy : uint8_t { Strict, LockstepClass };

EnginePolicy engine_policy();
const char* policy_name();
const char* engine_token(EngineKind e);
// the JIT kind this build compiles (A64 on arm64, x64 on x86_64)
EngineKind host_jit_kind();

std::array<uint8_t, 32> sha256(const void* data, size_t len);
std::string hex(const uint8_t* p, size_t n);
// SHA-256 of the firmware image with the per-player fields zeroed: MAC and
// the Wi-Fi config CRC that covers it, both user-data copies' nickname,
// message, favourite colour, birthday and CRC, and the Wi-Fi access points.
std::array<uint8_t, 32> firmware_code_hash(const melonDS::Firmware& fw);

// canonical text that is hashed (also logged)
std::string canonical_text(const GuestConfig& c);
// computes and installs the identity layer A reads; returns the 64-hex id
const std::string& install(const GuestConfig& c);
bool installed();
const std::string& canonical();  // text of the installed identity

}  // namespace blt2id

// NDS_WM_NET_IDENTITY in 2.0 (e6/src/wm_net_identity.h); aborts if called
// before install(), so a station can never present a partial identity
const char* blt2_net_identity();
