//! `blt2-net`: the WM-level network service for Bomberman Land Touch! 2
//! (plan `docs/mp_netcode/PLAN.md`, decision D3).
//!
//! Layout (sans-IO core, thin IO shells):
//! - [`proto`]: B2W/2 datagram/record codec, HMAC/HKDF, lobby JSON types.
//! - [`transport`]: per-link reliability (R lane), acks, RTT, replay window,
//!   per-frame datagram budget.
//! - [`relay`]: rooms, members, epochs, association, round broadcast, beacon
//!   cache, liveness, DataSharing integration. Pure state machine driven by
//!   `on_datagram(now, src, bytes)` / `poll(now)`.
//! - [`dsseq`]: the DataSharing sequencer of PLAN §3.6 (I1-I4).
//! - [`replaysim`]: discrete-event replay of latency series through the
//!   sequencer (used by the `replay` binary and by automatic L selection).
//! - [`client`]: reference runner-side endpoint (what the C++ client mirrors).
//! - [`impair`]: delay/jitter/loss/Gilbert-Elliott/reorder/dup/outage.
//! - [`probe`]: fake stations (parent, children, DataSharing) with checks.
//! - [`simnet`]: in-memory deterministic network for tests.
//! - [`vstation`]: V22 online party, virtual stations driven by an owner.
//! - [`server`], [`lobby`], [`discovery`]: std::net IO for `blt2-server`.
//! - [`abuse`]: v3 server30, the one `--abuse on|off` switch of `blt2-server`.
//! - [`voice`]: V3-VOICE, the B2V/1 voice wire and the forwarding hub (its
//!   own thread next to the relay; never touches game traffic).
//!
//! Everything is std-only (no tokio, no platform APIs) so it builds on
//! macOS, Linux and Windows.

pub mod abuse;
pub mod client;
pub mod discovery;
pub mod dsseq;
pub mod evlog;
pub mod fuzzing;
pub mod impair;
pub mod lcap;
pub mod lobby;
/// SEC-2 (3.5): the B2L/3 lobby channel (docs/v35/SEC-2_PROTOCOL.md).
pub mod lobby_chan;
pub use lobby::lobby_party;
pub mod probe;
pub mod proto;
pub mod relay;
pub mod replaysim;
pub mod rng;
pub mod server;
pub mod simnet;
pub mod spect_client;
/// 3.7 P-LANCAST: the cast forwarder's rules (the LAN host's records to the internet relay)
pub mod cast_fwd;
pub mod spect_codec;
pub mod splr;
pub mod spect_wire;
/// 3.6 DURUM-ROLE: SPEC_SEED, the round-start state container on the spectator lane
pub mod seed_wire;
pub mod stats;
pub mod transport;
pub mod util;
pub mod vectors;
pub mod voice;
pub use relay::vstation;
pub use relay::spect;
pub mod fuzzing_spect;
/// B5-1 (3.5): the server's match replays (store, writer, file format) and their lobby requests.
pub mod lobby_replay;
pub mod replay_store;
pub mod replay_upload;
/// 3.6 DURUM-TEKRAR (IZLE/FMT2-2): the server replay's round points (`<match_id>.b5p`, off by default).
pub mod replay_points;
pub mod replay_talk; // 3.6 G-ONE-CIKAN
/// 3.7 Z-SUNUCU: the commentator's lines (store, the hand-over to its separate program) and their lobby requests.
pub mod lobby_spiker;
pub mod spiker;
/// EVT-SRV (3.5): the dedicated server's event calendar (store, file, owner commands) and its lobby requests.
pub mod event_store;
pub mod lobby_events;
/// 3.6 H-GUNLUK-YUKLE: the dedicated server's log upload store (private files, quotas) and its lobby requests.
pub mod log_store;
pub mod lobby_logs;
/// 3.7 W-LIDER: the dedicated server's leaderboard store (its lobby side is `lobby::lobby_stats`).
pub mod stats_store;
pub mod master; // 3.7 X-MASTER
pub mod srv_password; // 3.7 X-MASTER

/// Native DS frame rate used by the game (PLAN §1.5: F = 1000/59.8261 ms).
pub const DS_FRAME_HZ: f64 = 59.8261;
/// One DS frame in microseconds (16 715).
pub const FRAME_US: u64 = 16_715;
