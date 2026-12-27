// wm_net_party_test.cpp -- V22 online party (docs/V22_PARTY_NET.md §8a) in the C++ wmnet client: the datagrams a
// runner that owns virtual stations sends, checked against a scripted relay on 127.0.0.1 (UDP 27890-27899, moved by
// WMNET_UNIT_PORT_OFFSET as the 1.0 unit test's range). The relay end and the pump are the 1.0 unit test's FakeRelay
// (ndsrecomp/runner/tests/wm_net_unit_test.cpp), with WELCOME server_flags and the records kept per datagram.
//
//  1. owner (nv 2) + a PARTY relay: every DS_INPUT [a,b] comes right after a PARTY_INPUT [a,b] of the same ds_epoch
//     in the same datagram; the keys are the callback's, sampled with input index i (masked 0x2FFF); DS_ACK drops
//     keys and inputs together; the statistics count the records;
//  2. a burst of 60 inputs (data_len 32, nv 7): the pairs split within MAX_RECORD, every input covered, order kept;
//  3. a relay without server_flags PARTY: DS_INPUT only (the keys are sampled but never sent), party_active false;
//  4. nv 0 (no registration) and a PARTY relay: the old client, no PARTY_INPUT;
//  5. set_party_keys -> Config::from_env (relay path) fills party_nv / party_keys; cleared -> 0; a local peer
//     ignores it;
//  6. [FROZEN-NET A1-2] a relay that answers the HELLO with REJECT N: ClientStats::reject_reason = N (port 27894/27899).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#include <vector>

#include "wm_net.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace wmnet;

static int g_fail = 0, g_checks = 0;
static int g_port_off = 0;
static uint16_t P(int port) { return uint16_t(port + g_port_off); }
#define CHECK(cond, ...)                                     \
    do {                                                     \
        ++g_checks;                                          \
        if (!(cond)) {                                       \
            ++g_fail;                                        \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            std::printf(__VA_ARGS__);                        \
            std::printf("\n");                               \
        }                                                    \
    } while (0)

#ifdef _WIN32
using fsock_t = SOCKET;
#else
using fsock_t = int;
#endif

// A scripted relay end: one session, R lane via the C++ Link (1.0 FakeRelay), WELCOME with `server_flags`, and the
// non-R records of every client datagram kept in datagram order.
struct FakeRelay {
    fsock_t s;
    sockaddr_in peer{};
    bool have_peer = false;
    Ticket ticket;
    std::unique_ptr<Link> link;
    uint64_t sid = 0;
    uint32_t server_flags = 0;
    uint8_t reject = 0;   // [FROZEN-NET A1-2] != 0: the HELLO is answered with REJECT <reject> instead of WELCOME
    std::vector<Record> r_rx;
    std::vector<std::vector<Record>> dgrams;   // per client datagram: its non-R records, in order
    std::vector<OutItem> items;

    FakeRelay(uint16_t port, const Ticket& t, uint32_t flags) : ticket(t), server_flags(flags) {
        s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(port);
        if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            std::printf("fake relay bind %u failed\n", port);
            std::exit(2);
        }
#ifdef _WIN32
        u_long on = 1;
        ioctlsocket(s, FIONBIO, &on);
#else
        timeval tv{0, 1000};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    }
    ~FakeRelay() {
#ifdef _WIN32
        closesocket(s);
#else
        ::close(s);
#endif
    }
    static uint64_t now() {
        static auto t = std::chrono::steady_clock::now();
        return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t)
                            .count()) +
               1000000;
    }
    void pump(int ms) {
        auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        uint8_t buf[2048];
        while (std::chrono::steady_clock::now() < until) {
            sockaddr_in from{};
#ifdef _WIN32
            int fl = sizeof(from);
#else
            socklen_t fl = sizeof(from);
#endif
            int n = int(recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fl));
            uint64_t t = now();
            if (n > 0) {
                Header h;
                if (Header::decode(buf, size_t(n), &h) == WireError::None) {
                    if (h.kind == KIND_HELLO) {
                        if (!link || h.session_id != sid) {
                            sid = h.session_id;
                            SessionKeys k = ticket.session_keys(sid);
                            link.reset(new Link(LinkConfig(), sid, k.s2c, k.c2s));
                            peer = from;
                            have_peer = true;
                            const bool hello_ok = link->receive(t, h, buf, size_t(n), nullptr) == RecvError::None;
                            if (hello_ok && reject) {
                                Reject rj;
                                rj.reason = reject;
                                items.push_back(OutItem{encode_framed(std::nullopt, rj), prio::CONTROL, 0});
                            } else if (hello_ok) {
                                Welcome w;
                                w.role = role::CHILD;
                                w.slot = 1;
                                w.t_drop_ms = 5000;
                                w.server_flags = server_flags;
                                items.push_back(OutItem{encode_framed(std::nullopt, w), prio::CONTROL, 0});
                            }
                        }
                    } else if (link && h.session_id == sid && link->receive(t, h, buf, size_t(n), nullptr) == RecvError::None) {
                        std::vector<Framed> fr;
                        if (parse_records(buf + HEADER_LEN, size_t(n) - HEADER_LEN - TAG_LEN, &fr) == WireError::None) {
                            std::vector<Record> u;
                            for (Framed& f : fr) {
                                if (f.rseq) link->recv_r(t, *f.rseq, std::move(f.rec), &r_rx);
                                else u.push_back(std::move(f.rec));
                            }
                            dgrams.push_back(std::move(u));
                        } else {
                            std::printf("relay: a client datagram did not parse\n");
                            ++g_fail;
                        }
                    }
                }
            }
            if (link && have_peer) {
                auto dl = link->next_deadline(t);
                if (dl && *dl <= t) link->on_timers(t);
                bool f = t >= link->last_tx_us + FRAME_US;
                BuildResult r = link->build(t, items, f);
                items.clear();
                for (auto& d : r.datagrams)
                    sendto(s, reinterpret_cast<const char*>(d.data()), int(d.size()), 0, reinterpret_cast<sockaddr*>(&peer),
                           sizeof(peer));
            }
        }
    }
    void send_r(const Record& r) { link->queue_r(r, record_is_sparse(r)); }
    void send_u(const Record& r) { items.push_back(OutItem{encode_framed(std::nullopt, r), prio::U, 0}); }
};

static void drain(Client& c) {
    Event e;
    while (c.poll_event(&e)) {
    }
}

static Config base_cfg(uint16_t relay_port, uint16_t local_port, const Ticket& t) {
    Config c;
    c.server = "127.0.0.1:" + std::to_string(relay_port);
    c.ticket = t;
    c.have_ticket = true;
    c.local_port = local_port;
    c.name = "party-unit";
    c.log_level = 0;
    return c;
}

// keys of virtual station v for input i: distinct per (i, v), with bits outside 0x2FFF the client must mask
static uint16_t raw_key(uint64_t i, size_t v) { return uint16_t(0xD000 | ((i * 7 + v * 3 + 1) & 0x0FFF) | (v == 1 ? 0x2000 : 0)); }

static void open_ds(FakeRelay& relay, Client& c, uint32_t epoch, uint16_t dl) {
    DsOpen o;
    o.ds_epoch = epoch;
    o.bss_epoch = 1;
    o.port = 15;
    o.aid = 2;
    o.aid_bitmap = 0x0007;
    o.data_len = dl;
    o.l = 2;
    o.k = 0;
    o.j = 2;
    relay.send_r(o);
    relay.pump(40);
    drain(c);
}

struct Pair {
    PartyInput p;
    DsInput d;
};
// Every datagram's DS_INPUTs, each with the record right before it (must be its PARTY_INPUT when `party`)
static std::vector<Pair> pairs_of(FakeRelay& relay, bool party, int* orphans, int* stray_party) {
    std::vector<Pair> out;
    for (const auto& dg : relay.dgrams) {
        for (size_t k = 0; k < dg.size(); ++k) {
            if (std::holds_alternative<PartyInput>(dg[k])) {
                if (!(k + 1 < dg.size() && std::holds_alternative<DsInput>(dg[k + 1]))) ++*stray_party;
                continue;
            }
            const auto* d = std::get_if<DsInput>(&dg[k]);
            if (!d) continue;
            const PartyInput* p = k > 0 ? std::get_if<PartyInput>(&dg[k - 1]) : nullptr;
            if (party && !p) {
                ++*orphans;
                continue;
            }
            out.push_back(Pair{p ? *p : PartyInput{}, *d});
        }
    }
    relay.dgrams.clear();
    return out;
}

static void test_owner_party_relay() {
    Ticket t = Ticket::dev("unit", "party", 1);
    FakeRelay relay(P(27890), t, server_flags::PARTY);
    Client c;
    Config cfg = base_cfg(P(27890), P(27895), t);
    std::vector<uint64_t> sampled;
    cfg.party_nv = 2;
    cfg.party_keys = [&](uint64_t i, uint16_t* keys) {
        sampled.push_back(i);
        keys[0] = raw_key(i, 0);
        keys[1] = raw_key(i, 1);
    };
    std::string err;
    CHECK(c.start(cfg, &err), "start: %s", err.c_str());
    relay.pump(150);
    drain(c);
    open_ds(relay, c, 5, 4);
    relay.dgrams.clear();
    for (uint64_t i = 0; i < 3; ++i) CHECK(c.ds_push_input(5, i, {uint8_t(i), 1, 2, 3}), "input %llu pushed", (unsigned long long)i);
    CHECK(sampled == std::vector<uint64_t>({0, 1, 2}), "keys sampled once per input, with its index (%zu)", sampled.size());
    relay.pump(60);
    int orphans = 0, stray = 0;
    auto pr = pairs_of(relay, true, &orphans, &stray);
    CHECK(orphans == 0 && stray == 0, "every DS_INPUT right after its PARTY_INPUT (orphans %d, stray %d)", orphans, stray);
    CHECK(!pr.empty(), "inputs went out (%zu pairs)", pr.size());
    bool all_ok = !pr.empty(), saw_all3 = false;
    for (const Pair& x : pr) {
        const PartyInput& p = x.p;
        const DsInput& d = x.d;
        if (p.ds_epoch != d.ds_epoch || p.first_i != d.first_i || p.count != d.count || p.nv != 2 || d.ds_epoch != 5 ||
            p.keys.size() != size_t(p.count) * 2) {
            all_ok = false;
            continue;
        }
        for (uint8_t k = 0; k < p.count; ++k) {
            const uint64_t i = p.first_i + k;
            if (p.keys[k * 2] != (raw_key(i, 0) & PARTY_KEY_MASK) || p.keys[k * 2 + 1] != (raw_key(i, 1) & PARTY_KEY_MASK) ||
                d.data[k * 4] != uint8_t(i))
                all_ok = false;
        }
        if (p.first_i == 0 && p.count == 3) saw_all3 = true;
    }
    CHECK(all_ok, "PARTY_INPUT [a,b] matches its DS_INPUT [a,b]; keys = the callback's, masked 0x2FFF (%zu pairs)", pr.size());
    CHECK(saw_all3, "the unacked inputs 0..2 travel together");
    // the relay acks 0 and 1: from now on only input 2 (both records)
    relay.send_u(DsAck{5, 2, 0});
    relay.pump(40);
    relay.dgrams.clear();
    relay.pump(60);
    pr = pairs_of(relay, true, &orphans, &stray);
    bool only2 = !pr.empty();
    for (const Pair& x : pr)
        if (!(x.p.first_i == 2 && x.p.count == 1 && x.d.first_i == 2 && x.d.count == 1 && x.p.keys.size() == 2 &&
              x.p.keys[0] == (raw_key(2, 0) & PARTY_KEY_MASK)))
            only2 = false;
    CHECK(only2 && orphans == 0, "after DS_ACK next=2 only input 2 is repeated, with its own keys (%zu pairs)", pr.size());
    relay.send_u(DsAck{5, 3, 0});
    relay.pump(40);
    relay.dgrams.clear();
    relay.pump(60);
    pr = pairs_of(relay, true, &orphans, &stray);
    CHECK(pr.empty(), "nothing repeated after everything was acked (%zu)", pr.size());
    // the stats (published every ~100 ms)
    relay.pump(150);
    const ClientStats st = c.stats();
    CHECK(st.party_nv == 2 && st.party_active, "stats: party_nv %u, party_active %d", unsigned(st.party_nv), int(st.party_active));
    CHECK(st.party_input_records_tx > 0 && st.party_input_records_tx <= st.ds_input_records_tx,
          "stats: %llu PARTY_INPUT records of %llu DS_INPUT records", (unsigned long long)st.party_input_records_tx,
          (unsigned long long)st.ds_input_records_tx);
    const std::string js = c.stats_json();
    CHECK(js.find("\"party_nv\":2,\"party_active\":true") != std::string::npos, "stats_json party fields");
    c.stop(false);
}

static void test_burst_split() {
    Ticket t = Ticket::dev("unit", "party", 1);
    FakeRelay relay(P(27891), t, server_flags::PARTY);
    Client c;
    Config cfg = base_cfg(P(27891), P(27896), t);
    cfg.party_nv = 7;
    cfg.party_keys = [](uint64_t i, uint16_t* keys) {
        for (size_t v = 0; v < 7; ++v) keys[v] = raw_key(i, v);
    };
    std::string err;
    CHECK(c.start(cfg, &err), "start: %s", err.c_str());
    relay.pump(150);
    drain(c);
    open_ds(relay, c, 9, 32);
    relay.dgrams.clear();
    for (uint64_t i = 0; i < 60; ++i) {
        std::vector<uint8_t> in(32, uint8_t(i));
        CHECK(c.ds_push_input(9, i, in), "input %llu", (unsigned long long)i);
    }
    relay.pump(80);
    int orphans = 0, stray = 0;
    auto pr = pairs_of(relay, true, &orphans, &stray);
    std::map<uint32_t, int> covered;
    bool sizes_ok = true, keys_ok = true;
    const size_t per = (MAX_RECORD - 2 * (3 + 12)) / (32 + 2 * 7);
    for (const Pair& x : pr) {
        if (x.p.count > per || x.p.count != x.d.count || x.p.first_i != x.d.first_i) sizes_ok = false;
        const size_t framed = 3 + 12 + 2 * x.p.keys.size() + 3 + 12 + x.d.data.size();
        if (framed > MAX_RECORD) sizes_ok = false;
        for (uint8_t k = 0; k < x.p.count; ++k) {
            covered[x.p.first_i + k] += 1;
            for (size_t v = 0; v < 7; ++v)
                if (x.p.keys[k * 7 + v] != (raw_key(x.p.first_i + k, v) & PARTY_KEY_MASK)) keys_ok = false;
        }
    }
    CHECK(orphans == 0 && stray == 0, "burst: no DS_INPUT without its PARTY_INPUT (orphans %d, stray %d)", orphans, stray);
    CHECK(sizes_ok, "burst: every pair within MAX_RECORD (%zu inputs per pair at most)", per);
    CHECK(covered.size() == 60 && covered.begin()->first == 0 && covered.rbegin()->first == 59, "burst: inputs 0..59 covered (%zu)",
          covered.size());
    CHECK(keys_ok, "burst: keys of every input in place");
    c.stop(false);
}

static void test_relay_without_party() {
    Ticket t = Ticket::dev("unit", "party", 1);
    FakeRelay relay(P(27892), t, 0);
    Client c;
    Config cfg = base_cfg(P(27892), P(27897), t);
    int calls = 0;
    cfg.party_nv = 3;
    cfg.party_keys = [&](uint64_t, uint16_t* keys) {
        ++calls;
        keys[0] = keys[1] = keys[2] = 0x0001;
    };
    std::string err;
    CHECK(c.start(cfg, &err), "start: %s", err.c_str());
    relay.pump(150);
    drain(c);
    open_ds(relay, c, 3, 4);
    relay.dgrams.clear();
    CHECK(c.ds_push_input(3, 0, {1, 2, 3, 4}), "input pushed");
    relay.pump(80);
    int orphans = 0, stray = 0, party = 0, ds_in = 0;
    for (const auto& dg : relay.dgrams)
        for (const Record& r : dg) {
            party += std::holds_alternative<PartyInput>(r) ? 1 : 0;
            ds_in += std::holds_alternative<DsInput>(r) ? 1 : 0;
        }
    (void)pairs_of(relay, false, &orphans, &stray);
    CHECK(party == 0 && ds_in > 0, "no PARTY_INPUT without server_flags PARTY (%d), DS_INPUT as before (%d)", party, ds_in);
    CHECK(calls == 1, "the keys were still sampled once (%d)", calls);
    relay.pump(150);
    const ClientStats st = c.stats();
    CHECK(st.party_nv == 3 && !st.party_active && st.party_input_records_tx == 0, "stats: nv %u active %d tx %llu",
          unsigned(st.party_nv), int(st.party_active), (unsigned long long)st.party_input_records_tx);
    c.stop(false);
}

static void test_no_party_owner() {
    Ticket t = Ticket::dev("unit", "party", 1);
    FakeRelay relay(P(27893), t, server_flags::PARTY);
    Client c;
    std::string err;
    CHECK(c.start(base_cfg(P(27893), P(27898), t), &err), "start: %s", err.c_str());
    relay.pump(150);
    drain(c);
    open_ds(relay, c, 2, 4);
    relay.dgrams.clear();
    CHECK(c.ds_push_input(2, 0, {9, 9, 9, 9}), "input pushed");
    // [CILA] poll until the DS_INPUT datagram is in (a fixed 80 ms failed 1 run in 10 on a loaded Mac), at most ~1 s; then a
    // short tail so that a PARTY_INPUT sent next to it would show too
    int party = 0, ds_in = 0;
    auto count = [&] {
        party = ds_in = 0;
        for (const auto& dg : relay.dgrams)
            for (const Record& r : dg) {
                party += std::holds_alternative<PartyInput>(r) ? 1 : 0;
                ds_in += std::holds_alternative<DsInput>(r) ? 1 : 0;
            }
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
    do {
        relay.pump(20);
        count();
    } while (ds_in == 0 && std::chrono::steady_clock::now() < deadline);
    relay.pump(40);
    count();
    CHECK(party == 0 && ds_in > 0, "nv 0 + PARTY relay: the old client (PARTY_INPUT %d, DS_INPUT %d)", party, ds_in);
    c.stop(false);
}

static void set_env(const char* k, const char* v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

struct NullPeer : LocalPeer {
    void start(const Config&) override {}
    void stop() override {}
    uint64_t now_us() const override { return 0; }
    bool parent_state(const ParentState&) override { return true; }
    bool publish_beacon(const Beacon&) override { return true; }
    void withdraw_beacon() override {}
    bool assoc_respond(const AssocResp&) override { return true; }
    bool send_round(const WmRound&) override { return true; }
    bool disassoc(const Disassoc&) override { return true; }
    void frame() override {}
    bool ds_open(const DsOpen&) override { return true; }
    bool ds_close(const DsClose&) override { return true; }
    bool ds_push_input(uint32_t, uint64_t, std::vector<uint8_t>) override { return true; }
    bool ds_take_set(DsSet*) override { return false; }
    bool poll_event(Event*) override { return false; }
    size_t pending_events() const override { return 0; }
    std::string stats_json() const override { return "{}"; }
};

static void test_registration() {
    set_env("NDS_WMNET_SERVER", "127.0.0.1:27899");
    set_env("NDS_WMNET_ROOM", "unit");
    set_env("NDS_WMNET_DEV_SECRET", "unit");
    set_env("NDS_WMNET_SLOT", "2");
    Config c;
    bool configured = false;
    std::string err;
    CHECK(Config::from_env(&c, &configured, &err) && configured && c.party_nv == 0 && !c.party_keys,
          "no registration: party_nv 0 (%s)", err.c_str());
    CHECK(party_keys_nv() == 0, "nothing registered");
    int hit = 0;
    set_party_keys(3, [&](uint64_t, uint16_t* k) {
        ++hit;
        k[0] = 1;
    });
    CHECK(party_keys_nv() == 3, "registered nv 3");
    Config c2;
    CHECK(Config::from_env(&c2, &configured, &err) && c2.party_nv == 3 && c2.party_keys, "from_env took the registration");
    uint16_t k[3] = {0, 0, 0};
    if (c2.party_keys) c2.party_keys(0, k);
    CHECK(hit == 1 && k[0] == 1, "the registered function is the one called");
    set_party_keys(9, [](uint64_t, uint16_t*) {});
    CHECK(party_keys_nv() == PARTY_NV_MAX, "nv clamped to 7 (%u)", unsigned(party_keys_nv()));
    // a local peer (Y1 party mode) owns the session: no keys go anywhere
    set_local_peer(std::make_shared<NullPeer>());
    Config c3;
    CHECK(Config::from_env(&c3, &configured, &err) && c3.local && c3.party_nv == 0, "a local peer ignores the registration");
    set_local_peer(nullptr);
    set_party_keys(0, nullptr);
    Config c4;
    CHECK(Config::from_env(&c4, &configured, &err) && c4.party_nv == 0 && party_keys_nv() == 0, "cleared");
    for (const char* key : {"NDS_WMNET_SERVER", "NDS_WMNET_ROOM", "NDS_WMNET_DEV_SECRET", "NDS_WMNET_SLOT"}) set_env(key, nullptr);
}

// [FROZEN-NET A1-2] the relay's REJECT reason reaches ClientStats::reject_reason (the session reports it to app/, which
// shows the build card for 4 only); 0 before any REJECT
static void test_reject_reason() {
    const uint8_t reasons[] = {reject_reason::BAD_TICKET, reject_reason::EXPIRED, reject_reason::BUILD_MISMATCH,
                               reject_reason::STALE_HELLO, reject_reason::ROOM_CLOSED};
    for (uint8_t why : reasons) {
        Ticket t = Ticket::dev("unit", "reject", 1);
        FakeRelay relay(P(27894), t, 0);
        relay.reject = why;
        Client c;
        std::string err;
        CHECK(c.start(base_cfg(P(27894), P(27899), t), &err), "start: %s", err.c_str());
        CHECK(c.stats().reject_reason == 0, "no reason before a REJECT");
        ClientStats s;
        for (int k = 0; k < 40; ++k) {
            relay.pump(25);
            drain(c);
            s = c.stats();
            if (s.state == LinkState::Rejected) break;
        }
        CHECK(s.state == LinkState::Rejected && s.reject_reason == why, "REJECT %u: state %s, reason %u", unsigned(why),
              link_state_name(s.state), unsigned(s.reject_reason));
        c.stop(false);
    }
}

int main() {
#ifdef _WIN32
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    if (const char* off = std::getenv("WMNET_UNIT_PORT_OFFSET")) g_port_off = std::atoi(off);
    test_registration();
    test_owner_party_relay();
    test_burst_split();
    test_relay_without_party();
    test_no_party_owner();
    test_reject_reason();
    std::printf("wm_net_party_test: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
