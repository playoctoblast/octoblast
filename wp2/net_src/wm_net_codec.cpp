// wm_net_codec.cpp -- see wm_net_codec.h. Mirrors net/blt2-net/src/proto/wire.rs
// statement by statement, including the order of checks (so the error class
// of a rejected datagram matches the Rust decoder's).
#include "wm_net_codec.h"

#include <cstring>
#include <type_traits>

namespace wmnet {

Lane lane_of(uint8_t t) {
    if (t <= 0x2F) return Lane::R;
    if (t <= 0x3F) return Lane::C;
    if (t <= 0x5F) return Lane::F;
    if (t <= 0x7F) return Lane::U;
    return Lane::Invalid;
}

const char* wire_error_name(WireError e) {
    switch (e) {
        case WireError::None: return "None";
        case WireError::TooShort: return "TooShort";
        case WireError::TooLong: return "TooLong";
        case WireError::BadMagic: return "BadMagic";
        case WireError::BadVersion: return "BadVersion";
        case WireError::BadFlags: return "BadFlags";
        case WireError::BadHelloLength: return "BadHelloLength";
        case WireError::HelloPadding: return "HelloPadding";
        case WireError::UnknownRecord: return "UnknownRecord";
        case WireError::Truncated: return "Truncated";
        case WireError::BadField: return "BadField";
        case WireError::BadLength: return "BadLength";
        case WireError::Reserved: return "Reserved";
        case WireError::BadTag: return "BadTag";
    }
    return "?";
}

// ------------------------------------------------------------------ header

void Header::encode(Writer& w) const {
    w.u16(MAGIC);
    w.u8(VERSION);
    w.u8(flags());
    w.u64(session_id);
    w.u32(seq);
    w.u32(r_ack);
    w.u32(r_sack);
    w.u32(t_tx);
    w.u32(t_echo);
    w.u32(t_held);
}

WireError Header::decode(const uint8_t* d, size_t n, Header* out) {
    if (n < HEADER_LEN + TAG_LEN) return WireError::TooShort;
    if (n > MAX_DATAGRAM) return WireError::TooLong;
    Reader r(d, n);
    if (r.u16() != MAGIC) return WireError::BadMagic;
    uint8_t v = r.u8();
    if (v != VERSION) return WireError::BadVersion;
    uint8_t flags = r.u8();
    uint8_t kind = flags & FLAG_KIND_MASK;
    if ((flags & FLAG_RESERVED) != 0 || kind > KIND_HELLO) return WireError::BadFlags;
    Header h;
    h.kind = kind;
    h.echo = (flags & FLAG_ECHO) != 0;
    h.session_id = r.u64();
    h.seq = r.u32();
    h.r_ack = r.u32();
    h.r_sack = r.u32();
    h.t_tx = r.u32();
    h.t_echo = r.u32();
    h.t_held = r.u32();
    if (!r.ok) return WireError::Truncated;
    if (!h.echo && (h.t_echo != 0 || h.t_held != 0)) return WireError::BadFlags;
    if (h.seq == 0 || h.session_id == 0) return WireError::BadFlags;
    if (kind == KIND_HELLO && n != HELLO_LEN) return WireError::BadHelloLength;
    *out = h;
    return WireError::None;
}

void Hello::encode_body(Writer& w) const {
    w.u16(proto);
    w.u16(0);
    w.bytes(ticket_id.data(), 16);
    w.bytes(mac.data(), 6);
    w.u16(0);
    w.bytes(build_hash.data(), 8);
    w.bytes(rom_sha1.data(), 20);
    w.u64(client_time_ms);
    size_t target = HELLO_LEN - TAG_LEN;
    if (w.buf.size() < target) w.zeros(target - w.buf.size());
}

WireError Hello::decode(const uint8_t* payload, size_t n, Hello* out) {
    if (n != HELLO_LEN - HEADER_LEN - TAG_LEN) return WireError::BadHelloLength;
    Reader r(payload, n);
    Hello h;
    h.proto = r.u16();
    if (r.u16() != 0) return WireError::Reserved;
    const uint8_t* q;
    r.take(16, &q);
    std::memcpy(h.ticket_id.data(), q, 16);
    r.take(6, &q);
    std::memcpy(h.mac.data(), q, 6);
    if (r.u16() != 0) return WireError::Reserved;
    r.take(8, &q);
    std::memcpy(h.build_hash.data(), q, 8);
    r.take(20, &q);
    std::memcpy(h.rom_sha1.data(), q, 20);
    h.client_time_ms = r.u64();
    if (!r.ok) return WireError::Truncated;
    for (size_t i = r.pos; i < n; ++i) {
        if (payload[i] != 0) return WireError::HelloPadding;
    }
    *out = h;
    return WireError::None;
}

// ------------------------------------------------------------------ records

namespace {

struct TypeInfo {
    uint8_t type;
    const char* name;
};

// Same order as the Record variant.
const TypeInfo kTypes[] = {
    {rt::NOP, "NOP"},
    {rt::ASSOC_REQ, "ASSOC_REQ"},
    {rt::ASSOC_RESP, "ASSOC_RESP"},
    {rt::DISASSOC, "DISASSOC"},
    {rt::PARENT_STATE, "PARENT_STATE"},
    {rt::MEMBER_EVENT, "MEMBER_EVENT"},
    {rt::WM_ROUND, "WM_ROUND"},
    {rt::WM_REPLY, "WM_REPLY"},
    {rt::DS_OPEN, "DS_OPEN"},
    {rt::DS_CLOSE, "DS_CLOSE"},
    {rt::WELCOME, "WELCOME"},
    {rt::REJECT, "REJECT"},
    {rt::BYE, "BYE"},
    {rt::SACK_EXT, "SACK_EXT"},
    {rt::DS_INPUT, "DS_INPUT"},
    {rt::DS_SET, "DS_SET"},
    {rt::DS_ACK, "DS_ACK"},
    {rt::BEACON, "BEACON"},
    {rt::STATS, "STATS"},
    {rt::ECHO, "ECHO"},
    {rt::PATH_CHALLENGE, "PATH_CHALLENGE"},
    {rt::PATH_RESPONSE, "PATH_RESPONSE"},
    {rt::PARTY_INPUT, "PARTY_INPUT"},
};
static_assert(sizeof(kTypes) / sizeof(kTypes[0]) == std::variant_size_v<Record>,
              "type table must cover the Record variant");

bool aid_ok(uint8_t a) { return a <= MAX_AID; }
bool slot_ok(uint8_t s) { return s <= MAX_SLOT; }

int popcount16(uint16_t v) {
    int c = 0;
    while (v) {
        v &= uint16_t(v - 1);
        ++c;
    }
    return c;
}

void encode_pkts(Writer& w, const std::vector<Packet>& pkts) {
    for (const Packet& p : pkts) {
        w.u16(p.dest);
        w.u8(p.port);
        w.u8(p.prio);
        w.u16(uint16_t(p.data.size()));
        w.bytes(p.data);
    }
}

WireError decode_pkts(Reader& r, size_t n, std::vector<Packet>* out) {
    if (n > MAX_ROUND_PKTS) return WireError::BadField;
    out->clear();
    out->reserve(n);
    size_t total = 0;
    for (size_t i = 0; i < n; ++i) {
        Packet p;
        p.dest = r.u16();
        p.port = r.u8();
        p.prio = r.u8();
        size_t len = r.u16();
        if (!r.ok) return WireError::Truncated;
        if (p.port >= NUM_PORTS) return WireError::BadField;
        if (p.prio > 3) return WireError::BadField;
        if (len > MP_DATA_MAX) return WireError::BadField;
        total += len;
        if (total > MP_DATA_MAX) return WireError::BadField;
        const uint8_t* q;
        if (!r.take(len, &q)) return WireError::Truncated;
        p.data.assign(q, q + len);
        out->push_back(std::move(p));
    }
    return WireError::None;
}

}  // namespace

bool ds_slots_ok(uint16_t bitmap, uint16_t data_len) {
    return (bitmap & ~uint16_t(0x00FF)) == 0 && data_len >= 1 &&
           size_t(data_len) * size_t(popcount16(bitmap)) <= DS_DATA_MAX;
}

const uint8_t* DsSet::slot(uint8_t aid) const {
    if (aid > MAX_AID || (recv_bitmap & (1u << aid)) == 0) return nullptr;
    size_t idx = size_t(popcount16(uint16_t(recv_bitmap & ((1u << aid) - 1))));
    size_t dl = data_len;
    if ((idx + 1) * dl > data.size()) return nullptr;
    return data.data() + idx * dl;
}

uint8_t record_type(const Record& r) { return kTypes[r.index()].type; }
const char* record_name(const Record& r) { return kTypes[r.index()].name; }

bool record_is_sparse(const Record& r) {
    return std::holds_alternative<AssocReq>(r) || std::holds_alternative<AssocResp>(r) ||
           std::holds_alternative<Disassoc>(r) || std::holds_alternative<ParentState>(r) ||
           std::holds_alternative<DsOpen>(r) || std::holds_alternative<DsClose>(r);
}

void encode_body(const Record& rec, Writer& w) {
    std::visit(
        [&w](const auto& x) {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, Nop>) {
            } else if constexpr (std::is_same_v<T, AssocReq>) {
                w.u32(x.bss_epoch);
                w.u32(x.assoc_epoch);
                w.u16(x.req_id);
                w.u8(x.child_slot);
                w.u8(0);
                w.bytes(x.mac.data(), 6);
                w.bytes(x.ssid.data(), SSID_LEN);
            } else if constexpr (std::is_same_v<T, AssocResp>) {
                w.u32(x.bss_epoch);
                w.u32(x.assoc_epoch);
                w.u16(x.req_id);
                w.u8(x.child_slot);
                w.u8(x.result);
                w.u8(x.aid);
                w.u8(0);
                w.u16(x.parent_max);
                w.u16(x.child_max);
            } else if constexpr (std::is_same_v<T, Disassoc>) {
                w.u32(x.bss_epoch);
                w.u32(x.assoc_epoch);
                w.u8(x.aid);
                w.u8(x.origin);
                w.u16(x.reason);
                w.u8(x.child_slot);
                w.u8(0);
            } else if constexpr (std::is_same_v<T, ParentState>) {
                w.u32(x.bss_epoch);
                w.u8(x.state);
                w.u8(x.entry_open ? 1 : 0);
                w.u8(x.max_entry);
                w.u8(0);
                w.u16(x.parent_max);
                w.u16(x.child_max);
                w.bytes(x.mac.data(), 6);
            } else if constexpr (std::is_same_v<T, MemberEvent>) {
                w.u8(x.slot);
                w.u8(x.aid);
                w.u8(x.event);
                w.u8(x.reason);
                w.u16(x.silent_ms);
                w.u16(0);
                w.u32(x.assoc_epoch);
            } else if constexpr (std::is_same_v<T, WmRound>) {
                w.u32(x.bss_epoch);
                w.u32(x.assoc_epoch);
                w.u32(x.round);
                w.u8(x.flags);
                w.u8(uint8_t(x.pkts.size()));
                w.u16(0);
                encode_pkts(w, x.pkts);
            } else if constexpr (std::is_same_v<T, WmReply>) {
                w.u32(x.bss_epoch);
                w.u32(x.assoc_epoch);
                w.u32(x.round);
                w.u8(x.aid);
                w.u8(uint8_t(x.pkts.size()));
                w.u16(0);
                encode_pkts(w, x.pkts);
            } else if constexpr (std::is_same_v<T, DsOpen>) {
                w.u32(x.ds_epoch);
                w.u32(x.bss_epoch);
                w.u8(x.port);
                w.u8(x.aid);
                w.u16(x.aid_bitmap);
                w.u16(x.data_len);
                w.u8(x.l);
                w.u8(x.flags);
                w.u32(x.k);
                w.u32(x.j);
            } else if constexpr (std::is_same_v<T, DsClose>) {
                w.u32(x.ds_epoch);
                w.u8(x.aid);
                w.u8(x.reason);
                w.u16(x.has_final ? ds_close_flags::FINAL : 0);
                if (x.has_final) w.u32(x.final_n);
            } else if constexpr (std::is_same_v<T, Welcome>) {
                w.u16(x.proto);
                w.u8(x.role);
                w.u8(x.slot);
                w.u8(x.mode);
                w.u8(x.max_stations);
                w.u16(0);
                w.u32(x.t_drop_ms);
                w.u32(x.server_flags);
            } else if constexpr (std::is_same_v<T, Reject> || std::is_same_v<T, Bye>) {
                w.u8(x.reason);
                w.zeros(3);
            } else if constexpr (std::is_same_v<T, SackExt>) {
                w.u32(x.base);
                w.u8(uint8_t(x.bits.size()));
                w.u8(0);
                w.bytes(x.bits);
            } else if constexpr (std::is_same_v<T, DsInput>) {
                w.u32(x.ds_epoch);
                w.u32(x.first_i);
                w.u8(x.count);
                w.u8(0);
                w.u16(x.data_len);
                w.bytes(x.data);
            } else if constexpr (std::is_same_v<T, DsSet>) {
                w.u32(x.ds_epoch);
                w.u32(x.n);
                w.u16(x.recv_bitmap);
                w.u16(x.data_len);
                w.bytes(x.data);
            } else if constexpr (std::is_same_v<T, DsAck>) {
                w.u32(x.ds_epoch);
                w.u32(x.next);
                w.u32(x.sack);
            } else if constexpr (std::is_same_v<T, Beacon>) {
                w.u32(x.bss_epoch);
                w.u32(x.version);
                w.u8(x.flags);
                w.u8(0);
                w.u16(uint16_t(x.pparam.size()));
                w.u16(uint16_t(x.ginfo.size()));
                w.u16(0);
                w.bytes(x.pparam);
                w.bytes(x.ginfo);
            } else if constexpr (std::is_same_v<T, StatsRecord>) {
                w.u32(x.rtt_us);
                w.u32(x.rttvar_us);
                w.u32(x.loss_ppm);
                w.u8(uint8_t(x.entries.size()));
                w.zeros(3);
                for (const StatsEntry& e : x.entries) {
                    w.u8(e.slot);
                    w.u8(e.aid);
                    w.u8(e.flags);
                    w.u8(0);
                    w.u32(e.rtt_us);
                }
            } else if constexpr (std::is_same_v<T, Echo>) {
                w.u32(x.nonce);
                w.u8(x.reply ? 1 : 0);
                w.zeros(3);
            } else if constexpr (std::is_same_v<T, PathChallenge> ||
                                 std::is_same_v<T, PathResponse>) {
                w.bytes(x.data.data(), 8);
            } else if constexpr (std::is_same_v<T, PartyInput>) {
                w.u32(x.ds_epoch);
                w.u32(x.first_i);
                w.u8(x.count);
                w.u8(x.nv);
                w.u16(0);
                for (uint16_t k : x.keys) w.u16(k);
            }
        },
        rec);
}

#define WM_RD(expr)                                 \
    expr;                                           \
    if (!r.ok) return WireError::Truncated
#define WM_NEED(cond)                               \
    if (!(cond)) return WireError::BadField
#define WM_ZERO8(v)                                 \
    if ((v) != 0) return WireError::Reserved
#define WM_ZERO16(v)                                \
    if ((v) != 0) return WireError::Reserved

WireError decode_body(uint8_t t, const uint8_t* body, size_t len, Record* out) {
    Reader r(body, len);
    const uint8_t* q = nullptr;
    switch (t) {
        case rt::NOP:
            *out = Nop{};
            break;
        case rt::ASSOC_REQ: {
            AssocReq a;
            WM_RD(a.bss_epoch = r.u32());
            WM_RD(a.assoc_epoch = r.u32());
            WM_RD(a.req_id = r.u16());
            WM_RD(a.child_slot = r.u8());
            WM_RD(uint8_t z = r.u8());
            WM_ZERO8(z);
            if (!r.take(6, &q)) return WireError::Truncated;
            std::memcpy(a.mac.data(), q, 6);
            if (!r.take(SSID_LEN, &q)) return WireError::Truncated;
            std::memcpy(a.ssid.data(), q, SSID_LEN);
            WM_NEED(slot_ok(a.child_slot) || a.child_slot == NO_SLOT);
            *out = a;
            break;
        }
        case rt::ASSOC_RESP: {
            AssocResp a;
            WM_RD(a.bss_epoch = r.u32());
            WM_RD(a.assoc_epoch = r.u32());
            WM_RD(a.req_id = r.u16());
            WM_RD(a.child_slot = r.u8());
            WM_RD(a.result = r.u8());
            WM_RD(a.aid = r.u8());
            WM_RD(uint8_t z = r.u8());
            WM_ZERO8(z);
            WM_RD(a.parent_max = r.u16());
            WM_RD(a.child_max = r.u16());
            WM_NEED(slot_ok(a.child_slot));
            WM_NEED(a.result <= 7);
            WM_NEED(aid_ok(a.aid));
            WM_NEED(a.parent_max <= MP_DATA_MAX);
            WM_NEED(a.child_max <= MP_DATA_MAX);
            *out = a;
            break;
        }
        case rt::DISASSOC: {
            Disassoc d;
            WM_RD(d.bss_epoch = r.u32());
            WM_RD(d.assoc_epoch = r.u32());
            WM_RD(d.aid = r.u8());
            WM_RD(d.origin = r.u8());
            WM_RD(d.reason = r.u16());
            WM_RD(d.child_slot = r.u8());
            WM_RD(uint8_t z = r.u8());
            WM_ZERO8(z);
            WM_NEED(aid_ok(d.aid));
            WM_NEED(d.origin <= 3);
            WM_NEED(slot_ok(d.child_slot) || d.child_slot == NO_SLOT);
            *out = d;
            break;
        }
        case rt::PARENT_STATE: {
            ParentState p;
            WM_RD(p.bss_epoch = r.u32());
            WM_RD(p.state = r.u8());
            WM_RD(uint8_t eo = r.u8());
            WM_RD(p.max_entry = r.u8());
            WM_RD(uint8_t z = r.u8());
            WM_ZERO8(z);
            WM_RD(p.parent_max = r.u16());
            WM_RD(p.child_max = r.u16());
            if (!r.take(6, &q)) return WireError::Truncated;
            std::memcpy(p.mac.data(), q, 6);
            WM_NEED(p.state >= 1 && p.state <= 7);
            WM_NEED(eo <= 1);
            WM_NEED(p.max_entry <= MAX_AID);
            WM_NEED(p.parent_max <= MP_DATA_MAX);
            WM_NEED(p.child_max <= MP_DATA_MAX);
            p.entry_open = eo == 1;
            *out = p;
            break;
        }
        case rt::MEMBER_EVENT: {
            MemberEvent m;
            WM_RD(m.slot = r.u8());
            WM_RD(m.aid = r.u8());
            WM_RD(m.event = r.u8());
            WM_RD(m.reason = r.u8());
            WM_RD(m.silent_ms = r.u16());
            WM_RD(uint16_t z = r.u16());
            WM_ZERO16(z);
            WM_RD(m.assoc_epoch = r.u32());
            WM_NEED(slot_ok(m.slot));
            WM_NEED(aid_ok(m.aid) || m.aid == NO_AID);
            WM_NEED(m.event >= 1 && m.event <= 5);
            *out = m;
            break;
        }
        case rt::WM_ROUND: {
            WmRound m;
            WM_RD(m.bss_epoch = r.u32());
            WM_RD(m.assoc_epoch = r.u32());
            WM_RD(m.round = r.u32());
            WM_RD(m.flags = r.u8());
            WM_RD(size_t n = r.u8());
            WM_RD(uint16_t z = r.u16());
            WM_ZERO16(z);
            WM_ZERO8(m.flags);
            WireError e = decode_pkts(r, n, &m.pkts);
            if (e != WireError::None) return e;
            *out = std::move(m);
            break;
        }
        case rt::WM_REPLY: {
            WmReply m;
            WM_RD(m.bss_epoch = r.u32());
            WM_RD(m.assoc_epoch = r.u32());
            WM_RD(m.round = r.u32());
            WM_RD(m.aid = r.u8());
            WM_RD(size_t n = r.u8());
            WM_RD(uint16_t z = r.u16());
            WM_ZERO16(z);
            WM_NEED(aid_ok(m.aid));
            WireError e = decode_pkts(r, n, &m.pkts);
            if (e != WireError::None) return e;
            *out = std::move(m);
            break;
        }
        case rt::DS_OPEN: {
            DsOpen d;
            WM_RD(d.ds_epoch = r.u32());
            WM_RD(d.bss_epoch = r.u32());
            WM_RD(d.port = r.u8());
            WM_RD(d.aid = r.u8());
            WM_RD(d.aid_bitmap = r.u16());
            WM_RD(d.data_len = r.u16());
            WM_RD(d.l = r.u8());
            WM_RD(d.flags = r.u8());
            WM_NEED((d.flags & uint8_t(~ds_open_flags::KNOWN)) == 0);
            WM_RD(d.k = r.u32());
            WM_RD(d.j = r.u32());
            WM_NEED(d.port < NUM_PORTS);
            WM_NEED(aid_ok(d.aid));
            WM_NEED(ds_slots_ok(uint16_t(d.aid_bitmap | (1u << d.aid)), d.data_len));
            WM_NEED(d.l <= 16);
            *out = d;
            break;
        }
        case rt::DS_CLOSE: {
            DsClose d;
            WM_RD(d.ds_epoch = r.u32());
            WM_RD(d.aid = r.u8());
            WM_RD(d.reason = r.u8());
            WM_RD(uint16_t fl = r.u16());
            WM_NEED((fl & ~ds_close_flags::KNOWN) == 0);
            d.has_final = (fl & ds_close_flags::FINAL) != 0;
            if (d.has_final) {
                WM_RD(d.final_n = r.u32());
            }
            WM_NEED(aid_ok(d.aid));
            WM_NEED(d.reason <= 7);
            *out = d;
            break;
        }
        case rt::WELCOME: {
            Welcome x;
            WM_RD(x.proto = r.u16());
            WM_RD(x.role = r.u8());
            WM_RD(x.slot = r.u8());
            WM_RD(x.mode = r.u8());
            WM_RD(x.max_stations = r.u8());
            WM_RD(uint16_t z = r.u16());
            WM_ZERO16(z);
            WM_RD(x.t_drop_ms = r.u32());
            WM_RD(x.server_flags = r.u32());
            WM_NEED(x.role <= 1);
            WM_NEED(slot_ok(x.slot));
            WM_NEED(x.mode <= 1);
            WM_NEED(x.max_stations >= 1 && x.max_stations <= MAX_STATIONS);
            *out = x;
            break;
        }
        case rt::REJECT:
        case rt::BYE: {
            WM_RD(uint8_t reason = r.u8());
            WM_RD(uint8_t z8 = r.u8());
            WM_ZERO8(z8);
            WM_RD(uint16_t z16 = r.u16());
            WM_ZERO16(z16);
            WM_NEED(reason <= 15);
            if (t == rt::REJECT) {
                *out = Reject{reason};
            } else {
                *out = Bye{reason};
            }
            break;
        }
        case rt::SACK_EXT: {
            SackExt s;
            WM_RD(s.base = r.u32());
            WM_RD(size_t n = r.u8());
            WM_RD(uint8_t z = r.u8());
            WM_ZERO8(z);
            WM_NEED(n >= 1 && n <= SACK_EXT_MAX_BYTES);
            if (!r.take(n, &q)) return WireError::Truncated;
            s.bits.assign(q, q + n);
            WM_NEED(s.bits[n - 1] != 0);
            *out = std::move(s);
            break;
        }
        case rt::DS_INPUT: {
            DsInput d;
            WM_RD(d.ds_epoch = r.u32());
            WM_RD(d.first_i = r.u32());
            WM_RD(d.count = r.u8());
            WM_RD(uint8_t z = r.u8());
            WM_ZERO8(z);
            WM_RD(d.data_len = r.u16());
            WM_NEED(d.count >= 1);
            WM_NEED(d.data_len >= 1 && d.data_len <= DS_DATA_MAX);
            WM_NEED(uint64_t(d.first_i) + (d.count - 1) <= 0xFFFFFFFFull);
            size_t n = size_t(d.count) * size_t(d.data_len);
            WM_NEED(n <= MAX_PAYLOAD);
            if (!r.take(n, &q)) return WireError::Truncated;
            d.data.assign(q, q + n);
            *out = std::move(d);
            break;
        }
        case rt::DS_SET: {
            DsSet d;
            WM_RD(d.ds_epoch = r.u32());
            WM_RD(d.n = r.u32());
            WM_RD(d.recv_bitmap = r.u16());
            WM_RD(d.data_len = r.u16());
            WM_NEED(ds_slots_ok(d.recv_bitmap, d.data_len));
            size_t sz = size_t(popcount16(d.recv_bitmap)) * d.data_len;
            if (!r.take(sz, &q)) return WireError::Truncated;
            d.data.assign(q, q + sz);
            *out = std::move(d);
            break;
        }
        case rt::DS_ACK: {
            DsAck a;
            WM_RD(a.ds_epoch = r.u32());
            WM_RD(a.next = r.u32());
            WM_RD(a.sack = r.u32());
            *out = a;
            break;
        }
        case rt::PARTY_INPUT: {   // V22; the order of checks follows wire.rs
            PartyInput p;
            WM_RD(p.ds_epoch = r.u32());
            WM_RD(p.first_i = r.u32());
            WM_RD(p.count = r.u8());
            WM_RD(p.nv = r.u8());
            WM_RD(uint16_t z = r.u16());
            WM_ZERO16(z);
            WM_NEED(p.count >= 1);
            WM_NEED(p.nv >= 1 && p.nv <= PARTY_NV_MAX);
            WM_NEED(uint64_t(p.first_i) + (p.count - 1) <= 0xFFFFFFFFull);
            const size_t n = size_t(p.count) * size_t(p.nv);
            p.keys.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                WM_RD(const uint16_t k = r.u16());
                WM_NEED((k & ~PARTY_KEY_MASK) == 0);
                p.keys.push_back(k);
            }
            *out = std::move(p);
            break;
        }
        case rt::BEACON: {
            Beacon b;
            WM_RD(b.bss_epoch = r.u32());
            WM_RD(b.version = r.u32());
            WM_RD(b.flags = r.u8());
            WM_RD(uint8_t z8 = r.u8());
            WM_ZERO8(z8);
            WM_RD(size_t pl = r.u16());
            WM_RD(size_t gl = r.u16());
            WM_RD(uint16_t z16 = r.u16());
            WM_ZERO16(z16);
            WM_NEED(b.flags <= 3);
            WM_NEED(pl <= PPARAM_MAX);
            WM_NEED(gl <= GINFO_MAX);
            if (!r.take(pl, &q)) return WireError::Truncated;
            b.pparam.assign(q, q + pl);
            if (!r.take(gl, &q)) return WireError::Truncated;
            b.ginfo.assign(q, q + gl);
            *out = std::move(b);
            break;
        }
        case rt::STATS: {
            StatsRecord s;
            WM_RD(s.rtt_us = r.u32());
            WM_RD(s.rttvar_us = r.u32());
            WM_RD(s.loss_ppm = r.u32());
            WM_RD(size_t n = r.u8());
            WM_RD(uint8_t z8 = r.u8());
            WM_ZERO8(z8);
            WM_RD(uint16_t z16 = r.u16());
            WM_ZERO16(z16);
            WM_NEED(n <= MAX_STATIONS);
            for (size_t i = 0; i < n; ++i) {
                StatsEntry e;
                WM_RD(e.slot = r.u8());
                WM_RD(e.aid = r.u8());
                WM_RD(e.flags = r.u8());
                WM_RD(uint8_t ez = r.u8());
                WM_ZERO8(ez);
                WM_RD(e.rtt_us = r.u32());
                WM_NEED(slot_ok(e.slot));
                WM_NEED(aid_ok(e.aid) || e.aid == NO_AID);
                s.entries.push_back(e);
            }
            *out = std::move(s);
            break;
        }
        case rt::ECHO: {
            Echo e;
            WM_RD(e.nonce = r.u32());
            WM_RD(uint8_t flags = r.u8());
            WM_RD(uint8_t z8 = r.u8());
            WM_ZERO8(z8);
            WM_RD(uint16_t z16 = r.u16());
            WM_ZERO16(z16);
            WM_NEED(flags <= 1);
            e.reply = flags == 1;
            *out = e;
            break;
        }
        case rt::PATH_CHALLENGE: {
            PathChallenge c;
            if (!r.take(8, &q)) return WireError::Truncated;
            std::memcpy(c.data.data(), q, 8);
            *out = c;
            break;
        }
        case rt::PATH_RESPONSE: {
            PathResponse c;
            if (!r.take(8, &q)) return WireError::Truncated;
            std::memcpy(c.data.data(), q, 8);
            *out = c;
            break;
        }
        default:
            return WireError::UnknownRecord;
    }
    if (r.remaining() != 0) return WireError::BadLength;
    return WireError::None;
}

#undef WM_RD
#undef WM_NEED
#undef WM_ZERO8
#undef WM_ZERO16

void encode_framed_into(std::vector<uint8_t>& out, std::optional<uint32_t> rseq,
                        const Record& r) {
    uint8_t t = record_type(r);
    out.push_back(t);
    size_t len_pos = out.size();
    out.push_back(0);
    out.push_back(0);
    Writer w(out);
    if (rseq) w.u32(*rseq);
    size_t body_start = out.size();
    encode_body(r, w);
    size_t body_len = out.size() - body_start;
    out[len_pos] = uint8_t(body_len);
    out[len_pos + 1] = uint8_t(body_len >> 8);
}

std::vector<uint8_t> encode_framed(std::optional<uint32_t> rseq, const Record& r) {
    std::vector<uint8_t> out;
    if ((record_lane(r) == Lane::R) != rseq.has_value()) return out;
    out.reserve(64);
    encode_framed_into(out, rseq, r);
    return out;
}

WireError parse_records(const uint8_t* payload, size_t n, std::vector<Framed>* out) {
    out->clear();
    Reader r(payload, n);
    while (r.remaining() > 0) {
        uint8_t t = r.u8();
        if (!r.ok) return WireError::Truncated;
        Lane lane = lane_of(t);
        if (lane == Lane::Invalid) return WireError::UnknownRecord;
        size_t len = r.u16();
        if (!r.ok) return WireError::Truncated;
        std::optional<uint32_t> rseq;
        if (lane == Lane::R) {
            uint32_t s = r.u32();
            if (!r.ok) return WireError::Truncated;
            rseq = s;
        }
        size_t framed = 3 + (rseq ? 4 : 0) + len;
        if (framed > MAX_RECORD) return WireError::BadLength;
        const uint8_t* body;
        if (!r.take(len, &body)) return WireError::Truncated;
        Framed f;
        f.rseq = rseq;
        WireError e = decode_body(t, body, len, &f.rec);
        if (e != WireError::None) return e;
        out->push_back(std::move(f));
    }
    return WireError::None;
}

std::vector<uint8_t> reencode_payload(const std::vector<Framed>& frames) {
    std::vector<uint8_t> out;
    for (const Framed& f : frames) encode_framed_into(out, f.rseq, f.rec);
    return out;
}

bool record_valid(const Record& r) {
    std::vector<uint8_t> body;
    Writer w(body);
    encode_body(r, w);
    if (body.size() > 0xFFFF) return false;
    size_t framed = 3 + (record_lane(r) == Lane::R ? 4 : 0) + body.size();
    if (framed > MAX_RECORD) return false;
    Record back;
    return decode_body(record_type(r), body.data(), body.size(), &back) == WireError::None;
}

// ------------------------------------------------------------------ builder

DatagramBuilder::DatagramBuilder(const Header& h, size_t cap) {
    if (cap < HEADER_LEN + TAG_LEN) cap = HEADER_LEN + TAG_LEN;
    if (cap > MAX_DATAGRAM) cap = MAX_DATAGRAM;
    cap_ = cap;
    buf_.reserve(MAX_DATAGRAM);
    Writer w(buf_);
    h.encode(w);
}

bool DatagramBuilder::push(const uint8_t* framed, size_t n) {
    if (n > remaining()) return false;
    buf_.insert(buf_.end(), framed, framed + n);
    return true;
}

std::vector<uint8_t> DatagramBuilder::finish(const LaneKey& key) {
    std::vector<uint8_t> out = std::move(buf_);
    seal_datagram(key, &out);
    return out;
}

std::vector<uint8_t> build_hello(const Header& h, const Hello& hello, const LaneKey& key) {
    std::vector<uint8_t> out;
    out.reserve(HELLO_LEN);
    Writer w(out);
    h.encode(w);
    hello.encode_body(w);
    seal_datagram(key, &out);
    return out;
}

// ------------------------------------------------------------------ SEC-3 sealing

namespace {
void dgram_ids(const uint8_t* d, size_t n, uint64_t* sid, uint32_t* seq) {
    *sid = 0;
    *seq = 0;
    if (n < 16) return;
    for (int i = 0; i < 8; ++i) *sid |= uint64_t(d[4 + i]) << (8 * i);
    for (int i = 0; i < 4; ++i) *seq |= uint32_t(d[12 + i]) << (8 * i);
}
}  // namespace

size_t clear_len(const uint8_t* d, size_t n) {
    size_t c = (n > 3 && (d[3] & FLAG_KIND_MASK) == KIND_HELLO) ? HEADER_LEN + HELLO_CLEAR : HEADER_LEN;
    return c < n ? c : n;
}

void seal_datagram(const LaneKey& key, std::vector<uint8_t>* buf) {
    uint64_t sid;
    uint32_t seq;
    dgram_ids(buf->data(), buf->size(), &sid, &seq);
    if (seq == 0) {
        buf->clear();
        return;
    }
    const size_t clear = clear_len(buf->data(), buf->size());
    uint8_t tag[AEAD_TAG_LEN];
    key.seal(sid, seq, buf->data(), buf->size(), clear, tag);
    buf->insert(buf->end(), tag, tag + AEAD_TAG_LEN);
}

bool open_datagram(const LaneKey& key, uint8_t* d, size_t n) {
    if (n < HEADER_LEN + TAG_LEN) return false;
    uint64_t sid;
    uint32_t seq;
    dgram_ids(d, n, &sid, &seq);
    return key.open(sid, seq, d, n, clear_len(d, n));
}

bool hello_clear(const uint8_t* d, size_t n, uint16_t* flags, std::array<uint8_t, 16>* ticket_id) {
    if (n < HEADER_LEN + HELLO_CLEAR) return false;
    if (flags) *flags = uint16_t(d[HEADER_LEN + 2] | (d[HEADER_LEN + 3] << 8));
    if (ticket_id) std::memcpy(ticket_id->data(), d + HEADER_LEN + 4, 16);
    return true;
}

}  // namespace wmnet
