// share_trace_check.cpp -- drive the clean share layer from a hand-over interface trace and compare (P2-3 item 3).
//
//   gzcat TRACE.txt.gz | share_trace_check [--name LABEL] [--json FILE]
//
// The harness stands in for everything around layer C: for every Start / Step / End of the trace (C1 / C1E lines) it
// fills a fake guest memory with this station's record (the trace's ds_push_input data), hands the layer exactly the
// sets the trace's call took (ds_take_set ret=1), passes the relay's open / close events (poll_event ev=DsOpen /
// DsClose) through the layer A hand-off of question 01, with the station's role and aid as the trace's records show
// them, and compares per call: the result and the charge, the set-buffer bytes the trace shows (W at r2, cut by the
// hand-over mask), the dsInfo bytes (W at r0 + 0x810), the push (epoch, index, data), the ds_open record (the parent's
// epoch is its own choice: compared through the trace renaming), and that every set offered was taken.
// At the end it prints the layer's eight counters (compare with layerc_counters.py on the same trace).
#include "share_core.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace blt2_clean;

namespace {

class FakeMemory final : public ShareMemory {
public:
    std::map<uint32_t, uint8_t> m;
    uint8_t read8(uint32_t a) override { auto it = m.find(a); return it == m.end() ? 0 : it->second; }
    void write8(uint32_t a, uint8_t v) override { m[a] = v; }
    void write16(uint32_t a, uint16_t v) override { write8(a, uint8_t(v)); write8(a + 1, uint8_t(v >> 8)); }
    void write32(uint32_t a, uint32_t v) override { write16(a, uint16_t(v)); write16(a + 2, uint16_t(v >> 16)); }
};

class FeedPeer final : public wmnet::LocalPeer {
public:
    std::vector<wmnet::DsSet> offer;
    size_t next = 0;
    std::vector<wmnet::DsOpen> opens;
    std::vector<wmnet::DsClose> closes;
    struct Push { uint32_t e; uint64_t i; std::vector<uint8_t> d; };
    std::vector<Push> pushes;
    void start(const wmnet::Config&) override {}
    void stop() override {}
    uint64_t now_us() const override { return 0; }
    bool parent_state(const wmnet::ParentState&) override { return true; }
    bool publish_beacon(const wmnet::Beacon&) override { return true; }
    void withdraw_beacon() override {}
    bool assoc_respond(const wmnet::AssocResp&) override { return true; }
    bool send_round(const wmnet::WmRound&) override { return true; }
    bool disassoc(const wmnet::Disassoc&) override { return true; }
    void frame() override {}
    bool ds_open(const wmnet::DsOpen& d) override { opens.push_back(d); return true; }
    bool ds_close(const wmnet::DsClose& d) override { closes.push_back(d); return true; }
    bool ds_push_input(uint32_t e, uint64_t i, std::vector<uint8_t> d) override { pushes.push_back({e, i, std::move(d)}); return true; }
    bool ds_take_set(wmnet::DsSet* out) override {
        if (next >= offer.size()) return false;
        *out = offer[next++];
        return true;
    }
    bool poll_event(wmnet::Event*) override { return false; }
    size_t pending_events() const override { return 0; }
    std::string stats_json() const override { return "{}"; }
};

std::map<std::string, std::string> kv(const std::string& s) {
    std::map<std::string, std::string> d;
    std::istringstream in(s);
    std::string w;
    while (in >> w) {
        const size_t e = w.find('=');
        if (e != std::string::npos) d[w.substr(0, e)] = w.substr(e + 1);
    }
    return d;
}
std::vector<uint8_t> unhex(const std::string& h) {
    std::vector<uint8_t> b;
    for (size_t i = 0; i + 1 < h.size(); i += 2) b.push_back(uint8_t(std::strtoul(h.substr(i, 2).c_str(), nullptr, 16)));
    return b;
}
uint32_t hx(const std::string& s) { return uint32_t(std::strtoul(s.c_str(), nullptr, 16)); }
uint64_t dec(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 10); }
std::string right_of(const std::string& line, const char* tag) {
    const size_t p = line.find(tag);
    return p == std::string::npos ? std::string() : line.substr(p + std::strlen(tag));
}
wmnet::DsOpen parse_open(const std::string& r) {
    auto d = kv(r);
    wmnet::DsOpen o;
    o.ds_epoch = uint32_t(dec(d["ds"]));
    o.bss_epoch = uint32_t(dec(d["bss"]));
    o.port = uint8_t(dec(d["port"]));
    o.aid = uint8_t(dec(d["aid"]));
    o.aid_bitmap = uint16_t(hx(d["bitmap"]));
    o.data_len = uint16_t(dec(d["len"]));
    o.l = uint8_t(dec(d["l"]));
    o.flags = uint8_t(dec(d["flags"]));
    o.k = uint32_t(dec(d["k"]));
    o.j = uint32_t(dec(d["j"]));
    return o;
}

struct Act {
    int site = -1;
    uint64_t frame = 0;
    ShareCall call;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes;
    std::vector<wmnet::DsSet> sets;
    bool pushed = false;
    uint32_t push_e = 0;
    uint64_t push_i = 0;
    std::vector<uint8_t> push_d;
    bool opened = false;
    wmnet::DsOpen open;
};

}  // namespace

int main(int argc, char** argv) {
    std::string name = "trace", json;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--name") && i + 1 < argc) name = argv[++i];
        else if (!std::strcmp(argv[i], "--json") && i + 1 < argc) json = argv[++i];
    }
    auto peer = std::make_shared<FeedPeer>();
    wmnet::Client client;
    {
        wmnet::Config cfg;
        cfg.local = peer;
        std::string e;
        if (!client.start(cfg, &e)) { std::fprintf(stderr, "client: %s\n", e.c_str()); return 2; }
    }
    ShareCore core;
    FakeMemory mem;
    std::map<uint32_t, uint32_t> rename;   // the trace's epoch -> the layer's (a parent picks its own)
    bool have_open_ev = false;
    wmnet::DsOpen first_open_ev{};
    std::map<std::string, uint64_t> n;     // check counts
    std::vector<std::string> firsts;
    auto bad = [&](const std::string& what, uint64_t frame, const std::string& detail) {
        ++n["MISMATCH " + what];
        if (firsts.size() < 8) firsts.push_back("frame " + std::to_string(frame) + " " + what + ": " + detail);
    };
    auto mapped = [&](uint32_t e) { auto it = rename.find(e); return it == rename.end() ? e : it->second; };

    Act act;
    bool in_act = false;
    std::string line;
    uint64_t frames = 0;
    while (std::getline(std::cin, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (line.compare(0, 2, "G ") == 0) { ++frames; continue; }
        if (line.compare(0, 3, "C1 ") == 0) {
            std::istringstream in(line);
            std::string tag;
            act = Act{};
            in >> tag >> act.frame;
            uint64_t t;
            in >> t >> act.site;
            auto d = kv(line);
            act.call.r0 = hx(d["r0"]);
            act.call.r1 = hx(d["r1"]);
            act.call.r2 = hx(d["r2"]);
            act.call.r3 = hx(d["r3"]);
            act.call.sp = hx(d["sp"]);
            act.call.frame = act.frame;
            in_act = true;
            continue;
        }
        if (in_act && line.compare(0, 2, "W ") == 0) {
            std::istringstream in(line);
            std::string tag, a, h;
            in >> tag >> a >> h;
            act.writes.emplace_back(hx(a), unhex(h));
            continue;
        }
        if (line.compare(0, 2, "N ") == 0) {
            const size_t bar = line.find(" | ");
            const std::string left = line.substr(0, bar), right = bar == std::string::npos ? "" : line.substr(bar + 3);
            if (in_act && left.find(" ds_take_set ") != std::string::npos && left.find(" ret=1") != std::string::npos) {
                std::istringstream in(right);
                std::string tag, ds, nn, recv, len, data;
                in >> tag >> ds >> nn >> recv >> len >> data;
                wmnet::DsSet s;
                s.ds_epoch = mapped(uint32_t(dec(ds.substr(3))));
                s.n = uint32_t(dec(nn.substr(2)));
                s.recv_bitmap = uint16_t(hx(recv.substr(5)));
                s.data_len = uint16_t(dec(len.substr(4)));
                if (data != "-") s.data = unhex(data);
                act.sets.push_back(std::move(s));
            } else if (in_act && left.find(" ds_push_input ") != std::string::npos) {
                auto d = kv(left);
                act.pushed = true;
                act.push_e = uint32_t(dec(d["a"]));
                act.push_i = dec(d["b"]);
                act.push_d = unhex(right_of(right, "data="));
            } else if (in_act && left.find(" ds_open ") != std::string::npos) {
                act.opened = true;
                act.open = parse_open(right_of(right, "DS_OPEN"));
            } else if (left.find(" poll_event ") != std::string::npos && right.find("ev=DsOpen") != std::string::npos) {
                wmnet::DsOpen o = parse_open(right_of(right, "DS_OPEN"));
                if (!have_open_ev) { have_open_ev = true; first_open_ev = o; }
                // layer A's facts as this trace shows them: a parent is aid 0 (its own Start chose the epoch)
                o.ds_epoch = mapped(o.ds_epoch);
                core.note_station(o.aid == 0, o.aid, o.aid == 0 ? o.bss_epoch : 0);
                core.note_relay_open(o);
                ++n["relay opens"];
            } else if (left.find(" poll_event ") != std::string::npos && right.find("ev=DsClose") != std::string::npos) {
                auto d = kv(right_of(right, "DS_CLOSE"));
                wmnet::DsClose c;
                c.ds_epoch = mapped(uint32_t(dec(d["ds"])));
                c.aid = uint8_t(dec(d["aid"]));
                c.reason = uint8_t(dec(d["reason"]));
                core.note_relay_close(c);
                ++n["relay closes"];
            }
            continue;
        }
        if (in_act && line.compare(0, 4, "C1E ") == 0) {
            in_act = false;
            auto d = kv(line);
            const uint32_t want_r0 = hx(d["r0"]), want_cyc = uint32_t(dec(d["cycles"]));
            if (d["handled"] != "1") { ++n["declined in trace"]; continue; }
            // inputs: this station's record at r1, the sets the call took
            if (act.pushed)
                for (size_t i = 0; i < act.push_d.size(); ++i) mem.write8(act.call.r1 + uint32_t(i), act.push_d[i]);
            peer->offer = act.sets;
            peer->next = 0;
            const size_t pushes0 = peer->pushes.size(), opens0 = peer->opens.size();
            ShareResult r;
            if (act.site == 0) {
                // a Start before any relay open: the trace's own record says which station this is
                // layer A's facts at a Start, as the trace's own record shows them (a parent's bss changes with every parent)
                if (act.opened && (act.open.aid == 0 || !have_open_ev))
                    core.note_station(act.open.aid == 0, act.open.aid, act.open.aid == 0 ? act.open.bss_epoch : 0);
                r = core.start(act.call, mem, &client);
                ++n["starts"];
            } else if (act.site == 2) {
                if (!act.sets.empty() && act.pushed && want_r0 == 0 &&
                    (!core.bound() || (core.playback() && (act.sets.front().ds_epoch != core.binding().epoch ||
                                                           act.sets.front().n != core.binding().want)))) {
                    // (in playback: a set other than the next one = an index jump, a seed loaded again)
                    // a Step with no Start before it (a spectator's rebuild: the session bound the layer from a seed's
                    // text): bind the same way, with a text made from what this Step shows (epoch, next set, K = n -
                    // push index; J and L are not visible: J = K, L 0)
                    const wmnet::DsSet& s0 = act.sets.front();
                    const uint64_t k = s0.n - act.push_i;
                    std::ostringstream t;
                    t << "blt2-layerc-session 1\nbind_epoch " << s0.ds_epoch << "\nnext_n " << s0.n << "\nbind_aid 0\n"
                      << "bind_port 15\nbind_aid_bitmap 255\nbind_data_len " << s0.data_len << "\nset_bytes "
                      << 4 + 8 * s0.data_len << "\nfirst_k " << k << "\nfirst_j " << k << "\nlag 0\n";
                    std::string e;
                    if (core.replay_begin(t.str(), &client, &e)) ++n["seed binds (no Start, or an index jump)"];
                    else bad("seed bind", act.frame, e);
                }
                r = core.step(act.call, mem, &client);
                ++n["steps"];
            } else {
                r = core.end(act.call, mem, &client);
                ++n["ends"];
            }
            const std::string where = "site " + std::to_string(act.site);
            if (r.r0 != want_r0) bad("result", act.frame, where + " r0 " + std::to_string(r.r0) + " want " + std::to_string(want_r0));
            if (r.cycles != want_cyc) bad("charge", act.frame, where + " " + std::to_string(r.cycles) + " want " + std::to_string(want_cyc));
            if (peer->next != peer->offer.size()) bad("takes", act.frame, std::to_string(peer->next) + " of " + std::to_string(peer->offer.size()));
            // the bytes the trace shows the layer wrote (last write wins per address)
            std::map<uint32_t, uint8_t> want_mem;
            for (const auto& w : act.writes)
                for (size_t i = 0; i < w.second.size(); ++i) want_mem[w.first + uint32_t(i)] = w.second[i];
            size_t diff = 0;
            uint32_t first_diff = 0;
            for (const auto& [a, v] : want_mem)
                if (mem.read8(a) != v) { if (!diff++) first_diff = a; }
            if (diff) {
                char b[96];
                std::snprintf(b, sizeof b, "%zu bytes, first at %08x (r2 %08x)", diff, first_diff, act.call.r2);
                bad("written bytes", act.frame, where + " " + b);
            } else {
                n["written bytes checked"] += want_mem.size();
            }
            // the push
            const bool did_push = peer->pushes.size() > pushes0;
            if (did_push != act.pushed) bad("push", act.frame, did_push ? "pushed, trace did not" : "no push");
            else if (did_push) {
                const auto& p = peer->pushes.back();
                if (p.i != act.push_i || mapped(act.push_e) != p.e || p.d != act.push_d)
                    bad("push", act.frame, "index " + std::to_string(p.i) + " want " + std::to_string(act.push_i));
            }
            // the ds_open record
            const bool did_open = peer->opens.size() > opens0;
            if (did_open != act.opened) bad("ds_open", act.frame, did_open ? "sent, trace did not" : "not sent");
            else if (did_open) {
                wmnet::DsOpen mine = peer->opens.back(), want = act.open;
                if (!rename.count(want.ds_epoch)) rename[want.ds_epoch] = mine.ds_epoch;
                want.ds_epoch = mapped(want.ds_epoch);
                if (!(mine == want)) {
                    char b[200];
                    std::snprintf(b, sizeof b, "ds=%u bss=%u port=%u aid=%u bitmap=%04x len=%u want ds=%u bss=%u aid=%u",
                                  mine.ds_epoch, mine.bss_epoch, mine.port, mine.aid, mine.aid_bitmap, mine.data_len,
                                  want.ds_epoch, want.bss_epoch, want.aid);
                    bad("ds_open", act.frame, b);
                }
            }
            ++n["calls compared"];
        }
    }
    const auto& c = core.counters();
    uint64_t mism = 0;
    for (const auto& [k, v] : n)
        if (k.rfind("MISMATCH", 0) == 0) mism += v;
    std::printf("%s: %s; frames %llu; calls %llu (starts %llu, steps %llu, ends %llu); relay opens %llu\n", name.c_str(),
                mism ? "DIFFERENT" : "EQUAL", (unsigned long long)frames, (unsigned long long)n["calls compared"],
                (unsigned long long)n["starts"], (unsigned long long)n["steps"], (unsigned long long)n["ends"],
                (unsigned long long)n["relay opens"]);
    for (const auto& [k, v] : n)
        if (k.rfind("MISMATCH", 0) == 0) std::printf("  %s: %llu\n", k.c_str(), (unsigned long long)v);
    for (const auto& f : firsts) std::printf("  first: %s\n", f.c_str());
    std::printf("  written bytes checked %llu; counters ds_epoch %lld L %lld sets_rx %lld sets_consumed %lld sets_stale %lld "
                "sets_dropped_full %lld own_lag_bad %lld stall_frames %lld next_n %u queued %zu\n",
                (unsigned long long)n["written bytes checked"], c.ds_epoch, c.L, c.sets_rx, c.sets_consumed, c.sets_stale,
                c.sets_dropped_full, c.own_lag_bad, c.stall_frames, core.next_n(), core.queued());
    if (!json.empty())
        if (FILE* f = std::fopen(json.c_str(), "w")) {
            std::fprintf(f, "{\"name\":\"%s\",\"equal\":%s,\"mismatches\":%llu,\"stats\":%s}\n", name.c_str(),
                         mism ? "false" : "true", (unsigned long long)mism, core.stats_json().c_str());
            std::fclose(f);
        }
    (void)first_open_ev;
    return mism ? 1 : 0;
}
