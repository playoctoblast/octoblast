//! std::net IO shell around the sans-IO [`Relay`]: one relay thread on a
//! `UdpSocket` (B2W/2 + LAN discovery on the same port), commands from the
//! lobby over a channel, periodic stats snapshots. No tokio; one platform
//! call (WSAPoll, Windows only, see [`winpoll`]): otherwise the same code
//! runs on macOS, Linux and Windows.
//!
//! Timing: the socket blocks with a read timeout equal to the time until
//! the next relay tick (1 ms while sessions exist), then drains everything
//! queued (non-blocking) before running timers and flushing, so a datagram
//! is forwarded as soon as it is read. `Relay::record_latency` measures
//! receive -> send of what each datagram caused. On Windows the socket stays
//! non-blocking and the wait is a WSAPoll with the same timeout instead of
//! SO_RCVTIMEO (see [`winpoll`] for why).
//!
//! Windows note: a UDP recv may fail with WSAECONNRESET after an ICMP port
//! unreachable; all receive errors other than timeouts are counted and the
//! loop continues.

use std::collections::HashMap;
use std::io;
use std::net::{SocketAddr, UdpSocket};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::Arc;
use std::thread::{self, JoinHandle};
use std::time::Duration;

use crate::discovery::{is_discovery, Discovery};
use crate::impair::{ImpairConfig, Impairer};
use crate::proto::crypto::Ticket;
use crate::relay::{Relay, RelayConfig, RelayEvent, RelaySnapshot};
use crate::util::Clock;
use crate::voice::hub::{HubConfig, VoiceCmd, VoiceHub, VoiceSnapshot};

pub enum RelayCmd {
    OpenRoom {
        name: String,
        members: Vec<(Ticket, u8, u8)>,
        ttl_us: u64,
        dev: bool,
        /// V3-HOSTMIG F2 (plan finding 2): Some(on) = the room's own host
        /// migration switch (the lobby: the creator's caps), ANDed with the
        /// relay's flag; None = the relay's flag (dev rooms, tools).
        hostmig: Option<bool>,
        reply: Sender<u32>,
    },
    CloseRoom(u32),
    Snapshot(Sender<RelaySnapshot>),
    /// V22: the virtual stations of a room, sent by the lobby right after
    /// its OpenRoom (ignored with the party flag off).
    SetVirtuals {
        room: u32,
        virtuals: Vec<crate::relay::vstation::VirtualSpec>,
    },
    /// v3.1 LCAP: the room's own key-delay ceiling, sent by the lobby right
    /// after its OpenRoom when it is below the relay's own `--l-max`
    /// (`Relay::set_room_l_max`).
    SetRoomLMax { room: u32, l_max: u32 },
    /// SEY-5 (`--spectate on`, SEY-7 sends them): the match parent's watch8
    /// and engine make the relay room watchable (right after OpenRoom), a
    /// spectator's ticket (index 0..7), and its removal.
    SetSpect { room: u32, watch8: [u8; 8], host_engine: u8 },
    /// REPLAY-SIMID: right after SetSpect, when the match parent sent one: its sim8 (the stored match's key "sim8",
    /// `Relay::set_spect_sim`). Absent = the stored match keyed by watch8 only, as before.
    SetSpectSim { room: u32, sim8: [u8; 8] },
    AddSpectator { room: u32, spect: u8, ticket: Ticket },
    RemoveSpectator { room: u32, spect: u8 },
    /// REJOIN-1: a returning station's spectator ticket that may drive seat `aid` (`Relay::add_rejoiner`).
    AddRejoiner { room: u32, spect: u8, ticket: Ticket, aid: u8 },
    /// GEC-1 (`docs/v35/GEC-1.md`, closes BOT1-4 / MB5-1 for server replays): newcomer `name` plays seat `aid` of the
    /// room's running match since a round start (the lobby's "taken<aid>"); the relay's replay capture of that match
    /// names the seat in its header (`Relay::set_taker_name`). Sent only while the server records (`--replays on`).
    TakerName { room: u32, aid: u8, name: String },
    /// 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`): the seed role of spectator `spect`'s ticket (after its AddSpectator /
    /// AddRejoiner; `crate::seed_wire::seed_role`): the match parent's uploader, a newcomer that asked, a returning player.
    SeedRole { room: u32, spect: u8, role: u8 },
    /// 3.6 DURUM-ROLE: the match parent's answer for newcomer `spect` (lobby JoinAnswer).
    SeedAnswer { room: u32, spect: u8, accept: bool },
    /// 3.6 G-ONE-CIKAN (`docs/v36/G-ONE-CIKAN-1.md`): the voice thread's talkers of lobby room `room` changed (bit = lobby
    /// slot; `VoiceHub::take_talk`). Sent only while the server records (`--replays on`); the relay marks the capture of
    /// the room's running match with it (`Relay::voice_talk`). Who and when only, never audio.
    VoiceTalk { room: String, slots: u8 },
    /// 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`): the LAN host's match started: memberless relay room `room` becomes a cast
    /// room watchable with `watch8` / `host_engine`, and `ticket` is its source's (`Relay::cast_source`).
    CastSource { room: u32, watch8: [u8; 8], host_engine: u8, ticket: Ticket },
}

#[derive(Clone)]
pub struct RelayOptions {
    pub relay: RelayConfig,
    pub discovery: bool,
    pub advertise_ip: String,
    pub stats_json: Option<PathBuf>,
    /// Append one JSON line per stats interval with that interval's
    /// latency/processing histograms (time series for long runs).
    pub stats_log: Option<PathBuf>,
    pub stats_interval: Duration,
    /// Server-side impairment applied per peer address (both directions).
    pub sim: Option<ImpairConfig>,
    pub seed: Option<u64>,
    /// M8 close-out ruling 2: opt-in RTT trace (CSV, no addresses), at
    /// most `rtt_trace_max_bytes`; off by default.
    pub rtt_trace: Option<PathBuf>,
    pub rtt_trace_max_bytes: u64,
    /// V3-VOICE: the voice hub on its own thread (`None` = voice off: the
    /// relay drops voice datagrams unread and the server sends no voice).
    pub voice: Option<HubConfig>,
    /// V3-VOICE: the voice snapshot (counters, CPU time) as JSON every
    /// `stats_interval` (tests: server CPU per voice stream).
    pub voice_stats_json: Option<PathBuf>,
    /// B5-1 (`blt2-server --replays on`): the replay writer's queue; None = the relay records nothing.
    pub replays: Option<crate::replay_store::ReplaySink>,
    /// 3.6 DURUM-TEKRAR (`blt2-server --replay-points on`): keep the round points of the recorded sessions (`.b5p`)
    pub replay_points: bool,
}

impl RelayOptions {
    pub fn new(relay: RelayConfig) -> Self {
        RelayOptions {
            relay,
            discovery: false,
            advertise_ip: "127.0.0.1".into(),
            stats_json: None,
            stats_log: None,
            stats_interval: Duration::from_secs(5),
            sim: None,
            seed: None,
            rtt_trace: None,
            rtt_trace_max_bytes: 64 << 20,
            voice: None,
            voice_stats_json: None,
            replays: None,
            replay_points: false,
        }
    }
}

/// The opt-in RTT trace file (`--rtt-trace`): one CSV line per accepted
/// datagram (`t_us,room,slot,seq,rtt_us,ds`; a DataSharing open is a line
/// with slot 255 and seq = the chosen L). The first line gives the relay
/// clock's origin in unix ms. It stops at `max_bytes` (a last comment line
/// says so) and never holds addresses or tickets.
struct RttTraceFile {
    w: std::io::BufWriter<std::fs::File>,
    written: u64,
    max: u64,
    full: bool,
}

impl RttTraceFile {
    fn open(path: &std::path::Path, max: u64, clock_now_us: u64) -> Option<Self> {
        use std::io::Write;
        let f = std::fs::OpenOptions::new().create(true).append(true).open(path).ok()?;
        let mut t = RttTraceFile {
            w: std::io::BufWriter::new(f),
            written: 0,
            max,
            full: false,
        };
        let head = format!(
            "# blt2 rtt trace v1 unix_ms={} t_us={}\nt_us,room,slot,seq,rtt_us,ds\n",
            crate::util::unix_ms(),
            clock_now_us
        );
        let _ = t.w.write_all(head.as_bytes());
        t.written += head.len() as u64;
        Some(t)
    }

    fn write(&mut self, recs: &[crate::relay::RttTraceRec], dropped: u64) {
        use std::io::Write;
        if self.full {
            return;
        }
        for r in recs {
            let line = format!("{},{},{},{},{},{}\n", r.t_us, r.room, r.slot, r.seq, r.rtt_us, r.in_ds as u8);
            if self.written + line.len() as u64 + 64 > self.max {
                let _ = writeln!(self.w, "# size limit reached ({} bytes): trace stopped", self.written);
                self.full = true;
                break;
            }
            let _ = self.w.write_all(line.as_bytes());
            self.written += line.len() as u64;
        }
        if dropped > 0 && !self.full {
            let _ = writeln!(self.w, "# {} records dropped (buffer full)", dropped);
        }
        let _ = self.w.flush();
    }
}

pub struct RelayHandle {
    pub addr: SocketAddr,
    pub stop: Arc<AtomicBool>,
    pub cmd: Sender<RelayCmd>,
    pub events: Receiver<RelayEvent>,
    pub join: Option<JoinHandle<RelaySnapshot>>,
    /// v2.1 event log records (unix ms), when `RelayConfig::evlog` is on.
    pub evlog: Option<Receiver<crate::evlog::Ev>>,
    /// V3-VOICE: the voice thread (None when voice is off).
    pub voice: Option<VoiceHandle>,
}

/// V3-VOICE: what the server and the lobby hold of the voice thread.
pub struct VoiceHandle {
    /// The lobby's room directory (seated players and their tokens).
    pub cmd: Sender<VoiceCmd>,
    snap: Sender<Sender<VoiceSnapshot>>,
    join: Option<JoinHandle<()>>,
}

impl VoiceHandle {
    pub fn snapshot(&self) -> Option<VoiceSnapshot> {
        let (tx, rx) = mpsc::channel();
        self.snap.send(tx).ok()?;
        rx.recv_timeout(Duration::from_secs(2)).ok()
    }
}

/// One voice datagram handed from the relay thread to the voice thread.
struct VoiceIn {
    t: std::time::Instant,
    src: SocketAddr,
    data: Vec<u8>,
}

/// The relay thread's side of the voice queue: bounded, never waited for.
struct VoiceTx {
    tx: mpsc::SyncSender<VoiceIn>,
    full: Arc<AtomicU64>,
}

/// Capacity of the relay -> voice queue (datagrams). 8 rooms x 4 speakers x
/// 50 frames/s is 1600/s; the voice thread drains in microseconds, so 1024
/// only fills when that thread is starved, and then voice is what is lost.
const VOICE_QUEUE: usize = 1024;

/// Lower the calling thread's scheduling priority (the voice thread): Linux
/// nice +10 for this thread only, macOS QoS utility; elsewhere unchanged.
fn lower_thread_priority() {
    #[cfg(target_os = "linux")]
    // SAFETY: plain syscalls on the calling thread; no memory is shared.
    unsafe {
        let tid = libc::syscall(libc::SYS_gettid) as libc::id_t;
        let _ = libc::setpriority(libc::PRIO_PROCESS, tid, 10);
    }
    #[cfg(target_os = "macos")]
    // SAFETY: sets the QoS class of the calling thread only.
    unsafe {
        let _ = libc::pthread_set_qos_class_self_np(libc::qos_class_t::QOS_CLASS_UTILITY, 0);
    }
}

/// The voice thread: authenticate, cap and forward voice frames (see
/// `voice::hub`). It sends on a clone of the relay socket (same port, so
/// the clients' NAT mappings hold) and never touches the relay's state.
#[allow(clippy::too_many_arguments)]
fn voice_loop(
    sock: UdpSocket,
    cfg: HubConfig,
    rx: Receiver<VoiceIn>,
    cmd_rx: Receiver<VoiceCmd>,
    snap_rx: Receiver<Sender<VoiceSnapshot>>,
    full: Arc<AtomicU64>,
    stop: Arc<AtomicBool>,
    stats_json: Option<PathBuf>,
    stats_interval: Duration,
    talk_tx: Option<Sender<RelayCmd>>,
) {
    lower_thread_priority();
    let clock = Clock::new();
    let mut hub = VoiceHub::new(cfg);
    let (mut proc_ns, mut proc_n) = (0u64, 0u64);
    let (mut last_poll, mut last_stats) = (0u64, 0u64);
    let snapshot = |hub: &VoiceHub, proc_ns: u64, proc_n: u64| {
        let mut s = hub.snapshot();
        s.counters.drop_queue_full = full.load(Ordering::Relaxed);
        s.proc_ns_total = proc_ns;
        s.proc_dgrams = proc_n;
        s
    };
    let flush = |hub: &mut VoiceHub, sock: &UdpSocket| {
        for o in hub.take_out() {
            let _ = sock.send_to(&o.bytes, o.dst);
        }
    };
    while !stop.load(Ordering::Relaxed) {
        let wait = if hub.session_count() > 0 { 5 } else { 50 };
        let first = match rx.recv_timeout(Duration::from_millis(wait)) {
            Ok(v) => Some(v),
            Err(mpsc::RecvTimeoutError::Timeout) => None,
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        };
        if let Some(v) = first {
            let mut next = Some(v);
            let mut n = 0;
            while let Some(v) = next {
                let t0 = std::time::Instant::now();
                // queue time is not voice CPU: count from the dequeue
                let _ = v.t;
                hub.on_datagram(clock.now_us(), v.src, &v.data);
                flush(&mut hub, &sock);
                proc_ns += t0.elapsed().as_nanos() as u64;
                proc_n += 1;
                n += 1;
                next = if n < 256 { rx.try_recv().ok() } else { None };
            }
        }
        let now = clock.now_us();
        while let Ok(c) = cmd_rx.try_recv() {
            hub.on_cmd(now, c);
            flush(&mut hub, &sock);
        }
        while let Ok(tx) = snap_rx.try_recv() {
            let _ = tx.send(snapshot(&hub, proc_ns, proc_n));
        }
        if now >= last_poll + 1_000_000 {
            last_poll = now;
            hub.poll(now);
            flush(&mut hub, &sock);
        }
        // 3.6 G-ONE-CIKAN: who talks, for the server's replay of the room's match (only while it records)
        if let Some(tx) = talk_tx.as_ref() {
            for (room, slots) in hub.take_talk(clock.now_us()) {
                let _ = tx.send(RelayCmd::VoiceTalk { room, slots });
            }
        }
        if let Some(p) = stats_json.as_ref() {
            if now >= last_stats + stats_interval.as_micros() as u64 {
                last_stats = now;
                if let Ok(j) = serde_json::to_string_pretty(&snapshot(&hub, proc_ns, proc_n)) {
                    let tmp = p.with_extension("tmp");
                    if std::fs::write(&tmp, j).is_ok() {
                        let _ = std::fs::rename(&tmp, p);
                    }
                }
            }
        }
    }
    if let Some(p) = stats_json.as_ref() {
        if let Ok(j) = serde_json::to_string_pretty(&snapshot(&hub, proc_ns, proc_n)) {
            let _ = std::fs::write(p, j);
        }
    }
}

impl RelayHandle {
    pub fn open_room(&self, name: &str, members: Vec<(Ticket, u8, u8)>, ttl_us: u64, dev: bool) -> Option<u32> {
        self.open_room_hostmig(name, members, ttl_us, dev, None)
    }

    /// [`RelayHandle::open_room`] with the room's own host migration switch
    /// (`RelayCmd::OpenRoom::hostmig`).
    pub fn open_room_hostmig(
        &self,
        name: &str,
        members: Vec<(Ticket, u8, u8)>,
        ttl_us: u64,
        dev: bool,
        hostmig: Option<bool>,
    ) -> Option<u32> {
        let (tx, rx) = mpsc::channel();
        self.cmd
            .send(RelayCmd::OpenRoom {
                name: name.to_string(),
                members,
                ttl_us,
                dev,
                hostmig,
                reply: tx,
            })
            .ok()?;
        rx.recv_timeout(Duration::from_secs(2)).ok()
    }

    pub fn snapshot(&self) -> Option<RelaySnapshot> {
        let (tx, rx) = mpsc::channel();
        self.cmd.send(RelayCmd::Snapshot(tx)).ok()?;
        rx.recv_timeout(Duration::from_secs(2)).ok()
    }

    /// Stop the relay thread and return its final snapshot.
    pub fn shutdown(mut self) -> Option<RelaySnapshot> {
        self.stop.store(true, Ordering::SeqCst);
        let snap = self.join.take().and_then(|j| j.join().ok());
        if let Some(j) = self.voice.as_mut().and_then(|v| v.join.take()) {
            let _ = j.join();
        }
        snap
    }
}

/// Bind and start the relay thread.
pub fn spawn_relay(bind: SocketAddr, opts: RelayOptions) -> io::Result<RelayHandle> {
    let sock = UdpSocket::bind(bind)?;
    let addr = sock.local_addr()?;
    let stop = Arc::new(AtomicBool::new(false));
    let (cmd_tx, cmd_rx) = mpsc::channel();
    // bounded: an embedding that never reads events must not grow memory
    let (ev_tx, ev_rx) = mpsc::sync_channel(1024);
    let st = stop.clone();
    // v2.1 event log: bounded as well; only when it is on
    let (log_tx, log_rx) = if opts.relay.evlog {
        let (t, r) = mpsc::sync_channel(crate::evlog::CHANNEL_CAP);
        (Some(t), Some(r))
    } else {
        (None, None)
    };
    // V3-VOICE: the voice thread on a clone of the socket, fed by a bounded queue
    let (voice, voice_tx) = match opts.voice.clone() {
        Some(vcfg) => {
            let vsock = sock.try_clone()?;
            let (qtx, qrx) = mpsc::sync_channel::<VoiceIn>(VOICE_QUEUE);
            let (ctx, crx) = mpsc::channel::<VoiceCmd>();
            let (stx, srx) = mpsc::channel::<Sender<VoiceSnapshot>>();
            let full = Arc::new(AtomicU64::new(0));
            let (f2, st2) = (full.clone(), stop.clone());
            let (vjson, vint) = (opts.voice_stats_json.clone(), opts.stats_interval);
            let talk_tx = opts.replays.is_some().then(|| cmd_tx.clone()); // 3.6 G-ONE-CIKAN
            let vj = thread::Builder::new()
                .name("blt2-voice".into())
                .spawn(move || voice_loop(vsock, vcfg, qrx, crx, srx, f2, st2, vjson, vint, talk_tx))?;
            (Some(VoiceHandle { cmd: ctx, snap: stx, join: Some(vj) }), Some(VoiceTx { tx: qtx, full }))
        }
        None => (None, None),
    };
    let join = thread::Builder::new()
        .name("blt2-relay".into())
        .spawn(move || relay_loop_full(sock, opts, cmd_rx, ev_tx, log_tx, st, voice_tx))?;
    Ok(RelayHandle {
        addr,
        stop,
        cmd: cmd_tx,
        events: ev_rx,
        join: Some(join),
        evlog: log_rx,
        voice,
    })
}

/// Windows: wait until the relay socket is readable with WSAPoll instead of
/// a blocking `recv_from` with SO_RCVTIMEO (`set_read_timeout`). On Windows
/// a receive that times out can consume a datagram that arrives at that
/// moment: about one timeout in ten lost one in a loopback test, on x86_64
/// and arm64 alike, none with WSAPoll and none on macOS (Microsoft documents
/// the socket state after an SO_RCVTIMEO timeout as indeterminate). The
/// aarch64 relay also crashed now and then on this path (a return address
/// with its low 32 bits zeroed); see docs/mp_netcode/windows/
/// WINDOWS_REPORT.md §3c. AFD completes a poll on its own timeout, nothing
/// is cancelled behind the caller's back; the C++ client waits the same way
/// (select).
#[cfg(windows)]
mod winpoll {
    use std::net::UdpSocket;
    use std::os::windows::io::AsRawSocket;
    use std::time::Duration;

    #[repr(C)]
    struct WsaPollFd {
        fd: usize, // SOCKET (UINT_PTR)
        events: i16,
        revents: i16,
    }
    const POLLRDNORM: i16 = 0x0100;

    #[link(name = "ws2_32")]
    extern "system" {
        fn WSAPoll(fds: *mut WsaPollFd, nfds: u32, timeout_ms: i32) -> i32;
    }

    /// Wait up to `us` microseconds (rounded up to whole milliseconds, as
    /// SO_RCVTIMEO was) until `sock` has a datagram queued.
    pub fn wait_readable(sock: &UdpSocket, us: u64) {
        let mut p = WsaPollFd { fd: sock.as_raw_socket() as usize, events: POLLRDNORM, revents: 0 };
        let ms = us.div_ceil(1000).min(i32::MAX as u64) as i32;
        // SAFETY: one initialised WSAPOLLFD for a socket that outlives the
        // call; WSAPoll reads `fd`/`events` and writes only `revents`.
        let r = unsafe { WSAPoll(&mut p, 1, ms) };
        if r < 0 {
            std::thread::sleep(Duration::from_micros(us)); // never spin
        }
    }
}

/// How the relay loop treats a failed `recv_from`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RecvErrorKind {
    /// Nothing queued (non-blocking) or the read timeout expired.
    Empty,
    /// Count it and keep receiving. Windows reports an ICMP port
    /// unreachable for an earlier send as WSAECONNRESET (ConnectionReset)
    /// on the next receive of an unconnected UDP socket; Linux can report
    /// ConnectionRefused; a signal gives Interrupted. None of them says
    /// anything about the queued datagrams, so the loop must not stop.
    Transient,
}

pub fn classify_recv_error(e: &io::Error) -> RecvErrorKind {
    match e.kind() {
        io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut => RecvErrorKind::Empty,
        _ => RecvErrorKind::Transient,
    }
}

/// Receive up to `max` datagrams with `recv`, handing each to `on`.
/// Stops when nothing is queued; transient errors are counted and skipped.
/// Returns (datagrams handled, transient errors).
pub fn drain_datagrams<R, F>(mut recv: R, buf: &mut [u8], max: usize, on: &mut F) -> (usize, u64)
where
    R: FnMut(&mut [u8]) -> io::Result<(usize, SocketAddr)>,
    F: FnMut(&[u8], SocketAddr),
{
    let (mut n, mut errs) = (0usize, 0u64);
    for _ in 0..max {
        match recv(buf) {
            Ok((len, src)) => {
                on(&buf[..len], src);
                n += 1;
            }
            Err(e) => match classify_recv_error(&e) {
                RecvErrorKind::Empty => break,
                RecvErrorKind::Transient => errs += 1,
            },
        }
    }
    (n, errs)
}

fn write_stats(path: &PathBuf, snap: &RelaySnapshot) {
    if let Ok(j) = serde_json::to_string_pretty(snap) {
        let tmp = path.with_extension("tmp");
        if std::fs::write(&tmp, j).is_ok() {
            let _ = std::fs::rename(&tmp, path);
        }
    }
}

struct PeerSim {
    inbound: Impairer<Vec<u8>>,
    outbound: Impairer<Vec<u8>>,
}

pub fn relay_loop(
    sock: UdpSocket,
    opts: RelayOptions,
    cmd_rx: Receiver<RelayCmd>,
    ev_tx: mpsc::SyncSender<RelayEvent>,
    stop: Arc<AtomicBool>,
) -> RelaySnapshot {
    relay_loop_evlog(sock, opts, cmd_rx, ev_tx, None, stop)
}

/// [`relay_loop`] that also forwards the relay's event log records
/// (`RelayConfig::evlog`), converted to unix ms, with `try_send` on
/// `log_tx`: a full channel never blocks the relay; what it loses is
/// reported in one `suppressed` line once there is room again.
pub fn relay_loop_evlog(
    sock: UdpSocket,
    opts: RelayOptions,
    cmd_rx: Receiver<RelayCmd>,
    ev_tx: mpsc::SyncSender<RelayEvent>,
    log_tx: Option<mpsc::SyncSender<crate::evlog::Ev>>,
    stop: Arc<AtomicBool>,
) -> RelaySnapshot {
    relay_loop_full(sock, opts, cmd_rx, ev_tx, log_tx, stop, None)
}

/// [`relay_loop_evlog`] plus the V3-VOICE demux: a voice datagram (magic
/// `B2 56`) is handed to the voice thread with a non-blocking `try_send`
/// (a full queue drops it) and never reaches the relay; without a voice
/// thread it is dropped unread.
fn relay_loop_full(
    sock: UdpSocket,
    opts: RelayOptions,
    cmd_rx: Receiver<RelayCmd>,
    ev_tx: mpsc::SyncSender<RelayEvent>,
    log_tx: Option<mpsc::SyncSender<crate::evlog::Ev>>,
    stop: Arc<AtomicBool>,
    voice_tx: Option<VoiceTx>,
) -> RelaySnapshot {
    let clock = Clock::new();
    // relay clock (us) -> unix ms for the event log
    let unix0_ms = crate::util::unix_ms().saturating_sub(clock.now_us() / 1000);
    let mut log_lost = 0u64;
    let mut rcfg = opts.relay.clone();
    rcfg.async_l = true;
    rcfg.rtt_trace = opts.rtt_trace.is_some();
    let mut trace_file = opts
        .rtt_trace
        .as_ref()
        .and_then(|p| RttTraceFile::open(p, opts.rtt_trace_max_bytes, clock.now_us()));
    let mut last_trace_flush = 0u64;
    let mut relay = match opts.seed {
        Some(s) => Relay::new_seeded(rcfg, s),
        None => Relay::new(rcfg),
    };
    relay.replays_enable(opts.replays.is_some()); // B5-1
    relay.replay_points_enable(opts.replay_points && opts.replays.is_some()); // DURUM-TEKRAR (default off)
    if let Some(s) = opts.replays.as_ref() {
        relay.replays_share_budget(s.budget_handle()); // B5-FMT2: one in-flight budget with the writer queue
    }
    let port = sock.local_addr().map(|a| a.port()).unwrap_or(0);
    let mut disc = Discovery::new(opts.advertise_ip.clone(), port);
    let mut sims: HashMap<SocketAddr, PeerSim> = HashMap::new();
    let mut buf = vec![0u8; 2048];
    let mut last_stats = 0u64;
    let mut recv_errors = 0u64;
    let mut rooms_open = 0usize;
    let mut sim_seed = 1u64;
    // background worker for automatic L (keeps the replay off this thread)
    let (ljob_tx, ljob_rx) = mpsc::channel::<crate::relay::LJob>();
    let (lres_tx, lres_rx) = mpsc::channel::<(u32, u32, u64, f64, String)>();
    let _ = thread::Builder::new().name("blt2-auto-l".into()).spawn(move || {
        while let Ok(job) = ljob_rx.recv() {
            let t0 = std::time::Instant::now();
            let (l, why) = crate::relay::compute_l_explained_max(&job.input, job.min, job.max, job.replay_rows_max);
            let _ = lres_tx.send((job.room, l, job.at_us, t0.elapsed().as_secs_f64() * 1000.0, why));
        }
    });
    let mut last_l_poll = 0u64;
    #[cfg(not(windows))]
    let mut last_wait = 0u64;
    #[cfg(windows)]
    let _ = sock.set_nonblocking(true); // waits are WSAPoll (winpoll)

    let send_out = |relay: &mut Relay, sims: &mut HashMap<SocketAddr, PeerSim>, sock: &UdpSocket| {
        let out = relay.take_out();
        if out.is_empty() {
            return;
        }
        if opts.sim.is_some() {
            let t = clock.now_us();
            for o in out {
                if o.origin_us != 0 {
                    relay.record_latency(t.saturating_sub(o.origin_us));
                }
                if let Some(p) = sims.get_mut(&o.dst) {
                    p.outbound.submit(t, o.bytes);
                } else {
                    let _ = sock.send_to(&o.bytes, o.dst);
                }
            }
        } else {
            // added latency = receive of the causing datagram -> hand-off of
            // this datagram to the OS (includes the send syscalls of every
            // datagram before it in the same burst)
            for o in out {
                if o.origin_us != 0 {
                    let t = clock.now_us();
                    relay.record_latency(t.saturating_sub(o.origin_us));
                }
                let _ = sock.send_to(&o.bytes, o.dst);
            }
        }
    };

    let mut handle_in = |relay: &mut Relay,
                         disc: &mut Discovery,
                         sims: &mut HashMap<SocketAddr, PeerSim>,
                         sock: &UdpSocket,
                         now: u64,
                         src: SocketAddr,
                         data: &[u8],
                         rooms_open: usize| {
        // V3-VOICE: one compare; voice never reaches the relay, the sims or the discovery
        if crate::voice::is_voice(data) {
            if let Some(v) = voice_tx.as_ref() {
                let item = VoiceIn { t: std::time::Instant::now(), src, data: data.to_vec() };
                if v.tx.try_send(item).is_err() {
                    v.full.fetch_add(1, Ordering::Relaxed);
                }
            }
            return;
        }
        if is_discovery(data) {
            if opts.discovery {
                if let Some(r) = disc.handle(now, src, data, rooms_open) {
                    let _ = sock.send_to(&r, src);
                }
            }
            return;
        }
        if let Some(sim) = opts.sim.as_ref() {
            let p = sims.entry(src).or_insert_with(|| {
                sim_seed += 1;
                let mut c = sim.clone();
                c.seed = sim.seed.wrapping_add(sim_seed * 7919);
                // `start=MS` / `stop=MS`: outages from/until MS after this peer's first datagram
                let plan = crate::impair::OutagePlan::new(c.outage.clone(), c.seed).for_link(&c, now);
                PeerSim {
                    inbound: Impairer::with_outage(c.clone(), plan.clone()),
                    outbound: Impairer::with_outage(c, plan),
                }
            });
            p.inbound.submit(now, data.to_vec());
            return;
        }
        relay.on_datagram(now, src, data);
        // forward immediately: flush what this datagram caused
        let t = clock.now_us();
        relay.flush(t);
        relay.record_processing(clock.now_us().saturating_sub(now));
    };

    while !stop.load(Ordering::Relaxed) {
        let now = clock.now_us();
        let mut wake = relay.next_wakeup(now);
        for p in sims.values() {
            if let Some(t) = p.inbound.next_due() {
                wake = wake.min(t);
            }
            if let Some(t) = p.outbound.next_due() {
                wake = wake.min(t);
            }
        }
        let wait = wake.saturating_sub(now).clamp(100, 50_000);
        // setsockopt only when the timeout really changes
        #[cfg(not(windows))]
        if wait.abs_diff(last_wait) * 5 > last_wait {
            let _ = sock.set_read_timeout(Some(Duration::from_micros(wait)));
            last_wait = wait;
        }
        // one blocking receive (up to the next tick), then drain what is
        // already queued without blocking; forwarded per datagram
        let mut on_dgram = |data: &[u8], src: SocketAddr| {
            let t = clock.now_us();
            handle_in(&mut relay, &mut disc, &mut sims, &sock, t, src, data, rooms_open);
            send_out(&mut relay, &mut sims, &sock);
        };
        #[cfg(not(windows))]
        {
            let (got, errs) = drain_datagrams(|b| sock.recv_from(b), &mut buf, 1, &mut on_dgram);
            recv_errors += errs;
            if got > 0 && sock.set_nonblocking(true).is_ok() {
                let (_, errs) = drain_datagrams(|b| sock.recv_from(b), &mut buf, 256, &mut on_dgram);
                recv_errors += errs;
                let _ = sock.set_nonblocking(false);
            }
        }
        #[cfg(windows)]
        {
            winpoll::wait_readable(&sock, wait);
            let (_, errs) = drain_datagrams(|b| sock.recv_from(b), &mut buf, 257, &mut on_dgram);
            recv_errors += errs;
        }
        let now = clock.now_us();
        // server-side impairment: deliver due inbound datagrams
        if !sims.is_empty() {
            let mut due: Vec<(SocketAddr, Vec<u8>)> = Vec::new();
            for (a, p) in sims.iter_mut() {
                for d in p.inbound.pop_due(now) {
                    due.push((*a, d));
                }
            }
            for (a, d) in due {
                relay.on_datagram(now, a, &d);
                relay.flush(clock.now_us());
                send_out(&mut relay, &mut sims, &sock);
            }
        }
        relay.poll(now);
        relay.flush(now);
        send_out(&mut relay, &mut sims, &sock);
        if opts.sim.is_some() {
            let t = clock.now_us();
            for (a, p) in sims.iter_mut() {
                for d in p.outbound.pop_due(t) {
                    let _ = sock.send_to(&d, *a);
                }
            }
        }
        // opt-in RTT trace: written about every 250 ms
        if relay.cfg.rtt_trace && now >= last_trace_flush + 250_000 {
            last_trace_flush = now;
            let recs = std::mem::take(&mut relay.rtt_trace);
            let dropped = std::mem::take(&mut relay.rtt_trace_dropped);
            match trace_file.as_mut() {
                Some(t) => {
                    t.write(&recs, dropped);
                    if t.full {
                        relay.cfg.rtt_trace = false;
                    }
                }
                None => relay.cfg.rtt_trace = false,
            }
        }
        // automatic L in the background
        if now >= last_l_poll + 1_000_000 {
            last_l_poll = now;
            // R-1c: answers first, so a room whose job is done is not taken as busy
            while let Ok((room, l, at, ms, why)) = lres_rx.try_recv() {
                relay.set_l_result_why(room, l, at, ms, why);
            }
            for j in relay.take_l_jobs(now) {
                let _ = ljob_tx.send(j);
            }
        }
        while let Ok((room, l, at, ms, why)) = lres_rx.try_recv() {
            relay.set_l_result_why(room, l, at, ms, why);
        }
        // lobby commands
        while let Ok(cmd) = cmd_rx.try_recv() {
            match cmd {
                RelayCmd::OpenRoom {
                    name,
                    members,
                    ttl_us,
                    dev,
                    hostmig,
                    reply,
                } => {
                    let id = match hostmig {
                        Some(h) => relay.open_room_hostmig(clock.now_us(), &name, &members, ttl_us, dev, h),
                        None => relay.open_room(clock.now_us(), &name, &members, ttl_us, dev),
                    };
                    rooms_open += 1;
                    let _ = reply.send(id);
                }
                RelayCmd::CloseRoom(id) => {
                    relay.close_room(clock.now_us(), id);
                    rooms_open = rooms_open.saturating_sub(1);
                }
                RelayCmd::Snapshot(tx) => {
                    let _ = tx.send(relay.snapshot());
                }
                RelayCmd::SetVirtuals { room, virtuals } => relay.set_virtuals(clock.now_us(), room, &virtuals),
                RelayCmd::SetRoomLMax { room, l_max } => relay.set_room_l_max(room, l_max),
                RelayCmd::SetSpect { room, watch8, host_engine } => {
                    relay.set_spect(room, watch8, host_engine);
                }
                RelayCmd::SetSpectSim { room, sim8 } => {
                    relay.set_spect_sim(room, sim8);
                }
                RelayCmd::AddSpectator { room, spect, ticket } => {
                    relay.add_spectator(clock.now_us(), room, spect, ticket);
                }
                RelayCmd::RemoveSpectator { room, spect } => relay.remove_spectator(clock.now_us(), room, spect),
                RelayCmd::AddRejoiner { room, spect, ticket, aid } => {
                    relay.add_rejoiner(clock.now_us(), room, spect, ticket, aid);
                }
                RelayCmd::TakerName { room, aid, name } => relay.set_taker_name(room, aid, &name),
                RelayCmd::SeedRole { room, spect, role } => {
                    relay.seed_role(clock.now_us(), room, spect, role);
                }
                RelayCmd::SeedAnswer { room, spect, accept } => {
                    relay.seed_answer(clock.now_us(), room, spect, accept);
                }
                RelayCmd::VoiceTalk { room, slots } => relay.voice_talk(&room, slots), // 3.6 G-ONE-CIKAN
                RelayCmd::CastSource { room, watch8, host_engine, ticket } => {
                    relay.cast_source(clock.now_us(), room, watch8, host_engine, ticket); // 3.7 P-LANCAST
                }
            }
        }
        for ev in relay.take_events() {
            let _ = ev_tx.try_send(ev);
        }
        // B5-1: finished sessions to the replay writer (try_send; a full queue drops the recording, never waits)
        if let Some(s) = opts.replays.as_ref() {
            // G-SUNUCU-NOKTA: the round points first (a capture finishes its room's stream); a lost point makes the
            // relay start the stream over with a full one, a lost capture drops its stream
            for m in relay.take_replay_points() {
                let room = match &m {
                    crate::replay_store::PointMsg::Point { room, .. } => Some(*room),
                    crate::replay_store::PointMsg::Abort { .. } => None,
                };
                if !s.offer_point(m) {
                    if let Some(r) = room {
                        relay.replay_point_lost(r);
                    }
                }
            }
            for c in relay.take_replay_captures() {
                let room = c.points_room;
                if !s.offer(c) {
                    if let Some(r) = room {
                        s.offer_point(crate::replay_store::PointMsg::Abort { room: r });
                    }
                }
            }
        }
        if relay.cfg.evlog {
            let (recs, dropped) = relay.evlog.take();
            if let Some(tx) = log_tx.as_ref() {
                log_lost += dropped;
                let to_unix = |t_us: u64| unix0_ms + t_us / 1000;
                if log_lost > 0 {
                    let t = recs.first().map_or(crate::util::unix_ms(), |r| to_unix(r.t));
                    if tx.try_send(crate::evlog::suppressed(t, None, "relay_buffer", log_lost)).is_ok() {
                        log_lost = 0;
                    }
                }
                for mut r in recs {
                    r.t = to_unix(r.t);
                    if tx.try_send(r).is_err() {
                        log_lost += 1;
                    }
                }
            }
        }
        if opts.stats_json.is_some() || opts.stats_log.is_some() {
            let now = clock.now_us();
            if now >= last_stats + opts.stats_interval.as_micros() as u64 {
                last_stats = now;
                if let Some(p) = opts.stats_json.as_ref() {
                    write_stats(p, &relay.snapshot());
                }
                if let Some(p) = opts.stats_log.as_ref() {
                    let line = serde_json::json!({
                        "t_s": now as f64 / 1e6,
                        "unix_ms": crate::util::unix_ms(),
                        "latency_us": relay.latency_iv.summary(),
                        "processing_us": relay.proc_latency_iv.summary(),
                        "rx": relay.counters.rx_dgrams,
                        "tx": relay.counters.tx_dgrams,
                    });
                    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(p) {
                        use std::io::Write;
                        let _ = writeln!(f, "{}", line);
                    }
                    relay.latency_iv = crate::stats::Hist::new();
                    relay.proc_latency_iv = crate::stats::Hist::new();
                }
            }
        }
    }
    let snap = relay.snapshot();
    if let Some(p) = opts.stats_json.as_ref() {
        write_stats(p, &snap);
    }
    if recv_errors > 0 && opts.relay.log {
        eprintln!("[relay] receive errors: {}", recv_errors);
    }
    snap
}

#[cfg(test)]
mod tests {
    use super::*;

    /// WSAECONNRESET (and other transient receive errors) between queued
    /// datagrams must not stop the drain or lose datagrams: a scripted
    /// receive sequence, so this runs on every platform.
    #[test]
    fn connection_reset_does_not_stop_the_drain() {
        let src: SocketAddr = "10.0.0.2:5000".parse().unwrap();
        let mut script: Vec<io::Result<(usize, SocketAddr)>> = vec![
            Ok((3, src)),
            Err(io::Error::from(io::ErrorKind::ConnectionReset)),
            Err(io::Error::from(io::ErrorKind::ConnectionRefused)),
            Ok((4, src)),
            Err(io::Error::from(io::ErrorKind::WouldBlock)),
            Ok((5, src)),
        ];
        script.reverse();
        let mut buf = [0u8; 16];
        let mut got: Vec<usize> = Vec::new();
        let (n, errs) = drain_datagrams(|_b| script.pop().unwrap(), &mut buf, 256, &mut |d: &[u8], _| got.push(d.len()));
        assert_eq!((n, errs), (2, 2));
        assert_eq!(got, vec![3, 4]);
        // the blocking first receive: a reset counts, the loop carries on
        let mut one: Vec<io::Result<(usize, SocketAddr)>> = vec![Err(io::Error::from(io::ErrorKind::ConnectionReset))];
        assert_eq!(drain_datagrams(|_b| one.pop().unwrap(), &mut buf, 1, &mut |_: &[u8], _| {}), (0, 1));
        assert_eq!(classify_recv_error(&io::Error::from(io::ErrorKind::TimedOut)), RecvErrorKind::Empty);
    }

    /// Real WSAECONNRESET on Windows: send to a closed local port, then a
    /// real datagram; the drain must report the reset and still deliver the
    /// datagram. (Compiled and run only on Windows; macOS and Linux do not
    /// report ICMP errors on unconnected UDP sockets.)
    #[cfg(windows)]
    #[test]
    fn windows_wsaeconnreset_is_skipped() {
        let a = UdpSocket::bind("127.0.0.1:0").unwrap();
        let closed = {
            let b = UdpSocket::bind("127.0.0.1:0").unwrap();
            b.local_addr().unwrap()
        };
        a.send_to(b"x", closed).unwrap();
        std::thread::sleep(Duration::from_millis(50));
        let c = UdpSocket::bind("127.0.0.1:0").unwrap();
        c.send_to(b"hello", a.local_addr().unwrap()).unwrap();
        std::thread::sleep(Duration::from_millis(50));
        a.set_nonblocking(true).unwrap();
        let mut buf = [0u8; 64];
        let mut got = 0;
        let (_, _errs) = drain_datagrams(|b| a.recv_from(b), &mut buf, 16, &mut |d: &[u8], _| {
            assert_eq!(d, b"hello");
            got += 1;
        });
        assert_eq!(got, 1);
    }
}
