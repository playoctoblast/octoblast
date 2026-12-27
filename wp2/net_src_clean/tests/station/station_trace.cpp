// station_trace.cpp -- open-loop check of the clean station against a hand-over trace of one station
// (design notes, not public). It feeds the game's FIFO words with their request snapshots (A9, Q, QP) and the
// events the relay client handed out (N poll_event) at their recorded times into a Station with a fake main RAM, a fake
// FIFO (the ARM9 clears the busy flag 300 cycles after each injection) and a fake client, and compares the callbacks
// and client calls the station makes with the trace's, in order. The game does not react to the station here, so a
// difference late in a run may follow from an earlier one; the first differences are the ones that count.
//   station_trace TRACE.txt [max_frame]      (a plain-text hand-over copy; gunzip it first)
// Clean room, P2-2: reads only hand-over copies.
#include "station.h"

#include "wm_net.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace blt2_clean;

namespace {

struct Ram final : GuestBus {
    std::vector<uint8_t> m = std::vector<uint8_t>(0x400000, 0);
    uint8_t r8(uint32_t a) override { return m[a & 0x3FFFFF]; }
    void w8(uint32_t a, uint8_t v) override { m[a & 0x3FFFFF] = v; }
};

std::vector<std::string> g_mine_cb, g_mine_calls;

std::string cb_key(Ram& ram, uint32_t box) {
    const uint16_t id = ram.r16(box);
    char b[64];
    if (id == 0x0E || id == 0x80 || id == 0x82)
        std::snprintf(b, sizeof b, "%02x/%u", id, ram.r16(box + 4));
    else if (id == 0x08 || id == 0x0A || id == 0x0C)
        std::snprintf(b, sizeof b, "%02x:%u", id, ram.r16(box + 8));
    else
        std::snprintf(b, sizeof b, "%02x", id);
    return b;
}

struct Fifo final : Injector {
    Ram* ram;
    uint64_t now = 0, last = 0;
    bool ready() override { return true; }
    bool inject(uint32_t w) override {
        const uint32_t box = 0x02000000u | ((w >> 6) & 0xFFFFFF);
        g_mine_cb.push_back(cb_key(*ram, box));
        if (std::getenv("TRACE_CB") && g_mine_cb.back().rfind(std::getenv("TRACE_CB"), 0) == 0)
            std::printf("   station %s at %llu\n", g_mine_cb.back().c_str(), (unsigned long long)now);
        last = now;
        return true;
    }
};

struct Net final : StationNet {
    std::deque<std::pair<uint64_t, wmnet::Event>> events;   // (available from, event)
    uint64_t now = 0;
    uint32_t seq = 0, token = 0;
    void call(const char* n) { g_mine_calls.push_back(n); }
    bool local() const override { return false; }
    void start() override {}
    void set_dormant(bool) override {}
    size_t pending_events() const override { return events.size(); }
    bool poll_event(wmnet::Event* out) override {
        if (events.empty() || events.front().first > now) return false;
        *out = events.front().second;
        events.pop_front();
        return true;
    }
    uint64_t now_us() const override { return now / 33; }
    uint64_t srtt_us() const override { return 0; }
    void parent_state(const wmnet::ParentState&) override { call("parent_state"); }
    void publish_beacon(const wmnet::Beacon&) override { call("publish_beacon"); }
    void withdraw_beacon() override { call("withdraw_beacon"); }
    void assoc_respond(const wmnet::AssocResp&) override { call("assoc_respond"); }
    void send_round(const wmnet::WmRound&) override { call("send_round"); }
    void assoc_request(const wmnet::AssocReq&) override { call("assoc_request"); }
    void child_auto_reply(bool) override { call("child_auto_reply"); }
    void child_null_reply(bool) override { call("child_null_reply"); }
    uint32_t child_reply_mode(bool, bool) override { call("child_reply_mode"); return ++token; }
    uint32_t push_reply(uint32_t, std::vector<wmnet::Packet>) override {
        call("push_reply");
        if (std::getenv("TRACE_PUSH")) std::printf("   station push %u at %llu\n", seq + 1, (unsigned long long)now);
        return ++seq;
    }
    void clear_replies() override { call("clear_replies"); }
    void disassoc(const wmnet::Disassoc&) override { call("disassoc"); }
};

std::map<std::string, std::string> fields(const std::string& s) {
    std::map<std::string, std::string> m;
    std::istringstream in(s);
    std::string w;
    while (in >> w) {
        const auto e = w.find('=');
        if (e != std::string::npos) m[w.substr(0, e)] = w.substr(e + 1);
    }
    return m;
}
std::vector<uint8_t> hex(const std::string& h) {
    std::vector<uint8_t> v;
    for (size_t i = 0; i + 1 < h.size(); i += 2) v.push_back(uint8_t(std::strtoul(h.substr(i, 2).c_str(), nullptr, 16)));
    return v;
}
unsigned long num(const std::map<std::string, std::string>& m, const char* k, int base = 10) {
    auto it = m.find(k);
    return it == m.end() ? 0 : std::strtoul(it->second.c_str(), nullptr, base);
}
std::array<uint8_t, 6> mac_of(const std::string& h) {
    std::array<uint8_t, 6> a{};
    auto v = hex(h);
    for (size_t i = 0; i < 6 && i < v.size(); ++i) a[i] = v[i];
    return a;
}

// a polled event from its N line; false for kinds the station does not use
bool parse_event(const std::string& line, wmnet::Event* ev) {
    const auto p1 = line.find("ev=");
    if (p1 == std::string::npos) return false;
    const std::string kind = line.substr(p1 + 3, line.find(' ', p1) - p1 - 3);
    const auto bar = line.find(" | ", p1);
    const std::string head = line.substr(p1, bar == std::string::npos ? std::string::npos : bar - p1);
    const std::string rec = bar == std::string::npos ? "" : line.substr(bar + 3);
    auto f = fields(rec);
    auto hf = fields(head);
    using K = wmnet::EventKind;
    if (kind == "Beacon") {
        ev->kind = K::Beacon;
        wmnet::Beacon b;
        b.bss_epoch = uint32_t(num(f, "bss"));
        b.version = uint32_t(num(f, "ver"));
        b.flags = uint8_t(num(f, "flags"));
        b.pparam = hex(f["pparam"]);
        b.ginfo = hex(f["ginfo"]);
        ev->rec = b;
    } else if (kind == "ParentState") {
        ev->kind = K::ParentState;
        wmnet::ParentState p;
        p.bss_epoch = uint32_t(num(f, "bss"));
        p.state = uint8_t(num(f, "state"));
        p.entry_open = num(f, "entry") != 0;
        p.max_entry = uint8_t(num(f, "maxent"));
        p.parent_max = uint16_t(num(f, "pmax"));
        p.child_max = uint16_t(num(f, "cmax"));
        p.mac = mac_of(f["mac"]);
        ev->rec = p;
    } else if (kind == "AssocResp") {
        ev->kind = K::AssocResp;
        wmnet::AssocResp r;
        r.bss_epoch = uint32_t(num(f, "bss"));
        r.assoc_epoch = uint32_t(num(f, "assoc"));
        r.req_id = uint16_t(num(f, "req"));
        r.child_slot = uint8_t(num(f, "slot"));
        r.result = uint8_t(num(f, "result"));
        r.aid = uint8_t(num(f, "aid"));
        r.parent_max = uint16_t(num(f, "pmax"));
        r.child_max = uint16_t(num(f, "cmax"));
        ev->rec = r;
    } else if (kind == "Disassoc") {
        ev->kind = K::Disassoc;
        wmnet::Disassoc d;
        d.bss_epoch = uint32_t(num(f, "bss"));
        d.assoc_epoch = uint32_t(num(f, "assoc"));
        d.aid = uint8_t(num(f, "aid"));
        d.origin = uint8_t(num(f, "origin"));
        d.reason = uint16_t(num(f, "reason"));
        ev->rec = d;
    } else if (kind == "DsOpen") {
        ev->kind = K::DsOpen;
        wmnet::DsOpen o;
        o.ds_epoch = uint32_t(num(f, "ds"));
        o.aid = uint8_t(num(f, "aid"));
        o.l = uint8_t(num(f, "l"));
        ev->rec = o;
    } else if (kind == "DsClose") {
        ev->kind = K::DsClose;
        wmnet::DsClose c;
        c.ds_epoch = uint32_t(num(f, "ds"));
        c.reason = uint8_t(num(f, "reason"));
        c.has_final = f["final"].rfind("1/", 0) == 0;
        ev->rec = c;
    } else if (kind == "Round") {
        ev->kind = K::Round;
        wmnet::WmRound r;
        r.bss_epoch = uint32_t(num(f, "bss"));
        r.assoc_epoch = uint32_t(num(f, "assoc"));
        r.round = uint32_t(num(f, "round"));
        size_t at = 0;
        while ((at = rec.find("[d=", at)) != std::string::npos) {
            const auto end = rec.find(']', at);
            auto pf = fields(rec.substr(at + 1, end - at - 1));
            wmnet::Packet pk;
            pk.dest = uint16_t(num(pf, "d", 16));
            const std::string body = rec.substr(at + 1, end - at - 1);
            pk.data = hex(body.substr(body.rfind(' ') + 1));
            r.pkts.push_back(pk);
            at = end;
        }
        ev->rec = r;
        ev->reply.replied = num(hf, "replied") != 0;
        ev->reply.from_queue = num(hf, "fromq") != 0;
        ev->reply.reply_seq = uint32_t(num(hf, "seq"));
        ev->reply.discarded_seq = uint32_t(num(hf, "disc"));
    } else if (kind == "MemberEvent") {
        ev->kind = K::MemberEvent;
        wmnet::MemberEvent m;
        m.aid = uint8_t(num(f, "aid"));
        m.event = uint8_t(num(f, "event"));
        ev->rec = m;
    } else {
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: station_trace TRACE.txt [max_frame]\n");
        return 2;
    }
    const long maxf = argc > 2 ? std::atol(argv[2]) : 1L << 40;
    std::ifstream in(argv[1]);
    Ram ram;
    Fifo fifo;
    fifo.ram = &ram;
    Net net;
    Station st(&ram, &fifo);
    st.set_net(&net);
    std::vector<std::string> ref_cb, ref_calls;
    std::string line;
    struct Word { uint64_t t; uint32_t w; };
    std::vector<std::pair<uint64_t, std::string>> todo;   // not used: events are queued with their times
    uint64_t now = 0;
    auto run_to = [&](uint64_t until) {
        for (int guard = 0; guard < 10000000; ++guard) {
            const uint64_t clr = ram.r16(kBusyFlag) ? fifo.last + 300 : kNever;
            const uint64_t n = std::min(st.next_event_time(), clr);
            if (n > until) break;
            now = n;
            if (ram.r16(kBusyFlag) && now >= fifo.last + 300) ram.w16(kBusyFlag, 0);
            if (st.next_event_time() <= now) {
                fifo.now = net.now = now;
                st.run_events(now);
            }
        }
        now = std::max(now, until);
        fifo.now = net.now = now;
        if (ram.r16(kBusyFlag) && now >= fifo.last + 300) ram.w16(kBusyFlag, 0);
    };
    long frame = 0;
    bool pending_word = false;
    uint64_t word_t = 0;
    uint32_t word = 0;
    auto flush_word = [&] {
        if (!pending_word) return;
        pending_word = false;
        run_to(word_t);
        fifo.now = net.now = word_t;
        st.on_arm9_word(word, word_t);
    };
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string k;
        ls >> k;
        if (k == "G") {
            ls >> frame;
            if (frame > maxf) break;
            continue;
        }
        if (k == "A9") {
            flush_word();
            long f;
            ls >> f >> word_t >> std::hex >> word;
            pending_word = true;
        } else if (k == "Q" || k == "QP") {
            std::string a, h;
            if (k == "QP") {
                std::string id, off;
                ls >> id >> off;
                if (id == "0c") continue;   // the descriptor: the layer-written part is withheld (zeroed) in a copy
            }
            ls >> a >> h;
            const uint32_t addr = uint32_t(std::strtoul(a.c_str(), nullptr, 16));
            auto v = hex(h);
            for (size_t i = 0; i < v.size(); ++i) ram.w8(addr + uint32_t(i), v[i]);
        } else if (k == "CB") {
            std::string a, flag, h;
            ls >> a >> flag >> h;
            auto v = hex(h);
            Ram tmp;
            for (size_t i = 0; i < v.size() && i < 0x40; ++i) tmp.w8(0x02000000u + uint32_t(i), v[i]);
            ref_cb.push_back(cb_key(tmp, 0x02000000u));
        } else if (k == "N") {
            flush_word();
            long f;
            uint64_t t;
            std::string name;
            ls >> f >> t >> name;
            if (name == "poll_event") {
                wmnet::Event ev;
                if (parse_event(line, &ev)) net.events.push_back({t, ev});
            } else if (name.rfind("ds_", 0) != 0 && name != "start" && name != "set_dormant") {
                ref_calls.push_back(name);
            }
        }
    }
    flush_word();
    run_to(now + 50 * kFrame);
    auto report = [](const char* what, const std::vector<std::string>& a, const std::vector<std::string>& b) {
        std::map<std::string, std::pair<int, int>> cnt;
        for (auto& x : a) ++cnt[x].first;
        for (auto& x : b) ++cnt[x].second;
        size_t i = 0;
        while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
        std::printf("%s: trace %zu, station %zu, equal prefix %zu\n", what, a.size(), b.size(), i);
        for (auto& c : cnt)
            if (c.second.first != c.second.second) std::printf("   %-18s trace %6d  station %6d\n", c.first.c_str(), c.second.first, c.second.second);
        if (i < a.size() || i < b.size()) {
            std::printf("   first difference at %zu:", i);
            for (size_t j = i >= 3 ? i - 3 : 0; j < i + 4; ++j)
                std::printf(" [%s|%s]", j < a.size() ? a[j].c_str() : "-", j < b.size() ? b[j].c_str() : "-");
            std::printf("\n");
        }
    };
    if (std::getenv("TRACE_CALLS")) {
        auto tail = [](const char* w, const std::vector<std::string>& v) {
            std::printf("%s tail:", w);
            for (size_t j = v.size() > 14 ? v.size() - 14 : 0; j < v.size(); ++j) std::printf(" %s", v[j].c_str());
            std::printf("\n");
        };
        tail("trace", ref_calls);
        tail("station", g_mine_calls);
    }
    report("callbacks", ref_cb, g_mine_cb);
    report("client calls", ref_calls, g_mine_calls);
    return 0;
}
