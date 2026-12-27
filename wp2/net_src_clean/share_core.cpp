// share_core.cpp -- clean layer C, the share layer proper (see share_core.h).
#include "share_core.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <sstream>

namespace blt2_clean {

namespace {

constexpr const char* kTextHead = "blt2-layerc-session 1";

int top_bit(uint16_t v) {
    int t = -1;
    for (int a = 0; a < 16; ++a)
        if (v >> a & 1u) t = a;
    return t;
}
// bytes the copy writes: the two u16 words, then one record slot per station 0 .. the highest bit of the bitmap
uint32_t set_bytes_of(uint16_t bitmap, uint16_t dl) {
    const int t = top_bit(bitmap);
    return t < 0 ? 4u : 4u + uint32_t(dl) * uint32_t(t + 1);
}
int popcount16(uint16_t v) {
    int c = 0;
    for (; v; v = uint16_t(v & (v - 1u))) ++c;
    return c;
}
// the record of station `aid` in a taken set (records in station order, one per set bit), or nullptr
const uint8_t* record_of(const wmnet::DsSet& s, uint8_t aid) {
    if (aid >= 16 || !(s.recv_bitmap >> aid & 1u) || s.data_len == 0) return nullptr;
    const int i = popcount16(uint16_t(s.recv_bitmap & ((1u << aid) - 1u)));
    const size_t off = size_t(i) * s.data_len;
    if (off + s.data_len > s.data.size()) return nullptr;
    return s.data.data() + off;
}

}  // namespace

// ── Start ───────────────────────────────────────────────────────────────────────────────────────────────────────────
ShareResult ShareCore::start(const ShareCall& c, ShareMemory& mem, wmnet::Client* live) {
    ++n_start_;
    const uint32_t port = c.r1, bitmap = c.r2, dl = c.r3;
    if (port > 15 || bitmap == 0 || bitmap > 0xFFFF || dl == 0 || dl > 508 ||
        set_bytes_of(uint16_t(bitmap), uint16_t(dl)) > kSetBufBytes)
        return {kShareBadParam, kCyclesStart};

    // dsInfo +0x810: written 0, then the record length (hand-over traces; question 02)
    mem.write16(c.r0 + kInfoReadOffset, 0);
    mem.write16(c.r0 + kInfoReadOffset, uint16_t(dl));

    wmnet::DsOpen d;
    d.port = uint8_t(port);
    d.aid_bitmap = uint16_t(bitmap);
    d.data_len = uint16_t(dl);
    if (st_parent_) {
        // a fresh epoch: the wall clock in seconds, above every epoch this process made [own]
        uint32_t e = uint32_t(std::time(nullptr));
        if (e <= last_epoch_made_) e = last_epoch_made_ + 1;
        if (e == 0) e = 1;
        last_epoch_made_ = e;
        d.ds_epoch = e;
        d.bss_epoch = st_bss_;
        d.aid = st_aid_;
    } else {
        d.ds_epoch = have_open_ ? last_open_.ds_epoch : 0;
        d.bss_epoch = 0;
        d.aid = st_aid_;
    }
    if (wmnet::Client* cl = source(live)) cl->ds_open(d);

    Binding nb;
    nb.on = true;
    nb.epoch = d.ds_epoch;
    nb.aid = d.aid;
    nb.port = d.port;
    nb.bitmap = d.aid_bitmap;
    nb.dl = d.data_len;
    nb.set_bytes = set_bytes_of(nb.bitmap, nb.dl);
    b_ = std::move(nb);
    if (have_open_ && last_open_.ds_epoch == b_.epoch && b_.epoch != 0) bind_from_open(last_open_);
    return {kShareOk, kCyclesStart};
}

void ShareCore::bind_from_open(const wmnet::DsOpen& o) {
    b_.on = true;
    b_.open_seen = true;
    b_.closed = false;
    b_.lead_counting = false;
    b_.first_seen = true;
    b_.consumed = 0;
    b_.epoch = o.ds_epoch;
    b_.aid = o.aid;
    b_.k = o.k;
    b_.j = o.j;
    b_.l = o.l;
    b_.next_n = b_.want = o.k;
    b_.queue.clear();
    b_.pushed.clear();
}

// ── from layer A ────────────────────────────────────────────────────────────────────────────────────────────────────
void ShareCore::note_station(bool parent, uint8_t aid, uint32_t bss_epoch) {
    st_parent_ = parent;
    st_aid_ = aid;
    st_bss_ = bss_epoch;
}

void ShareCore::note_relay_open(const wmnet::DsOpen& o) {
    have_open_ = true;
    last_open_ = o;
    if (playback_) return;   // a playback binding comes from its session text only
    cnt_.ds_epoch = o.ds_epoch;
    cnt_.L = o.l;
    if (!b_.on) return;   // a child: its Start binds from this record
    if (o.ds_epoch == b_.epoch && b_.open_seen) return;   // a repeat
    if (o.ds_epoch == b_.epoch && b_.consumed == 0) {
        // the open of the session this station's Start began (the parent): K / J / L from it, queued sets kept
        b_.open_seen = true;
        b_.first_seen = true;
        b_.lead_counting = false;
        b_.aid = o.aid;
        b_.k = o.k;
        b_.j = o.j;
        b_.l = o.l;
        b_.next_n = o.k;
        b_.want = std::max(b_.want, o.k);
        while (!b_.queue.empty() && b_.queue.front().n < o.k) {
            ++cnt_.sets_stale;
            b_.queue.pop_front();
        }
        return;
    }
    // the parent's own session announced, or a newer session (a host move): bind to it, keep the Start's sizes
    bind_from_open(o);
}

void ShareCore::note_relay_close(const wmnet::DsClose& c) {
    if (b_.on && c.ds_epoch == b_.epoch) b_.closed = true;   // the queued and still delivered sets are consumed as usual
}

// ── Step ────────────────────────────────────────────────────────────────────────────────────────────────────────────
void ShareCore::take_all(wmnet::Client* cl) {
    while (b_.queue.size() < kQueueCap) {
        wmnet::DsSet s;
        if (!cl->ds_take_set(&s)) break;
        ++cnt_.sets_rx;
        if (!b_.open_seen && !have_open_ && s.ds_epoch != b_.epoch && (b_.epoch == 0 || s.ds_epoch > b_.epoch)) {
            // no relay open from layer A (question 01): follow the sets' epoch
            b_.epoch = s.ds_epoch;
            b_.first_seen = false;
            b_.queue.clear();
            b_.pushed.clear();
            b_.consumed = 0;
        }
        if (!b_.open_seen && !b_.first_seen && s.ds_epoch == b_.epoch) {
            b_.first_seen = true;
            b_.lead_counting = true;
            b_.k = b_.next_n = b_.want = s.n;
            b_.l = 0;
        }
        if (s.ds_epoch != b_.epoch || s.n < b_.want) {
            ++cnt_.sets_stale;
            continue;
        }
        if (!b_.open_seen && b_.lead_counting) {
            if (s.recv_bitmap == 0) ++b_.l;
            else b_.lead_counting = false;
            b_.j = b_.k + std::max<uint32_t>(b_.l, 1);
            cnt_.ds_epoch = b_.epoch;
            cnt_.L = std::max<uint32_t>(b_.l, 1);
        }
        b_.want = s.n + 1;
        b_.queue.push_back(std::move(s));
    }
}

void ShareCore::note_frame_result(uint64_t frame, bool ok) {
    if (!have_frame_ || frame != frame_) {
        have_frame_ = true;
        frame_ = frame;
        frame_ok_ = frame_counted_ = false;
    }
    if (ok) {
        frame_ok_ = true;
        if (frame_counted_) {   // a stall earlier in this frame: the frame did consume a set after all
            --cnt_.stall_frames;
            frame_counted_ = false;
        }
    } else if (!frame_ok_ && !frame_counted_) {
        ++cnt_.stall_frames;
        frame_counted_ = true;
    }
}

ShareResult ShareCore::step(const ShareCall& c, ShareMemory& mem, wmnet::Client* live) {
    ++n_step_;
    if (!b_.on) {
        ++n_stall_steps_;
        note_frame_result(c.frame, false);
        return {kShareNoSession, kCyclesStepNone};
    }
    wmnet::Client* cl = source(live);
    if (cl) take_all(cl);
    if (b_.queue.empty()) {
        ++n_stall_steps_;
        last_step_stalled_ = true;
        note_frame_result(c.frame, false);
        return {kShareNoSet, kCyclesStepNone};
    }
    wmnet::DsSet s = std::move(b_.queue.front());
    b_.queue.pop_front();

    // the set into the game's buffer, records byte for byte, absent slots zero
    std::vector<uint8_t> buf(b_.set_bytes, 0);
    const uint16_t head = s.recv_bitmap == 0 ? uint16_t(1) : b_.bitmap;   // question 02
    buf[0] = uint8_t(head);
    buf[1] = uint8_t(head >> 8);
    buf[2] = uint8_t(s.recv_bitmap);
    buf[3] = uint8_t(s.recv_bitmap >> 8);
    const size_t slots = (b_.set_bytes - 4) / (b_.dl ? b_.dl : 1);
    for (uint8_t aid = 0; aid < 16 && aid < slots; ++aid)
        if (const uint8_t* r = record_of(s, aid))
            std::memcpy(buf.data() + 4 + size_t(aid) * b_.dl, r, std::min<size_t>(s.data_len, b_.dl));
    uint32_t o = 0;
    for (; o + 4 <= buf.size(); o += 4)
        mem.write32(c.r2 + o, uint32_t(buf[o]) | uint32_t(buf[o + 1]) << 8 | uint32_t(buf[o + 2]) << 16 |
                                  uint32_t(buf[o + 3]) << 24);
    for (; o < buf.size(); ++o) mem.write8(c.r2 + o, buf[o]);

    // own record of this Step: input n - K
    std::vector<uint8_t> mine(b_.dl);
    for (uint32_t i = 0; i < b_.dl; ++i) mine[i] = mem.read8(c.r1 + i);
    const uint64_t index = s.n >= b_.k ? uint64_t(s.n - b_.k) : 0;

    // own_lag_bad: the record in this station's slot against what it pushed for this set (input n - J)
    if (s.n >= b_.j) {
        const uint64_t mine_index = uint64_t(s.n - b_.j);
        for (const auto& p : b_.pushed)
            if (p.first == mine_index) {
                const uint8_t* r = record_of(s, b_.aid);
                if (!r || s.data_len != p.second.size() || std::memcmp(r, p.second.data(), p.second.size()) != 0)
                    ++cnt_.own_lag_bad;
                break;
            }
    }
    if (index >= b_.push_from) {   // [DURUM-CEKIRDEK] after a live_attach the re-consumed sets' inputs are already out
        b_.pushed.emplace_back(index, mine);
        while (b_.pushed.size() > kPushMemory) b_.pushed.pop_front();
        if (cl) cl->ds_push_input(b_.epoch, index, std::move(mine));
    }

    ++cnt_.sets_consumed;
    ++b_.consumed;
    b_.next_n = s.n + 1;
    last_step_stalled_ = false;
    note_frame_result(c.frame, true);
    return {kShareOk, kCyclesStepOk};
}

// ── End ─────────────────────────────────────────────────────────────────────────────────────────────────────────────
ShareResult ShareCore::end(const ShareCall&, ShareMemory&, wmnet::Client* live) {
    ++n_end_;
    if (b_.on) {
        if (wmnet::Client* cl = source(live)) {
            wmnet::DsClose d;
            d.ds_epoch = b_.epoch;
            d.aid = b_.aid;
            d.reason = 0;
            cl->ds_close(d);
        }
        b_ = Binding{};
    }
    return {kShareOk, kCyclesEnd};
}

// ── runner ──────────────────────────────────────────────────────────────────────────────────────────────────────────
bool ShareCore::pace_nudge(double* ds, bool) const {
    if (!b_.on || playback_ || !ds) return false;
    const size_t q = b_.queue.size();
    const size_t lag = std::max<uint32_t>(b_.l, 1);
    double v = 0.0;
    if (q == 0 && last_step_stalled_) v = 0.004;
    else if (q > lag) v = std::max(-0.008, -0.002 * double(q - lag));
    *ds = v;
    return true;
}

std::string ShareCore::stats_json() const {
    char b[720];
    std::snprintf(b, sizeof b,
                  "{\"layer\":\"clean-share\",\"ds_epoch\":%lld,\"L\":%lld,\"sets_rx\":%lld,\"sets_consumed\":%lld,"
                  "\"sets_stale\":%lld,\"sets_dropped_full\":%lld,\"own_lag_bad\":%lld,\"stall_frames\":%lld,"
                  "\"next_n\":%u,\"queued\":%zu,\"bound\":%s,\"playback\":%s,\"open_seen\":%s,\"stall_steps\":%" PRIu64
                  ",\"starts\":%" PRIu64 ",\"steps\":%" PRIu64 ",\"ends\":%" PRIu64 ",\"replay_begins\":%" PRIu64
                  ",\"replay_refused\":%" PRIu64 ",\"live_attach\":%" PRIu64 ",\"refed\":%" PRIu64 "}",
                  cnt_.ds_epoch, cnt_.L, cnt_.sets_rx, cnt_.sets_consumed, cnt_.sets_stale, cnt_.sets_dropped_full,
                  cnt_.own_lag_bad, cnt_.stall_frames, b_.next_n, b_.queue.size(), b_.on ? "true" : "false",
                  playback_ ? "true" : "false", b_.open_seen ? "true" : "false", n_stall_steps_, n_start_, n_step_,
                  n_end_, n_replay_begin_, n_refused_, n_live_attach_, n_refed_);
    return b;
}

// ── session text ────────────────────────────────────────────────────────────────────────────────────────────────────
std::string ShareCore::session_save() const {
    if (!b_.on) return std::string();
    std::ostringstream t;
    t << kTextHead << "\n"
      << "bind_epoch " << b_.epoch << "\n"
      << "next_n " << b_.next_n << "\n"
      << "bind_aid " << unsigned(b_.aid) << "\n"
      << "bind_port " << unsigned(b_.port) << "\n"
      << "bind_aid_bitmap " << b_.bitmap << "\n"
      << "bind_data_len " << b_.dl << "\n"
      << "set_bytes " << b_.set_bytes << "\n"
      << "first_k " << b_.k << "\n"
      << "first_j " << b_.j << "\n"
      << "lag " << b_.l << "\n";
    return t.str();
}

bool share_parse_session(const std::string& text, ShareCore::Binding* out, std::string* err) {
    auto fail = [&](const std::string& why) {
        if (err) *err = "share layer session text: " + why;
        return false;
    };
    if (text.size() > 64 * 1024) return fail("too long");
    static const char* const kKeys[] = {"bind_epoch",    "next_n",    "bind_aid", "bind_port", "bind_aid_bitmap",
                                        "bind_data_len", "set_bytes", "first_k",  "first_j",   "lag"};
    std::map<std::string, uint64_t> v;
    std::istringstream in(text);
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first) {
            first = false;
            if (line != kTextHead) return fail("not of this version");
            continue;
        }
        if (line.empty()) continue;
        const size_t sp = line.find(' ');
        const std::string key = line.substr(0, sp);
        if (std::find_if(std::begin(kKeys), std::end(kKeys), [&](const char* k) { return key == k; }) == std::end(kKeys))
            continue;   // not ours: ignored
        const std::string val = sp == std::string::npos ? std::string() : line.substr(sp + 1);
        if (val.empty() || val.size() > 10 || !std::all_of(val.begin(), val.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
            return fail(key + " is not a decimal of at most 10 digits");
        const uint64_t x = std::strtoull(val.c_str(), nullptr, 10);
        if (x > 0xFFFFFFFFull) return fail(key + " is out of range");
        if (!v.emplace(key, x).second) return fail(key + " is repeated");
    }
    if (first) return fail("empty");
    for (const char* k : kKeys)
        if (!v.count(k)) return fail(std::string(k) + " is missing");
    const uint64_t epoch = v["bind_epoch"], next = v["next_n"], aid = v["bind_aid"], port = v["bind_port"],
                   bitmap = v["bind_aid_bitmap"], dl = v["bind_data_len"], sb = v["set_bytes"], k = v["first_k"],
                   j = v["first_j"], l = v["lag"];
    if (epoch == 0) return fail("bind_epoch is out of range");
    if (aid > 15) return fail("bind_aid is out of range");
    if (port > 15) return fail("bind_port is out of range");
    if (bitmap == 0 || bitmap > 0xFFFF || !(bitmap >> aid & 1u)) return fail("bind_aid_bitmap is out of range");
    if (dl == 0 || dl > 508) return fail("bind_data_len is out of range");
    if (sb != set_bytes_of(uint16_t(bitmap), uint16_t(dl)) || sb > ShareCore::kSetBufBytes)
        return fail("set_bytes is out of range");
    if (k > j || k > next || l > 16) return fail("first_k / first_j / lag are out of range");
    ShareCore::Binding b;
    b.on = true;
    b.open_seen = true;
    b.first_seen = true;
    b.lead_counting = false;
    b.epoch = uint32_t(epoch);
    b.next_n = b.want = uint32_t(next);
    b.aid = uint8_t(aid);
    b.port = uint8_t(port);
    b.bitmap = uint16_t(bitmap);
    b.dl = uint16_t(dl);
    b.set_bytes = uint32_t(sb);
    b.k = uint32_t(k);
    b.j = uint32_t(j);
    b.l = uint32_t(l);
    *out = std::move(b);
    return true;
}

bool ShareCore::replay_begin(const std::string& text, wmnet::Client* client, std::string* err) {
    Binding nb;
    if (!client) {
        if (err) *err = "share layer: no relay client for playback";
        ++n_refused_;
        return false;
    }
    if (!share_parse_session(text, &nb, err)) {
        ++n_refused_;
        return false;
    }
    b_ = std::move(nb);
    playback_ = true;
    replay_client_ = client;
    cnt_.ds_epoch = b_.epoch;
    cnt_.L = b_.l;
    last_step_stalled_ = false;
    ++n_replay_begin_;
    return true;
}

bool ShareCore::live_attach(const std::string& text, const std::vector<wmnet::DsSet>& refeed, std::string* err) {
    auto refuse = [&](const std::string& why) {
        if (err) *err = "share layer live attach: " + why;
        ++n_refused_;
        return false;
    };
    if (playback_) return refuse("the layer is playing a replay");
    Binding nb;
    if (!share_parse_session(text, &nb, err)) {
        ++n_refused_;
        return false;
    }
    // the sets handed again: exactly the state's next_n .. (this binding's next_n - 1) of the state's session, in order,
    // each of the binding's slot shape (what the network codec accepts for this session)
    // [DURUM-YOLLAR] "opened by state": a rebuild (a returning player, a newcomer) holds the relay's open back while it waits
    // for the room's state, so its own Start's binding is provisional (no open seen) and has consumed nothing. Such a binding
    // is not a session yet: the state's binding replaces it, as on a console that never started the session.
    const bool bound = b_.on && (b_.open_seen || b_.consumed != 0);
    const uint32_t upto = bound ? b_.next_n : nb.next_n + uint32_t(refeed.size());
    if (refeed.size() > kQueueCap * 64) return refuse("too many sets to hand again");
    for (size_t i = 0; i < refeed.size(); ++i) {
        const wmnet::DsSet& s = refeed[i];
        if (s.ds_epoch != nb.epoch || s.n != nb.next_n + uint32_t(i)) return refuse("the sets to hand again are not the state's next ones");
        if (s.data_len != nb.dl || !wmnet::ds_slots_ok(s.recv_bitmap, s.data_len) ||
            s.data.size() != size_t(popcount16(s.recv_bitmap)) * s.data_len)
            return refuse("a set to hand again is not valid");
    }
    if (bound) {
        // the same session: this station's own facts stay (aid, K, J, L, the open); only the set it consumes next moves
        // back to the state's
        if (nb.epoch != b_.epoch) return refuse("the state is of another session");
        if (nb.port != b_.port || nb.bitmap != b_.bitmap || nb.dl != b_.dl || nb.set_bytes != b_.set_bytes)
            return refuse("the state's session has another shape");
        if (nb.next_n > b_.next_n) return refuse("the state is ahead of this station");
        if (upto - nb.next_n != refeed.size()) return refuse("the sets to hand again do not reach this station's next set");
        if (b_.next_n < b_.k) return refuse("this station has not consumed its first set");
        b_.push_from = std::max<uint64_t>(b_.push_from, uint64_t(b_.next_n - b_.k));
        for (size_t i = refeed.size(); i-- > 0;) b_.queue.push_front(refeed[i]);
        b_.next_n = nb.next_n;
    } else {
        // not bound: the state's binding on the live client (its aid, K, J, L); every input from here is new
        nb.queue.assign(refeed.begin(), refeed.end());
        nb.want = upto;
        nb.push_from = nb.next_n >= nb.k ? uint64_t(nb.next_n - nb.k) : 0;   // the inputs below were the state's station's
        b_ = std::move(nb);
        cnt_.ds_epoch = b_.epoch;
        cnt_.L = b_.l;
    }
    last_step_stalled_ = false;
    ++n_live_attach_;
    n_refed_ += refeed.size();
    return true;
}

void ShareCore::replay_end() {
    if (!playback_) return;
    playback_ = false;
    replay_client_ = nullptr;
    b_ = Binding{};
}

void ShareCore::reset() {
    // the state of a fresh process (host API §1; P2-5 fix C-1): no binding, no playback, no station facts or relay
    // open, the eight counters and the call counts at zero (ds_epoch 0, L 0). Kept: the last epoch this process made,
    // so that a parent's next Start never offers the relay an epoch it already used.
    const uint32_t made = last_epoch_made_;
    *this = ShareCore{};
    last_epoch_made_ = made;
}

}  // namespace blt2_clean
