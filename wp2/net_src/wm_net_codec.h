// wm_net_codec.h -- B2W/3 wire format for the runner-side client "wmnet"
// (bomberman-lt2 PLAN §4.1). Byte-exact C++ port of the Rust codec
// net/blt2-net/src/proto/wire.rs; normative layout in
// net/blt2-net/PROTOCOL.md §2-§4. All integers little-endian.
//
// Datagram = header (36 B) | sealed payload | tag (16 B), total 52..1200 B;
// HELLO is exactly 256 B (SEC-3, 3.5: the payload is ChaCha20-Poly1305
// encrypted, the header and a HELLO's first HELLO_CLEAR body bytes are the
// AAD; B2W/2 had a clear payload and an 8-byte HMAC tag). The decoder is strict like the Rust one (every length,
// count, aid, slot, port, size bounds-checked; reserved fields zero; bodies
// consumed exactly), so encode(decode(b)) == b for every accepted b.
// tests/wm_net_golden_test.cpp checks this against the Rust golden vectors
// (net/blt2-net/tests/golden/b2w2_vectors.txt; the name is kept, the content is B2W/3).
//
// Pure value types and functions: usable from any thread.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "wm_net_crypto.h"

namespace wmnet {

constexpr uint16_t MAGIC = 0x57B2;
constexpr uint8_t VERSION = 3;
constexpr uint16_t PROTO_VERSION = 3;
constexpr size_t HEADER_LEN = 36;
constexpr size_t TAG_LEN = AEAD_TAG_LEN;  // 16
// HELLO body bytes sent in clear (AAD): proto u16, flags u16, ticket_id[16].
constexpr size_t HELLO_CLEAR = 20;
constexpr size_t MAX_DATAGRAM = 1200;
constexpr size_t HELLO_LEN = 256;
constexpr size_t HELLO_BODY_LEN = 64;
constexpr size_t MAX_PAYLOAD = MAX_DATAGRAM - HEADER_LEN - TAG_LEN;  // 1148

constexpr size_t MAX_STATIONS = 8;
constexpr uint8_t MAX_AID = 7;
constexpr uint8_t MAX_SLOT = 7;
constexpr uint8_t NO_SLOT = 0xFF;
constexpr uint8_t NO_AID = 0xFF;
constexpr size_t MP_DATA_MAX = 512;  // WM_SIZE_MP_DATA_MAX
constexpr size_t DS_DATA_MAX = 508;  // WM_DS_DATA_SIZE
constexpr size_t SSID_LEN = 24;
constexpr size_t PPARAM_MAX = 64;
constexpr size_t GINFO_MAX = 128;
constexpr size_t MAX_ROUND_PKTS = 16;
constexpr uint8_t NUM_PORTS = 16;

constexpr uint32_t R_WINDOW = 512;
constexpr size_t SACK_EXT_MAX_BYTES = R_WINDOW / 8;               // 64
constexpr size_t SACK_EXT_FRAMED_MAX = 3 + 6 + SACK_EXT_MAX_BYTES;  // 73
constexpr size_t MAX_RECORD = MAX_PAYLOAD - SACK_EXT_FRAMED_MAX;    // 1083

constexpr uint8_t KIND_DATA = 0;
constexpr uint8_t KIND_HELLO = 1;
constexpr uint8_t FLAG_KIND_MASK = 0x03;
constexpr uint8_t FLAG_ECHO = 0x04;
constexpr uint8_t FLAG_RESERVED = 0xF8;

namespace rt {
constexpr uint8_t NOP = 0x00;
constexpr uint8_t ASSOC_REQ = 0x01;
constexpr uint8_t ASSOC_RESP = 0x02;
constexpr uint8_t DISASSOC = 0x03;
constexpr uint8_t PARENT_STATE = 0x04;
constexpr uint8_t MEMBER_EVENT = 0x05;
constexpr uint8_t WM_ROUND = 0x06;
constexpr uint8_t WM_REPLY = 0x07;
constexpr uint8_t DS_OPEN = 0x08;
constexpr uint8_t DS_CLOSE = 0x09;
constexpr uint8_t WELCOME = 0x30;
constexpr uint8_t REJECT = 0x31;
constexpr uint8_t BYE = 0x32;
constexpr uint8_t SACK_EXT = 0x33;
constexpr uint8_t DS_INPUT = 0x40;
constexpr uint8_t DS_SET = 0x41;
constexpr uint8_t DS_ACK = 0x42;
// V22 online party (blt2-2.0/docs/V22_PARTY_NET.md 2.2): the owner's per-input keys of its virtual stations
constexpr uint8_t PARTY_INPUT = 0x43;
constexpr uint8_t BEACON = 0x60;
constexpr uint8_t STATS = 0x61;
constexpr uint8_t ECHO = 0x62;
constexpr uint8_t PATH_CHALLENGE = 0x63;
constexpr uint8_t PATH_RESPONSE = 0x64;
}  // namespace rt

namespace assoc_result {
constexpr uint8_t OK = 0, NO_ENTRY = 1, OVER_MAX = 2, REFUSED = 3, STALE = 4, TIMEOUT = 5,
                  NO_PARENT = 6;
}
namespace disassoc_origin {
constexpr uint8_t PARENT = 0, CHILD = 1, RELAY_TIMEOUT = 2, RELAY_RESET = 3;
}
namespace parent_state {
constexpr uint8_t STARTED = 1, MP_STARTED = 2, MP_ENDED = 3, ENDED = 4, RESET = 5, ENTRY = 6,
                  LOST = 7;
}
namespace member_event {
constexpr uint8_t JOINED = 1, STALLED = 2, RESUMED = 3, GONE = 4, LEFT = 5;
}
namespace ds_close_reason {
constexpr uint8_t END = 0, PARENT_CLOSED = 1, HALTED = 2, SUPERSEDED = 3, RESET = 4;
}
// DS_CLOSE flags (M6 fix; the u16 after `reason`, reserved and zero before):
// FINAL = a u32 final_n follows, the last set the relay composed. Sent on a
// graceful close of the parent's session (RESET/END, the parent's own End)
// ahead of the children's deauthentication (PLAN §8.1 M6 ruling 1). Any
// other bit is rejected.
namespace ds_close_flags {
constexpr uint16_t FINAL = 0x0001, KNOWN = 0x0001;
}
// DS_OPEN flags (M5 close; the byte after `l`, reserved and zero before):
// KIDS_AT_OPEN = the parent had an MP-ready child at its Start, so its start
// sets were sent with children (the set's sequence number = the port
// sequence) instead of NO_CHILD (sequence number 0xFFFF). The parent sets it;
// the relay copies it into every member's DS_OPEN, so a child numbers the
// sets it receives the same way as the host. Any other bit is rejected.
namespace ds_open_flags {
constexpr uint8_t KIDS_AT_OPEN = 0x01, KNOWN = 0x01;
}
namespace role {
constexpr uint8_t PARENT = 0, CHILD = 1;
}
namespace mode {
constexpr uint8_t LAN = 0, DEDICATED = 1;
}
namespace reject_reason {
constexpr uint8_t VERSION = 1, BAD_TICKET = 2, EXPIRED = 3, BUILD_MISMATCH = 4, STALE_HELLO = 5,
                  ROOM_CLOSED = 6, PROTOCOL = 7;
}
// WELCOME.server_flags bits (V22). The relay sets PARTY when it takes
// PARTY_INPUT (blt2-server --party on); a runner sends PARTY_INPUT only then.
namespace server_flags {
constexpr uint32_t PARTY = 0x00000001;
}
namespace bye_reason {
constexpr uint8_t QUIT = 0, REPLACED = 1, PROTOCOL = 2, QUEUE_CAP = 3, ROOM_CLOSED = 4,
                  TIMEOUT = 5;
}

enum class Lane : uint8_t { R, C, F, U, Invalid };
Lane lane_of(uint8_t rtype);

enum class WireError : uint8_t {
    None = 0,
    TooShort,
    TooLong,
    BadMagic,
    BadVersion,
    BadFlags,
    BadHelloLength,
    HelloPadding,
    UnknownRecord,
    Truncated,
    BadField,
    BadLength,
    Reserved,
    BadTag,
};
const char* wire_error_name(WireError e);

// ------------------------------------------------------------ byte helpers

struct Writer {
    std::vector<uint8_t>& buf;
    explicit Writer(std::vector<uint8_t>& b) : buf(b) {}
    void u8(uint8_t v) { buf.push_back(v); }
    void u16(uint16_t v) {
        buf.push_back(uint8_t(v));
        buf.push_back(uint8_t(v >> 8));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) buf.push_back(uint8_t(v >> (8 * i)));
    }
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) buf.push_back(uint8_t(v >> (8 * i)));
    }
    void bytes(const uint8_t* p, size_t n) { buf.insert(buf.end(), p, p + n); }
    void bytes(const std::vector<uint8_t>& v) { buf.insert(buf.end(), v.begin(), v.end()); }
    void zeros(size_t n) { buf.resize(buf.size() + n, 0); }
};

struct Reader {
    const uint8_t* p;
    size_t n;
    size_t pos = 0;
    bool ok = true;  // false after the first short read (-> Truncated)
    Reader(const uint8_t* d, size_t len) : p(d), n(len) {}
    size_t remaining() const { return n - pos; }
    bool take(size_t k, const uint8_t** out) {
        if (!ok || remaining() < k) {
            ok = false;
            return false;
        }
        *out = p + pos;
        pos += k;
        return true;
    }
    uint8_t u8() {
        const uint8_t* q;
        return take(1, &q) ? q[0] : 0;
    }
    uint16_t u16() {
        const uint8_t* q;
        return take(2, &q) ? uint16_t(q[0] | (q[1] << 8)) : 0;
    }
    uint32_t u32() {
        const uint8_t* q;
        if (!take(4, &q)) return 0;
        return uint32_t(q[0]) | (uint32_t(q[1]) << 8) | (uint32_t(q[2]) << 16) |
               (uint32_t(q[3]) << 24);
    }
    uint64_t u64() {
        const uint8_t* q;
        if (!take(8, &q)) return 0;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= uint64_t(q[i]) << (8 * i);
        return v;
    }
};

inline uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
inline uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

// ------------------------------------------------------------ header / HELLO

struct Header {
    uint8_t kind = KIND_DATA;
    bool echo = false;
    uint64_t session_id = 0;
    uint32_t seq = 0;
    uint32_t r_ack = 0;
    uint32_t r_sack = 0;
    uint32_t t_tx = 0;
    uint32_t t_echo = 0;
    uint32_t t_held = 0;

    uint8_t flags() const { return uint8_t((kind & FLAG_KIND_MASK) | (echo ? FLAG_ECHO : 0)); }
    void encode(Writer& w) const;
    // Structural check of a full datagram (including the tag; not verified).
    static WireError decode(const uint8_t* d, size_t n, Header* out);
};

struct Hello {
    uint16_t proto = PROTO_VERSION;
    std::array<uint8_t, 16> ticket_id{};
    std::array<uint8_t, 6> mac{};
    std::array<uint8_t, 8> build_hash{};
    std::array<uint8_t, 20> rom_sha1{};
    uint64_t client_time_ms = 0;

    void encode_body(Writer& w) const;  // pads to 248 bytes of datagram
    static WireError decode(const uint8_t* payload, size_t n, Hello* out);
};

// ------------------------------------------------------------ records

struct Packet {  // one MP packet inside a round or reply (Rust WmPacket)
    uint16_t dest = 0;  // aid bitmap
    uint8_t port = 0;   // < 16
    uint8_t prio = 0;   // <= 3
    std::vector<uint8_t> data;
    bool operator==(const Packet& o) const {
        return dest == o.dest && port == o.port && prio == o.prio && data == o.data;
    }
};

struct Nop {
    bool operator==(const Nop&) const { return true; }
};
struct AssocReq {
    uint32_t bss_epoch = 0;
    uint32_t assoc_epoch = 0;  // 0 from the child; the relay fills it
    uint16_t req_id = 0;
    uint8_t child_slot = NO_SLOT;  // NO_SLOT from the child; the relay fills it
    std::array<uint8_t, 6> mac{};
    std::array<uint8_t, SSID_LEN> ssid{};
    bool operator==(const AssocReq& o) const {
        return bss_epoch == o.bss_epoch && assoc_epoch == o.assoc_epoch && req_id == o.req_id &&
               child_slot == o.child_slot && mac == o.mac && ssid == o.ssid;
    }
};
struct AssocResp {
    uint32_t bss_epoch = 0;
    uint32_t assoc_epoch = 0;
    uint16_t req_id = 0;
    uint8_t child_slot = 0;
    uint8_t result = 0;
    uint8_t aid = 0;
    uint16_t parent_max = 0;
    uint16_t child_max = 0;
    bool operator==(const AssocResp& o) const {
        return bss_epoch == o.bss_epoch && assoc_epoch == o.assoc_epoch && req_id == o.req_id &&
               child_slot == o.child_slot && result == o.result && aid == o.aid &&
               parent_max == o.parent_max && child_max == o.child_max;
    }
};
struct Disassoc {
    uint32_t bss_epoch = 0;
    uint32_t assoc_epoch = 0;
    uint8_t aid = 0;
    uint8_t origin = 0;
    uint16_t reason = 0;
    uint8_t child_slot = NO_SLOT;
    bool operator==(const Disassoc& o) const {
        return bss_epoch == o.bss_epoch && assoc_epoch == o.assoc_epoch && aid == o.aid &&
               origin == o.origin && reason == o.reason && child_slot == o.child_slot;
    }
};
struct ParentState {
    uint32_t bss_epoch = 0;
    uint8_t state = 0;
    bool entry_open = false;
    uint8_t max_entry = 0;  // <= 7 on the wire
    uint16_t parent_max = 0;
    uint16_t child_max = 0;
    std::array<uint8_t, 6> mac{};
    bool operator==(const ParentState& o) const {
        return bss_epoch == o.bss_epoch && state == o.state && entry_open == o.entry_open &&
               max_entry == o.max_entry && parent_max == o.parent_max &&
               child_max == o.child_max && mac == o.mac;
    }
};
struct MemberEvent {
    uint8_t slot = 0;
    uint8_t aid = NO_AID;
    uint8_t event = 0;
    uint8_t reason = 0;
    uint16_t silent_ms = 0;
    uint32_t assoc_epoch = 0;
    bool operator==(const MemberEvent& o) const {
        return slot == o.slot && aid == o.aid && event == o.event && reason == o.reason &&
               silent_ms == o.silent_ms && assoc_epoch == o.assoc_epoch;
    }
};
struct WmRound {
    uint32_t bss_epoch = 0;
    uint32_t assoc_epoch = 0;  // 0 from the parent; the child's on relay -> child
    uint32_t round = 0;
    uint8_t flags = 0;
    std::vector<Packet> pkts;
    bool operator==(const WmRound& o) const {
        return bss_epoch == o.bss_epoch && assoc_epoch == o.assoc_epoch && round == o.round &&
               flags == o.flags && pkts == o.pkts;
    }
};
struct WmReply {
    uint32_t bss_epoch = 0;
    uint32_t assoc_epoch = 0;
    uint32_t round = 0;
    uint8_t aid = 0;
    std::vector<Packet> pkts;
    bool operator==(const WmReply& o) const {
        return bss_epoch == o.bss_epoch && assoc_epoch == o.assoc_epoch && round == o.round &&
               aid == o.aid && pkts == o.pkts;
    }
};
struct DsOpen {
    uint32_t ds_epoch = 0;
    uint32_t bss_epoch = 0;
    uint8_t port = 0;
    uint8_t aid = 0;
    uint16_t aid_bitmap = 0;
    uint16_t data_len = 0;
    uint8_t l = 0;
    uint8_t flags = 0;   // ds_open_flags
    uint32_t k = 0;
    uint32_t j = 0;
    bool operator==(const DsOpen& o) const {
        return ds_epoch == o.ds_epoch && bss_epoch == o.bss_epoch && port == o.port &&
               aid == o.aid && aid_bitmap == o.aid_bitmap && data_len == o.data_len && l == o.l &&
               flags == o.flags && k == o.k && j == o.j;
    }
};
struct DsClose {
    uint32_t ds_epoch = 0;
    uint8_t aid = 0;
    uint8_t reason = 0;
    bool has_final = false;   // ds_close_flags::FINAL (M6 fix)
    uint32_t final_n = 0;     // the last composed set (has_final)
    bool operator==(const DsClose& o) const {
        return ds_epoch == o.ds_epoch && aid == o.aid && reason == o.reason &&
               has_final == o.has_final && (!has_final || final_n == o.final_n);
    }
};
struct Welcome {
    uint16_t proto = PROTO_VERSION;
    uint8_t role = 0;
    uint8_t slot = 0;
    uint8_t mode = 0;
    uint8_t max_stations = 8;
    uint32_t t_drop_ms = 0;
    uint32_t server_flags = 0;
    bool operator==(const Welcome& o) const {
        return proto == o.proto && role == o.role && slot == o.slot && mode == o.mode &&
               max_stations == o.max_stations && t_drop_ms == o.t_drop_ms &&
               server_flags == o.server_flags;
    }
};
struct Reject {
    uint8_t reason = 0;
    bool operator==(const Reject& o) const { return reason == o.reason; }
};
struct Bye {
    uint8_t reason = 0;
    bool operator==(const Bye& o) const { return reason == o.reason; }
};
struct SackExt {
    uint32_t base = 0;
    std::vector<uint8_t> bits;  // 1..64 bytes, last non-zero
    bool has(uint32_t rseq) const {
        if (rseq <= base) return false;
        uint32_t i = rseq - base - 1;
        return i / 8 < bits.size() && (bits[i / 8] & (1u << (i % 8))) != 0;
    }
    bool operator==(const SackExt& o) const { return base == o.base && bits == o.bits; }
};
struct DsInput {
    uint32_t ds_epoch = 0;
    uint32_t first_i = 0;
    uint8_t count = 0;
    uint16_t data_len = 0;
    std::vector<uint8_t> data;
    bool operator==(const DsInput& o) const {
        return ds_epoch == o.ds_epoch && first_i == o.first_i && count == o.count &&
               data_len == o.data_len && data == o.data;
    }
};
// V22 PARTY_INPUT (F lane, owner -> relay): keys of the owner's `nv` virtual
// stations for its DataSharing inputs first_i .. first_i+count-1:
// keys[(i - first_i) * nv + v] = virtual station v's raw DS key bits (mask
// PARTY_KEY_MASK) for the owner's input i; v follows LaunchInstruction.party
// (ascending slot). It precedes the DS_INPUT of the same inputs in the same
// datagram (net/blt2-net PROTOCOL.md §7 item 12). Rust: wire.rs PartyInput.
constexpr uint16_t PARTY_KEY_MASK = 0x2FFF;  // PAD_Read's mask (A..Y, debug bit 13)
constexpr uint8_t PARTY_NV_MAX = 7;          // virtual stations of one owner at most
struct PartyInput {
    uint32_t ds_epoch = 0;
    uint32_t first_i = 0;
    uint8_t count = 0;
    uint8_t nv = 0;
    std::vector<uint16_t> keys;  // count * nv
    bool operator==(const PartyInput& o) const {
        return ds_epoch == o.ds_epoch && first_i == o.first_i && count == o.count && nv == o.nv &&
               keys == o.keys;
    }
};
struct DsSet {
    uint32_t ds_epoch = 0;
    uint32_t n = 0;
    uint16_t recv_bitmap = 0;
    uint16_t data_len = 0;
    std::vector<uint8_t> data;  // popcount(recv_bitmap) slots, aid order
    // Slot of `aid`, or nullptr.
    const uint8_t* slot(uint8_t aid) const;
    bool operator==(const DsSet& o) const {
        return ds_epoch == o.ds_epoch && n == o.n && recv_bitmap == o.recv_bitmap &&
               data_len == o.data_len && data == o.data;
    }
};
struct DsAck {
    uint32_t ds_epoch = 0;
    uint32_t next = 0;
    uint32_t sack = 0;
    bool operator==(const DsAck& o) const {
        return ds_epoch == o.ds_epoch && next == o.next && sack == o.sack;
    }
};
struct Beacon {
    uint32_t bss_epoch = 0;
    uint32_t version = 0;
    uint8_t flags = 0;  // bit0 parent active, bit1 entry open
    std::vector<uint8_t> pparam;  // <= 64
    std::vector<uint8_t> ginfo;   // <= 128
    bool operator==(const Beacon& o) const {
        return bss_epoch == o.bss_epoch && version == o.version && flags == o.flags &&
               pparam == o.pparam && ginfo == o.ginfo;
    }
};
struct StatsEntry {
    uint8_t slot = 0;
    uint8_t aid = 0;
    uint8_t flags = 0;
    uint32_t rtt_us = 0;
    bool operator==(const StatsEntry& o) const {
        return slot == o.slot && aid == o.aid && flags == o.flags && rtt_us == o.rtt_us;
    }
};
struct StatsRecord {
    uint32_t rtt_us = 0;
    uint32_t rttvar_us = 0;
    uint32_t loss_ppm = 0;
    std::vector<StatsEntry> entries;  // <= 8
    bool operator==(const StatsRecord& o) const {
        return rtt_us == o.rtt_us && rttvar_us == o.rttvar_us && loss_ppm == o.loss_ppm &&
               entries == o.entries;
    }
};
struct Echo {
    uint32_t nonce = 0;
    bool reply = false;
    bool operator==(const Echo& o) const { return nonce == o.nonce && reply == o.reply; }
};
struct PathChallenge {
    std::array<uint8_t, 8> data{};
    bool operator==(const PathChallenge& o) const { return data == o.data; }
};
struct PathResponse {
    std::array<uint8_t, 8> data{};
    bool operator==(const PathResponse& o) const { return data == o.data; }
};

// PartyInput (V22) is appended last: the type table in wm_net_codec.cpp
// follows this order.
using Record = std::variant<Nop, AssocReq, AssocResp, Disassoc, ParentState, MemberEvent,
                            WmRound, WmReply, DsOpen, DsClose, Welcome, Reject, Bye, SackExt,
                            DsInput, DsSet, DsAck, Beacon, StatsRecord, Echo, PathChallenge,
                            PathResponse, PartyInput>;

uint8_t record_type(const Record& r);
const char* record_name(const Record& r);
inline Lane record_lane(const Record& r) { return lane_of(record_type(r)); }
// Sparse records are copied into the next 2 datagrams (PROTOCOL.md §5).
bool record_is_sparse(const Record& r);

void encode_body(const Record& r, Writer& w);
WireError decode_body(uint8_t t, const uint8_t* body, size_t len, Record* out);

struct Framed {
    std::optional<uint32_t> rseq;  // present iff R lane
    Record rec;
};

// type u8, len u16, [rseq u32 iff R lane], body. Returns empty on a lane
// mismatch (rseq given for a non-R record or missing for an R record).
std::vector<uint8_t> encode_framed(std::optional<uint32_t> rseq, const Record& r);
void encode_framed_into(std::vector<uint8_t>& out, std::optional<uint32_t> rseq, const Record& r);
// All records of a DATA payload; fails on the first malformed record.
WireError parse_records(const uint8_t* payload, size_t n, std::vector<Framed>* out);
// Re-encode records (canonical-encoding checks).
std::vector<uint8_t> reencode_payload(const std::vector<Framed>& frames);
// Strict wire validity of a record we are about to send (encode -> decode).
bool record_valid(const Record& r);

// Popcount-based DataSharing slot check (Rust ds_slots_ok).
bool ds_slots_ok(uint16_t bitmap, uint16_t data_len);

// One DATA datagram: header, framed records while they fit, tag.
class DatagramBuilder {
public:
    explicit DatagramBuilder(const Header& h, size_t cap = MAX_DATAGRAM);
    size_t remaining() const { return cap_ - TAG_LEN - buf_.size(); }
    size_t len() const { return buf_.size() + TAG_LEN; }
    bool empty() const { return buf_.size() == HEADER_LEN; }
    bool push(const uint8_t* framed, size_t n);
    bool push(const std::vector<uint8_t>& framed) { return push(framed.data(), framed.size()); }
    std::vector<uint8_t> finish(const LaneKey& key);

private:
    std::vector<uint8_t> buf_;
    size_t cap_;
};

std::vector<uint8_t> build_hello(const Header& h, const Hello& hello, const LaneKey& key);

// SEC-3: the clear (AAD) prefix of a datagram (header, plus HELLO_CLEAR body
// bytes for a HELLO), with or without its tag.
size_t clear_len(const uint8_t* d, size_t n);
// Seal a datagram built as header | payload (no tag yet): session and seq come
// from the header; the tag is appended. A seq of 0 (a used-up link) is never
// sealed: the buffer is cleared.
void seal_datagram(const LaneKey& key, std::vector<uint8_t>* buf);
// Open a whole datagram in place (header | sealed payload | tag): true when the
// tag verified; the payload is then plaintext (tag bytes stay at the end, so
// d + HEADER_LEN, n - HEADER_LEN - TAG_LEN is the record area as before).
bool open_datagram(const LaneKey& key, uint8_t* d, size_t n);
// The flags / ticket id of a HELLO datagram (its clear part).
bool hello_clear(const uint8_t* d, size_t n, uint16_t* flags, std::array<uint8_t, 16>* ticket_id);

}  // namespace wmnet
