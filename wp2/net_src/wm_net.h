// wm_net.h -- "wmnet": the runner-side network client of the multiplayer
// plan (bomberman-lt2/docs/mp_netcode/PLAN.md §2.2, §3.4 "Child side", §3.5,
// §4.1; milestone M3a). It connects one runner to the relay (blt2-server, or
// the relay embedded in the launcher) over B2W/2 (UDP, HMAC-tagged,
// net/blt2-net/PROTOCOL.md) and carries layer A's WM traffic:
// association, PARENT_STATE, beacons, MP rounds/replies, member events, and
// (for layer C, M5) the DataSharing F lane.
//
// Mirrors the Rust reference client net/blt2-net/src/client.rs; the codec,
// keys and R lane are byte/behaviour-identical ports (wm_net_codec.h,
// wm_net_crypto.h, wm_net_link.h), checked against the Rust golden vectors
// and against the real relay (tests/wm_net_interop.cpp).
//
// THREADING CONTRACT
//   - A dedicated network thread owns the socket, the link (R/F/U lanes,
//     acks, retransmission, HMAC), the impairment simulator and the timers.
//     It never touches guest memory and never calls into the emulator.
//   - Every public method below except start()/stop()/wait_established() is
//     called from ONE thread, the emulation thread (layer A), and never
//     blocks: requests go through lock-free SPSC rings
//     (emulation -> network: commands and child replies; network ->
//     emulation: events and DataSharing sets). A full ring spills into a
//     private FIFO on the producing side, so nothing is ever dropped.
//   - stats() takes a mutex for a struct copy (diagnostics only).
//
// CHILD AUTO-REPLY (PLAN §3.4 "Child side"; the ARM7 auto-reply)
//   Layer A queues the packet(s) the game wants to send in the next MP
//   reply with push_reply() BEFORE the round arrives. When a WM_ROUND of the
//   child's current association arrives, the network thread answers it at
//   once (same loop iteration, no emulation involvement) with the head of
//   that queue, or with an empty reply if the queue is empty, and then hands
//   the round to the emulation thread as an Event{Round} that says which
//   queued entry went out (reply_seq; 0 = empty). Every round of the current
//   association is answered exactly once while auto-reply is on. While it is
//   off (default; the child is not in MP: before START_MP, after END_MP,
//   RESET, DISCONNECT) rounds are delivered but not answered, which is what
//   hardware does (a child not in MP does not answer polls; restated in
//   the design notes, not public).
//
// EPOCHS (PLAN §4.1, PROTOCOL.md §6-§7)
//   The network thread tracks the epochs from the records it sends and
//   receives and drops stale records before they reach layer A:
//   - child: WM_ROUND whose (bss_epoch, assoc_epoch) is not the current
//     association (from ASSOC_RESP OK; cleared by its own DISASSOC/ASSOC_REQ,
//     a DISASSOC from the parent, PARENT_STATE RESET/ENDED/LOST); BEACON of
//     an epoch the parent has RESET/ENDED (and every beacon after LOST until
//     the next PARENT_STATE STARTED); reply-queue entries pushed for another
//     assoc_epoch are discarded, never sent.
//   - parent: WM_REPLY whose aid/assoc_epoch is not a current association
//     (from its own ASSOC_RESP OK; cleared by DISASSOC either way and by its
//     own PARENT_STATE RESET/ENDED or STARTED of a new epoch) or whose
//     bss_epoch is not the current one.
//
// LIVENESS (PLAN §3.5): the relay is silent towards an idle session for up
// to ~1 s, so after 150 ms without an authenticated datagram the client sends
// an ECHO probe (answered at once). Stalled after 500 ms without an
// authenticated datagram (Resumed when traffic returns), Disconnected after
// T_drop (WELCOME's t_drop_ms, default 5 s): the session is then dead (layer
// A takes the beacon-loss / DISCONNECTED path). The relay's own view of the
// other members arrives as MEMBER_EVENT and relay DISASSOC records.
//
// DEV CONFIG (no launcher yet; M6 passes a lobby ticket instead):
//   NDS_WMNET_SERVER=host:port     relay address (IPv4 / hostname)
//   NDS_WMNET_TICKET=b2t1.<id>.<secret>     lobby ticket, or for a dev room:
//   NDS_WMNET_ROOM=name  NDS_WMNET_DEV_SECRET=text  NDS_WMNET_SLOT=0..7
//                                  (slot 0 = host/parent; the relay must run
//                                  `blt2-server --dev-room name --dev-secret text`)
//   NDS_WMNET_NAME=label           log label (default "slot<N>")
//   NDS_WMNET_BIND_PORT=N          local UDP port (default 0 = ephemeral)
//   NDS_WMNET_SIM=spec             impairment, both directions (wm_net_impair.h);
//   NDS_WMNET_SIM_UP / _DOWN=spec  per direction (runner->relay / relay->runner)
//   NDS_WMNET_LOG=0|1|2            quiet / lifecycle (default) / every record
//   NDS_WMNET_BUDGET=N             datagrams per DS frame (default 4; the
//                                  parent gets N x (1 + associated children))
//   NDS_WMNET_TDROP_MS=N           override WELCOME's T_drop
//   NDS_WMNET_CONNECT_TIMEOUT_MS=N give up (Disconnected) when no WELCOME/REJECT
//                                  arrives within N ms (default 30000; 0 = never)
//   NDS_WMNET_ULAG_MS=N            tests only (M3b gate 3): every BEACON (U lane)
//                                  that reaches this runner is processed N ms
//                                  after its datagram arrived, i.e. the U lane
//                                  lags N ms behind the R lane (0..5000)
//
// M3b (teardown):
//   - Rounds that are not answered (auto-reply off), answered with a null
//     key response (child_null_reply) or withheld while the emulation side is
//     stalled produce no Event{Round}: layer A ignores them (a child that is
//     not in MP does not take MP frames), so they are not queued at all.
//   - child_reply_mode() switches auto-reply / null reply together and returns
//     a token; the network thread emits Event{Marker, value = token} when the
//     switch took effect, so layer A knows exactly which rounds were answered
//     (acknowledged) before it: those precede the marker in the event stream.
//   - While the emulation side is stalled (no drain for longer than T_drop),
//     consecutive BEACON / STATS events are coalesced (latest wins) instead of
//     queued; any other event first releases the held ones, so the order of
//     the stream is kept.
//
// BOUNDED QUEUES (M3a fix round 1): every queue the network thread fills is
// bounded while the emulation side does not drain it. Before WELCOME at most
// 1024 R records wait for the role (older ones are dropped and counted);
// while layer A is dormant (set_dormant(true): between END and the next
// INITIALIZE) the network thread keeps only the events a new session still
// needs -- the latest beacon, the PARENT_STATE records after it and the link
// lifecycle events (at most 64) -- and drops the rest (rounds, replies,
// association records, member events, STATS).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "wm_net_codec.h"
#include "wm_net_crypto.h"
#include "wm_net_impair.h"
#include "wm_net_link.h"

namespace wmnet {

class LocalPeer;  // Y1 party mode, below

// V22 online party (blt2-2.0/docs/V22_PARTY_NET.md §8a): the keys of this
// runner's virtual stations for its DataSharing input `input_index`, written
// to keys[0 .. nv-1] (nv = Config::party_nv; key order = the launch's party
// list, ascending slot). Called on the emulation thread inside
// Client::ds_push_input, i.e. sampled together with the input.
using PartyKeysFn = std::function<void(uint64_t input_index, uint16_t* keys)>;

struct Config {
    // Y1 (blt2-2.0/docs/WP4_Y1.md): an in-process peer instead of a relay
    // socket; set by from_env only when the runner registered one
    // (set_local_peer). Null = the 1.0 network client, unchanged.
    std::shared_ptr<LocalPeer> local;
    std::string server;  // "host:port"
    Ticket ticket;
    bool have_ticket = false;
    std::array<uint8_t, 6> mac{};         // the station's DS MAC (HELLO)
    std::array<uint8_t, 8> build_hash{};  // runner build id (room members must match)
    std::array<uint8_t, 20> rom_sha1{};   // ROM identity (room members must match)
    uint16_t local_port = 0;
    std::string sim_up, sim_down;  // impairment specs ("" = none)
    uint8_t slot_hint = 0;         // default impairment seed = 1 + slot_hint; log label
    std::string name;              // log label
    uint64_t budget_per_frame = 4;
    int log_level = 1;
    bool trace_rounds = false;  // parent: emit Event{RoundSent} when a round first goes out
    uint64_t keepalive_us = FRAME_US;
    uint64_t stall_us = 500000;
    uint32_t t_drop_ms_override = 0;  // 0 = WELCOME's t_drop_ms
    uint32_t connect_timeout_ms = 30000;  // Connecting longer than this: Disconnected (0 = never)
    uint64_t ulag_us = 0;  // tests only: received BEACONs are processed this much later
    // The server address as from_env resolved it (sockaddr_in bytes), so that
    // start() -- which layer A calls on the emulation thread -- never blocks
    // in a name lookup (M3a fix round 2). Unset: start() resolves `server`.
    bool server_resolved = false;
    std::array<uint8_t, 16> server_sockaddr{};
    // V22 online party: this runner owns `party_nv` (1..7) virtual stations of
    // its lobby room. Every DataSharing input then carries their keys
    // (party_keys), and while the relay's WELCOME has server_flags PARTY each
    // DS_INPUT [a,b] goes out right after a PARTY_INPUT [a,b] in the same
    // datagram. from_env copies the process registration (set_party_keys).
    // 0 / empty = the old client: no path below changes.
    uint8_t party_nv = 0;
    PartyKeysFn party_keys;

    // Fill from NDS_WMNET_* (see the header comment). *configured = false
    // (and true returned) when NDS_WMNET_SERVER is unset. False + *err when
    // the variables are inconsistent (no ticket, bad address, bad spec).
    static bool from_env(Config* out, bool* configured, std::string* err);
};

enum class LinkState : uint8_t {
    Idle,          // not started
    Connecting,    // HELLO every 250 ms until WELCOME/REJECT
    Established,   // WELCOME received
    Stalled,       // established, relay silent > 500 ms
    Disconnected,  // relay silent > T_drop: session dead
    Rejected,      // REJECT (reason in the event)
    Closed,        // BYE from the relay, or stop()
};
const char* link_state_name(LinkState s);

enum class EventKind : uint8_t {
    Welcome,       // rec = Welcome (role, slot, mode, t_drop_ms)
    Rejected,      // value = reject reason
    Bye,           // value = bye reason (relay closed the session)
    Stalled,       // value = silent ms
    Resumed,       //
    Disconnected,  // value = silent ms
    AssocReq,      // parent: rec = AssocReq (child_slot + assoc_epoch filled by the relay)
    AssocResp,     // child: rec = AssocResp (OK: now associated with aid/assoc_epoch)
    Disassoc,      // rec = Disassoc (parent: a child left / timed out / was reset;
                   //                 child: deauthed by the parent or the relay)
    ParentState,   // child: rec = ParentState (STARTED/ENTRY/MP_*/ENDED/RESET/LOST)
    MemberEvent,   // rec = MemberEvent (another member JOINED/STALLED/RESUMED/GONE/LEFT)
    Round,         // child: rec = WmRound (packets addressed to this child) + `reply`
    Reply,         // parent: rec = WmReply (current association only)
    RoundSent,     // parent, trace_rounds only: value = round, t_us = first transmission
    Beacon,        // child: rec = Beacon (current epoch; latest version wins)
    DsOpen,        // rec = DsOpen from the relay (ds_epoch, aid, L, K, J)
    DsClose,       // rec = DsClose
    Stats,         // rec = StatsRecord from the relay (~1 Hz)
    EchoReply,     // value = nonce
    Marker,        // value = token of child_reply_mode(): the switch took effect here
};
const char* event_kind_name(EventKind k);

// What the network thread did with a child round (Event{Round}).
struct ChildReplyInfo {
    bool replied = false;     // a WM_REPLY went out for this round
    bool from_queue = false;  // ... carrying the head of the reply queue
    uint32_t reply_seq = 0;   // push_reply() number that went out (0 = empty reply)
    uint64_t tx_us = 0;       // when it was handed to the socket (or the up impairer)
    uint8_t not_replied = 0;  // !replied: 1 auto-reply off, 2 not established
    bool null_reply = false;  // answered with a null key response (child_null_reply)
    // A queued entry the network thread popped for this round but did not
    // send (larger than the association's child_max + 2): its push_reply()
    // number (0 = none). The reply went out empty; layer A reports the
    // entry's packets as not sent.
    uint32_t discarded_seq = 0;
};

struct Event {
    EventKind kind = EventKind::Welcome;
    uint64_t t_us = 0;  // network-thread time the causing datagram was processed
    Record rec;
    ChildReplyInfo reply;  // Round only
    uint32_t value = 0;
};

// Small fixed-bucket latency histogram (microseconds).
struct LatencyHist {
    static constexpr size_t N1 = 1000, N2 = 1000, N3 = 1000;  // 1us<1ms, 100us<100ms, 10ms<10s
    std::vector<uint32_t> b = std::vector<uint32_t>(N1 + N2 + N3 + 1, 0);
    uint64_t count = 0, sum = 0, max = 0;
    void add(uint64_t us);
    uint64_t quantile(double q) const;  // bucket upper bound
    double mean() const { return count ? double(sum) / double(count) : 0.0; }
};

struct ClientStats {
    LinkState state = LinkState::Idle;
    uint8_t reject_reason = 0;  // the relay's REJECT reason (reject_reason::*) once state is Rejected; 0 = none
    bool welcomed = false;
    uint8_t role = 0xFF, slot = 0xFF;
    uint32_t t_drop_ms = 0;
    uint64_t session_id = 0;
    uint64_t srtt_us = 0, rttvar_us = 0, min_rtt_us = 0, latest_rtt_us = 0, rtt_samples = 0;
    LinkStats link;
    uint32_t relay_rtt_us = 0, relay_rttvar_us = 0, relay_loss_ppm = 0;  // relay's STATS
    uint64_t hello_tx = 0, rx_foreign = 0, rx_bad = 0, rx_sock_errors = 0, tx_sock_errors = 0;
    uint64_t wake_rx = 0, wake_tx = 0;
    uint64_t echo_probes = 0, echo_probe_replies = 0;  // idle-link probes (relay silent >= 150 ms)
    uint64_t rounds_tx = 0, rounds_rx = 0, rounds_stale = 0;
    uint64_t replies_tx = 0, replies_tx_queued = 0, replies_tx_empty = 0;
    uint64_t rounds_unanswered = 0;  // auto-reply off (no event either, M3b)
    uint64_t rounds_null_answered = 0;  // null key response (no event, M3b)
    uint64_t markers = 0;               // child_reply_mode() switches applied
    uint64_t stalled_coalesced = 0;     // BEACON/STATS events coalesced while stalled
    uint64_t ulag_held = 0, ulag_peak = 0;  // NDS_WMNET_ULAG_MS (tests)
    // child: rounds not answered because the emulation thread had not drained
    // events for longer than T_drop (window drag, debugger, App Nap); their
    // events are not queued either (bounded backlog; M3a fix round 2)
    uint64_t rounds_withheld_stalled = 0;
    uint64_t reply_entries_discarded = 0, reply_oversize = 0;
    uint64_t replies_rx = 0, replies_stale = 0;
    uint64_t beacons_tx = 0, beacons_rx = 0, beacons_stale = 0;
    uint64_t r_backlog = 0, r_backlog_peak = 0;
    uint64_t role_violations = 0, invalid_records = 0, r_records_rx = 0;
    uint64_t events_total = 0, events_spill_peak = 0, cmd_spill_peak = 0;
    uint64_t pre_welcome_dropped = 0, connect_timeouts = 0;
    uint64_t dormant_dropped = 0, dormant_held_peak = 0;
    uint64_t ds_sets_rx = 0, ds_sets_dup = 0, ds_sets_stale = 0, ds_sets_out_of_window = 0;
    uint64_t ds_sets_delivered = 0, ds_inputs_queued = 0, ds_input_records_tx = 0;
    // M5 fix round: inputs not queued (no session / wrong size), inputs of an
    // older ds_epoch than the one held, index mismatches (never sent; logged
    // FATAL), datagrams that carried the DS items, and how many of those were
    // due on the per-frame DS clock alone (the repeat while waiting)
    uint64_t ds_inputs_dropped = 0, ds_inputs_stale_epoch = 0, ds_input_index_errors = 0;
    uint64_t ds_item_flushes = 0, ds_item_repeats = 0;
    // M6 fix: graceful closes received with the last composed set (DS_CLOSE
    // FINAL; the session is kept, closing, until every set up to it was
    // handed to the emulation thread and acked), closing sessions that ended
    // that way, and those that ended on their deadline instead
    uint64_t ds_close_final_rx = 0, ds_close_drained = 0, ds_close_expired = 0;
    // V22 online party: virtual stations owned (Config::party_nv), whether
    // PARTY_INPUT goes out (party_nv > 0 and WELCOME server_flags PARTY),
    // PARTY_INPUT records sent (each with the DS_INPUT of the same inputs)
    uint8_t party_nv = 0;
    bool party_active = false;
    uint64_t party_input_records_tx = 0;
    LatencyHist auto_reply_us;  // child: round processed -> reply handed to the socket
    ImpairStats sim_up, sim_down;
    std::string sim_up_desc, sim_down_desc;
    std::string crypto_backend;
};

// ── Y1 party mode: an in-process peer (blt2-2.0/docs/WP4_Y1.md) ──────────
// A LocalPeer stands in for the relay and for every other station of the
// room inside this process: no socket, no network thread, no network. The
// runner registers one with set_local_peer() before layer A's configure
// (--party N); Config::from_env then reports a configured relay without
// NDS_WMNET_SERVER, and a Client started with Config::local forwards the
// parent-side and DataSharing calls below to it. Every call runs on the
// emulation thread. With no peer registered nothing here is used and the
// Client is the 1.0 network client.
class LocalPeer {
public:
    virtual ~LocalPeer() = default;
    virtual void start(const Config& cfg) = 0;
    virtual void stop() = 0;
    virtual uint64_t now_us() const = 0;
    virtual bool parent_state(const ParentState& ps) = 0;
    virtual bool publish_beacon(const Beacon& b) = 0;
    virtual void withdraw_beacon() = 0;
    virtual bool assoc_respond(const AssocResp& r) = 0;
    virtual bool send_round(const WmRound& r) = 0;
    virtual bool disassoc(const Disassoc& d) = 0;
    virtual void frame() = 0;
    virtual bool ds_open(const DsOpen& d) = 0;
    virtual bool ds_close(const DsClose& d) = 0;
    virtual bool ds_push_input(uint32_t ds_epoch, uint64_t index, std::vector<uint8_t> data) = 0;
    virtual bool ds_take_set(DsSet* out) = 0;
    virtual bool poll_event(Event* out) = 0;
    virtual size_t pending_events() const = 0;
    virtual std::string stats_json() const = 0;
};
// Register (or clear, nullptr) the process's local peer. Read by
// Config::from_env.
void set_local_peer(std::shared_ptr<LocalPeer> peer);
std::shared_ptr<LocalPeer> local_peer();

// V22 online party: register (nv 1..7 + fn) or clear (0 / empty fn) the key
// source of this process's virtual stations, before layer A's configure (the
// session does it for a room launch whose LaunchInstruction.party is not
// empty). Read by Config::from_env (relay path only; ignored with a local
// peer). Emulation thread.
void set_party_keys(uint8_t nv, PartyKeysFn fn);
uint8_t party_keys_nv();

// V22 match replays (blt2-2.0/docs/V22_REPLAY_WIRE.md): an observer of the
// DataSharing traffic between a Client and its emulation thread, registered by
// the session while it records or plays a match (cleared with an empty tap).
// Inert without one: one empty-function test per call. Both callbacks run on
// the emulation thread, inside the Client method that hands the item out:
//   set   every set ds_take_set hands out (relay and local-peer path alike)
//   open  every DsOpen event poll_event hands out (the relay's binding)
// Nothing here changes what the Client sends or receives.
struct DsTap {
    std::function<void(const DsSet&)> set;
    std::function<void(const DsOpen&)> open;
};
void set_ds_tap(DsTap tap);

// Clean-room interface trace (research/cleanroom-net; design notes, not public): an observer of every call the
// emulation thread (layers A and C) makes on a Client, with its arguments, plus what poll_event / ds_take_set /
// push_reply / child_reply_mode hand back. Registered by the session only while BLT2_IFTRACE is set; null = none
// (one pointer test per call). Runs on the emulation thread, inside the Client method. Nothing here changes what the
// Client sends or receives.
struct ApiCall {
    const char* name = "";                       // the Client method
    const Record* rec = nullptr;                 // its record argument
    const Event* ev = nullptr;                   // poll_event: the event handed out
    const DsSet* set = nullptr;                  // ds_take_set: the set handed out
    const std::vector<Packet>* pkts = nullptr;   // push_reply: the queued packets
    const std::vector<uint8_t>* data = nullptr;  // ds_push_input: the input bytes
    uint64_t a = 0, b = 0;                       // scalar arguments (see each call site)
    int64_t ret = -1;                            // return value where the tap sees it (-1 = not reported)
};
using ApiTapFn = void (*)(const ApiCall&);
void set_api_tap(ApiTapFn fn);

class Client {
public:
    Client();
    ~Client();  // stop(true)
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // ---- lifecycle (any thread, not concurrently with each other)
    // Open the socket, start the network thread, begin HELLO. False + *err
    // on a bad configuration or socket error (fail loudly, PLAN S11).
    bool start(const Config& cfg, std::string* err);
    // Send BYE (if `bye`), stop and join the network thread, close the socket.
    void stop(bool bye = true);
    bool running() const;
    // Startup helper: block until Established/Rejected/timeout.
    bool wait_established(int timeout_ms);

    LinkState state() const;
    uint64_t now_us() const;  // the network thread's clock (steady, us)
    uint64_t session_id() const;
    // Smoothed RTT to the relay (us; 0 = no sample yet), refreshed by the
    // network thread every ~100 ms. Cheap (one atomic load).
    uint64_t srtt_us() const;

    // ---- emulation thread: parent (host)
    // PARENT_STATE (sparse R). max_entry is clamped to 7 (codec limit; the
    // lobby's MB parent uses maxEntry 15 but a room has at most 7 children).
    // STARTED(e) starts bss_epoch e; RESET/ENDED(e) make the relay deauth
    // every child (DISASSOC reason 3) and clear its beacon cache.
    // parent_max/child_max bound the payload sum of every round / reply
    // (+2) at the relay; a violation drops the record there.
    bool parent_state(const ParentState& ps);
    // Latest-wins beacon (U lane). Sent now and repeated every 250 ms while
    // published; withdrawn by withdraw_beacon() or PARENT_STATE RESET/ENDED.
    bool publish_beacon(const Beacon& b);
    void withdraw_beacon();
    // Answer an Event{AssocReq}: echo bss_epoch, assoc_epoch, req_id,
    // child_slot; result OK with aid 1..7 associates the child.
    bool assoc_respond(const AssocResp& r);
    // Broadcast round (R lane, immediately). assoc_epoch must be 0; the
    // relay gives each associated child the round header plus only the
    // packets whose dest has its aid bit.
    bool send_round(const WmRound& r);

    // ---- emulation thread: child
    // Association request (sparse R). The relay holds it until the parent is
    // STARTED in that bss_epoch with entry open (T_connect 10 s), then the
    // parent's answer comes back as Event{AssocResp}.
    bool assoc_request(const AssocReq& a);
    // Auto-reply on/off (see the header comment). Default off.
    void child_auto_reply(bool on);
    // While auto-reply is on: answer every round with a null key response
    // (a reply holding one zero-length packet) instead of the queue head --
    // a child that ended MP but is still associated (layer A, END_MP until
    // DISCONNECT/RESET), so the parent's W gate never waits on it. Default off.
    void child_null_reply(bool on);
    // Both switches at once (M3b teardown): returns a token (>= 1); the
    // network thread emits Event{Marker, value = token} right after applying
    // them, so every Event{Round} before the marker was answered under the
    // previous mode and every one after it under the new one.
    uint32_t child_reply_mode(bool auto_reply, bool null_reply);
    // Queue one reply (<= 16 packets, payload sum <= 512 and <= the
    // association's child_max + 2) for the association `assoc_epoch`.
    // Returns its sequence number (>= 1), or 0 if invalid / the queue (256)
    // is full.
    uint32_t push_reply(uint32_t assoc_epoch, std::vector<Packet> pkts);
    // Discard every reply queued so far (not yet sent).
    void clear_replies();

    // ---- emulation thread: both
    // Parent: deauth a child (aid, assoc_epoch); child: leave. Sparse R.
    bool disassoc(const Disassoc& d);
    // One call per emulated frame: forces a datagram now (acks, DS inputs).
    // The network thread also keeps the link alive by itself (at least one
    // datagram per frame period), so a stalled emulator is not a dead peer.
    void frame();
    // RTT probe; the relay answers with Event{EchoReply}. Bit 31 of the
    // nonce is reserved for the client's own idle-link probes.
    void send_echo(uint32_t nonce);

    // ---- emulation thread: DataSharing (F lane; layer C, M5)
    bool ds_open(const DsOpen& d);    // parent: open; child: Start (sparse R)
    bool ds_close(const DsClose& d);  // sparse R
    // V22: with Config::party_nv > 0 the indexed variant below also samples
    // the virtual stations' keys of the input (Config::party_keys); the
    // unindexed one samples them with input_index = UINT64_MAX (unknown).
    bool ds_push_input(std::vector<uint8_t> data);  // next input of this station
    // M5 fix round: the same, tied to the session the emulation thread
    // consumed from: dropped when the network thread holds another ds_epoch,
    // refused (logged FATAL) when `index` (consumed set n - K) is not the
    // next input index of that session.
    bool ds_push_input(uint32_t ds_epoch, uint64_t index, std::vector<uint8_t> data);
    // Next set in order (K, K+1, ...). Check set.ds_epoch against the
    // current DsOpen: sets of a closed session may still be queued.
    bool ds_take_set(DsSet* out);

    // ---- emulation thread: events (in network order)
    bool poll_event(Event* out);
    size_t pending_events() const;
    // Layer A dormant (END .. next INITIALIZE): the network thread stops
    // queueing events for the emulation thread and holds only what a new
    // session needs (see BOUNDED QUEUES above); set_dormant(false) releases
    // the held events, in order, ahead of every later one. Default off.
    void set_dormant(bool on);

    // ---- diagnostics (any thread)
    ClientStats stats() const;
    std::string stats_json() const;

    // ---- tests only: send any record without role/epoch tracking.
    bool test_send_raw(const Record& r, bool sparse = false);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

// Sleep about `us` microseconds (any thread). The runner's net pacing slices
// (frontend.cpp, 250 us) use it on Windows, where select() and libc++'s
// std::this_thread::sleep_for round up to the system timer (1-2 ms even after
// timeBeginPeriod(1)) and MinGW libstdc++'s returns at once for sub-ms
// sleeps (a busy loop); there it waits on a high-resolution waitable timer
// (Windows 10 1803+; falls back to sleep_for). Elsewhere it is exactly
// std::this_thread::sleep_for. Windows bring-up: windows/WINDOWS_REPORT.md.
void fine_sleep_us(uint32_t us);

}  // namespace wmnet
