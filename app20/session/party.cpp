// app20/session copy of wp2/src/party.cpp (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1" and the
// V22 online-party room mode marked "V22": docs/V22_PARTY_NET.md §8b).
// party.cpp -- Y1 party mode (see party.h and blt2-2.0/docs/WP4_Y1.md).
//
// Three parts:
//   1. options, the input config (JSON) and the scripted input file;
//   2. per-player input from SDL (keyboard bindings, up to 8 game
//      controllers in connection order, left stick and triggers);
//   3. PartyPeer, a wmnet::LocalPeer that plays the relay plus up to 7
//      virtual children for layer A (MP rounds,
//      association) and layer C (the DataSharing sequencer).
//
// Virtual child, per association (what a card-owning DS child does at the
// WM boundary; goldens e/e2m3 inst 1):
//   lobby (MB parent, port 1): 8 zero bytes until the first "send your
//   request" (type 1), then request pieces 7/1..4,0 (game id,
//   player info {colour, number, name}, version, file id) cyclically,
//   type 8 after DL_FILEINFO (3), type 10 after the first DATA block (4),
//   type 11 once after BOOTREQ (5), then it leaves (DISASSOC, reason 3);
//   match (tgid+1): associates while the host's MP runs, SSID user data
//   {token 0 x12, 2, 0, 0 (token invalid), 0...}, answers port-14 "begin"
//   (type 0, value 1) with 00 00 03 00 01 00 00 00 once, otherwise empty
//   replies; DataSharing (port 15) through layer C: input i of the host
//   lands in set L + i together with one record per virtual child built
//   from the host's record i: TP {0, 0, 0, 3} (released, like an idle DS),
//   keys = that player's raw bits (mask 0x2FFF), flag 0x09 | host bits 1-2,
//   the host's RNG word, the host's message when its bit 1 is set.
#include "party.h"

#include "sdl_io.h"
#include "wm_net.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr int kMaxPlayers = 8;
constexpr uint16_t kKeyMask = 0x2FFF;   // PAD_Read's mask (REPOS_REVIEW item 7)
constexpr uint32_t kDsLag = 2;          // L: native DataSharing lag (dsseq L_MIN)

uint64_t mono_us() {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(uint8_t(x));
    v.push_back(uint8_t(x >> 8));
}

// ── a small JSON reader (config file, debug commands) ────────────────────
struct JVal {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<JVal> a;
    std::vector<std::pair<std::string, JVal>> o;
    const JVal* get(const char* k) const {
        if (t != Obj) return nullptr;
        for (const auto& kv : o)
            if (kv.first == k) return &kv.second;
        return nullptr;
    }
};
struct JParser {
    const char* p;
    const char* e;
    std::string err;
    void ws() {
        while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool fail(const char* m) {
        if (err.empty()) err = m;
        return false;
    }
    static void utf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) out += char(cp);
        else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F));
            out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(uint32_t* v) {
        if (e - p < 4) return fail("short \\u escape");
        uint32_t x = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = *p++;
            x <<= 4;
            if (c >= '0' && c <= '9') x |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') x |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') x |= uint32_t(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        *v = x;
        return true;
    }
    bool str(std::string& out) {
        if (p >= e || *p != '"') return fail("expected string");
        ++p;
        while (p < e && *p != '"') {
            if (*p == '\\') {
                ++p;
                if (p >= e) return fail("bad escape");
                const char c = *p++;
                switch (c) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!hex4(&cp)) return false;
                        if (cp >= 0xD800 && cp < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                            p += 2;
                            uint32_t lo = 0;
                            if (!hex4(&lo)) return false;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                        utf8(out, cp);
                        break;
                    }
                    default: return fail("bad escape");
                }
            } else {
                out += *p++;
            }
        }
        if (p >= e) return fail("unterminated string");
        ++p;
        return true;
    }
    bool val(JVal& v, int depth = 0) {
        if (depth > 32) return fail("nested too deep");
        ws();
        if (p >= e) return fail("unexpected end");
        if (*p == '{') {
            v.t = JVal::Obj;
            ++p;
            ws();
            if (p < e && *p == '}') { ++p; return true; }
            for (;;) {
                ws();
                std::string k;
                if (!str(k)) return false;
                ws();
                if (p >= e || *p != ':') return fail("expected ':'");
                ++p;
                JVal x;
                if (!val(x, depth + 1)) return false;
                v.o.emplace_back(std::move(k), std::move(x));
                ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == '}') { ++p; return true; }
                return fail("expected ',' or '}'");
            }
        }
        if (*p == '[') {
            v.t = JVal::Arr;
            ++p;
            ws();
            if (p < e && *p == ']') { ++p; return true; }
            for (;;) {
                JVal x;
                if (!val(x, depth + 1)) return false;
                v.a.push_back(std::move(x));
                ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == ']') { ++p; return true; }
                return fail("expected ',' or ']'");
            }
        }
        if (*p == '"') {
            v.t = JVal::Str;
            return str(v.s);
        }
        if (e - p >= 4 && !std::strncmp(p, "true", 4)) { v.t = JVal::Bool; v.b = true; p += 4; return true; }
        if (e - p >= 5 && !std::strncmp(p, "false", 5)) { v.t = JVal::Bool; v.b = false; p += 5; return true; }
        if (e - p >= 4 && !std::strncmp(p, "null", 4)) { v.t = JVal::Null; p += 4; return true; }
        char* end = nullptr;
        const std::string tmp(p, size_t(std::min<ptrdiff_t>(e - p, 64)));
        const double d = std::strtod(tmp.c_str(), &end);
        if (end == tmp.c_str()) return fail("unexpected character");
        v.t = JVal::Num;
        v.n = d;
        p += end - tmp.c_str();
        return true;
    }
};
bool json_parse(const std::string& text, JVal* out, std::string* err) {
    JParser jp{text.data(), text.data() + text.size(), {}};
    if (!jp.val(*out)) {
        if (err) *err = jp.err + " at byte " + std::to_string(jp.p - text.data());
        return false;
    }
    jp.ws();
    if (jp.p != jp.e) {
        if (err) *err = "trailing data at byte " + std::to_string(jp.p - text.data());
        return false;
    }
    return true;
}

// UTF-8 -> UTF-16 (BMP; others become '?'), at most `max` units
std::u16string utf16(const std::string& s, size_t max) {
    std::u16string out;
    for (size_t i = 0; i < s.size() && out.size() < max;) {
        const uint8_t c = uint8_t(s[i]);
        uint32_t cp = '?';
        size_t n = 1;
        if (c < 0x80) cp = c;
        else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F); n = 2; }
        else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) | ((uint8_t(s[i + 1]) & 0x3F) << 6) | (uint8_t(s[i + 2]) & 0x3F);
            n = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) { cp = '?'; n = 4; }
        out.push_back(char16_t(cp > 0xFFFF ? '?' : cp));
        i += n;
    }
    return out;
}

// ── DS buttons ───────────────────────────────────────────────────────────
struct BtnName {
    const char* name;
    uint16_t bit;
};
constexpr BtnName kButtons[] = {
    {"A", 1u << 0},     {"B", 1u << 1},    {"SELECT", 1u << 2}, {"START", 1u << 3},
    {"RIGHT", 1u << 4}, {"LEFT", 1u << 5}, {"UP", 1u << 6},     {"DOWN", 1u << 7},
    {"R", 1u << 8},     {"L", 1u << 9},    {"X", 1u << 10},     {"Y", 1u << 11},
};
uint16_t button_bit(const std::string& n) {
    std::string u;
    for (char c : n) u += char(c >= 'a' && c <= 'z' ? c - 32 : c);
    for (const auto& b : kButtons)
        if (u == b.name) return b.bit;
    return 0;
}
// "A+RIGHT", "-", "0x0011" or a decimal number
bool parse_mask(const std::string& t, uint16_t* out) {
    if (t == "-" || t.empty()) { *out = 0; return true; }
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
        char* end = nullptr;
        const unsigned long v = std::strtoul(t.c_str() + 2, &end, 16);
        if (!end || *end) return false;
        *out = uint16_t(v & kKeyMask);
        return true;
    }
    if (std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        *out = uint16_t(std::strtoul(t.c_str(), nullptr, 10) & kKeyMask);
        return true;
    }
    uint16_t m = 0;
    size_t pos = 0;
    while (pos <= t.size()) {
        size_t q = t.find('+', pos);
        if (q == std::string::npos) q = t.size();
        const uint16_t b = button_bit(t.substr(pos, q - pos));
        if (!b) return false;
        m |= b;
        pos = q + 1;
    }
    *out = m;
    return true;
}

// ── configuration ────────────────────────────────────────────────────────
enum class Move : uint8_t { Both, Dpad, Stick };
struct PlayerCfg {
    std::string name_utf8;
    std::u16string name;
    uint8_t color = 0;
    bool kb_default = false;   // the frontend's map (sdl_key_bit, NDS_KEYMAP): P1's default
    std::vector<std::pair<SDL_Scancode, uint16_t>> kb;
    bool has_pad = true;       // false: "pad": null
    // which pad (blt2-input "pad.match"); all empty = the next free pad in
    // connection order
    std::string m_path, m_guid, m_name;
    int m_index = -1;
    bool pad_default_map = true;
    std::vector<std::pair<SDL_GameControllerButton, uint16_t>> pad_buttons;
    uint16_t trig_left = 0, trig_right = 0;   // DS bits on the analog triggers
    Move move = Move::Both;    // dpad + left stick (hysteresis 0.5 / 0.35)
    int pad_slot = -1;         // assigned pad (index into g_pads), -1 none
    bool pad_fallback = false; // INTEG (U2-1): pad_slot came from the fallback, not from the match
};

struct ScriptEv {
    uint64_t tick;
    uint16_t mask;
};

struct Options {
    int players = 0;
    std::string config, script;
    bool cli_players = false, cli_config = false, cli_script = false;
    // V22: a lobby room session whose launch carries this device's virtual players (players = 1 + nv): pads and keys
    // as in Y1, but no in-process peer -- the relay plays the virtual children, wmnet sends their keys
    bool room = false;
};
Options g_opt;
std::array<PlayerCfg, kMaxPlayers + 1> g_cfg;   // 1..8
std::array<std::vector<ScriptEv>, kMaxPlayers + 1> g_script;
uint64_t g_script_loop = 0;
uint64_t g_script_lines = 0;

// ── input state ──────────────────────────────────────────────────────────
struct Pad {
    SDL_GameController* c = nullptr;
    SDL_JoystickID id = -1;
    std::string name, path, guid;
};
std::vector<Pad> g_pads;   // slot = connection order; a freed slot is reused first
// INTEG (U2-1): the pads present at startup are all open (party_open_controllers
// done); only then may a player whose match fails take a free pad (fallback),
// so a pad enumerated later in the same startup is never taken from its match
bool g_pads_ready = false;
std::array<uint16_t, kMaxPlayers + 1> g_kb{}, g_padm{}, g_stick{}, g_trig{}, g_dbg{};
uint64_t g_frame = 0;
uint64_t g_events_taken = 0;
// V22 room mode: the keys the wmnet callback handed out (diagnostics: debug "party")
struct RoomKeys {
    uint64_t calls = 0, last_index = 0;
    std::array<uint16_t, kMaxPlayers + 1> last{};
    std::array<uint64_t, kMaxPlayers + 1> pressed_inputs{};   // inputs with any key of that player held
};
RoomKeys g_room_keys;

uint16_t script_mask(int player, uint64_t tick) {
    const auto& v = g_script[size_t(player)];
    if (v.empty()) return 0;
    const uint64_t t = g_script_loop ? tick % g_script_loop : tick;
    auto it = std::upper_bound(v.begin(), v.end(), t, [](uint64_t x, const ScriptEv& e) { return x < e.tick; });
    if (it == v.begin()) return 0;
    return (it - 1)->mask;
}
bool g_input_blocked = false;   // U3 A1: Tab menu open
bool g_devices_ignored = false;   // [v22-polish-1] BLT2_KEY_SCRIPT test run: no device reaches the game
// local players with their own input (Y1 party or a V22 room party)
bool active() { return g_opt.players >= 2; }
uint16_t device_mask(int p) {
    if (g_input_blocked || g_devices_ignored) return 0;
    return uint16_t((g_kb[size_t(p)] | g_padm[size_t(p)] | g_stick[size_t(p)] | g_trig[size_t(p)]) & 0x0FFF);
}
uint16_t player_mask(int p, uint64_t tick) {
    return uint16_t((device_mask(p) | g_dbg[size_t(p)] | script_mask(p, tick)) & kKeyMask);
}

// ── the in-process peer: relay stand-in + virtual children ───────────────
enum class St : uint8_t { Idle, Requested, Assoc };
enum class Mb : uint8_t { Fresh, Request, Accept, Done, Boot };
const char* st_name(St s) { return s == St::Idle ? "idle" : s == St::Requested ? "requested" : "assoc"; }
const char* mb_name(Mb m) {
    switch (m) {
        case Mb::Fresh: return "fresh";
        case Mb::Request: return "request";
        case Mb::Accept: return "accept";
        case Mb::Done: return "done";
        case Mb::Boot: return "boot";
    }
    return "?";
}

struct VChild {
    int player = 0;                  // 2..8
    uint8_t slot = 0;                // relay slot = player - 1
    std::array<uint8_t, 6> mac{};
    std::array<uint8_t, 30> req{};   // MB request data (5 pieces x 6 bytes)
    St st = St::Idle;
    uint16_t req_id = 0;
    uint32_t bss = 0, ae = 0;
    uint8_t aid = 0;
    bool match = false;              // this association is the match session
    bool mb_done = false;            // booted from the MB lobby: next association is the match
    Mb mb = Mb::Fresh;
    int piece = 1;
    std::array<uint8_t, 8> last{};   // last MB message (its bytes 1..7 stay "stale")
    bool leave_after_reply = false;
    bool ack_pending = false;
    uint16_t p14_seq = 1;
    std::array<uint16_t, 16> rx_seq{};
    uint64_t retry_frame = 0;
    uint32_t booted_bss = 0;         // the MB lobby epoch it booted from (never rejoined)
    // counters
    uint64_t assocs = 0, replies = 0, mb_msgs[16] = {}, p14_begin = 0, p14_setup = 0, p14_end = 0,
             acks = 0, kicked = 0, left = 0;
};

class PartyPeer : public wmnet::LocalPeer {
public:
    explicit PartyPeer(int players) {
        for (int p = 2; p <= players; ++p) {
            VChild c;
            c.player = p;
            c.slot = uint8_t(p - 1);
            // locally administered unicast, unique per player
            c.mac = {0x02, 0xB1, 0x2F, 0x59, 0x00, uint8_t(p)};
            const PlayerCfg& pc = g_cfg[size_t(p)];
            const std::u16string& nm = pc.name;
            // request data (golden L4): game id, player info
            // {colour | player number 1 << 4, name length, name}, version, file id
            c.req[0] = 0x00; c.req[1] = 0x07; c.req[2] = 0x00; c.req[3] = 0x00;
            c.req[4] = uint8_t((pc.color & 0x0F) | 0x10);
            c.req[5] = uint8_t(std::min<size_t>(nm.size(), 10));
            for (size_t i = 0; i < 10; ++i) {
                const char16_t ch = i < nm.size() ? nm[i] : 0;
                c.req[6 + 2 * i] = uint8_t(ch);
                c.req[7 + 2 * i] = uint8_t(ch >> 8);
            }
            c.req[26] = 0x01; c.req[27] = 0x00;   // version 1
            c.req[28] = 0x00;                     // fileid 0
            c.req[29] = 0x00;
            kids_.push_back(c);
        }
    }

    // ---- LocalPeer
    void start(const wmnet::Config& cfg) override {
        started_ = true;
        host_mac_ = cfg.mac;
        wmnet::Event ev;
        ev.kind = wmnet::EventKind::Welcome;
        ev.t_us = mono_us();
        wmnet::Welcome w;
        w.role = wmnet::role::PARENT;
        w.slot = 0;
        w.mode = wmnet::mode::LAN;
        w.max_stations = uint8_t(1 + kids_.size());
        w.t_drop_ms = 5000;
        ev.rec = w;
        push(std::move(ev));
        std::fprintf(stderr, "[party] in-process room started: host + %zu virtual players, no network\n",
                     kids_.size());
    }
    void stop() override { started_ = false; }
    uint64_t now_us() const override { return mono_us(); }

    bool parent_state(const wmnet::ParentState& ps) override {
        ++n_parent_state_;
        using namespace wmnet::parent_state;
        switch (ps.state) {
            case STARTED:
                bss_ = ps.bss_epoch;
                bss_started_ = true;
                started_frame_ = g_frame;
                entry_ = ps.entry_open;
                mp_started_ = false;
                child_max_ = ps.child_max;
                lobby_ = false;
                lobby_known_ = false;
                for (auto& c : kids_)
                    if (c.st != St::Idle) c.st = St::Idle;   // an older epoch's association is gone
                if (entry_) assoc_due_ = g_frame + kLobbyDelay;
                std::fprintf(stderr, "[party] host STARTED bss %u entry %d max_entry %u sizes %u/%u (frame %" PRIu64 ")\n",
                             bss_, entry_ ? 1 : 0, ps.max_entry, ps.parent_max, ps.child_max, g_frame);
                break;
            case ENTRY:
                if (ps.bss_epoch != bss_) break;
                if (ps.entry_open && !entry_) assoc_due_ = std::max(assoc_due_, g_frame + kLobbyDelay);
                entry_ = ps.entry_open;
                std::fprintf(stderr, "[party] host ENTRY %d bss %u (frame %" PRIu64 ")\n", entry_ ? 1 : 0, bss_,
                             g_frame);
                break;
            case MP_STARTED:
                if (ps.bss_epoch != bss_) break;
                mp_started_ = true;
                mp_started_frame_ = g_frame;
                break;
            case MP_ENDED:
                if (ps.bss_epoch == bss_) mp_started_ = false;
                break;
            case ENDED:
            case RESET:
            case LOST: {
                if (ps.bss_epoch != bss_ && ps.state != LOST) break;
                const bool was_lobby = session_is_lobby();
                for (auto& c : kids_) {
                    if (!was_lobby) c.mb_done = false;   // a match session ended: next room = MB again
                    else if (c.st != St::Idle) c.mb_done = false;   // still in the MB lobby: not booted
                    c.st = St::Idle;
                }
                bss_started_ = false;
                entry_ = false;
                mp_started_ = false;
                if (ds_.open) {
                    ds_.open = false;
                    sets_.clear();
                }
                std::fprintf(stderr, "[party] host %s bss %u (%s session; frame %" PRIu64 ")\n",
                             ps.state == ENDED ? "ENDED" : ps.state == RESET ? "RESET" : "LOST", ps.bss_epoch,
                             was_lobby ? "lobby" : "match", g_frame);
                break;
            }
            default:
                break;
        }
        return true;
    }
    bool publish_beacon(const wmnet::Beacon& b) override {
        if (b.bss_epoch == bss_ && b.pparam.size() >= 0x14) {
            lobby_ = le16(b.pparam.data() + 0x12) != 0;   // parent parameter block, u16 at +0x12: non-zero = MB lobby
            lobby_known_ = true;
        }
        ++n_beacons_;
        return true;
    }
    void withdraw_beacon() override {}

    bool assoc_respond(const wmnet::AssocResp& r) override {
        for (auto& c : kids_) {
            if (c.req_id != r.req_id || c.slot != r.child_slot) continue;
            if (c.st == St::Requested && r.result == wmnet::assoc_result::OK) {
                c.st = St::Assoc;
                c.aid = r.aid;
                c.ae = r.assoc_epoch;
                c.bss = r.bss_epoch;
                c.rx_seq.fill(1);
                c.ack_pending = false;
                c.leave_after_reply = false;
                c.p14_seq = 1;
                c.mb = Mb::Fresh;
                c.piece = 1;
                c.last.fill(0);
                ++c.assocs;
                if (c.match && ds_.open && c.bss == ds_.bss && c.aid < 8) {
                    // the host opened DataSharing at its MP start, before any
                    // child came back: a late join as
                    // in the relay's sequencer (dsseq.rs join): K = the next
                    // set, J = K + L; its records appear from set J on
                    const uint64_t k = kDsLag + ds_.next;
                    ds_.join[c.aid] = k + kDsLag;
                    std::fprintf(stderr, "[party] P%d joins DataSharing: aid %u K %" PRIu64 " J %" PRIu64 "\n",
                                 c.player, c.aid, k, k + kDsLag);
                }
                std::fprintf(stderr, "[party] P%d associated as aid %u (%s session, bss %u)\n", c.player, c.aid,
                             c.match ? "match" : "lobby", c.bss);
            } else if (r.result != wmnet::assoc_result::OK) {
                if (c.st != St::Idle)
                    std::fprintf(stderr, "[party] P%d association refused (result %u): retry later\n", c.player,
                                 r.result);
                c.st = St::Idle;
                c.retry_frame = g_frame + kRetryFrames;
            }
            return true;
        }
        return true;
    }

    bool send_round(const wmnet::WmRound& r) override {
        ++n_rounds_;
        if (r.pkts.empty()) return true;
        const wmnet::Packet& f = r.pkts[0];
        const uint64_t t = mono_us();
        for (auto& c : kids_) {
            if (c.st != St::Assoc || c.bss != r.bss_epoch || !(f.dest & (1u << c.aid))) continue;
            handle_frame(c, f.data);
            if (c.st != St::Assoc) continue;   // kicked / room full: it left in this round
            wmnet::WmReply rp;
            rp.bss_epoch = c.bss;
            rp.assoc_epoch = c.ae;
            rp.round = r.round;
            rp.aid = c.aid;
            std::vector<uint8_t> frame;
            if (!c.match) {
                const std::array<uint8_t, 8> m = mb_message(c);
                put16(frame, 0x8104);   // VSync bit + port 1 + 4 halfwords (golden 0x8104)
                frame.insert(frame.end(), m.begin(), m.end());
            } else if (c.ack_pending) {
                c.ack_pending = false;
                ++c.acks;
                // port 14 is sequential: 8 bytes + a sequence number
                put16(frame, 0x8E04);
                const uint8_t ack[8] = {0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00};
                frame.insert(frame.end(), ack, ack + 8);
                put16(frame, uint16_t(c.p14_seq++ & 0x7FFF));
            }
            if (!frame.empty()) {
                wmnet::Packet p;
                p.dest = 1;
                p.port = 0;
                p.prio = 0;
                p.data = std::move(frame);
                rp.pkts.push_back(std::move(p));
            }
            wmnet::Event ev;
            ev.kind = wmnet::EventKind::Reply;
            ev.t_us = t;
            ev.rec = rp;
            push(std::move(ev));
            ++c.replies;
            if (c.leave_after_reply) {
                // the MB child disconnects after its BOOTREQ answer; the host
                // counts a disconnect after SEND_COMPLETE as booted (§4.2)
                c.leave_after_reply = false;
                leave(c, "booted from the MB lobby");
                c.mb_done = true;
                c.booted_bss = c.bss;
            }
        }
        return true;
    }

    bool disassoc(const wmnet::Disassoc& d) override {
        for (auto& c : kids_) {
            if (c.st == St::Idle || c.aid != d.aid || (d.assoc_epoch && d.assoc_epoch != c.ae)) continue;
            std::fprintf(stderr, "[party] host disconnected P%d (aid %u reason %u)\n", c.player, c.aid, d.reason);
            c.st = St::Idle;
            c.retry_frame = g_frame + kRetryFrames;
            if (!c.match) c.mb_done = false;
        }
        return true;
    }
    void frame() override {}

    bool ds_open(const wmnet::DsOpen& o) override {
        if (o.aid != 0) return true;
        ds_ = Ds{};
        ds_.open = true;
        ds_.epoch = o.ds_epoch;
        ds_.bss = o.bss_epoch;
        ds_.dl = o.data_len;
        ds_.members = 1;
        ds_.join.fill(UINT64_MAX);
        ds_.join[0] = kDsLag;
        const uint16_t bm = uint16_t(o.aid_bitmap | 1u);
        ds_.aid_bitmap = bm;
        for (auto& c : kids_)
            if (c.st == St::Assoc && c.match && c.bss == o.bss_epoch && c.aid < 8 && (bm & (1u << c.aid))) {
                ds_.members = uint16_t(ds_.members | (1u << c.aid));
                ds_.join[c.aid] = kDsLag;
            }
        sets_.clear();
        for (uint32_t n = 0; n < kDsLag; ++n) {
            wmnet::DsSet s;
            s.ds_epoch = ds_.epoch;
            s.n = n;
            s.recv_bitmap = 0;
            s.data_len = ds_.dl;
            sets_.push_back(std::move(s));
        }
        wmnet::DsOpen a = o;
        a.aid = 0;
        a.l = uint8_t(kDsLag);
        a.k = 0;
        a.j = kDsLag;
        a.flags = uint8_t(o.flags & wmnet::ds_open_flags::KIDS_AT_OPEN);
        wmnet::Event ev;
        ev.kind = wmnet::EventKind::DsOpen;
        ev.t_us = mono_us();
        ev.rec = a;
        push(std::move(ev));
        ++n_ds_opens_;
        std::fprintf(stderr, "[party] DataSharing open: ds_epoch %u port %u dl %u L %u members 0x%04X (frame %" PRIu64 ")\n",
                     o.ds_epoch, o.port, o.data_len, kDsLag, ds_.members, g_frame);
        return true;
    }
    bool ds_close(const wmnet::DsClose& d) override {
        if (d.aid == 0 && ds_.open && d.ds_epoch == ds_.epoch) {
            ds_.open = false;
            sets_.clear();
        }
        return true;
    }
    bool ds_push_input(uint32_t ds_epoch, uint64_t index, std::vector<uint8_t> data) override {
        if (!ds_.open || ds_epoch != ds_.epoch) { ++n_inputs_dropped_; return false; }
        if (index != ds_.next || data.size() != ds_.dl) {
            ++n_input_errors_;
            if (n_input_errors_ <= 8)
                std::fprintf(stderr, "[party] DS input %" PRIu64 " (%zu B) refused: expected %" PRIu64 " (%u B)\n",
                             index, data.size(), ds_.next, ds_.dl);
            return false;
        }
        wmnet::DsSet s;
        s.ds_epoch = ds_.epoch;
        s.n = uint32_t(kDsLag + index);
        // I2 as the relay: the members whose J <= n (late joiners from J on)
        uint16_t due = 1;
        for (uint8_t a = 1; a < 8; ++a)
            if (ds_.join[a] <= s.n && kid_by_aid(a)) due = uint16_t(due | (1u << a));
        ds_.members = due;
        s.recv_bitmap = due;
        s.data_len = ds_.dl;
        s.data.reserve(size_t(ds_.dl) * 8);
        for (uint8_t aid = 0; aid < 8; ++aid) {
            if (!(ds_.members & (1u << aid))) continue;
            if (aid == 0) {
                s.data.insert(s.data.end(), data.begin(), data.end());
                continue;
            }
            const VChild* c = kid_by_aid(aid);
            std::array<uint8_t, 32> rec = vrecord(c ? c->player : 0, data, index);
            const size_t n = std::min<size_t>(ds_.dl, rec.size());
            s.data.insert(s.data.end(), rec.begin(), rec.begin() + long(n));
            if (ds_.dl > n) s.data.resize(s.data.size() + (ds_.dl - n), 0);
            if (c) last_keys_[size_t(c->player)] = uint16_t(rec[8] | (rec[9] << 8));
        }
        last_keys_[1] = data.size() >= 10 ? uint16_t(data[8] | (data[9] << 8)) : 0;
        sets_.push_back(std::move(s));
        ++ds_.next;
        ++n_sets_;
        return true;
    }
    bool ds_take_set(wmnet::DsSet* out) override {
        if (sets_.empty()) return false;
        *out = std::move(sets_.front());
        sets_.pop_front();
        return true;
    }
    bool poll_event(wmnet::Event* out) override {
        if (ev_.empty()) return false;
        *out = std::move(ev_.front());
        ev_.pop_front();
        ++g_events_taken;
        return true;
    }
    size_t pending_events() const override { return ev_.size(); }
    std::string stats_json() const override {
        char b[256];
        std::snprintf(b, sizeof b,
                      "{\"state\":\"party\",\"role\":0,\"slot\":0,\"srtt_us\":0,\"rounds\":%" PRIu64
                      ",\"ds_sets\":%" PRIu64 ",\"events_pending\":%zu}",
                      n_rounds_, n_sets_, ev_.size());
        return b;
    }

    // ---- frontend side
    void on_frame() {
        if (!bss_started_ || !entry_) return;
        if (g_frame < assoc_due_) return;
        const bool lobby = session_is_lobby();
        for (auto& c : kids_) {
            if (c.st != St::Idle || g_frame < c.retry_frame) continue;
            if (lobby && c.mb_done && c.booted_bss == bss_) continue;   // booted: wait for the match parent
            if (lobby && c.mb_done) c.mb_done = false;   // a fresh room: MB again
            if (!lobby && !c.mb_done) continue;           // cannot join a match it did not boot into
            // the host accepts the re-association only in comm state 6
            // (after its WMi_StartMPEx, one frame after STARTED in the logs);
            // a refused child retries after kRetryFrames within the host's
            // 1200-frame window
            if (!lobby && g_frame < started_frame_ + kMatchDelay) continue;
            c.match = !lobby;
            c.st = St::Requested;
            c.req_id = ++req_id_;
            wmnet::AssocReq a;
            a.bss_epoch = bss_;
            a.assoc_epoch = ++assoc_epoch_;
            a.req_id = c.req_id;
            a.child_slot = c.slot;
            a.mac = c.mac;
            a.ssid.fill(0);
            if (c.match) {
                // the association's token bytes as set below
                // [13] = boot-param byte 0, [14] = 0 (no valid token: the host
                // stores token 0 and copies b0/b1 from its own entry)
                a.ssid[12] = 2;
            }
            wmnet::Event ev;
            ev.kind = wmnet::EventKind::AssocReq;
            ev.t_us = mono_us();
            ev.rec = a;
            push(std::move(ev));
            assoc_due_ = g_frame + 1;   // one association per frame (children join one by one)
            return;
        }
    }

    std::string json() const {
        std::string s = "{\"players\":" + std::to_string(1 + kids_.size()) + ",\"frame\":" + std::to_string(g_frame) +
                        ",\"bss\":" + std::to_string(bss_) + ",\"bss_started\":" + (bss_started_ ? "true" : "false") +
                        ",\"entry\":" + (entry_ ? "true" : "false") + ",\"mp_started\":" +
                        (mp_started_ ? "true" : "false") + ",\"lobby_session\":" +
                        (session_is_lobby() ? "true" : "false") + ",\"rounds\":" + std::to_string(n_rounds_) +
                        ",\"events_taken\":" + std::to_string(g_events_taken) +
                        ",\"ds\":{\"open\":" + (ds_.open ? "true" : "false") + ",\"epoch\":" +
                        std::to_string(ds_.epoch) + ",\"members\":" + std::to_string(ds_.members) +
                        ",\"inputs\":" + std::to_string(ds_.next) + ",\"sets\":" + std::to_string(n_sets_) +
                        ",\"opens\":" + std::to_string(n_ds_opens_) + ",\"input_errors\":" +
                        std::to_string(n_input_errors_) + ",\"inputs_dropped\":" + std::to_string(n_inputs_dropped_) +
                        ",\"L\":" + std::to_string(kDsLag) + "},\"p1_keys_last_set\":" + std::to_string(last_keys_[1]) +
                        ",\"kids\":[";
        bool first = true;
        for (const auto& c : kids_) {
            if (!first) s += ",";
            first = false;
            char b[640];
            std::snprintf(b, sizeof b,
                          "{\"player\":%d,\"state\":\"%s\",\"aid\":%u,\"match\":%s,\"mb\":\"%s\",\"mb_done\":%s,"
                          "\"assocs\":%" PRIu64 ",\"replies\":%" PRIu64 ",\"mb_rx\":[%" PRIu64 ",%" PRIu64 ",%" PRIu64
                          ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "],\"p14\":{\"begin\":%" PRIu64
                          ",\"setup\":%" PRIu64 ",\"end\":%" PRIu64 ",\"acks\":%" PRIu64 "},\"kicked\":%" PRIu64
                          ",\"left\":%" PRIu64 ",\"keys_now\":%u,\"keys_last_set\":%u,\"devices\":%u}",
                          c.player, st_name(c.st), c.aid, c.match ? "true" : "false", mb_name(c.mb),
                          c.mb_done ? "true" : "false", c.assocs, c.replies, c.mb_msgs[0], c.mb_msgs[1],
                          c.mb_msgs[2], c.mb_msgs[3], c.mb_msgs[4], c.mb_msgs[5], c.mb_msgs[6], c.p14_begin,
                          c.p14_setup, c.p14_end, c.acks, c.kicked, c.left,
                          unsigned(player_mask(c.player, ds_.next)), unsigned(last_keys_[size_t(c.player)]),
                          unsigned(device_mask(c.player)));
            s += b;
        }
        s += "]}";
        return s;
    }

private:
    static constexpr uint64_t kLobbyDelay = 20;   // frames after the room's entry opens
    static constexpr uint64_t kMatchDelay = 10;   // frames after the match parent STARTED
    static constexpr uint64_t kRetryFrames = 60;

    struct Ds {
        bool open = false;
        uint32_t epoch = 0, bss = 0;
        uint16_t dl = 32, members = 1, aid_bitmap = 0xFF;
        uint64_t next = 0;
        std::array<uint64_t, 8> join{};   // J per aid (UINT64_MAX: not a member)
    };

    void push(wmnet::Event&& ev) { ev_.push_back(std::move(ev)); }
    bool session_is_lobby() const { return lobby_known_ ? lobby_ : child_max_ <= 16; }
    const VChild* kid_by_aid(uint8_t aid) const {
        for (const auto& c : kids_)
            if (c.st == St::Assoc && c.match && c.aid == aid) return &c;
        return nullptr;
    }

    void leave(VChild& c, const char* why) {
        wmnet::Disassoc d;
        d.bss_epoch = c.bss;
        d.assoc_epoch = c.ae;
        d.aid = c.aid;
        d.origin = wmnet::disassoc_origin::CHILD;
        d.reason = 3;
        d.child_slot = c.slot;
        wmnet::Event ev;
        ev.kind = wmnet::EventKind::Disassoc;
        ev.t_us = mono_us();
        ev.rec = d;
        push(std::move(ev));
        c.st = St::Idle;
        ++c.left;
        std::fprintf(stderr, "[party] P%d (aid %u) left: %s\n", c.player, c.aid, why);
    }

    // The parent's MP frame ([header][body], as the parent's layer A sends it):
    // the packets addressed to this child, after the sequential-port
    // duplicate filter.
    void handle_frame(VChild& c, const std::vector<uint8_t>& f) {
        if (f.size() < 2) return;
        const uint16_t wmh = le16(f.data());
        const uint8_t* d = f.data() + 2;
        const int length = int(f.size()) - 2;
        int rest = length, pos = 0;
        bool first = true;
        while (rest > 0) {
            uint16_t hdr;
            if (first) {
                first = false;
                hdr = wmh;
            } else {
                if (pos + 2 > length) return;
                hdr = le16(d + pos);
                pos += 2;
                rest -= 2;
            }
            int len = (hdr & 0xFF) << 1;
            if (len == 0) len = 512;
            const bool dstf = (hdr & 0x1000) != 0, seqf = (hdr & 0x800) != 0;
            const int plen = len + (seqf ? 2 : 0) + (dstf ? 2 : 0);
            rest -= plen;
            if (rest < 0) return;
            const uint8_t port = uint8_t((hdr >> 8) & 0xF);
            const int contents = pos;
            int footer = pos + len;
            pos += plen;
            if (dstf && (le16(d + footer + (seqf ? 2 : 0)) & (1u << c.aid)) == 0) continue;
            if (seqf) {
                const uint16_t seq2 = uint16_t(le16(d + footer) * 2);
                uint16_t& cur = c.rx_seq[port];
                if (cur & 1) cur = seq2;
                else {
                    if (uint16_t(cur - seq2) < 0x100) continue;   // duplicate
                    cur = seq2;
                }
            }
            on_packet(c, port, d + contents, len);
        }
    }

    void on_packet(VChild& c, uint8_t port, const uint8_t* p, int len) {
        if (!c.match && port == 1 && len >= 1) {
            const uint8_t type = p[0];
            if (type < 16) ++c.mb_msgs[type];
            switch (type) {
                case 1:   // "send your request"
                    if (c.mb == Mb::Fresh || c.mb == Mb::Accept || c.mb == Mb::Done) {
                        if (c.mb != Mb::Fresh)
                            std::fprintf(stderr, "[party] P%d: MB parent asks for the request again\n", c.player);
                        c.mb = Mb::Request;
                    }
                    break;
                case 2:   // kick
                    ++c.kicked;
                    c.leave_after_reply = false;
                    leave(c, "kicked by the MB parent");
                    c.retry_frame = g_frame + kRetryFrames;
                    break;
                case 3:   // DL_FILEINFO: accept it
                    if (c.mb == Mb::Fresh || c.mb == Mb::Request) c.mb = Mb::Accept;
                    break;
                case 4:   // DATA block: no download, report finished (§4.1)
                    if (c.mb != Mb::Boot) c.mb = Mb::Done;
                    break;
                case 5:   // BOOTREQ
                    c.mb = Mb::Boot;
                    break;
                case 6:   // MEMBER_FULL
                    leave(c, "room full");
                    c.retry_frame = UINT64_MAX;
                    break;
                default:
                    break;
            }
        } else if (c.match && port == 14 && len >= 8) {
            const uint16_t type = le16(p);
            const uint32_t value = uint32_t(p[4]) | (uint32_t(p[5]) << 8) | (uint32_t(p[6]) << 16) |
                                   (uint32_t(p[7]) << 24);
            if (type == 0 && value == 1) {
                ++c.p14_begin;
                c.ack_pending = true;
            } else if (type == 1) {
                ++c.p14_setup;
            } else if (type == 0 && value == 0) {
                ++c.p14_end;
            }
        }
    }

    std::array<uint8_t, 8> mb_message(VChild& c) {
        std::array<uint8_t, 8> m{};
        switch (c.mb) {
            case Mb::Fresh:
                break;   // all zero (sent before the first poll is answered)
            case Mb::Request:
                m[0] = 7;
                m[1] = uint8_t(c.piece);
                std::memcpy(m.data() + 2, c.req.data() + 6 * c.piece, 6);
                c.piece = (c.piece + 1) % 5;
                break;
            case Mb::Accept:
                m = c.last;
                m[0] = 8;
                break;
            case Mb::Done:
                m = c.last;
                m[0] = 10;
                break;
            case Mb::Boot:
                m = c.last;
                m[0] = 11;
                c.leave_after_reply = true;
                break;
        }
        c.last = m;
        return m;
    }

    std::array<uint8_t, 32> vrecord(int player, const std::vector<uint8_t>& host, uint64_t index) const {
        std::array<uint8_t, 32> r{};
        r[6] = 3;   // TPData {x 0, y 0, touch 0, validity 3}: released, as an idle DS sends
        const uint16_t keys = player ? player_mask(player, index) : 0;
        r[8] = uint8_t(keys);
        r[9] = uint8_t(keys >> 8);
        const uint8_t hflag = host.size() > 10 ? host[10] : 0x08;
        r[10] = uint8_t(0x09 | (hflag & 0x06));
        r[11] = 0;
        for (size_t i = 12; i < 16 && i < host.size(); ++i) r[i] = host[i];
        if (hflag & 0x02)
            for (size_t i = 16; i < 32 && i < host.size(); ++i) r[i] = host[i];
        return r;
    }

    std::vector<VChild> kids_;
    std::deque<wmnet::Event> ev_;
    std::deque<wmnet::DsSet> sets_;
    Ds ds_;
    std::array<uint8_t, 6> host_mac_{};
    std::array<uint16_t, kMaxPlayers + 1> last_keys_{};
    bool started_ = false, bss_started_ = false, entry_ = false, mp_started_ = false;
    bool lobby_ = false, lobby_known_ = false;
    uint16_t child_max_ = 0;
    uint32_t bss_ = 0, assoc_epoch_ = 0;
    uint16_t req_id_ = 0;
    uint64_t assoc_due_ = 0, mp_started_frame_ = 0, started_frame_ = 0;
    uint64_t n_rounds_ = 0, n_sets_ = 0, n_ds_opens_ = 0, n_input_errors_ = 0, n_inputs_dropped_ = 0;
    uint64_t n_parent_state_ = 0, n_beacons_ = 0;
};

std::shared_ptr<PartyPeer> g_peer;

// ── config loading ───────────────────────────────────────────────────────
bool read_text(const std::string& path, std::string* out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out->append(buf, n);
    std::fclose(f);
    return true;
}

void set_defaults(int players) {
    for (int p = 1; p <= kMaxPlayers; ++p) {
        PlayerCfg c;
        c.name_utf8 = "P" + std::to_string(p);
        c.color = uint8_t((p - 1) & 0x0F);
        c.kb_default = p == 1;     // P1: keyboard (the frontend's map / NDS_KEYMAP) + the first pad
        c.has_pad = p <= players;  // P2..: the next pads in connection order
        g_cfg[size_t(p)] = c;
    }
}

// The room name of a virtual player: the game takes an ASCII subset of at
// most 10 characters (launcher U1 rule, ui::runner_name)
std::string clean_name(const std::string& in, int p) {
    std::string o;
    for (char ch : in)
        if (ch >= 0x20 && ch <= 0x7E && o.size() < 10) o += ch;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o.empty() ? "P" + std::to_string(p) : o;
}

// "A=Z,B=X,..." (NDS_KEYMAP / the launcher's keybindings) or an object
bool parse_keyboard(const JVal& v, PlayerCfg& c, std::string* err) {
    c.kb.clear();
    c.kb_default = false;
    if (v.t == JVal::Null) return true;
    auto add = [&](const std::string& btn, const std::string& key) -> bool {
        const uint16_t bit = button_bit(btn);
        if (!bit) { *err = "input config: unknown DS button '" + btn + "'"; return false; }
        if (key.empty()) return true;
        const SDL_Scancode sc = SDL_GetScancodeFromName(key.c_str());
        if (sc == SDL_SCANCODE_UNKNOWN) { *err = "input config: unknown key '" + key + "'"; return false; }
        c.kb.emplace_back(sc, bit);
        return true;
    };
    if (v.t == JVal::Str) {
        if (v.s == "default") { c.kb_default = true; return true; }
        size_t pos = 0;
        while (pos < v.s.size()) {
            size_t q = v.s.find(',', pos);
            if (q == std::string::npos) q = v.s.size();
            const std::string pair = v.s.substr(pos, q - pos);
            pos = q + 1;
            const size_t eq = pair.find('=');
            if (eq == std::string::npos) continue;
            if (!add(pair.substr(0, eq), pair.substr(eq + 1))) return false;
        }
        return true;
    }
    if (v.t == JVal::Obj) {
        for (const auto& kv : v.o) {
            if (kv.second.t == JVal::Str) {
                if (!add(kv.first, kv.second.s)) return false;
            } else if (kv.second.t == JVal::Arr) {
                for (const JVal& x : kv.second.a)
                    if (x.t == JVal::Str && !add(kv.first, x.s)) return false;
            }
        }
        return true;
    }
    *err = "input config: keyboard must be a \"A=Z,...\" string, \"default\", an object or null";
    return false;
}

bool parse_pad(const JVal& v, PlayerCfg& c, std::string* err) {
    if (v.t == JVal::Null) { c.has_pad = false; return true; }
    c.has_pad = true;
    if (v.t == JVal::Num) { c.m_index = int(v.n); return true; }   // shorthand: connection-order index
    if (v.t != JVal::Obj) { *err = "input config: pad must be an object, an index or null"; return false; }
    if (const JVal* m = v.get("match")) {
        if (m->t == JVal::Obj) {
            if (const JVal* x = m->get("path"); x && x->t == JVal::Str) c.m_path = x->s;
            if (const JVal* x = m->get("guid"); x && x->t == JVal::Str) c.m_guid = x->s;
            if (const JVal* x = m->get("name"); x && x->t == JVal::Str) c.m_name = x->s;
            if (const JVal* x = m->get("index"); x && x->t == JVal::Num) c.m_index = int(x->n);
        }
    }
    if (const JVal* b = v.get("buttons")) {
        if (b->t != JVal::Obj) { *err = "input config: pad.buttons must be an object"; return false; }
        c.pad_default_map = false;
        c.pad_buttons.clear();
        c.trig_left = c.trig_right = 0;
        for (const auto& kv : b->o) {
            const uint16_t bit = button_bit(kv.first);
            if (!bit || kv.second.t != JVal::Str) { *err = "input config: bad pad.buttons entry '" + kv.first + "'"; return false; }
            if (kv.second.s.empty()) continue;
            if (kv.second.s == "lefttrigger") { c.trig_left |= bit; continue; }
            if (kv.second.s == "righttrigger") { c.trig_right |= bit; continue; }
            const SDL_GameControllerButton sb = SDL_GameControllerGetButtonFromString(kv.second.s.c_str());
            if (sb == SDL_CONTROLLER_BUTTON_INVALID) {
                *err = "input config: unknown controller button '" + kv.second.s + "'";
                return false;
            }
            c.pad_buttons.emplace_back(sb, bit);
        }
    }
    if (const JVal* m = v.get("movement")) {
        if (m->t != JVal::Str) { *err = "input config: pad.movement must be dpad, lstick or both"; return false; }
        if (m->s == "dpad") c.move = Move::Dpad;
        else if (m->s == "lstick") c.move = Move::Stick;
        else if (m->s == "both") c.move = Move::Both;
        else { *err = "input config: pad.movement must be dpad, lstick or both"; return false; }
    }
    return true;
}

bool load_config(const std::string& path, std::string* err) {
    std::string text;
    if (!read_text(path, &text)) { *err = "cannot read input config " + path; return false; }
    JVal root;
    std::string e;
    if (!json_parse(text, &root, &e)) { *err = "input config " + path + ": " + e; return false; }
    if (root.t != JVal::Obj) { *err = "input config: not a JSON object"; return false; }
    if (const JVal* sc = root.get("schema")) {
        if (sc->t != JVal::Str || (sc->s != "blt2-input/1" && sc->s != "blt2-input/0")) {
            *err = "input config: schema must be blt2-input/1 (blt2-input/0 accepted)";
            return false;
        }
    }
    const JVal* pl = root.get("players");
    if (!pl || pl->t != JVal::Arr) { *err = "input config: \"players\" array missing"; return false; }
    for (size_t idx = 0; idx < pl->a.size(); ++idx) {
        const JVal& it = pl->a[idx];
        if (it.t != JVal::Obj) { *err = "input config: players[] entries must be objects"; return false; }
        const JVal* sl = it.get("player");
        if (!sl) sl = it.get("slot");
        int p = sl && sl->t == JVal::Num ? int(sl->n) : int(idx) + 1;
        if (p < 1 || p > kMaxPlayers) { *err = "input config: player must be 1..8"; return false; }
        PlayerCfg& c = g_cfg[size_t(p)];
        if (const JVal* v = it.get("name")) {
            if (v->t != JVal::Str) { *err = "input config: name must be a string"; return false; }
            c.name_utf8 = v->s;
        }
        if (const JVal* v = it.get("color")) {
            if (v->t != JVal::Num || v->n < 0 || v->n > 15) { *err = "input config: color must be 0..15"; return false; }
            c.color = uint8_t(v->n);
        }
        if (const JVal* v = it.get("keyboard")) {
            if (!parse_keyboard(*v, c, err)) return false;
        } else if (p != 1) {
            c.kb.clear();
            c.kb_default = false;
        }
        if (const JVal* v = it.get("pad")) {
            if (!parse_pad(*v, c, err)) return false;
        }
    }
    return true;
}

bool load_script(const std::string& path, std::string* err) {
    std::string text;
    if (!read_text(path, &text)) { *err = "cannot read party script " + path; return false; }
    size_t pos = 0;
    uint64_t line_no = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        ++line_no;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        char a[64] = {0}, b[64] = {0}, c[128] = {0};
        const int n = std::sscanf(line.c_str(), "%63s %63s %127s", a, b, c);
        if (n <= 0) continue;
        if (!std::strcmp(a, "loop") && n >= 2) {
            g_script_loop = std::strtoull(b, nullptr, 10);
            continue;
        }
        if (n != 3) { *err = "party script line " + std::to_string(line_no) + ": expected <tick> <player> <keys>"; return false; }
        char* end = nullptr;
        const uint64_t tick = std::strtoull(a, &end, 10);
        if (!end || *end) { *err = "party script line " + std::to_string(line_no) + ": bad tick"; return false; }
        const long player = std::strtol(b, &end, 10);
        if (!end || *end || player < 2 || player > kMaxPlayers) {
            *err = "party script line " + std::to_string(line_no) + ": player must be 2..8 (P1 is the console)";
            return false;
        }
        uint16_t m = 0;
        if (!parse_mask(c, &m)) { *err = "party script line " + std::to_string(line_no) + ": bad keys '" + c + "'"; return false; }
        g_script[size_t(player)].push_back({tick, m});
        ++g_script_lines;
    }
    for (auto& v : g_script)
        std::stable_sort(v.begin(), v.end(), [](const ScriptEv& x, const ScriptEv& y) { return x.tick < y.tick; });
    return true;
}

// ── controllers ──────────────────────────────────────────────────────────
int pad_slot_of(SDL_JoystickID id) {
    for (size_t i = 0; i < g_pads.size(); ++i)
        if (g_pads[i].c && g_pads[i].id == id) return int(i);
    return -1;
}
int player_of_pad(int slot) {
    for (int p = 1; p <= g_opt.players; ++p)
        if (g_cfg[size_t(p)].pad_slot == slot) return p;
    return 0;
}
// INTEG (U2-1): the pad is the one the player's non-empty match names
bool has_match(const PlayerCfg& c) {
    return !c.m_path.empty() || !c.m_guid.empty() || !c.m_name.empty() || c.m_index >= 0;
}
bool pad_matches(const PlayerCfg& c, const Pad& d, int i) {
    return (!c.m_path.empty() && c.m_path == d.path) || (!c.m_guid.empty() && c.m_guid == d.guid) ||
           (!c.m_name.empty() && c.m_name == d.name) || (c.m_index >= 0 && c.m_index == i);
}
// Pads -> players (blt2-input "pad.match"), on every connect / disconnect.
// Assignments are stable: a player keeps its pad while it is connected, and
// a pad that leaves frees only its own player. A player without a pad takes
// a newly free pad: an exact path first, then the GUID, then the name, then
// a fixed connection-order index, and otherwise the free pads in connection
// order (P1 first: the defaults "P1 = first pad, P2.. = next pads").
void assign_pads() {
    std::vector<int> owner(g_pads.size(), 0);
    std::array<int, kMaxPlayers + 1> old{};
    for (int p = 1; p <= kMaxPlayers; ++p) {
        PlayerCfg& c = g_cfg[size_t(p)];
        old[size_t(p)] = c.pad_slot;
        const bool live = c.pad_slot >= 0 && size_t(c.pad_slot) < g_pads.size() && g_pads[size_t(c.pad_slot)].c &&
                          p <= g_opt.players && c.has_pad;
        if (live) owner[size_t(c.pad_slot)] = p;
        else c.pad_slot = -1;
    }
    // INTEG (U2-1): a player holding a fallback pad gets its own pad as soon
    // as a free pad matches its path/GUID/name/index exactly; the fallback
    // pad is freed for the players still without one
    for (int p = 1; p <= g_opt.players; ++p) {
        PlayerCfg& c = g_cfg[size_t(p)];
        if (c.pad_slot < 0 || !c.pad_fallback) continue;
        for (size_t i = 0; i < g_pads.size(); ++i)
            if (g_pads[i].c && !owner[i] && pad_matches(c, g_pads[i], int(i))) {
                owner[size_t(c.pad_slot)] = 0;
                c.pad_slot = -1;
                break;
            }
    }
    auto pass = [&](auto pred) {
        for (int p = 1; p <= g_opt.players; ++p) {
            PlayerCfg& c = g_cfg[size_t(p)];
            if (!c.has_pad || c.pad_slot >= 0) continue;
            for (size_t i = 0; i < g_pads.size(); ++i)
                // [PARTY-MOB] ruling 175: the touch controller (a tablet's P1) is taken only by the player whose match names it; the
                // guests never get it, not even as the next free pad. No such pad exists off a mobile platform: nothing changes there.
                if (g_pads[i].c && !owner[i] && !(g_pads[i].name == kTouchPadName && c.m_name != kTouchPadName) && pred(c, g_pads[i], int(i))) {
                    c.pad_slot = int(i);
                    owner[i] = p;
                    break;
                }
        }
    };
    pass([](const PlayerCfg& c, const Pad& d, int) { return !c.m_path.empty() && c.m_path == d.path; });
    pass([](const PlayerCfg& c, const Pad& d, int) { return !c.m_guid.empty() && c.m_guid == d.guid; });
    pass([](const PlayerCfg& c, const Pad& d, int) { return !c.m_name.empty() && c.m_name == d.name; });
    pass([](const PlayerCfg& c, const Pad&, int i) { return c.m_index >= 0 && c.m_index == i; });
    pass([](const PlayerCfg& c, const Pad&, int) { return c.m_path.empty() && c.m_guid.empty() && c.m_name.empty() && c.m_index < 0; });
    // INTEG (U2-1, PLAN §8.1 ruling 33): a player whose non-empty match finds
    // no connected pad takes the next free pad in connection order instead of
    // waiting forever. The launcher records path/GUID/name in its own SDL
    // process; if the runner's SDL reports the same pad differently, the
    // match fails and, in party mode, a pad press is the only way to play.
    // Exact matches above always win; the fallback runs only once the
    // startup pads are all open, and a fallback pad is given back when the
    // player's own pad shows up (upgrade, below).
    if (g_pads_ready)
        pass([](const PlayerCfg&, const Pad&, int) { return true; });
    for (int p = 1; p <= kMaxPlayers; ++p) {
        PlayerCfg& c = g_cfg[size_t(p)];
        if (c.pad_slot < 0) c.pad_fallback = false;
        else if (c.pad_slot != old[size_t(p)])
            c.pad_fallback = has_match(c) && !pad_matches(c, g_pads[size_t(c.pad_slot)], c.pad_slot);
    }
    for (int p = 1; p <= kMaxPlayers; ++p) {
        if (g_cfg[size_t(p)].pad_slot == old[size_t(p)]) continue;
        g_padm[size_t(p)] = g_stick[size_t(p)] = g_trig[size_t(p)] = 0;
        if (p <= g_opt.players)
            std::fprintf(stderr, "[party] P%d %s pad %d%s%s%s\n", p, g_cfg[size_t(p)].pad_slot >= 0 ? "<-" : "lost",
                         g_cfg[size_t(p)].pad_slot >= 0 ? g_cfg[size_t(p)].pad_slot : old[size_t(p)],
                         g_cfg[size_t(p)].pad_slot >= 0 ? " " : "",
                         g_cfg[size_t(p)].pad_slot >= 0 ? g_pads[size_t(g_cfg[size_t(p)].pad_slot)].name.c_str() : "",
                         g_cfg[size_t(p)].pad_fallback ? " (fallback: no connected pad matches the config)" : "");
    }
}
void open_pad(int device_index) {
    if (!SDL_IsGameController(device_index)) return;
    const SDL_JoystickID jid = SDL_JoystickGetDeviceInstanceID(device_index);
    if (pad_slot_of(jid) >= 0) return;
    SDL_GameController* gc = SDL_GameControllerOpen(device_index);
    if (!gc) return;
    Pad pd;
    pd.c = gc;
    pd.id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gc));
    const char* nm = SDL_GameControllerName(gc);
    pd.name = nm ? nm : "";
    if (sdl_is_touch_pad(gc)) pd.name = kTouchPadName;   // [PARTY-MOB] the mapping's name may differ from the virtual joystick's own: the match uses the latter
#if SDL_VERSION_ATLEAST(2, 24, 0)
    if (const char* pth = SDL_JoystickPathForIndex(device_index)) pd.path = pth;
#endif
    char g[64] = {0};
    SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(device_index), g, sizeof g);
    pd.guid = g;
    size_t slot = g_pads.size();
    for (size_t i = 0; i < g_pads.size(); ++i)
        if (!g_pads[i].c) { slot = i; break; }
    if (slot == g_pads.size()) g_pads.push_back(pd);
    else g_pads[slot] = pd;
    std::fprintf(stderr, "[party] pad %zu connected: %s (guid %s)\n", slot, pd.name.c_str(), pd.guid.c_str());
    assign_pads();
}
void close_pad(SDL_JoystickID id) {
    const int slot = pad_slot_of(id);
    if (slot < 0) return;
    SDL_GameControllerClose(g_pads[size_t(slot)].c);
    g_pads[size_t(slot)] = Pad{};
    std::fprintf(stderr, "[party] pad %d disconnected\n", slot);
    assign_pads();
}
// DS bits of a controller button for player c: the launcher's map, or the
// positional default (DS A = right face button "b", B = "a", X = "y",
// Y = "x", L/R = shoulders, START = start, SELECT = back; the approved
// Kontroller board), plus the D-pad unless movement is "lstick"
uint16_t pad_bits(const PlayerCfg& c, SDL_GameControllerButton b) {
    uint16_t m = 0;
    if (c.move != Move::Stick) {
        if (b == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) m |= 1u << 4;
        if (b == SDL_CONTROLLER_BUTTON_DPAD_LEFT) m |= 1u << 5;
        if (b == SDL_CONTROLLER_BUTTON_DPAD_UP) m |= 1u << 6;
        if (b == SDL_CONTROLLER_BUTTON_DPAD_DOWN) m |= 1u << 7;
    }
    if (c.pad_default_map) {
        switch (b) {
            case SDL_CONTROLLER_BUTTON_B: m |= 1u << 0; break;
            case SDL_CONTROLLER_BUTTON_A: m |= 1u << 1; break;
            case SDL_CONTROLLER_BUTTON_BACK: m |= 1u << 2; break;
            case SDL_CONTROLLER_BUTTON_START: m |= 1u << 3; break;
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: m |= 1u << 8; break;
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: m |= 1u << 9; break;
            case SDL_CONTROLLER_BUTTON_Y: m |= 1u << 10; break;
            case SDL_CONTROLLER_BUTTON_X: m |= 1u << 11; break;
            default: break;
        }
        return m;
    }
    for (const auto& kv : c.pad_buttons)
        if (kv.first == b) m |= kv.second;
    return m;
}

}  // namespace

// ── public ───────────────────────────────────────────────────────────────
bool party_option(const std::string& flag, const std::string& value, std::string* err) {
    if (flag == "--party") {
        char* end = nullptr;
        const long n = std::strtol(value.c_str(), &end, 10);
        if (!end || *end || n < 2 || n > kMaxPlayers) {
            if (err) *err = "--party must be 2..8 (1 player = the normal single-player path)";
            return false;
        }
        g_opt.players = int(n);
        g_opt.cli_players = true;
        return true;
    }
    if (flag == "--input-config" || flag == "--party-config") { g_opt.config = value; g_opt.cli_config = true; return true; }
    if (flag == "--party-script") { g_opt.script = value; g_opt.cli_script = true; return true; }
    if (err) *err = "unknown party option " + flag;
    return false;
}

bool party_finish_options(std::string* err) {
    if (!g_opt.cli_players) {
        if (const char* v = std::getenv("BLT2_PARTY"); v && *v) {
            if (!party_option("--party", v, err)) return false;
        }
    }
    if (!g_opt.cli_config) {
        if (const char* v = std::getenv("BLT2_INPUT_CONFIG"); v && *v) g_opt.config = v;
        else if (const char* w = std::getenv("BLT2_PARTY_CONFIG"); w && *w) g_opt.config = w;
    }
    if (!g_opt.cli_script)
        if (const char* v = std::getenv("BLT2_PARTY_SCRIPT"); v && *v) g_opt.script = v;
    if (!g_opt.players && (!g_opt.config.empty() || !g_opt.script.empty())) {
        if (err) *err = "--input-config / --party-script need --party N";
        return false;
    }
    return true;
}

bool party_enabled() { return active() && !g_opt.room; }
int party_players() { return party_enabled() ? g_opt.players : 0; }
bool party_room_enabled() { return active() && g_opt.room; }
int party_room_players() { return party_room_enabled() ? g_opt.players - 1 : 0; }
bool party_local_input() { return active(); }

bool party_room_option(int nv, const std::string& input_config, std::string* err) {
    if (nv < 1 || nv > kMaxPlayers - 1) {
        if (err) *err = "a room party needs 1..7 virtual players";
        return false;
    }
    g_opt.players = nv + 1;
    g_opt.cli_players = true;
    g_opt.room = true;
    if (!input_config.empty()) {
        g_opt.config = input_config;
        g_opt.cli_config = true;
    }
    return true;
}

bool party_install(std::string* err) {
    if (!active()) return true;
    set_defaults(g_opt.players);
    if (!g_opt.config.empty() && !load_config(g_opt.config, err)) return false;
    for (int p = 1; p <= kMaxPlayers; ++p) {
        g_cfg[size_t(p)].name_utf8 = clean_name(g_cfg[size_t(p)].name_utf8, p);
        g_cfg[size_t(p)].name = utf16(g_cfg[size_t(p)].name_utf8, 10);
    }
    if (!g_opt.script.empty() && !load_script(g_opt.script, err)) return false;
    if (g_opt.room) {
        // V22 (V22_PARTY_NET.md §8b): no LocalPeer -- the relay plays the virtual children (vstation.rs). This runner
        // only sends their keys: player v + 2 for virtual station v (launch.party order = ascending slot), sampled by
        // wmnet with each DataSharing input (Client::ds_push_input) through the same mask Y1's vrecord used
        const int nv = g_opt.players - 1;
        g_room_keys = RoomKeys{};
        wmnet::set_party_keys(uint8_t(nv), [nv](uint64_t index, uint16_t* keys) {
            ++g_room_keys.calls;
            g_room_keys.last_index = index;
            for (int v = 0; v < nv; ++v) {
                const uint16_t k = player_mask(v + 2, index);
                keys[v] = k;
                g_room_keys.last[size_t(v + 2)] = k;
                if (k) ++g_room_keys.pressed_inputs[size_t(v + 2)];
            }
        });
        std::string plan;
        for (int p = 2; p <= g_opt.players; ++p) {
            const PlayerCfg& c = g_cfg[size_t(p)];
            plan += std::string(p > 2 ? " " : "") + "P" + std::to_string(p) + "=" +
                    (c.has_pad ? (c.kb.empty() ? "pad" : "keys+pad") : (c.kb.empty() ? "-" : "keys")) +
                    (g_script[size_t(p)].empty() ? "" : "+script");
        }
        std::fprintf(stderr, "[party] V22 room party: this device owns %d virtual player(s) of the room (%s); P1 = the "
                             "console (keyboard + first pad, touch); config %s; script %s (%" PRIu64 " lines)\n",
                     nv, plan.c_str(), g_opt.config.empty() ? "defaults" : g_opt.config.c_str(),
                     g_opt.script.empty() ? "none" : g_opt.script.c_str(), g_script_lines);
        return true;
    }
    // the virtual children speak DataSharing only through layer C's
    // sequencer (seq); native DataSharing would put port 15 on the MP rounds
    if (const char* ds = std::getenv("NDS_WMNET_DS"); ds && std::strcmp(ds, "seq") && std::strcmp(ds, "force"))
        std::fprintf(stderr, "[party] NDS_WMNET_DS=%s ignored: party mode needs the layer-C sequencer (seq)\n", ds);
#ifdef _WIN32
    _putenv_s("NDS_WMNET_DS", "seq");
#else
    setenv("NDS_WMNET_DS", "seq", 1);
#endif
    g_peer = std::make_shared<PartyPeer>(g_opt.players);
    wmnet::set_local_peer(g_peer);
    std::string plan;
    for (int p = 1; p <= g_opt.players; ++p) {
        const PlayerCfg& c = g_cfg[size_t(p)];
        char b[160];
        std::snprintf(b, sizeof b, "%sP%d%s%s=%s%s%s", p > 1 ? " " : "", p, p == 1 ? "(console)" : "",
                      p > 1 ? (" '" + c.name_utf8 + "'").c_str() : "",
                      c.kb_default ? "keyboard" : (c.kb.empty() ? "" : "keys"),
                      c.has_pad ? ((c.kb_default || !c.kb.empty()) ? "+pad" : "pad") : "",
                      g_script[size_t(p)].empty() ? "" : "+script");
        plan += b;
    }
    std::fprintf(stderr, "[party] Y1 party mode: %d players (%s); config %s; script %s (%" PRIu64 " lines, loop %" PRIu64
                         "); DataSharing L=%u\n",
                 g_opt.players, plan.c_str(), g_opt.config.empty() ? "defaults" : g_opt.config.c_str(),
                 g_opt.script.empty() ? "none" : g_opt.script.c_str(), g_script_lines, g_script_loop, kDsLag);
    return true;
}

// INTEG (U2-1, PLAN §8.1 ruling 33): the SDL joystick hints of party mode,
// the SAME list as the launcher's pad watcher (launcher/src/controls.rs
// PAD_SDL_HINTS; a launcher unit test compares the two lists). The launcher
// records each pad's path/GUID/name with these hints; with different hints
// SDL can drive a pad through another backend (GameController.framework vs
// IOKit/HIDAPI) and report another GUID/name, and the match fails.
//   ALLOW_BACKGROUND_EVENTS=1: pads keep working while another window has
//     the focus (a couch party: the game window may lose the focus to the
//     launcher or a notification); the keyboard still follows the OS focus.
//   MFI=0: no GameController.framework backend (the launcher's watcher runs
//     on a background thread, where that backend does not work), so both
//     processes see every pad through IOKit / HIDAPI.
//   IOKIT=1, HIDAPI=1: SDL's defaults, spelled out so both lists are equal.
const char* const kPadSdlHints[][2] = {
    {"SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1"},
    {"SDL_JOYSTICK_MFI", "0"},
    {"SDL_JOYSTICK_IOKIT", "1"},
    {"SDL_JOYSTICK_HIDAPI", "1"},
};
void party_sdl_hints() {
    if (!active()) return;
    std::string list;
    for (const auto& h : kPadSdlHints) {
        SDL_SetHint(h[0], h[1]);
        list += std::string(list.empty() ? "" : " ") + h[0] + "=" + h[1];
    }
    std::fprintf(stderr, "[party] SDL pad hints (same as the launcher): %s\n", list.c_str());
}
void party_open_controllers() {
    if (!active()) return;
    // (the hints were set before SDL_Init by party_sdl_hints, main.cpp)
    g_pads_ready = false;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) open_pad(i);
    g_pads_ready = true;
    assign_pads();   // INTEG (U2-1): fallback for players whose match found no pad
}
void party_close_controllers() {
    for (auto& p : g_pads)
        if (p.c) SDL_GameControllerClose(p.c);
    g_pads.clear();
}

bool party_handle_event(const SDL_Event& ev) {
    if (!active()) return false;
    switch (ev.type) {
        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            if (ev.key.keysym.scancode == SDL_SCANCODE_F11) return false;
            if (ev.type == SDL_KEYDOWN && ev.key.repeat) return true;
            const bool down = ev.type == SDL_KEYDOWN;
            const SDL_Scancode sc = ev.key.keysym.scancode;
            for (int p = 1; p <= g_opt.players; ++p) {
                const PlayerCfg& c = g_cfg[size_t(p)];
                uint16_t bits = 0;
                if (c.kb_default) bits |= sdl_key_bit(sc);
                for (const auto& kv : c.kb)
                    if (kv.first == sc) bits |= kv.second;
                if (!bits) continue;
                if (down) g_kb[size_t(p)] |= bits;
                else g_kb[size_t(p)] &= uint16_t(~bits);
            }
            return true;
        }
        case SDL_CONTROLLERDEVICEADDED:
            open_pad(ev.cdevice.which);
            return true;
        case SDL_CONTROLLERDEVICEREMOVED:
            close_pad(ev.cdevice.which);
            return true;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP: {
            const int slot = pad_slot_of(ev.cbutton.which);
            const int p = slot >= 0 ? player_of_pad(slot) : 0;
            if (!p) return true;
            const uint16_t bit = pad_bits(g_cfg[size_t(p)], SDL_GameControllerButton(ev.cbutton.button));
            if (ev.type == SDL_CONTROLLERBUTTONDOWN) g_padm[size_t(p)] |= bit;
            else g_padm[size_t(p)] &= uint16_t(~bit);
            return true;
        }
        case SDL_CONTROLLERAXISMOTION: {
            const int slot = pad_slot_of(ev.caxis.which);
            const int p = slot >= 0 ? player_of_pad(slot) : 0;
            if (!p) return true;
            const PlayerCfg& c = g_cfg[size_t(p)];
            const float v = ev.caxis.value / 32767.0f;
            uint16_t& st = g_stick[size_t(p)];
            auto dir = [&](float value, uint16_t bit) {
                const bool held = (st & bit) != 0;
                const bool next = value > (held ? 0.35f : 0.5f);
                if (next) st |= bit; else st &= uint16_t(~bit);
            };
            switch (ev.caxis.axis) {
                case SDL_CONTROLLER_AXIS_LEFTX:
                    if (c.move != Move::Dpad) { dir(v, 1u << 4); dir(-v, 1u << 5); }
                    break;
                case SDL_CONTROLLER_AXIS_LEFTY:
                    if (c.move != Move::Dpad) { dir(-v, 1u << 6); dir(v, 1u << 7); }
                    break;
                case SDL_CONTROLLER_AXIS_TRIGGERLEFT:
                    if (c.trig_left) {
                        if (v > 0.5f) g_trig[size_t(p)] |= c.trig_left;
                        else if (v < 0.35f) g_trig[size_t(p)] &= uint16_t(~c.trig_left);
                    }
                    break;
                case SDL_CONTROLLER_AXIS_TRIGGERRIGHT:
                    if (c.trig_right) {
                        if (v > 0.5f) g_trig[size_t(p)] |= c.trig_right;
                        else if (v < 0.35f) g_trig[size_t(p)] &= uint16_t(~c.trig_right);
                    }
                    break;
                default:
                    break;
            }
            return true;
        }
        default:
            return false;
    }
}

uint16_t party_p1_keys() { return active() ? device_mask(1) : 0; }
uint16_t party_p1_device_keys() {   // [3.5 RJ-KEYS] device_mask(1) without the forced block
    if (!active() || g_devices_ignored) return 0;
    return uint16_t((g_kb[1] | g_padm[1] | g_stick[1] | g_trig[1]) & 0x0FFF);
}

void party_on_frame(uint64_t nds_frame) {
    if (!active()) return;
    g_frame = nds_frame;
    if (g_peer) g_peer->on_frame();
}

std::string party_stats_json() {
    if (!active() || (!g_opt.room && !g_peer)) return "{\"enabled\":false}";
    std::string pads = "[";
    for (size_t i = 0; i < g_pads.size(); ++i) {
        if (i) pads += ",";
        pads += g_pads[i].c ? "\"" + g_pads[i].name + "\"" : "null";
    }
    pads += "]";
    std::string asg = "[";
    for (int p = 1; p <= g_opt.players; ++p) {
        if (p > 1) asg += ",";
        asg += std::to_string(g_cfg[size_t(p)].pad_slot);
    }
    asg += "]";
    std::string fb = "[";   // INTEG (U2-1): pad came from the fallback
    for (int p = 1; p <= g_opt.players; ++p) fb += std::string(p > 1 ? "," : "") + (g_cfg[size_t(p)].pad_fallback ? "true" : "false");
    fb += "]";
    if (g_opt.room) {   // V22: no peer; the keys wmnet sampled
        std::string last = "[", pressed = "[", now = "[";
        for (int p = 2; p <= g_opt.players; ++p) {
            const char* sep = p > 2 ? "," : "";
            last += sep + std::to_string(g_room_keys.last[size_t(p)]);
            pressed += sep + std::to_string(g_room_keys.pressed_inputs[size_t(p)]);
            now += sep + std::to_string(player_mask(p, g_room_keys.last_index));
        }
        return "{\"enabled\":true,\"room_party\":true,\"virtual_players\":" + std::to_string(g_opt.players - 1) +
               ",\"pads\":" + pads + ",\"pad_of_player\":" + asg + ",\"pad_fallback\":" + fb +
               ",\"p1_devices\":" + std::to_string(device_mask(1)) + ",\"keys_sampled\":" + std::to_string(g_room_keys.calls) +
               ",\"last_index\":" + std::to_string(g_room_keys.last_index) + ",\"last_keys\":" + last + "]" +
               ",\"keys_now\":" + now + "],\"inputs_with_keys\":" + pressed + "]}";
    }
    return "{\"enabled\":true,\"pads\":" + pads + ",\"pad_of_player\":" + asg + ",\"pad_fallback\":" + fb + ",\"p1_devices\":" + std::to_string(device_mask(1)) +
           ",\"room\":" + g_peer->json() + "}";
}

bool party_debug_command(const std::string& cmd, const std::string& line, std::string* reply) {
    if (cmd == "party") {
        *reply = party_stats_json();
        return true;
    }
    if (cmd == "party_vpad") {
        // tests (no physical pads on the test Mac): SDL virtual game
        // controllers whose events take the same SDL path as real pads
        JVal v;
        std::string e;
        if (!json_parse(line, &v, &e)) { *reply = "{\"error\":\"bad json\"}"; return true; }
#if SDL_VERSION_ATLEAST(2, 24, 0)
        const JVal* op = v.get("op");
        const std::string o = op && op->t == JVal::Str ? op->s : "";
        if (o == "attach") {
            SDL_VirtualJoystickDesc d;
            SDL_zero(d);
            d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
            d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
            d.naxes = SDL_CONTROLLER_AXIS_MAX;
            d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
            d.axis_mask = (1u << SDL_CONTROLLER_AXIS_MAX) - 1u;
            d.button_mask = (1u << SDL_CONTROLLER_BUTTON_MAX) - 1u;
            // INTEG (U2-1 tests): optional "name" (the GUID's name CRC follows it)
            const JVal* nmj = v.get("name");
            const std::string vname = nmj && nmj->t == JVal::Str && !nmj->s.empty() ? nmj->s : "Y1 virtual pad";
            d.name = vname.c_str();
            const int idx = SDL_JoystickAttachVirtualEx(&d);
            *reply = idx < 0 ? std::string("{\"error\":\"") + SDL_GetError() + "\"}"
                             : "{\"ok\":true,\"device_index\":" + std::to_string(idx) + "}";
            return true;
        }
        const JVal* pj = v.get("pad");
        const int slot = pj && pj->t == JVal::Num ? int(pj->n) : -1;
        if (slot < 0 || size_t(slot) >= g_pads.size() || !g_pads[size_t(slot)].c) {
            *reply = "{\"error\":\"no such pad\"}";
            return true;
        }
        SDL_Joystick* js = SDL_GameControllerGetJoystick(g_pads[size_t(slot)].c);
        if (o == "button") {
            const JVal* b = v.get("button");
            const JVal* dn = v.get("down");
            const SDL_GameControllerButton btn =
                b && b->t == JVal::Str ? SDL_GameControllerGetButtonFromString(b->s.c_str()) : SDL_CONTROLLER_BUTTON_INVALID;
            if (btn == SDL_CONTROLLER_BUTTON_INVALID) { *reply = "{\"error\":\"bad button\"}"; return true; }
            const int rc = SDL_JoystickSetVirtualButton(js, int(btn), dn && dn->t == JVal::Bool && dn->b ? 1 : 0);
            *reply = rc == 0 ? "{\"ok\":true}" : std::string("{\"error\":\"") + SDL_GetError() + "\"}";
            return true;
        }
        if (o == "axis") {
            const JVal* ax = v.get("axis");
            const JVal* val = v.get("value");
            const SDL_GameControllerAxis a =
                ax && ax->t == JVal::Str ? SDL_GameControllerGetAxisFromString(ax->s.c_str()) : SDL_CONTROLLER_AXIS_INVALID;
            if (a == SDL_CONTROLLER_AXIS_INVALID || !val || val->t != JVal::Num) { *reply = "{\"error\":\"bad axis\"}"; return true; }
            const int rc = SDL_JoystickSetVirtualAxis(js, int(a), Sint16(std::max(-32768.0, std::min(32767.0, val->n))));
            *reply = rc == 0 ? "{\"ok\":true}" : std::string("{\"error\":\"") + SDL_GetError() + "\"}";
            return true;
        }
        if (o == "detach") {
            const SDL_JoystickID id = g_pads[size_t(slot)].id;
            for (int i = 0; i < SDL_NumJoysticks(); ++i)
                if (SDL_JoystickGetDeviceInstanceID(i) == id) {
                    const int rc = SDL_JoystickDetachVirtual(i);
                    *reply = rc == 0 ? "{\"ok\":true}" : std::string("{\"error\":\"") + SDL_GetError() + "\"}";
                    return true;
                }
            *reply = "{\"error\":\"not found\"}";
            return true;
        }
        *reply = "{\"error\":\"op must be attach, button, axis or detach\"}";
#else
        *reply = "{\"error\":\"SDL < 2.24: no virtual joysticks\"}";
#endif
        return true;
    }
    if (cmd == "party_keys") {
        JVal v;
        std::string e;
        if (!json_parse(line, &v, &e)) { *reply = "{\"error\":\"bad json\"}"; return true; }
        const JVal* p = v.get("player");
        const JVal* m = v.get("mask");
        if (!p || p->t != JVal::Num || p->n < 2 || p->n > kMaxPlayers || !m || m->t != JVal::Num) {
            *reply = "{\"error\":\"party_keys needs player 2..8 and mask\"}";
            return true;
        }
        g_dbg[size_t(p->n)] = uint16_t(uint32_t(m->n) & kKeyMask);
        *reply = "{\"ok\":true}";
        return true;
    }
    return false;
}

// ── U3 A1 (R1) ───────────────────────────────────────────────────────────
void party_reset() {
    party_close_controllers();
    if (g_peer) wmnet::set_local_peer(nullptr);
    g_peer.reset();
    if (g_opt.room) wmnet::set_party_keys(0, nullptr);   // V22
    g_room_keys = RoomKeys{};
    g_opt = Options{};
    for (auto& c : g_cfg) c = PlayerCfg{};
    for (auto& v : g_script) v.clear();
    g_script_loop = 0;
    g_script_lines = 0;
    g_pads_ready = false;
    g_kb.fill(0);
    g_padm.fill(0);
    g_stick.fill(0);
    g_trig.fill(0);
    g_dbg.fill(0);
    g_frame = 0;
    g_events_taken = 0;
    g_input_blocked = false;
    g_devices_ignored = false;
}
void party_set_input_blocked(bool blocked) { g_input_blocked = blocked; }
uint16_t party_guest_keys(int p) { return active() && p >= 2 && p <= g_opt.players ? device_mask(p) : uint16_t(0); }
int party_local_players() { return party_room_enabled() ? g_opt.players : 0; }
void party_set_devices_ignored(bool ignored) { g_devices_ignored = ignored; }
