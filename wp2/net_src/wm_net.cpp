// wm_net.cpp -- "wmnet" runner-side network client. See wm_net.h for the
// contract (threading, child auto-reply, epochs, liveness, dev config).
//
// Structure: Client::Impl holds everything. The emulation-thread API only
// validates and pushes into SPSC rings (and wakes the network thread with a
// 1-byte datagram to its own socket when it sleeps). The network thread
// (Impl::run) loops: commands -> receive (-> down impairer) -> datagrams due
// -> timers (HELLO, RTO/TLP, liveness, beacon repeat, keepalive) -> flush
// (-> up impairer) -> sends due -> events out -> select() until the next
// deadline. A datagram is flushed right after it is processed, so a child's
// reply to a round leaves within the same iteration.
//
// Platform code is limited to the socket layer, the thread QoS hint, the
// timer resolution and the randomness source (#ifdef _WIN32 / __APPLE__
// below). The Windows path (Winsock2, ioctlsocket FIONBIO, SIO_UDP_CONNRESET
// off, closesocket, WSAStartup, timeBeginPeriod, the high-resolution
// waitable timer of fine_sleep_us) is built and tested with MinGW-w64 gcc
// (x86_64) and clang (arm64): bomberman-lt2 docs/mp_netcode/windows/.
// NOMINMAX: <windows.h> (minwindef.h) otherwise defines function-like
// min/max macros that break every std::min(a, b) / std::max(a, b) below (MSVC
// and MinGW-w64 alike); it must precede every Windows header.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include "wm_net.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <thread>

#include "wm_net_spsc.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>  // timeBeginPeriod (winmm)
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#endif
#endif

namespace wmnet {

namespace {

#ifdef _WIN32
using sock_t = SOCKET;
const sock_t kBadSock = INVALID_SOCKET;
int sock_err() { return WSAGetLastError(); }
bool err_would_block(int e) { return e == WSAEWOULDBLOCK; }
void sock_close(sock_t s) { closesocket(s); }
bool sock_nonblock(sock_t s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
using socklen_type = int;
// Never destroyed: a Client owned by another translation unit's global (layer
// A's Engine) is stopped during static destruction, whose order across
// translation units is unspecified, and its net_fini() must find the mutex.
std::mutex& wsa_mu() {
    static std::mutex* m = new std::mutex;
    return *m;
}
int g_wsa_refs = 0;
// While a client runs (a relay session), ask for the 1 ms system timer:
// select() in the network thread rounds its timeout up to the timer period
// (15.6 ms by default), which would delay RTO/TLP, keepalive and impairer
// releases. Windows 11 may ignore the request while the process's window is
// minimized or occluded unless the process opts out of that throttling
// (PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, Windows 11+; resolved at
// run time so older systems just skip it). Windows bring-up, WINDOWS_REPORT §3d.
void timer_resolution_begin() {
    struct PowerThrottlingState { ULONG Version, ControlMask, StateMask; };
    using SetProcInfoFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    if (HMODULE k = GetModuleHandleW(L"kernel32.dll")) {
        auto fn = reinterpret_cast<SetProcInfoFn>(
            reinterpret_cast<void*>(GetProcAddress(k, "SetProcessInformation")));
        // ProcessPowerThrottling = 4; version 1; IGNORE_TIMER_RESOLUTION = 0x4,
        // StateMask 0 = always honour the timer resolution request.
        PowerThrottlingState st{1, 0x4, 0};
        if (fn) fn(GetCurrentProcess(), 4, &st, sizeof(st));
    }
    timeBeginPeriod(1);
}
bool net_init() {
    std::lock_guard<std::mutex> g(wsa_mu());
    if (g_wsa_refs++ == 0) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) {
            --g_wsa_refs;
            return false;
        }
        timer_resolution_begin();
    }
    return true;
}
void net_fini() {
    std::lock_guard<std::mutex> g(wsa_mu());
    if (g_wsa_refs > 0 && --g_wsa_refs == 0) {
        timeEndPeriod(1);
        WSACleanup();
    }
}
#else
using sock_t = int;
const sock_t kBadSock = -1;
int sock_err() { return errno; }
bool err_would_block(int e) { return e == EWOULDBLOCK || e == EAGAIN; }
void sock_close(sock_t s) { ::close(s); }
bool sock_nonblock(sock_t s) {
    int fl = ::fcntl(s, F_GETFL, 0);
    return fl >= 0 && ::fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0;
}
using socklen_type = socklen_t;
bool net_init() { return true; }
void net_fini() {}
#endif

uint64_t mono_us() {
    static const auto t0 = std::chrono::steady_clock::now();
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count()) +
           1000000;  // never 0: 0 means "unset" in the link's token bucket
}

uint64_t unix_ms() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count());
}

uint64_t mix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

uint64_t random_u64() {
    uint64_t v = 0;
#if defined(__APPLE__)
    arc4random_buf(&v, sizeof(v));
#else
    std::random_device rd;
    v = (uint64_t(rd()) << 32) ^ uint64_t(rd());
#endif
    // Defend against a deterministic random_device (old MinGW): mix in time
    // and an address. session_id is public; it must only be unique.
    v ^= mix64(uint64_t(std::chrono::high_resolution_clock::now().time_since_epoch().count()) ^
               uint64_t(reinterpret_cast<uintptr_t>(&v)));
    return v ? v : 1;
}

bool same_addr(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_family == b.sin_family && a.sin_port == b.sin_port &&
           a.sin_addr.s_addr == b.sin_addr.s_addr;
}

bool resolve_ipv4(const std::string& hostport, sockaddr_in* out, std::string* err) {
    size_t c = hostport.rfind(':');
    if (c == std::string::npos || c == 0 || c + 1 >= hostport.size()) {
        if (err) *err = "server must be host:port, got '" + hostport + "'";
        return false;
    }
    std::string host = hostport.substr(0, c), port = hostport.substr(c + 1);
    addrinfo hints{};
    hints.ai_family = AF_INET;  // IPv4 only in v1 (PLAN §4.3)
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    int rc = getaddrinfo(host.c_str(), port.c_str(), &hints, &res);
    if (rc != 0 || !res) {
        if (err) *err = "cannot resolve '" + hostport + "'";
        return false;
    }
    std::memcpy(out, res->ai_addr, sizeof(sockaddr_in));
    freeaddrinfo(res);
    return true;
}

void set_net_thread_priority() {
#if defined(__APPLE__)
    // Keep the network thread off the efficiency cores and out of App Nap
    // style throttling: it answers rounds on the critical path.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#elif defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
}

const uint8_t kWakeByte = 0x5A;
constexpr uint64_t kBeaconRepeatUs = 250000;
constexpr uint64_t kHelloIntervalUs = 250000;
// The relay sends nothing to an idle session for up to ~1 s (STATS/beacons
// are 1 Hz), so silence alone would trip the 500 ms STALLED rule. While
// nothing arrives for kProbeUs the client sends an ECHO (the relay answers
// at once): silence > 500 ms then really means a dead path or relay.
constexpr uint64_t kProbeUs = 150000;
constexpr uint32_t kProbeNonceBit = 0x80000000u;
constexpr uint64_t kPublishUs = 100000;
constexpr uint64_t kDsItemKey = 1ull << 63;
constexpr uint64_t kBeaconKey = 1ull << 62;
constexpr size_t kBacklogMax = 16384;
// R records issued before WELCOME (role unknown); more is a runaway caller.
constexpr size_t kPreWelcomeMax = 1024;
// Events held while layer A is dormant (latest beacon + PARENT_STATE after
// it + link lifecycle; the rest is dropped).
constexpr size_t kDormantHoldMax = 64;

struct Command {
    enum class Op : uint8_t {
        None,
        SendR,
        RawR,
        RawU,
        Beacon,
        WithdrawBeacon,
        AutoReply,
        NullReply,
        Frame,
        DsInput,
        Echo,
        Dormant,
        ReplyMode,  // flag = auto-reply, data[0] = null reply, value = marker token
    };
    Op op = Op::None;
    Record rec;
    bool flag = false;
    std::vector<uint8_t> data;
    uint32_t value = 0;
    uint64_t index = 0;  // DsInput with flag: input index (consumed n - K); value = ds_epoch
    std::vector<uint16_t> keys;  // DsInput, V22: the virtual stations' keys of this input (party_nv)
};

struct ReplyEntry {
    uint32_t seq = 0;
    uint32_t assoc_epoch = 0;
    std::vector<Packet> pkts;
};

size_t pkts_total(const std::vector<Packet>& p) {
    size_t t = 0;
    for (const Packet& x : p) t += x.data.size();
    return t;
}

bool pkts_valid(const std::vector<Packet>& p) {
    if (p.size() > MAX_ROUND_PKTS) return false;
    size_t t = 0;
    for (const Packet& x : p) {
        if (x.port >= NUM_PORTS || x.prio > 3 || x.data.size() > MP_DATA_MAX) return false;
        t += x.data.size();
    }
    return t <= MP_DATA_MAX;
}

}  // namespace

const char* link_state_name(LinkState s) {
    switch (s) {
        case LinkState::Idle: return "idle";
        case LinkState::Connecting: return "connecting";
        case LinkState::Established: return "established";
        case LinkState::Stalled: return "stalled";
        case LinkState::Disconnected: return "disconnected";
        case LinkState::Rejected: return "rejected";
        case LinkState::Closed: return "closed";
    }
    return "?";
}

const char* event_kind_name(EventKind k) {
    switch (k) {
        case EventKind::Welcome: return "Welcome";
        case EventKind::Rejected: return "Rejected";
        case EventKind::Bye: return "Bye";
        case EventKind::Stalled: return "Stalled";
        case EventKind::Resumed: return "Resumed";
        case EventKind::Disconnected: return "Disconnected";
        case EventKind::AssocReq: return "AssocReq";
        case EventKind::AssocResp: return "AssocResp";
        case EventKind::Disassoc: return "Disassoc";
        case EventKind::ParentState: return "ParentState";
        case EventKind::MemberEvent: return "MemberEvent";
        case EventKind::Round: return "Round";
        case EventKind::Reply: return "Reply";
        case EventKind::RoundSent: return "RoundSent";
        case EventKind::Beacon: return "Beacon";
        case EventKind::DsOpen: return "DsOpen";
        case EventKind::DsClose: return "DsClose";
        case EventKind::Stats: return "Stats";
        case EventKind::EchoReply: return "EchoReply";
        case EventKind::Marker: return "Marker";
    }
    return "?";
}

// ------------------------------------------------------------------ hist

void LatencyHist::add(uint64_t us) {
    size_t i;
    if (us < 1000) {
        i = size_t(us);
    } else if (us < 100000) {
        i = N1 + size_t((us - 1000) / 100) + 1;  // 1000..99999 -> 991 buckets
        if (i >= N1 + N2) i = N1 + N2 - 1;
    } else if (us < 10000000) {
        i = N1 + N2 + size_t((us - 100000) / 10000);
        if (i >= N1 + N2 + N3) i = N1 + N2 + N3 - 1;
    } else {
        i = N1 + N2 + N3;
    }
    ++b[i];
    ++count;
    sum += us;
    if (us > max) max = us;
}

uint64_t LatencyHist::quantile(double q) const {
    if (!count) return 0;
    uint64_t want = uint64_t(q * double(count) + 0.5);
    if (want < 1) want = 1;
    if (want > count) want = count;
    uint64_t acc = 0;
    for (size_t i = 0; i < b.size(); ++i) {
        acc += b[i];
        if (acc >= want) {
            uint64_t ub;
            if (i < N1) {
                ub = i;
            } else if (i < N1 + N2) {
                ub = 1000 + (i - N1) * 100;
            } else if (i < N1 + N2 + N3) {
                ub = 100000 + (i - N1 - N2 + 1) * 10000;
            } else {
                ub = max;
            }
            return std::min<uint64_t>(ub, max);
        }
    }
    return max;
}

// ------------------------------------------------------------------ config

namespace {
std::shared_ptr<LocalPeer>& local_peer_slot() {
    static std::shared_ptr<LocalPeer> p;
    return p;
}
}  // namespace
void set_local_peer(std::shared_ptr<LocalPeer> peer) { local_peer_slot() = std::move(peer); }
std::shared_ptr<LocalPeer> local_peer() { return local_peer_slot(); }

// V22 online party: the process's key source of its virtual stations
namespace {
struct PartyKeysReg {
    uint8_t nv = 0;
    PartyKeysFn fn;
};
PartyKeysReg& party_keys_slot() {
    static PartyKeysReg r;
    return r;
}
}  // namespace
void set_party_keys(uint8_t nv, PartyKeysFn fn) {
    PartyKeysReg& r = party_keys_slot();
    if (nv == 0 || !fn) {
        r = PartyKeysReg{};
        return;
    }
    r.nv = std::min<uint8_t>(nv, PARTY_NV_MAX);
    r.fn = std::move(fn);
}
uint8_t party_keys_nv() { return party_keys_slot().nv; }

// V22 match replays: the process's DataSharing observer (emulation thread)
namespace {
DsTap& ds_tap_slot() {
    static DsTap t;
    return t;
}
}  // namespace
void set_ds_tap(DsTap tap) { ds_tap_slot() = std::move(tap); }

// Clean-room interface trace: the process's Client API observer (emulation thread; observer only)
namespace {
ApiTapFn g_api_tap = nullptr;
inline void api_tap(const char* name, const Record* rec = nullptr, uint64_t a = 0, uint64_t b = 0,
                    int64_t ret = -1) {
    if (!g_api_tap) return;
    ApiCall c;
    c.name = name;
    c.rec = rec;
    c.a = a;
    c.b = b;
    c.ret = ret;
    g_api_tap(c);
}
}  // namespace
void set_api_tap(ApiTapFn fn) { g_api_tap = fn; }

bool Config::from_env(Config* out, bool* configured, std::string* err) {
    // Y1 party mode: the registered in-process peer is the "relay" (no
    // NDS_WMNET_* variable is read; WP4_Y1.md)
    if (std::shared_ptr<LocalPeer> lp = local_peer()) {
        Config c = *out;
        c.local = lp;
        c.server = "party (in-process)";
        c.name = "party";
        c.have_ticket = true;
        *out = c;
        *configured = true;
        return true;
    }
    auto env = [](const char* k) -> std::string {
        const char* v = std::getenv(k);
        return v ? std::string(v) : std::string();
    };
    // A whole decimal number in [lo, hi] (M3b fix round 1: atoi turned
    // NDS_WMNET_SLOT=abc into slot 0, the host -- M3a VERIFY_FINAL trivia)
    auto num = [&](const char* k, const std::string& v, long lo, long hi, long* outv) {
        char* end = nullptr;
        errno = 0;
        const long x = std::strtol(v.c_str(), &end, 10);
        if (v.empty() || !end || *end || errno || x < lo || x > hi) {
            if (err) *err = std::string(k) + " must be a number in " + std::to_string(lo) + ".." + std::to_string(hi);
            return false;
        }
        *outv = x;
        return true;
    };
    Config c = *out;
    c.server = env("NDS_WMNET_SERVER");
    *configured = !c.server.empty();
    if (!*configured) return true;
    std::string slot_s = env("NDS_WMNET_SLOT");
    long slot_l = -1;
    if (!slot_s.empty() && !num("NDS_WMNET_SLOT", slot_s, 0, 7, &slot_l)) return false;
    const int slot = int(slot_l);
    std::string ticket = env("NDS_WMNET_TICKET");
    if (!ticket.empty()) {
        if (!Ticket::parse(ticket, &c.ticket)) {
            if (err) *err = "NDS_WMNET_TICKET is not a b2t1.<id>.<secret> ticket";
            return false;
        }
        c.have_ticket = true;
    } else {
        std::string room = env("NDS_WMNET_ROOM"), sec = env("NDS_WMNET_DEV_SECRET");
        if (room.empty() || sec.empty() || slot < 0) {
            if (err)
                *err = "NDS_WMNET_SERVER needs NDS_WMNET_TICKET, or NDS_WMNET_ROOM + "
                       "NDS_WMNET_DEV_SECRET + NDS_WMNET_SLOT (dev room)";
            return false;
        }
        c.ticket = Ticket::dev(sec, room, uint8_t(slot));
        c.have_ticket = true;
    }
    if (slot >= 0) c.slot_hint = uint8_t(slot);
    c.name = env("NDS_WMNET_NAME");
    if (c.name.empty()) c.name = slot >= 0 ? "slot" + std::to_string(slot) : "wmnet";
    std::string bp = env("NDS_WMNET_BIND_PORT");
    if (!bp.empty()) {
        long p = 0;
        if (!num("NDS_WMNET_BIND_PORT", bp, 0, 65535, &p)) return false;
        c.local_port = uint16_t(p);
    }
    std::string sim = env("NDS_WMNET_SIM"), su = env("NDS_WMNET_SIM_UP"),
                sd = env("NDS_WMNET_SIM_DOWN");
    c.sim_up = !su.empty() ? su : sim;
    c.sim_down = !sd.empty() ? sd : sim;
    std::string lg = env("NDS_WMNET_LOG");
    long v = 0;
    if (!lg.empty()) {
        if (!num("NDS_WMNET_LOG", lg, 0, 9, &v)) return false;
        c.log_level = int(v);
    }
    std::string bud = env("NDS_WMNET_BUDGET");
    if (!bud.empty()) {
        if (!num("NDS_WMNET_BUDGET", bud, 1, 1000000, &v)) return false;
        c.budget_per_frame = uint64_t(v);
    }
    std::string td = env("NDS_WMNET_TDROP_MS");
    if (!td.empty()) {
        if (!num("NDS_WMNET_TDROP_MS", td, 0, 600000, &v)) return false;
        c.t_drop_ms_override = uint32_t(v);
    }
    std::string ct = env("NDS_WMNET_CONNECT_TIMEOUT_MS");
    if (!ct.empty()) {
        if (!num("NDS_WMNET_CONNECT_TIMEOUT_MS", ct, 0, 600000, &v)) return false;
        c.connect_timeout_ms = uint32_t(v);
    }
    std::string ul = env("NDS_WMNET_ULAG_MS");
    if (!ul.empty()) {
        char* end = nullptr;
        const long v = std::strtol(ul.c_str(), &end, 10);
        if (!end || *end || v < 0 || v > 5000) {
            if (err) *err = "NDS_WMNET_ULAG_MS must be 0..5000";
            return false;
        }
        c.ulag_us = uint64_t(v) * 1000;
    }
    for (const std::string* s : {&c.sim_up, &c.sim_down}) {
        ImpairConfig ic;
        std::string e;
        if (!s->empty() && !ImpairConfig::parse(*s, &ic, &e)) {
            if (err) *err = "NDS_WMNET_SIM: " + e;
            return false;
        }
    }
    sockaddr_in tmp{};
    if (!resolve_ipv4(c.server, &tmp, err)) return false;
    static_assert(sizeof(tmp) == sizeof(c.server_sockaddr), "sockaddr_in size");
    std::memcpy(c.server_sockaddr.data(), &tmp, sizeof(tmp));
    c.server_resolved = true;
    // V22 online party: the registered key source (none = the old client)
    if (party_keys_slot().nv > 0) {
        c.party_nv = party_keys_slot().nv;
        c.party_keys = party_keys_slot().fn;
    }
    *out = c;
    return true;
}

// ------------------------------------------------------------------ Impl

struct Client::Impl {
    Config cfg;
    std::shared_ptr<LocalPeer> local;  // Y1 party mode (null: the network client)
    std::atomic<int> state{int(LinkState::Idle)};
    std::atomic<bool> stop_req{false};
    std::atomic<bool> bye_on_stop{true};
    std::thread thr;
    sock_t sock = kBadSock;
    bool net_inited = false;
    sockaddr_in server{};
    sockaddr_in wake_addr{};
    uint64_t sid = 0;
    uint64_t client_time_ms = 0;

    SpscRing<Command> cmds{4096};
    std::deque<Command> cmd_spill;  // emulation thread only
    SpscRing<Event> events{16384};
    std::deque<Event> ev_spill;  // network thread only
    SpscRing<ReplyEntry> replies{256};
    std::atomic<uint32_t> reply_flush_seq{0};
    uint32_t reply_next_seq = 1;  // emulation thread only
    SpscRing<DsSet> sets{512};
    std::atomic<bool> net_sleeping{false};
    std::atomic<bool> wake_pending{false};
    std::atomic<uint64_t> wake_tx{0};
    std::atomic<uint64_t> cmd_spill_peak{0};
    // emulation side: when it last drained events (poll_event); the network
    // thread withholds auto-replies when this is older than T_drop
    std::atomic<uint64_t> last_drain_us{0};
    std::atomic<uint64_t> srtt_pub{0};   // srtt_us() (refreshed in publish)
    uint32_t marker_next = 1;            // emulation thread only

    mutable std::mutex snap_mu;
    ClientStats snap;

    // ---------------- network thread state
    std::unique_ptr<Link> link;
    Impairer up, down;
    uint64_t last_hello_us = 0;
    uint64_t last_probe_us = 0;
    uint32_t probe_nonce = 0;
    bool welcomed = false;
    Welcome welcome;
    uint64_t t_drop_us = 5000000;
    bool stalled = false;
    std::vector<OutItem> items;
    std::deque<std::pair<Record, bool>> r_backlog;
    bool frame_due = false;
    std::deque<Record> pre_welcome;  // R commands issued before WELCOME (role unknown)
    uint64_t connect_start_us = 0;   // Connecting since (connect timeout)
    // layer A dormant: events held instead of queued (hold_dormant)
    bool dormant = false;
    std::deque<Event> dormant_hold;
    // emulation side stalled: the latest BEACON / STATS event held back
    std::optional<Event> stalled_beacon, stalled_stats;
    // NDS_WMNET_ULAG_MS: beacons waiting for their processing time
    std::deque<std::pair<uint64_t, Record>> ulag_q;
    // parent
    uint32_t cur_bss = 0;
    bool bss_started = false;
    std::array<uint32_t, 8> assoc_ae{};  // 0 = none
    uint16_t parent_max = 0, child_max = 0;
    bool beacon_live = false;
    uint32_t beacon_bss = 0;
    std::vector<uint8_t> beacon_framed;
    uint64_t beacon_next_tx = 0;
    std::vector<uint32_t> rounds_untraced;
    // child
    struct ChildAssoc {
        bool valid = false;
        uint32_t bss = 0, ae = 0;
        uint8_t aid = 0;
        uint16_t pmax = 0, cmax = 0;
    } ca;
    bool auto_reply = false;
    bool null_reply = false;  // answer with a null key response (child left MP)
    uint32_t beacon_floor = 0;
    bool awaiting_started = false;
    // DataSharing (client.rs ClientDs)
    struct Ds {
        uint32_t epoch = 0;
        uint8_t aid = 0;
        uint32_t l = 0;
        uint64_t k = 0, j = 0;
        uint8_t port = 0;
        uint16_t data_len = 0, aid_bitmap = 0;
        uint64_t next_deliver = 0, recv_next = 0;
        std::map<uint64_t, DsSet> received;
        std::deque<std::vector<uint8_t>> inputs;
        // V22: the virtual stations' keys of each input in `inputs` (party_nv
        // values each, empty without party); dropped together with it
        std::deque<std::vector<uint16_t>> party_keys;
        uint64_t input_base = 0, next_input = 0;
        // M5 fix round: when the DS items (the set ack and every unacked
        // input) last went out in a datagram. They go out at least once per
        // frame period whatever else keeps the link busy (flush), so inputs
        // lost on the way are repeated while this station waits for the set
        // that needs them (relay.rs assumes exactly that).
        uint64_t items_tx_us = 0;
        // M6 fix (PLAN §8.1 M6 ruling 1): the relay closed the session
        // gracefully (DS_CLOSE FINAL, ahead of this child's deauthentication
        // on the R lane). The session is kept -- across the DISASSOC and the
        // PARENT_STATE RESET/ENDED that follow -- receiving, acking and
        // delivering sets up to final_n (the relay resends lost ones), so
        // layer C can consume every set the host committed before its quit.
        // It ends once they are all delivered and acked, or at the deadline;
        // PARENT_STATE LOST, a new association or DS_OPEN end it at once. No
        // inputs are sent any more.
        bool closing = false;
        uint64_t final_n = 0;
        uint64_t close_deadline_us = 0;
    };
    std::optional<Ds> ds;
    static constexpr uint64_t kDsCloseKeepUs = 2'000'000;   // = the relay's drain (DS_DRAIN_US)
    // stats + per-datagram event batch
    ClientStats st;
    uint64_t last_publish = 0;
    std::vector<Event> batch;
    std::vector<size_t> batch_replied;
    uint64_t rx_buf_dgram_us = 0;

    // ------------------------------------------------ logging
    void log(int level, const char* fmt, ...) const {
        if (cfg.log_level < level) return;
        char b[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(b, sizeof(b), fmt, ap);
        va_end(ap);
        std::fprintf(stderr, "[wmnet %s] %s\n", cfg.name.c_str(), b);
    }

    LinkState get_state() const { return LinkState(state.load(std::memory_order_acquire)); }
    void set_state(LinkState s) { state.store(int(s), std::memory_order_release); }

    // ------------------------------------------------ emulation side
    void wake() {
        if (sock == kBadSock) return;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (net_sleeping.load(std::memory_order_seq_cst) &&
            !wake_pending.exchange(true, std::memory_order_seq_cst)) {
            sendto(sock, reinterpret_cast<const char*>(&kWakeByte), 1, 0,
                   reinterpret_cast<const sockaddr*>(&wake_addr), sizeof(wake_addr));
            wake_tx.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void flush_cmd_spill() {
        while (!cmd_spill.empty()) {
            if (!cmds.push(cmd_spill.front())) break;
            cmd_spill.pop_front();
        }
    }

    void submit(Command&& c) {
        flush_cmd_spill();
        if (!cmd_spill.empty() || !cmds.push(c)) {
            cmd_spill.push_back(std::move(c));
            uint64_t n = cmd_spill.size();
            if (n > cmd_spill_peak.load(std::memory_order_relaxed))
                cmd_spill_peak.store(n, std::memory_order_relaxed);
        }
        wake();
    }

    // ------------------------------------------------ network thread
    void emit(Event&& e) {
        ++st.events_total;
        batch.push_back(std::move(e));
    }

    // Layer A dormant (wm_net.h BOUNDED QUEUES): keep only what a new session
    // needs. A beacon supersedes every held beacon and every PARENT_STATE
    // before it: the epoch filter (on_unreliable) already drops beacons of an
    // epoch the parent RESET/ENDED and every beacon after LOST until the next
    // STARTED, so no earlier record can invalidate a later beacon. Lifecycle
    // events are kept; everything else is meaningless to a session that has
    // not started yet (stale epochs) and is dropped.
    void hold_dormant(Event&& e) {
        switch (e.kind) {
            case EventKind::Beacon: {
                std::deque<Event> keep;
                for (Event& h : dormant_hold) {
                    if (h.kind == EventKind::Beacon || h.kind == EventKind::ParentState) {
                        ++st.dormant_dropped;
                    } else {
                        keep.push_back(std::move(h));
                    }
                }
                dormant_hold.swap(keep);
                break;
            }
            case EventKind::ParentState:
            case EventKind::Welcome:
            case EventKind::Rejected:
            case EventKind::Bye:
            case EventKind::Stalled:
            case EventKind::Resumed:
            case EventKind::Disconnected:
                break;
            default:
                ++st.dormant_dropped;
                return;
        }
        if (dormant_hold.size() >= kDormantHoldMax) {
            dormant_hold.pop_front();
            ++st.dormant_dropped;
        }
        dormant_hold.push_back(std::move(e));
        if (dormant_hold.size() > st.dormant_held_peak) st.dormant_held_peak = dormant_hold.size();
    }

    // The emulation side stalled (M3a §8 item 12 / M3b): runs of BEACON and
    // STATS events are coalesced (latest wins); any other event first
    // releases what is held, so the stream keeps its order.
    void release_stalled_hold() {
        if (stalled_beacon) {
            ev_spill.push_back(std::move(*stalled_beacon));
            stalled_beacon.reset();
        }
        if (stalled_stats) {
            ev_spill.push_back(std::move(*stalled_stats));
            stalled_stats.reset();
        }
    }

    void flush_events() {
        const bool stalled_emu = !batch.empty() && emulation_stalled(mono_us());
        for (Event& e : batch) {
            if (dormant) {
                hold_dormant(std::move(e));
            } else if (stalled_emu && (e.kind == EventKind::Beacon || e.kind == EventKind::Stats)) {
                std::optional<Event>& slot = e.kind == EventKind::Beacon ? stalled_beacon : stalled_stats;
                if (slot) ++st.stalled_coalesced;
                slot = std::move(e);
            } else {
                release_stalled_hold();
                ev_spill.push_back(std::move(e));
            }
        }
        if (!stalled_emu && (stalled_beacon || stalled_stats) &&
            !emulation_stalled(mono_us()))
            release_stalled_hold();
        batch.clear();
        batch_replied.clear();
        while (!ev_spill.empty()) {
            if (!events.push(ev_spill.front())) break;
            ev_spill.pop_front();
        }
        if (ev_spill.size() > st.events_spill_peak) st.events_spill_peak = ev_spill.size();
    }

    void send_raw(const std::vector<uint8_t>& d) {
        int rc = int(sendto(sock, reinterpret_cast<const char*>(d.data()), int(d.size()), 0,
                            reinterpret_cast<const sockaddr*>(&server), sizeof(server)));
        if (rc < 0) ++st.tx_sock_errors;
    }

    void send_out(uint64_t now, std::vector<uint8_t>&& d) {
        if (up.active()) {
            up.submit(now, std::move(d));
        } else {
            send_raw(d);
        }
    }

    bool established() const {
        LinkState s = get_state();
        return s == LinkState::Established || s == LinkState::Stalled;
    }
    bool is_parent() const { return welcomed && welcome.role == role::PARENT; }
    // V22: PARTY_INPUT goes out (an owner of virtual stations, and the relay
    // said in its WELCOME that it takes it)
    bool party_active() const {
        return cfg.party_nv > 0 && welcomed && (welcome.server_flags & server_flags::PARTY) != 0;
    }
    bool is_child() const { return welcomed && welcome.role == role::CHILD; }

    void update_budget() {
        if (!link) return;
        uint64_t kids = 0;
        for (int a = 1; a <= 7; ++a) kids += assoc_ae[a] ? 1 : 0;
        link->cfg.budget_per_frame = cfg.budget_per_frame * (is_parent() ? 1 + kids : 1);
    }

    void queue_r(const Record& rec, bool sparse) {
        if (r_backlog.empty() && link->queue_r(rec, sparse)) return;
        if (r_backlog.size() >= kBacklogMax) {
            // A runner can only get here if the relay stopped acking for a
            // very long time; T_drop ends the session long before.
            log(1, "R backlog over %zu records: dropping session", kBacklogMax);
            go_disconnected(mono_us(), uint32_t((mono_us() - link->last_rx_us) / 1000));
            return;
        }
        r_backlog.emplace_back(rec, sparse);
        st.r_backlog_peak = std::max<uint64_t>(st.r_backlog_peak, r_backlog.size());
    }

    void reset_child_assoc() {
        ca = ChildAssoc{};
    }

    void reset_ds() { ds.reset(); }
    // DISASSOC / PARENT_STATE RESET|ENDED from the relay: a gracefully closed
    // session (closing) outlives them (M6 fix)
    void reset_ds_unless_closing() {
        if (ds && ds->closing) return;
        ds.reset();
    }

    // Outgoing R record from the emulation thread: role check + epoch
    // tracking, then the R lane.
    void on_cmd_send_r(uint64_t now, const Record& rec) {
        (void)now;
        bool parent_only = std::holds_alternative<ParentState>(rec) ||
                           std::holds_alternative<AssocResp>(rec) ||
                           std::holds_alternative<WmRound>(rec);
        bool child_only = std::holds_alternative<AssocReq>(rec) || std::holds_alternative<WmReply>(rec);
        if ((parent_only && !is_parent()) || (child_only && !is_child())) {
            ++st.role_violations;
            log(1, "dropped %s: not allowed for role %s", record_name(rec),
                welcomed ? (welcome.role == role::PARENT ? "parent" : "child") : "(no WELCOME yet)");
            return;
        }
        if (const auto* p = std::get_if<ParentState>(&rec)) {
            switch (p->state) {
                case parent_state::STARTED:
                    if (!bss_started || p->bss_epoch != cur_bss) {
                        assoc_ae.fill(0);
                        if (beacon_live && beacon_bss != p->bss_epoch) beacon_live = false;
                    }
                    cur_bss = p->bss_epoch;
                    bss_started = true;
                    parent_max = p->parent_max;
                    child_max = p->child_max;
                    break;
                case parent_state::RESET:
                case parent_state::ENDED:
                    assoc_ae.fill(0);
                    bss_started = false;
                    beacon_live = false;
                    reset_ds();
                    break;
                case parent_state::MP_STARTED:
                case parent_state::MP_ENDED:
                    if (p->parent_max) parent_max = p->parent_max;
                    if (p->child_max) child_max = p->child_max;
                    break;
                default:
                    break;
            }
            update_budget();
        } else if (const auto* a = std::get_if<AssocResp>(&rec)) {
            if (a->result == assoc_result::OK && a->aid >= 1 && a->aid <= 7) {
                assoc_ae[a->aid] = a->assoc_epoch;
                update_budget();
            }
        } else if (const auto* d = std::get_if<Disassoc>(&rec)) {
            if (is_parent()) {
                if (d->aid >= 1 && d->aid <= 7 &&
                    (d->assoc_epoch == 0 || assoc_ae[d->aid] == d->assoc_epoch)) {
                    assoc_ae[d->aid] = 0;
                    update_budget();
                }
            } else if (d->assoc_epoch == 0 || !ca.valid || d->assoc_epoch == ca.ae) {
                // (a DISASSOC for an older association -- layer A leaving a
                // stale OK ASSOC_RESP -- must not clear a newer one)
                reset_child_assoc();
                reset_ds();
            }
        } else if (std::holds_alternative<AssocReq>(rec)) {
            // the relay replaces any association of this child
            reset_child_assoc();
            reset_ds();
        } else if (const auto* r = std::get_if<WmRound>(&rec)) {
            if (parent_max && pkts_total(r->pkts) > parent_max) {
                // the relay would count a violation (and drop the parent
                // after 32): refuse here, loudly
                ++st.invalid_records;
                log(1, "round %u: %zu bytes > parent_max %u, not sent", r->round,
                    pkts_total(r->pkts), parent_max);
                return;
            }
            ++st.rounds_tx;
            if (cfg.trace_rounds) rounds_untraced.push_back(r->round);
        }
        queue_r(rec, record_is_sparse(rec));
    }

    void process_commands(uint64_t now) {
        Command c;
        int budget = 4096;
        while (budget-- > 0 && cmds.pop(c)) {
            switch (c.op) {
                case Command::Op::SendR:
                    if (established()) {
                        on_cmd_send_r(now, c.rec);
                    } else if (get_state() == LinkState::Connecting) {
                        if (pre_welcome.size() >= kPreWelcomeMax) {
                            if (st.pre_welcome_dropped++ == 0)
                                log(1, "more than %zu records before WELCOME: dropping the oldest",
                                    kPreWelcomeMax);
                            pre_welcome.pop_front();
                        }
                        pre_welcome.push_back(std::move(c.rec));
                    }
                    break;
                case Command::Op::RawR:
                    queue_r(c.rec, c.flag);
                    break;
                case Command::Op::RawU:
                    items.push_back(OutItem{encode_framed(std::nullopt, c.rec), prio::U, 0});
                    break;
                case Command::Op::Beacon: {
                    const Beacon& b = std::get<Beacon>(c.rec);
                    if (!is_parent()) {
                        ++st.role_violations;
                        break;
                    }
                    beacon_live = true;
                    beacon_bss = b.bss_epoch;
                    beacon_framed = encode_framed(std::nullopt, c.rec);
                    beacon_next_tx = now;  // send now
                    break;
                }
                case Command::Op::WithdrawBeacon:
                    beacon_live = false;
                    break;
                case Command::Op::AutoReply:
                    auto_reply = c.flag;
                    break;
                case Command::Op::NullReply:
                    null_reply = c.flag;
                    break;
                case Command::Op::ReplyMode: {
                    auto_reply = c.flag;
                    null_reply = !c.data.empty() && c.data[0] != 0;
                    ++st.markers;
                    Event e;
                    e.kind = EventKind::Marker;
                    e.t_us = now;
                    e.value = c.value;
                    emit(std::move(e));
                    break;
                }
                case Command::Op::Frame:
                    frame_due = true;
                    break;
                case Command::Op::DsInput:
                    if (!ds || ds->closing || c.data.size() != ds->data_len) {
                        ++st.ds_inputs_dropped;
                        break;
                    }
                    if (c.flag) {
                        // M5 fix round (I1/I3): the input belongs to the
                        // DataSharing session the emulation thread consumed
                        // from. One of an older epoch (this thread already
                        // holds a newer DS_OPEN) is never counted as an
                        // input of the new session.
                        if (c.value != ds->epoch) {
                            ++st.ds_inputs_stale_epoch;
                            break;
                        }
                        if (c.index != ds->next_input) {
                            // input i must be the i-th of this binding: a
                            // gap or a repeat would land a record in the
                            // wrong set (I1). Not sent: the sequencer waits,
                            // and the game's own error path follows.
                            ++st.ds_input_index_errors;
                            log(0, "FATAL: DataSharing input index %llu, expected %llu (ds_epoch %u): "
                                   "not sent",
                                (unsigned long long)c.index, (unsigned long long)ds->next_input,
                                ds->epoch);
                            break;
                        }
                    }
                    ds->inputs.push_back(std::move(c.data));
                    ds->party_keys.push_back(std::move(c.keys));
                    ++ds->next_input;
                    ++st.ds_inputs_queued;
                    frame_due = true;  // inputs go out at once
                    break;
                case Command::Op::Echo:
                    items.push_back(OutItem{
                        encode_framed(std::nullopt, Record(Echo{c.value, false})), prio::U, 0});
                    break;
                case Command::Op::Dormant:
                    if (c.flag != dormant) {
                        dormant = c.flag;
                        if (!dormant) {
                            // the held events go first, in order (batch is
                            // empty here: every path flushes it)
                            for (Event& e : dormant_hold) ev_spill.push_back(std::move(e));
                            dormant_hold.clear();
                        }
                    }
                    break;
                case Command::Op::None:
                    break;
            }
        }
    }

    // ------------------------------------------------ receive path
    void handle_datagram(uint64_t now, uint8_t* d, size_t n) {  // SEC-3: d is opened in place
        Header h;
        if (Header::decode(d, n, &h) != WireError::None || h.kind != KIND_DATA ||
            h.session_id != sid) {
            ++st.rx_bad;
            return;
        }
        RecvInfo info;
        if (link->receive(now, h, d, n, &info) != RecvError::None) {
            ++st.rx_bad;
            return;
        }
        std::vector<Framed> frames;
        if (parse_records(d + HEADER_LEN, n - HEADER_LEN - TAG_LEN, &frames) != WireError::None) {
            ++st.rx_bad;
            return;
        }
        if (stalled && established()) {
            stalled = false;
            set_state(LinkState::Established);
            Event e;
            e.kind = EventKind::Resumed;
            e.t_us = now;
            emit(std::move(e));
            log(1, "relay link resumed");
        }
        std::vector<Record> deliver;
        for (Framed& f : frames) {
            if (f.rseq) {
                deliver.clear();
                link->recv_r(now, *f.rseq, std::move(f.rec), &deliver);
                for (Record& r : deliver) on_r(now, std::move(r));
            } else {
                on_unreliable(now, std::move(f.rec));
            }
        }
    }

    void on_r(uint64_t now, Record&& r) {
        ++st.r_records_rx;
        if (cfg.log_level >= 2) log(2, "R <- %s", record_name(r));
        Event e;
        e.t_us = now;
        if (std::holds_alternative<Nop>(r)) return;
        if (auto* a = std::get_if<AssocReq>(&r)) {
            (void)a;
            e.kind = EventKind::AssocReq;
        } else if (auto* a = std::get_if<AssocResp>(&r)) {
            if (a->result == assoc_result::OK) {
                ca.valid = true;
                ca.bss = a->bss_epoch;
                ca.ae = a->assoc_epoch;
                ca.aid = a->aid;
                ca.pmax = a->parent_max;
                ca.cmax = a->child_max;
            }
            e.kind = EventKind::AssocResp;
        } else if (auto* d = std::get_if<Disassoc>(&r)) {
            if (is_parent()) {
                if (d->aid >= 1 && d->aid <= 7 &&
                    (d->assoc_epoch == 0 || assoc_ae[d->aid] == d->assoc_epoch)) {
                    assoc_ae[d->aid] = 0;
                    update_budget();
                }
            } else if (ca.valid && (d->assoc_epoch == 0 || d->assoc_epoch == ca.ae)) {
                reset_child_assoc();
                reset_ds_unless_closing();
            }
            e.kind = EventKind::Disassoc;
        } else if (auto* p = std::get_if<ParentState>(&r)) {
            switch (p->state) {
                case parent_state::RESET:
                case parent_state::ENDED:
                    beacon_floor = std::max(beacon_floor, p->bss_epoch);
                    if (ca.valid && ca.bss <= p->bss_epoch) reset_child_assoc();
                    reset_ds_unless_closing();
                    break;
                case parent_state::LOST:
                    // the next parent session may count epochs from 1 again
                    beacon_floor = 0;
                    awaiting_started = true;
                    reset_child_assoc();
                    reset_ds();
                    break;
                case parent_state::STARTED:
                    awaiting_started = false;
                    if (ca.valid && ca.bss < p->bss_epoch) reset_child_assoc();
                    break;
                default:
                    break;
            }
            e.kind = EventKind::ParentState;
        } else if (std::holds_alternative<MemberEvent>(r)) {
            e.kind = EventKind::MemberEvent;
        } else if (auto* rd = std::get_if<WmRound>(&r)) {
            ++st.rounds_rx;
            if (!ca.valid || rd->bss_epoch != ca.bss || rd->assoc_epoch != ca.ae) {
                ++st.rounds_stale;
                return;
            }
            if (emulation_stalled(now)) {
                // the emulation thread has not drained events for longer than
                // T_drop: answering would keep the parent's gate open while
                // every round piles up here for a replay later (verifier,
                // M3a fix round 2). Not answered (the parent sees a silent
                // child, as with a frozen console) and not queued -- whatever
                // the reply mode (M3b: also while auto-reply is off).
                ++st.rounds_withheld_stalled;
                return;
            }
            e.kind = EventKind::Round;
            auto_reply_to(now, *rd, &e.reply);
            // A round that was not answered (auto-reply off) or answered with
            // a null key response is not handed to layer A: a child that is
            // not in MP does not take MP frames (M3a VERIFY_FINAL item 3).
            if (!e.reply.replied || e.reply.null_reply) return;
            batch_replied.push_back(batch.size());
        } else if (auto* rp = std::get_if<WmReply>(&r)) {
            ++st.replies_rx;
            if (!bss_started || rp->bss_epoch != cur_bss || rp->aid < 1 || rp->aid > 7 ||
                assoc_ae[rp->aid] == 0 || assoc_ae[rp->aid] != rp->assoc_epoch) {
                ++st.replies_stale;
                return;
            }
            e.kind = EventKind::Reply;
        } else if (auto* o = std::get_if<DsOpen>(&r)) {
            if (!ds || o->ds_epoch > ds->epoch) {
                Ds x;
                x.epoch = o->ds_epoch;
                x.aid = o->aid;
                x.l = o->l;
                x.k = o->k;
                x.j = o->j;
                x.port = o->port;
                x.data_len = o->data_len;
                x.aid_bitmap = o->aid_bitmap;
                x.next_deliver = o->k;
                x.recv_next = o->k;
                ds = std::move(x);
            }
            e.kind = EventKind::DsOpen;
        } else if (auto* c = std::get_if<DsClose>(&r)) {
            if (ds && ds->epoch == c->ds_epoch) {
                if (c->has_final && is_child() && !ds->closing) {
                    ds->closing = true;
                    ds->final_n = c->final_n;
                    ds->close_deadline_us = now + kDsCloseKeepUs;
                    ds->inputs.clear();
                    ds->party_keys.clear();
                    ++st.ds_close_final_rx;
                    log(1, "relay closed DataSharing ds_epoch %u (reason %u) with final set %u: "
                           "delivered %llu, received up to %llu; kept until every set is delivered",
                        ds->epoch, c->reason, c->final_n, (unsigned long long)ds->next_deliver,
                        (unsigned long long)ds->recv_next);
                    deliver_sets();
                } else if (!ds->closing) {
                    reset_ds();
                }
            }
            e.kind = EventKind::DsClose;
        } else {
            ++st.invalid_records;
            log(1, "unexpected R record %s from the relay", record_name(r));
            return;
        }
        e.rec = std::move(r);
        emit(std::move(e));
    }

    bool ulag_release = false;  // on_unreliable called from release_ulag()
    void release_ulag(uint64_t now) {
        while (!ulag_q.empty() && ulag_q.front().first <= now) {
            Record r = std::move(ulag_q.front().second);
            ulag_q.pop_front();
            ulag_release = true;
            on_unreliable(now, std::move(r));
            ulag_release = false;
        }
    }

    bool emulation_stalled(uint64_t now) const {
        const uint64_t ld = last_drain_us.load(std::memory_order_relaxed);
        return ld != 0 && now > ld && now - ld > t_drop_us;
    }

    // ARM7 auto-reply: answer at once with the head of the reply queue.
    void auto_reply_to(uint64_t now, const WmRound& rd, ChildReplyInfo* info) {
        (void)now;
        if (!auto_reply) {
            ++st.rounds_unanswered;
            info->not_replied = 1;
            return;
        }
        WmReply rep;
        rep.bss_epoch = ca.bss;
        rep.assoc_epoch = ca.ae;
        rep.round = rd.round;
        rep.aid = ca.aid;
        if (null_reply) {
            // a child that left MP but is still associated: one empty
            // packet = the hardware's null key response (no data, no ack)
            Packet nul;
            nul.dest = 1;
            rep.pkts.push_back(std::move(nul));
            queue_r(Record(std::move(rep)), false);
            info->replied = true;
            info->null_reply = true;
            ++st.replies_tx;
            ++st.replies_tx_empty;
            ++st.rounds_null_answered;
            return;
        }
        uint32_t flushed = reply_flush_seq.load(std::memory_order_acquire);
        ReplyEntry ent;
        while (replies.pop(ent)) {
            if (ent.seq <= flushed || ent.assoc_epoch != ca.ae) {
                ++st.reply_entries_discarded;
                continue;
            }
            if (ca.cmax && pkts_total(ent.pkts) > size_t(ca.cmax) + 2) {
                ++st.reply_oversize;
                log(1, "reply #%u is %zu bytes > child_max %u + 2: sent empty", ent.seq,
                    pkts_total(ent.pkts), ca.cmax);
                info->discarded_seq = ent.seq;  // layer A reports it as not sent
                break;
            }
            rep.pkts = std::move(ent.pkts);
            info->from_queue = true;
            info->reply_seq = ent.seq;
            break;
        }
        queue_r(Record(std::move(rep)), false);
        info->replied = true;
        ++st.replies_tx;
        if (info->from_queue) {
            ++st.replies_tx_queued;
        } else {
            ++st.replies_tx_empty;
        }
    }

    void on_unreliable(uint64_t now, Record&& r) {
        if (auto* w = std::get_if<Welcome>(&r)) {
            if (get_state() == LinkState::Connecting) {
                welcomed = true;
                welcome = *w;
                t_drop_us = uint64_t(cfg.t_drop_ms_override ? cfg.t_drop_ms_override
                                                            : (w->t_drop_ms ? w->t_drop_ms : 5000)) *
                            1000;
                set_state(LinkState::Established);
                update_budget();
                while (!pre_welcome.empty()) {
                    on_cmd_send_r(now, pre_welcome.front());
                    pre_welcome.pop_front();
                }
                log(1, "WELCOME: role %s slot %u mode %s t_drop %u ms",
                    w->role == role::PARENT ? "parent" : "child", w->slot,
                    w->mode == mode::LAN ? "lan" : "dedicated", unsigned(t_drop_us / 1000));
                if (cfg.party_nv > 0)
                    log(party_active() ? 1 : 0, "V22 party: %u virtual station(s) of this runner; %s",
                        unsigned(cfg.party_nv),
                        party_active() ? "the relay takes PARTY_INPUT"
                                       : "the relay does NOT take PARTY_INPUT (server_flags 0): their keys are not sent");
                Event e;
                e.kind = EventKind::Welcome;
                e.t_us = now;
                e.rec = std::move(r);
                emit(std::move(e));
            }
        } else if (auto* x = std::get_if<Reject>(&r)) {
            set_state(LinkState::Rejected);
            st.reject_reason = x->reason;
            log(1, "REJECT reason %u", x->reason);
            Event e;
            e.kind = EventKind::Rejected;
            e.t_us = now;
            e.value = x->reason;
            emit(std::move(e));
        } else if (auto* b = std::get_if<Bye>(&r)) {
            set_state(LinkState::Closed);
            log(1, "BYE from the relay, reason %u", b->reason);
            Event e;
            e.kind = EventKind::Bye;
            e.t_us = now;
            e.value = b->reason;
            emit(std::move(e));
        } else if (auto* c = std::get_if<PathChallenge>(&r)) {
            items.push_back(
                OutItem{encode_framed(std::nullopt, Record(PathResponse{c->data})), prio::CONTROL, 0});
        } else if (std::holds_alternative<Beacon>(r) && cfg.ulag_us && !ulag_release) {
            // tests (M3b gate 3): the U lane lags behind the R lane
            ulag_q.emplace_back(now + cfg.ulag_us, std::move(r));
            ++st.ulag_held;
            st.ulag_peak = std::max<uint64_t>(st.ulag_peak, ulag_q.size());
        } else if (auto* b = std::get_if<Beacon>(&r)) {
            ++st.beacons_rx;
            if (awaiting_started || b->bss_epoch <= beacon_floor) {
                ++st.beacons_stale;
                return;
            }
            Event e;
            e.kind = EventKind::Beacon;
            e.t_us = now;
            e.rec = std::move(r);
            emit(std::move(e));
        } else if (auto* s = std::get_if<StatsRecord>(&r)) {
            st.relay_rtt_us = s->rtt_us;
            st.relay_rttvar_us = s->rttvar_us;
            st.relay_loss_ppm = s->loss_ppm;
            Event e;
            e.kind = EventKind::Stats;
            e.t_us = now;
            e.rec = std::move(r);
            emit(std::move(e));
        } else if (auto* ec = std::get_if<Echo>(&r)) {
            if (ec->reply && (ec->nonce & kProbeNonceBit)) {
                ++st.echo_probe_replies;
            } else if (ec->reply) {
                Event e;
                e.kind = EventKind::EchoReply;
                e.t_us = now;
                e.value = ec->nonce;
                emit(std::move(e));
            }
        } else if (auto* set = std::get_if<DsSet>(&r)) {
            on_set(std::move(*set));
        } else if (auto* a = std::get_if<DsAck>(&r)) {
            if (ds && a->ds_epoch == ds->epoch) {
                uint64_t next = a->next;
                while (ds->input_base < next && !ds->inputs.empty()) {
                    ds->inputs.pop_front();
                    if (!ds->party_keys.empty()) ds->party_keys.pop_front();
                    ++ds->input_base;
                }
            }
        } else if (std::holds_alternative<SackExt>(r)) {
            // consumed by the link
        } else {
            ++st.rx_bad;
        }
    }

    void on_set(DsSet&& s) {
        if (!ds || s.ds_epoch != ds->epoch || s.data_len != ds->data_len) {
            ++st.ds_sets_stale;
            return;
        }
        uint64_t n = s.n;
        if (ds->closing && n > ds->final_n) {
            ++st.ds_sets_stale;
            return;
        }
        if (n < ds->recv_next || ds->received.count(n) || n < ds->next_deliver) {
            ++st.ds_sets_dup;
            return;
        }
        if (n >= ds->recv_next + 128) {
            ++st.ds_sets_out_of_window;
            return;
        }
        ++st.ds_sets_rx;
        ds->received.emplace(n, std::move(s));
        while (ds->received.count(ds->recv_next)) ++ds->recv_next;
        deliver_sets();
    }

    void deliver_sets() {
        if (!ds) return;
        for (;;) {
            auto it = ds->received.find(ds->next_deliver);
            if (it == ds->received.end()) break;
            if (!sets.push(it->second)) break;  // the emulation thread is behind
            ds->received.erase(it);
            ++ds->next_deliver;
            ++st.ds_sets_delivered;
        }
    }

    void ds_items(std::vector<OutItem>* v) {
        if (!ds) return;
        uint32_t sack = 0;
        for (auto it = ds->received.upper_bound(ds->recv_next); it != ds->received.end(); ++it) {
            if (it->first >= ds->recv_next + 33) break;
            sack |= 1u << (it->first - ds->recv_next - 1);
        }
        v->push_back(OutItem{encode_framed(std::nullopt, Record(DsAck{ds->epoch,
                                                                      uint32_t(ds->recv_next), sack})),
                             prio::F, kDsItemKey});
        if (ds->closing) return;   // M6 fix: a closed session takes no inputs
        size_t dl = ds->data_len;
        if (party_active()) {
            // V22 (V22_PARTY_NET.md §2.2, client.rs ds_items party branch):
            // PARTY_INPUT [a,b] + DS_INPUT [a,b] as ONE item, keys first, so
            // the link can never put them into different datagrams; the pair
            // stays within MAX_RECORD
            const size_t nv = cfg.party_nv;
            const size_t per = std::clamp<size_t>((MAX_RECORD - 2 * (3 + 12)) / (dl + 2 * nv), 1, 255);
            size_t i = 0;
            while (i < ds->inputs.size()) {
                const size_t cnt = std::min(ds->inputs.size() - i, per);
                const uint32_t first_i = uint32_t(ds->input_base + i);
                PartyInput pin;
                pin.ds_epoch = ds->epoch;
                pin.first_i = first_i;
                pin.count = uint8_t(cnt);
                pin.nv = uint8_t(nv);
                pin.keys.reserve(cnt * nv);
                DsInput in;
                in.ds_epoch = ds->epoch;
                in.first_i = first_i;
                in.count = uint8_t(cnt);
                in.data_len = ds->data_len;
                in.data.reserve(cnt * dl);
                for (size_t k = i; k < i + cnt; ++k) {
                    in.data.insert(in.data.end(), ds->inputs[k].begin(), ds->inputs[k].end());
                    const std::vector<uint16_t>* keys = k < ds->party_keys.size() ? &ds->party_keys[k] : nullptr;
                    for (size_t v = 0; v < nv; ++v)
                        pin.keys.push_back(keys && v < keys->size() ? uint16_t((*keys)[v] & PARTY_KEY_MASK) : 0);
                }
                std::vector<uint8_t> bytes = encode_framed(std::nullopt, Record(std::move(pin)));
                encode_framed_into(bytes, std::nullopt, Record(std::move(in)));
                v->push_back(OutItem{std::move(bytes), prio::F, kDsItemKey});
                ++st.ds_input_records_tx;
                ++st.party_input_records_tx;
                i += cnt;
            }
            return;
        }
        size_t per_rec = std::clamp<size_t>((MAX_RECORD - 3 - 12) / dl, 1, 255);
        size_t i = 0;
        while (i < ds->inputs.size()) {
            size_t cnt = std::min(ds->inputs.size() - i, per_rec);
            DsInput in;
            in.ds_epoch = ds->epoch;
            in.first_i = uint32_t(ds->input_base + i);
            in.count = uint8_t(cnt);
            in.data_len = ds->data_len;
            in.data.reserve(cnt * dl);
            for (size_t k = i; k < i + cnt; ++k)
                in.data.insert(in.data.end(), ds->inputs[k].begin(), ds->inputs[k].end());
            v->push_back(OutItem{encode_framed(std::nullopt, Record(std::move(in))), prio::F,
                                 kDsItemKey});
            ++st.ds_input_records_tx;
            i += cnt;
        }
    }

    // ------------------------------------------------ send path
    void flush(uint64_t now, bool force) {
        if (!established()) return;
        while (!r_backlog.empty() && link->queue_r(r_backlog.front().first, r_backlog.front().second))
            r_backlog.pop_front();
        auto dl = link->next_deadline(now);
        if (dl && *dl <= now) link->on_timers(now);
        if (ds && ds->closing && now >= ds->close_deadline_us) {
            ++st.ds_close_expired;
            log(1, "closing DataSharing ds_epoch %u: deadline, delivered up to %llu of final %llu",
                ds->epoch, (unsigned long long)ds->next_deliver, (unsigned long long)ds->final_n);
            reset_ds();
        }
        bool f = force || frame_due || now >= link->last_tx_us + cfg.keepalive_us;
        // M5 fix round: the DS items are due at least once per frame period
        // on their own clock. `f` alone missed them: MP rounds, replies and
        // ack-only datagrams keep last_tx_us fresh, so after the datagrams
        // carrying a station's last inputs were lost, nothing repeated them
        // while it waited (without new inputs) for the set that needs them.
        const bool ds_due = ds && (f || now >= ds->items_tx_us + cfg.keepalive_us);
        std::vector<OutItem> its = std::move(items);
        items.clear();
        bool beacon_queued = false;
        if (beacon_live && now >= beacon_next_tx) {
            its.push_back(OutItem{beacon_framed, prio::U, kBeaconKey});
            beacon_queued = true;
        }
        if (ds_due) ds_items(&its);
        if (its.empty() && !f && !link->wants_flush(now)) return;
        for (size_t i = 0; i < its.size(); ++i) {
            if (!(its[i].key & (kDsItemKey | kBeaconKey))) its[i].key = i;
        }
        BuildResult res = link->build(now, its, f);
        bool beacon_unsent = false, ds_unsent = false;
        for (uint64_t k : res.unsent_keys) {
            if (k & kDsItemKey) ds_unsent = true;
            if (k == kBeaconKey) {
                beacon_unsent = true;
            } else if (!(k & kDsItemKey) && k < its.size() && its[k].prio < prio::REDUNDANT) {
                items.push_back(std::move(its[k]));  // retry (budget)
            }
        }
        if (beacon_queued && !beacon_unsent) {
            beacon_next_tx = now + kBeaconRepeatUs;
            ++st.beacons_tx;
        }
        if (ds_due && !ds_unsent && !res.datagrams.empty()) {
            ds->items_tx_us = now;
            ++st.ds_item_flushes;
            if (!f) ++st.ds_item_repeats;  // due on the DS clock only
            // M6 fix: every set up to the final one delivered, and this
            // datagram carried the ack of the last one (ends the relay's drain)
            if (ds->closing && ds->next_deliver > ds->final_n) {
                ++st.ds_close_drained;
                reset_ds();
            }
        }
        if (!res.datagrams.empty()) {
            frame_due = false;
            for (auto& d : res.datagrams) send_out(now, std::move(d));
            if (!rounds_untraced.empty()) {
                for (uint32_t r : rounds_untraced) {
                    Event e;
                    e.kind = EventKind::RoundSent;
                    e.t_us = now;
                    e.value = r;
                    emit(std::move(e));
                }
                rounds_untraced.clear();
            }
        }
    }

    void send_hello(uint64_t now) {
        Header h = link->make_header(now, KIND_HELLO);
        Hello hello;
        hello.proto = PROTO_VERSION;
        hello.ticket_id = cfg.ticket.id;
        hello.mac = cfg.mac;
        hello.build_hash = cfg.build_hash;
        hello.rom_sha1 = cfg.rom_sha1;
        hello.client_time_ms = client_time_ms;
        std::vector<uint8_t> d = build_hello(h, hello, link->tx_key());
        link->note_sent(now, d.size());
        send_out(now, std::move(d));
        last_hello_us = now;
        ++st.hello_tx;
    }

    void send_bye_now(uint64_t now) {
        if (!established()) return;
        std::vector<OutItem> its;
        its.push_back(OutItem{encode_framed(std::nullopt, Record(Bye{bye_reason::QUIT})),
                              prio::CONTROL, 0});
        // BYE bypasses the budget and the impairment: it is the last word.
        link->cfg.budget_per_frame = 1000;
        BuildResult res = link->build(now + 100, its, true);
        for (auto& d : res.datagrams) send_raw(d);
    }

    void go_disconnected(uint64_t now, uint32_t silent_ms) {
        (void)now;
        if (get_state() == LinkState::Disconnected) return;
        set_state(LinkState::Disconnected);
        reset_child_assoc();
        reset_ds();
        log(1, "relay silent for %u ms: disconnected", silent_ms);
        Event e;
        e.kind = EventKind::Disconnected;
        e.t_us = now;
        e.value = silent_ms;
        emit(std::move(e));
    }

    void timers(uint64_t now) {
        LinkState s = get_state();
        if (s == LinkState::Connecting) {
            if (cfg.connect_timeout_ms && connect_start_us &&
                now >= connect_start_us + uint64_t(cfg.connect_timeout_ms) * 1000) {
                // no relay answered: the session is dead (layer A logs it and
                // the game finds no room), and nothing keeps queueing
                const uint32_t ms = uint32_t((now - connect_start_us) / 1000);
                ++st.connect_timeouts;
                st.pre_welcome_dropped += pre_welcome.size();
                pre_welcome.clear();
                set_state(LinkState::Disconnected);
                log(1, "no WELCOME/REJECT from the relay after %u ms: giving up", ms);
                Event e;
                e.kind = EventKind::Disconnected;
                e.t_us = now;
                e.value = ms;
                emit(std::move(e));
                return;
            }
            if (last_hello_us == 0 || now >= last_hello_us + kHelloIntervalUs) send_hello(now);
            return;
        }
        if (s != LinkState::Established && s != LinkState::Stalled) return;
        uint64_t silent = now > link->last_rx_us ? now - link->last_rx_us : 0;
        if (silent > t_drop_us) {
            go_disconnected(now, uint32_t(silent / 1000));
            return;
        }
        if (silent >= kProbeUs && now >= last_probe_us + kProbeUs) {
            last_probe_us = now;
            ++st.echo_probes;
            items.push_back(OutItem{encode_framed(std::nullopt,
                                                  Record(Echo{kProbeNonceBit | (++probe_nonce & 0x7FFFFFFFu), false})),
                                    prio::U, 0});
        }
        if (!stalled && silent > cfg.stall_us) {
            stalled = true;
            set_state(LinkState::Stalled);
            log(1, "relay silent for %llu ms: stalled", (unsigned long long)(silent / 1000));
            Event e;
            e.kind = EventKind::Stalled;
            e.t_us = now;
            e.value = uint32_t(silent / 1000);
            emit(std::move(e));
        }
    }

    uint64_t next_deadline(uint64_t now) {
        uint64_t dl = now + 50000;
        auto m = [&dl](uint64_t t) { dl = std::min(dl, t); };
        LinkState s = get_state();
        if (s == LinkState::Connecting) {
            m(last_hello_us + kHelloIntervalUs);
            if (cfg.connect_timeout_ms && connect_start_us)
                m(connect_start_us + uint64_t(cfg.connect_timeout_ms) * 1000);
        } else if (s == LinkState::Established || s == LinkState::Stalled) {
            if (auto d = link->next_deadline(now)) m(*d);
            m(std::max(link->last_tx_us + cfg.keepalive_us, link->token_ready_at(now)));
            m(link->last_rx_us + (stalled ? t_drop_us : cfg.stall_us) + 1);
            m(std::max(link->last_rx_us + kProbeUs, last_probe_us + kProbeUs));
            if (beacon_live) m(beacon_next_tx);
            if (ds) m(std::max(ds->items_tx_us + cfg.keepalive_us, link->token_ready_at(now)));
            // budget-deferred items / a forced frame datagram wait for a token
            // (the R backlog waits for acks, which arrive as datagrams)
            if (!items.empty() || frame_due) m(std::max(now + 100, link->token_ready_at(now)));
        }
        m(up.next_due());
        m(down.next_due());
        if (!ulag_q.empty()) m(ulag_q.front().first);
        if (stalled_beacon || stalled_stats) m(now + 20000);  // release after the stall
        return dl;
    }

    void receive_all(uint64_t now) {
        uint8_t buf[2048];
        for (int i = 0; i < 512; ++i) {
            sockaddr_in from{};
            socklen_type fl = sizeof(from);
            int n = int(recvfrom(sock, reinterpret_cast<char*>(buf), int(sizeof(buf)), 0,
                                 reinterpret_cast<sockaddr*>(&from), &fl));
            if (n < 0) {
                int e = sock_err();
                if (err_would_block(e)) break;
                ++st.rx_sock_errors;  // WSAECONNRESET / ECONNREFUSED: keep going
                continue;
            }
            if (n == 1 && buf[0] == kWakeByte && same_addr(from, wake_addr)) {
                ++st.wake_rx;
                continue;
            }
            if (!same_addr(from, server)) {
                ++st.rx_foreign;
                continue;
            }
            if (down.active()) {
                down.submit(now, std::vector<uint8_t>(buf, buf + n));
            } else {
                process_one(now, buf, size_t(n));
            }
        }
    }

    // Process one datagram and flush at once (the child's auto-reply and
    // any path response leave in the same loop iteration).
    void process_one(uint64_t now, uint8_t* d, size_t n) {
        handle_datagram(now, d, n);
        if (established()) {
            uint64_t t = mono_us();
            flush(t, false);
            if (!batch_replied.empty()) {
                uint64_t tx = mono_us();
                for (size_t idx : batch_replied) {
                    if (idx < batch.size()) {
                        batch[idx].reply.tx_us = tx;
                        st.auto_reply_us.add(tx - batch[idx].t_us);
                    }
                }
            }
        }
        flush_events();
    }

    void publish(uint64_t now, bool force) {
        if (!force && now < last_publish + kPublishUs) return;
        last_publish = now;
        std::lock_guard<std::mutex> g(snap_mu);
        ClientStats s = st;
        s.state = get_state();
        s.welcomed = welcomed;
        s.role = welcomed ? welcome.role : 0xFF;
        s.slot = welcomed ? welcome.slot : 0xFF;
        s.t_drop_ms = uint32_t(t_drop_us / 1000);
        s.session_id = sid;
        if (link) {
            srtt_pub.store(link->rtt.samples() ? link->rtt.srtt_us() : 0, std::memory_order_relaxed);
            s.srtt_us = link->rtt.srtt_us();
            s.rttvar_us = link->rtt.rttvar_us();
            s.min_rtt_us = link->rtt.min_us();
            s.latest_rtt_us = link->rtt.latest_us();
            s.rtt_samples = link->rtt.samples();
            s.link = link->stats;
        }
        s.r_backlog = r_backlog.size();
        s.wake_tx = wake_tx.load(std::memory_order_relaxed);
        s.cmd_spill_peak = cmd_spill_peak.load(std::memory_order_relaxed);
        s.sim_up = up.stats;
        s.sim_down = down.stats;
        s.sim_up_desc = up.active() ? up.config().describe() : "";
        s.sim_down_desc = down.active() ? down.config().describe() : "";
        s.crypto_backend = LaneKey::backend();
        s.party_nv = cfg.party_nv;
        s.party_active = party_active();
        snap = std::move(s);
    }

    // Sleep until the socket is readable or `us` elapsed. select() keeps
    // microsecond timeouts (macOS/Linux; Windows rounds to the system timer,
    // see the report); on POSIX an fd >= FD_SETSIZE cannot go into an fd_set,
    // so poll() (millisecond timeout, rounded up) takes over.
    void wait_readable(uint64_t us) {
#ifndef _WIN32
        if (sock >= FD_SETSIZE) {
            pollfd pf{};
            pf.fd = sock;
            pf.events = POLLIN;
            poll(&pf, 1, int(std::min<uint64_t>((us + 999) / 1000, 1000)));
            return;
        }
#endif
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(sock, &rs);
        timeval tv;
        tv.tv_sec = long(us / 1000000);
        tv.tv_usec = long(us % 1000000);
        select(int(sock) + 1, &rs, nullptr, nullptr, &tv);
    }

    void run() {
        set_net_thread_priority();
        std::vector<std::vector<uint8_t>> due;
        while (!stop_req.load(std::memory_order_acquire)) {
            uint64_t now = mono_us();
            process_commands(now);
            receive_all(now);
            now = mono_us();
            due.clear();
            down.pop_due(now, &due);
            for (auto& d : due) process_one(mono_us(), d.data(), d.size());
            now = mono_us();
            timers(now);
            flush(now, false);
            due.clear();
            up.pop_due(now, &due);
            for (auto& d : due) send_raw(d);
            if (get_state() == LinkState::Established || get_state() == LinkState::Stalled)
                deliver_sets();
            if (!ulag_q.empty()) release_ulag(mono_us());
            flush_events();
            publish(now, false);
            // sleep until the next deadline, a datagram or a wake-up
            uint64_t dl = next_deadline(now);
            // Lost-wake-up guard (M3a fix): wake_pending is cleared on every
            // entry to the sleep path, after net_sleeping is raised and before
            // the queue check. Every wake byte sent before this point is either
            // consumed already (receive_all) or still queued on the socket,
            // where it ends the wait at once; every producer after it sees
            // net_sleeping with the flag clear and sends its byte. (Clearing
            // only after a real sleep let a flag set in the window below
            // survive the `continue` into a later sleep whose wake() then sent
            // nothing: the command waited for a timer, 2 .. 50 ms.)
            net_sleeping.store(true, std::memory_order_seq_cst);
            wake_pending.store(false, std::memory_order_seq_cst);
            std::atomic_thread_fence(std::memory_order_seq_cst);
            if (!cmds.empty() || stop_req.load(std::memory_order_acquire)) {
                net_sleeping.store(false, std::memory_order_seq_cst);
                wake_pending.store(false, std::memory_order_seq_cst);
                continue;
            }
            uint64_t now2 = mono_us();
            uint64_t wait = dl > now2 ? dl - now2 : 0;
            if (wait > 0) wait_readable(wait);
            net_sleeping.store(false, std::memory_order_seq_cst);
            wake_pending.store(false, std::memory_order_release);
        }
        uint64_t now = mono_us();
        process_commands(now);
        flush(now, false);
        due.clear();
        up.pop_due(UINT64_MAX, &due);  // what the sim still holds goes out now
        for (auto& d : due) send_raw(d);
        if (bye_on_stop.load()) send_bye_now(mono_us());
        flush_events();
        if (get_state() != LinkState::Rejected && get_state() != LinkState::Disconnected)
            set_state(LinkState::Closed);
        publish(mono_us(), true);
    }
};

// ------------------------------------------------------------------ Client

Client::Client() : d_(new Impl) {}

Client::~Client() { stop(true); }

bool Client::start(const Config& cfg, std::string* err) {
    api_tap("start", nullptr, cfg.local ? 1 : 0, cfg.slot_hint);
    if (running()) {
        if (err) *err = "already running";
        return false;
    }
    d_.reset(new Impl);
    Impl& I = *d_;
    I.cfg = cfg;
    if (cfg.local) {
        // Y1 party mode: no socket, no thread; the peer answers in-process
        I.local = cfg.local;
        I.local->start(cfg);
        I.set_state(LinkState::Established);
        return true;
    }
    if (!cfg.have_ticket) {
        if (err) *err = "no ticket";
        return false;
    }
    ImpairConfig iu, idn;
    std::string e;
    if (!cfg.sim_up.empty() && !ImpairConfig::parse(cfg.sim_up, &iu, &e)) {
        if (err) *err = "sim_up: " + e;
        return false;
    }
    if (!cfg.sim_down.empty() && !ImpairConfig::parse(cfg.sim_down, &idn, &e)) {
        if (err) *err = "sim_down: " + e;
        return false;
    }
    if (!iu.seed_given) iu.seed = 1 + cfg.slot_hint;
    if (!idn.seed_given) idn.seed = 1 + cfg.slot_hint;
    I.up = Impairer(iu);
    I.down = Impairer(idn);
    I.up.set_label('U');
    I.down.set_label('D');
    if (!net_init()) {
        if (err) *err = "WSAStartup failed";
        return false;
    }
    I.net_inited = true;
    if (cfg.server_resolved) {
        std::memcpy(&I.server, cfg.server_sockaddr.data(), sizeof(I.server));
    } else if (!resolve_ipv4(cfg.server, &I.server, err)) {
        net_fini();
        I.net_inited = false;
        return false;
    }
    I.sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (I.sock == kBadSock) {
        if (err) *err = "socket() failed: " + std::to_string(sock_err());
        net_fini();
        I.net_inited = false;
        return false;
    }
#ifdef _WIN32
    {
        BOOL off = FALSE;
        DWORD ret = 0;
        WSAIoctl(I.sock, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
    }
#endif
    {
        int sz = 1 << 20;  // bursts of rounds/replies must not overflow the kernel queue
        setsockopt(I.sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&sz), sizeof(sz));
        setsockopt(I.sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sz), sizeof(sz));
    }
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(cfg.local_port);
    if (::bind(I.sock, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0) {
        if (err) *err = "bind(udp " + std::to_string(cfg.local_port) + ") failed: " +
                        std::to_string(sock_err());
        sock_close(I.sock);
        I.sock = kBadSock;
        net_fini();
        I.net_inited = false;
        return false;
    }
    sockaddr_in bound{};
    socklen_type bl = sizeof(bound);
    getsockname(I.sock, reinterpret_cast<sockaddr*>(&bound), &bl);
    I.wake_addr = sockaddr_in{};
    I.wake_addr.sin_family = AF_INET;
    I.wake_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    I.wake_addr.sin_port = bound.sin_port;
    if (!sock_nonblock(I.sock)) {
        if (err) *err = "non-blocking socket setup failed";
        sock_close(I.sock);
        I.sock = kBadSock;
        net_fini();
        I.net_inited = false;
        return false;
    }
    I.sid = random_u64();
    I.client_time_ms = unix_ms();
    LinkConfig lc;
    lc.budget_per_frame = cfg.budget_per_frame;
    SessionKeys keys = cfg.ticket.session_keys(I.sid);
    I.link.reset(new Link(lc, I.sid, keys.c2s, keys.s2c));
    I.connect_start_us = mono_us();
    I.set_state(LinkState::Connecting);
    I.log(1, "start: server %s local udp %u session %016" PRIx64 " crypto %s", cfg.server.c_str(),
          unsigned(ntohs(bound.sin_port)), I.sid, LaneKey::backend());
    if (I.up.active()) I.log(1, "sim up (runner->relay): %s", I.up.config().describe().c_str());
    if (I.down.active())
        I.log(1, "sim down (relay->runner): %s", I.down.config().describe().c_str());
    I.publish(mono_us(), true);
    I.thr = std::thread([this] { d_->run(); });
    return true;
}

void Client::stop(bool bye) {
    api_tap("stop", nullptr, bye ? 1 : 0);
    if (!d_) return;
    Impl& I = *d_;
    if (I.local) {  // Y1 party mode
        I.local->stop();
        I.local.reset();
        I.set_state(LinkState::Closed);
        return;
    }
    if (I.thr.joinable()) {
        I.bye_on_stop.store(bye);
        I.stop_req.store(true, std::memory_order_release);
        I.net_sleeping.store(true);
        I.wake_pending.store(false);
        I.wake();
        I.thr.join();
        I.net_sleeping.store(false);
    }
    if (I.sock != kBadSock) {
        sock_close(I.sock);
        I.sock = kBadSock;
    }
    if (I.net_inited) {
        net_fini();
        I.net_inited = false;
    }
}

bool Client::running() const { return d_ && (d_->thr.joinable() || d_->local); }

bool Client::wait_established(int timeout_ms) {
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        LinkState s = state();
        if (s == LinkState::Established || s == LinkState::Stalled) return true;
        if (s != LinkState::Connecting) return false;
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

LinkState Client::state() const { return d_->get_state(); }
uint64_t Client::now_us() const { return mono_us(); }
uint64_t Client::session_id() const { return d_->sid; }
uint64_t Client::srtt_us() const { return d_->srtt_pub.load(std::memory_order_relaxed); }

namespace {
bool closed_state(LinkState s) {
    return s == LinkState::Idle || s == LinkState::Closed || s == LinkState::Rejected ||
           s == LinkState::Disconnected;
}
}  // namespace

bool Client::parent_state(const ParentState& ps) {
    if (g_api_tap) { const Record r_(ps); api_tap("parent_state", &r_); }
    if (d_->local) return d_->local->parent_state(ps);
    if (closed_state(state())) return false;
    ParentState p = ps;
    if (p.max_entry > MAX_AID) p.max_entry = MAX_AID;
    Record r(p);
    if (!record_valid(r)) return false;
    Command c;
    c.op = Command::Op::SendR;
    c.rec = std::move(r);
    d_->submit(std::move(c));
    return true;
}

bool Client::publish_beacon(const Beacon& b) {
    if (g_api_tap) { const Record r_(b); api_tap("publish_beacon", &r_); }
    if (d_->local) return d_->local->publish_beacon(b);
    if (closed_state(state())) return false;
    if (b.flags > 3 || b.pparam.size() > PPARAM_MAX || b.ginfo.size() > GINFO_MAX) return false;
    Command c;
    c.op = Command::Op::Beacon;
    c.rec = b;
    d_->submit(std::move(c));
    return true;
}

void Client::withdraw_beacon() {
    api_tap("withdraw_beacon");
    if (d_->local) return d_->local->withdraw_beacon();
    Command c;
    c.op = Command::Op::WithdrawBeacon;
    d_->submit(std::move(c));
}

bool Client::assoc_respond(const AssocResp& a) {
    if (g_api_tap) { const Record r_(a); api_tap("assoc_respond", &r_); }
    if (d_->local) return d_->local->assoc_respond(a);
    if (closed_state(state())) return false;
    Record r(a);
    if (!record_valid(r)) return false;
    Command c;
    c.op = Command::Op::SendR;
    c.rec = std::move(r);
    d_->submit(std::move(c));
    return true;
}

bool Client::send_round(const WmRound& rd) {
    if (g_api_tap) { const Record r_(rd); api_tap("send_round", &r_); }
    if (d_->local) return d_->local->send_round(rd);
    if (closed_state(state())) return false;
    if (rd.assoc_epoch != 0 || rd.flags != 0 || !pkts_valid(rd.pkts)) return false;
    Command c;
    c.op = Command::Op::SendR;
    c.rec = rd;
    d_->submit(std::move(c));
    return true;
}

bool Client::assoc_request(const AssocReq& a) {
    if (g_api_tap) { const Record r_(a); api_tap("assoc_request", &r_); }
    if (d_->local) return false;  // party mode: this station is always the parent
    if (closed_state(state())) return false;
    AssocReq x = a;
    x.assoc_epoch = 0;
    x.child_slot = NO_SLOT;
    Command c;
    c.op = Command::Op::SendR;
    c.rec = x;
    d_->submit(std::move(c));
    return true;
}

void Client::child_auto_reply(bool on) {
    api_tap("child_auto_reply", nullptr, on ? 1 : 0);
    if (d_->local) return;
    Command c;
    c.op = Command::Op::AutoReply;
    c.flag = on;
    d_->submit(std::move(c));
}

void Client::child_null_reply(bool on) {
    api_tap("child_null_reply", nullptr, on ? 1 : 0);
    if (d_->local) return;
    Command c;
    c.op = Command::Op::NullReply;
    c.flag = on;
    d_->submit(std::move(c));
}

uint32_t Client::child_reply_mode(bool auto_reply, bool null_reply) {
    if (d_->local) {
        api_tap("child_reply_mode", nullptr, auto_reply ? 1 : 0, null_reply ? 1 : 0, 1);
        return 1;
    }
    Command c;
    c.op = Command::Op::ReplyMode;
    c.flag = auto_reply;
    c.data.push_back(null_reply ? 1 : 0);
    uint32_t tok = d_->marker_next++;
    if (!tok) tok = d_->marker_next++;
    c.value = tok;
    d_->submit(std::move(c));
    api_tap("child_reply_mode", nullptr, auto_reply ? 1 : 0, null_reply ? 1 : 0, tok);
    return tok;
}

uint32_t Client::push_reply(uint32_t assoc_epoch, std::vector<Packet> pkts) {
    const auto tap = [&](int64_t ret, const std::vector<Packet>& p) {
        if (!g_api_tap) return;
        ApiCall c;
        c.name = "push_reply";
        c.pkts = &p;
        c.a = assoc_epoch;
        c.ret = ret;
        g_api_tap(c);
    };
    if (d_->local) { tap(0, pkts); return 0; }
    if (!pkts_valid(pkts)) { tap(0, pkts); return 0; }
    ReplyEntry e;
    e.seq = d_->reply_next_seq;
    e.assoc_epoch = assoc_epoch;
    e.pkts = std::move(pkts);
    if (!d_->replies.push(e)) { tap(0, e.pkts); return 0; }
    tap(int64_t(d_->reply_next_seq), e.pkts);
    return d_->reply_next_seq++;
}

void Client::clear_replies() {
    api_tap("clear_replies");
    d_->reply_flush_seq.store(d_->reply_next_seq - 1, std::memory_order_release);
}

bool Client::disassoc(const Disassoc& dd) {
    if (g_api_tap) { const Record r_(dd); api_tap("disassoc", &r_); }
    if (d_->local) return d_->local->disassoc(dd);
    if (closed_state(state())) return false;
    Record r(dd);
    if (!record_valid(r)) return false;
    Command c;
    c.op = Command::Op::SendR;
    c.rec = std::move(r);
    d_->submit(std::move(c));
    return true;
}

void Client::frame() {
    api_tap("frame");
    if (d_->local) return d_->local->frame();
    Command c;
    c.op = Command::Op::Frame;
    d_->submit(std::move(c));
}

void Client::send_echo(uint32_t nonce) {
    api_tap("send_echo", nullptr, nonce);
    if (d_->local) return;
    Command c;
    c.op = Command::Op::Echo;
    c.value = nonce;
    d_->submit(std::move(c));
}

bool Client::ds_open(const DsOpen& o) {
    if (g_api_tap) { const Record r_(o); api_tap("ds_open", &r_); }
    if (d_->local) return d_->local->ds_open(o);
    if (closed_state(state())) return false;
    Record r(o);
    if (!record_valid(r)) return false;
    Command c;
    c.op = Command::Op::SendR;
    c.rec = std::move(r);
    d_->submit(std::move(c));
    return true;
}

bool Client::ds_close(const DsClose& o) {
    if (g_api_tap) { const Record r_(o); api_tap("ds_close", &r_); }
    if (d_->local) return d_->local->ds_close(o);
    if (closed_state(state())) return false;
    Record r(o);
    if (!record_valid(r)) return false;
    Command c;
    c.op = Command::Op::SendR;
    c.rec = std::move(r);
    d_->submit(std::move(c));
    return true;
}

namespace {
// V22: the virtual stations' keys of one input, sampled now (emulation thread)
std::vector<uint16_t> sample_party_keys(const Config& cfg, uint64_t index) {
    std::vector<uint16_t> k;
    if (cfg.party_nv == 0 || !cfg.party_keys) return k;
    k.assign(cfg.party_nv, 0);
    cfg.party_keys(index, k.data());
    for (uint16_t& x : k) x = uint16_t(x & PARTY_KEY_MASK);
    return k;
}
}  // namespace

bool Client::ds_push_input(std::vector<uint8_t> data) {
    if (g_api_tap) {
        ApiCall c;
        c.name = "ds_push_input";
        c.data = &data;
        c.a = UINT64_MAX;
        c.b = UINT64_MAX;
        g_api_tap(c);
    }
    if (d_->local) return false;  // party mode: layer C pushes with epoch + index
    if (data.empty() || data.size() > DS_DATA_MAX) return false;
    Command c;
    c.op = Command::Op::DsInput;
    c.data = std::move(data);
    c.keys = sample_party_keys(d_->cfg, UINT64_MAX);
    d_->submit(std::move(c));
    return true;
}

bool Client::ds_push_input(uint32_t ds_epoch, uint64_t index, std::vector<uint8_t> data) {
    if (g_api_tap) {
        ApiCall c;
        c.name = "ds_push_input";
        c.data = &data;
        c.a = ds_epoch;
        c.b = index;
        g_api_tap(c);
    }
    if (d_->local) return d_->local->ds_push_input(ds_epoch, index, std::move(data));
    if (data.empty() || data.size() > DS_DATA_MAX) return false;
    Command c;
    c.op = Command::Op::DsInput;
    c.flag = true;
    c.value = ds_epoch;
    c.index = index;
    c.data = std::move(data);
    c.keys = sample_party_keys(d_->cfg, index);
    d_->submit(std::move(c));
    return true;
}

bool Client::ds_take_set(DsSet* out) {
    const bool got = d_->local ? d_->local->ds_take_set(out) : d_->sets.pop(*out);
    if (got && ds_tap_slot().set) ds_tap_slot().set(*out);  // V22 replays (observer only)
    if (got && g_api_tap) {
        ApiCall c;
        c.name = "ds_take_set";
        c.set = out;
        c.ret = 1;
        g_api_tap(c);
    }
    return got;
}

bool Client::poll_event(Event* out) {
    bool got = false;
    if (d_->local) {
        got = d_->local->poll_event(out);
    } else {
        d_->last_drain_us.store(mono_us(), std::memory_order_relaxed);
        d_->flush_cmd_spill();
        got = d_->events.pop(*out);
    }
    if (got && out->kind == EventKind::DsOpen && ds_tap_slot().open)  // V22 replays (observer only)
        ds_tap_slot().open(std::get<DsOpen>(out->rec));
    if (got && g_api_tap) {
        ApiCall c;
        c.name = "poll_event";
        c.ev = out;
        c.ret = 1;
        g_api_tap(c);
    }
    return got;
}

size_t Client::pending_events() const {
    if (d_->local) return d_->local->pending_events();
    return d_->events.size();
}

void Client::set_dormant(bool on) {
    api_tap("set_dormant", nullptr, on ? 1 : 0);
    if (d_->local) return;
    Command c;
    c.op = Command::Op::Dormant;
    c.flag = on;
    d_->submit(std::move(c));
}

bool Client::test_send_raw(const Record& r, bool sparse) {
    if (d_->local) return false;
    Command c;
    c.rec = r;
    c.flag = sparse;
    c.op = record_lane(r) == Lane::R ? Command::Op::RawR : Command::Op::RawU;
    d_->submit(std::move(c));
    return true;
}

ClientStats Client::stats() const {
    std::lock_guard<std::mutex> g(d_->snap_mu);
    return d_->snap;
}

std::string Client::stats_json() const {
    if (d_->local) return d_->local->stats_json();
    ClientStats s = stats();
    char b[4096];
    const LinkStats& l = s.link;
    std::snprintf(
        b, sizeof(b),
        "{\"state\":\"%s\",\"role\":%d,\"slot\":%d,\"session\":\"%016" PRIx64
        "\",\"crypto\":\"%s\",\"srtt_us\":%" PRIu64 ",\"rttvar_us\":%" PRIu64
        ",\"min_rtt_us\":%" PRIu64 ",\"rtt_samples\":%" PRIu64 ",\"rx_loss_ppm\":%u,"
        "\"relay_rtt_us\":%u,\"relay_loss_ppm\":%u,\"dgrams_tx\":%" PRIu64 ",\"dgrams_rx\":%" PRIu64
        ",\"bytes_tx\":%" PRIu64 ",\"bytes_rx\":%" PRIu64 ",\"bad_tag\":%" PRIu64
        ",\"replayed\":%" PRIu64 ",\"rx_bad\":%" PRIu64 ",\"rx_foreign\":%" PRIu64
        ",\"budget_deferred\":%" PRIu64 ",\"ack_only_tx\":%" PRIu64 ",\"r_queued\":%" PRIu64
        ",\"r_retx\":%" PRIu64 ",\"r_rto_events\":%" PRIu64 ",\"r_tlp\":%" PRIu64
        ",\"r_rx_dup\":%" PRIu64 ",\"r_rx_buffered\":%" PRIu64 ",\"r_delivered\":%" PRIu64
        ",\"r_backlog\":%" PRIu64 ",\"r_backlog_peak\":%" PRIu64 ",\"rounds_tx\":%" PRIu64
        ",\"rounds_rx\":%" PRIu64 ",\"rounds_stale\":%" PRIu64 ",\"rounds_unanswered\":%" PRIu64
        ",\"rounds_withheld_stalled\":%" PRIu64 ",\"rounds_null_answered\":%" PRIu64
        ",\"markers\":%" PRIu64 ",\"stalled_coalesced\":%" PRIu64 ",\"ulag_held\":%" PRIu64
        ",\"replies_tx\":%" PRIu64 ",\"replies_tx_queued\":%" PRIu64 ",\"replies_tx_empty\":%" PRIu64
        ",\"reply_entries_discarded\":%" PRIu64 ",\"reply_oversize\":%" PRIu64
        ",\"replies_rx\":%" PRIu64 ",\"replies_stale\":%" PRIu64 ",\"beacons_tx\":%" PRIu64
        ",\"beacons_rx\":%" PRIu64 ",\"beacons_stale\":%" PRIu64 ",\"role_violations\":%" PRIu64
        ",\"events_total\":%" PRIu64 ",\"events_spill_peak\":%" PRIu64 ",\"wake_tx\":%" PRIu64
        ",\"wake_rx\":%" PRIu64 ",\"auto_reply_us\":{\"n\":%" PRIu64 ",\"p50\":%" PRIu64
        ",\"p99\":%" PRIu64 ",\"max\":%" PRIu64 "},\"ds_sets_rx\":%" PRIu64
        ",\"ds_sets_delivered\":%" PRIu64 ",\"ds_inputs_queued\":%" PRIu64
        ",\"ds_inputs_dropped\":%" PRIu64 ",\"ds_inputs_stale_epoch\":%" PRIu64
        ",\"ds_input_index_errors\":%" PRIu64 ",\"ds_input_records_tx\":%" PRIu64
        ",\"ds_item_flushes\":%" PRIu64 ",\"ds_item_repeats\":%" PRIu64
        ",\"ds_close_final_rx\":%" PRIu64 ",\"ds_close_drained\":%" PRIu64
        ",\"ds_close_expired\":%" PRIu64
        ",\"party_nv\":%u,\"party_active\":%s,\"party_input_records_tx\":%" PRIu64
        ",\"pre_welcome_dropped\":%" PRIu64 ",\"connect_timeouts\":%" PRIu64
        ",\"dormant_dropped\":%" PRIu64 ",\"dormant_held_peak\":%" PRIu64
        ",\"sim_up\":\"%s\",\"sim_down\":\"%s\"}",
        link_state_name(s.state), s.role == 0xFF ? -1 : int(s.role),
        s.slot == 0xFF ? -1 : int(s.slot), s.session_id, s.crypto_backend.c_str(), s.srtt_us,
        s.rttvar_us, s.min_rtt_us, s.rtt_samples, l.rx_loss_ppm(), s.relay_rtt_us,
        s.relay_loss_ppm, l.dgrams_tx, l.dgrams_rx, l.bytes_tx, l.bytes_rx, l.bad_tag, l.replayed,
        s.rx_bad, s.rx_foreign, l.budget_deferred, l.ack_only_tx, l.r_queued, l.r_retx,
        l.r_rto_events, l.r_tlp, l.r_rx_dup, l.r_rx_buffered, l.r_delivered, s.r_backlog,
        s.r_backlog_peak, s.rounds_tx, s.rounds_rx, s.rounds_stale, s.rounds_unanswered,
        s.rounds_withheld_stalled, s.rounds_null_answered, s.markers, s.stalled_coalesced,
        s.ulag_held,
        s.replies_tx, s.replies_tx_queued, s.replies_tx_empty, s.reply_entries_discarded,
        s.reply_oversize, s.replies_rx, s.replies_stale, s.beacons_tx, s.beacons_rx,
        s.beacons_stale, s.role_violations, s.events_total, s.events_spill_peak, s.wake_tx,
        s.wake_rx, s.auto_reply_us.count, s.auto_reply_us.quantile(0.5),
        s.auto_reply_us.quantile(0.99), s.auto_reply_us.max, s.ds_sets_rx, s.ds_sets_delivered,
        s.ds_inputs_queued, s.ds_inputs_dropped, s.ds_inputs_stale_epoch, s.ds_input_index_errors,
        s.ds_input_records_tx, s.ds_item_flushes, s.ds_item_repeats, s.ds_close_final_rx,
        s.ds_close_drained, s.ds_close_expired, unsigned(s.party_nv), s.party_active ? "true" : "false",
        s.party_input_records_tx, s.pre_welcome_dropped, s.connect_timeouts, s.dormant_dropped,
        s.dormant_held_peak, s.sim_up_desc.c_str(), s.sim_down_desc.c_str());
    return b;
}

#ifdef _WIN32
void fine_sleep_us(uint32_t us) {
    // One high-resolution waitable timer per calling thread (closed at
    // thread exit). Relative due time in 100 ns units. Windows 7 and
    // Windows 10 before 1803 refuse the high-resolution flag: a plain
    // waitable timer then (timer resolution, 1 ms with timeBeginPeriod(1)),
    // so the pacer still sleeps instead of spinning through sleep_for, which
    // returns at once for less than 1 ms there (FROZEN-NET W7-R1).
    struct HiResTimer {
        HANDLE h = make();
        static HANDLE make() {
            HANDLE x = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                              TIMER_ALL_ACCESS);
            if (!x) x = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
            return x;
        }
        ~HiResTimer() {
            if (h) CloseHandle(h);
        }
    };
    thread_local HiResTimer t;
    if (t.h) {
        LARGE_INTEGER due;
        due.QuadPart = -int64_t(us) * 10;
        if (SetWaitableTimer(t.h, &due, 0, nullptr, nullptr, FALSE) &&
            WaitForSingleObject(t.h, INFINITE) == WAIT_OBJECT_0)
            return;
    }
    std::this_thread::sleep_for(std::chrono::microseconds(us));
}
#else
void fine_sleep_us(uint32_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
#endif

}  // namespace wmnet
