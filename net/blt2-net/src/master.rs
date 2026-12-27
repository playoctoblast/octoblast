//! 3.7 X-MASTER: the master server (the server list) and a dedicated server's opt-in listing.
//!
//! The plan (1 Dec 2026): other servers send it their addresses, a client that connects gets them all and chooses by ping; being listed
//! is optional and needs a parameter, because not everybody who runs a server wants to be listed.
//!
//! * **Master** = the same program, `blt2-server --mode master` ([`run_master`]): no relay, no rooms; a B2L/3 lobby channel (its own
//!   `--lobby-key`, like any server) that takes two requests: [`MasterRequest::ListRegister`] (a dedicated server asks to be listed)
//!   and [`MasterRequest::ServerList`] (an app reads the list).
//! * **Listing is opt-in:** a dedicated server registers only when started with `--list-on HOST[:PORT]` ([`ListOn`], default: not
//!   listed). It registers at start and every [`HEARTBEAT`]; an entry the master could not verify for [`ENTRY_TTL`] is dropped.
//! * **Verification** (nobody lists someone else's address, nor a fake one): the register names the server's lobby port, its lobby
//!   public key and a per-run random `proof`. Before answering, the master opens a B2L/3 session to that address WITH that key (only
//!   the holder of the key's private half completes the handshake) and asks [`ListVerify`] `{proof, nonce}`; the server answers only
//!   a proof it sent itself ([`ListOn::verify`]) with [`ListInfo`] (name, version, protocol, players, rooms, password flag), so the
//!   listed facts come from the server over the authenticated channel, never from the register. The listed host is the register's
//!   source address; another host (`--list-host`, e.g. a master on the same machine or LAN) is taken only from a loopback / private
//!   source. Without `--master-private on` (local tests) the master lists public addresses only.
//! * **Limits:** per source address (/64 for IPv6) registers [`REG_BURST`] then one per [`REG_EVERY_S`] s, lists [`LIST_BURST`]
//!   then [`LIST_PER_S`] per s (loopback exempt unless `--rate-limit-loopback`); at most [`PER_HOST_MAX`] ports per host and
//!   `--master-max` entries (500); a heartbeat within [`PROBE_SPACING`] of the last verified probe answers without a new probe;
//!   at most [`PROBES_MAX`] probes at once; a list page holds at most [`PAGE_MAX`] servers.
//!
//! Wire (inside B2L/3, one request per connection as every lobby request; errors in the lobby's `{"Error":{"message","code"}}`):
//! ```text
//! server -> master  {"ListRegister":{"port":26700,"key":"<64 hex>","proof":"<32 hex>"[,"host":"IP"]}}
//!                   <- {"ListAccepted":{"ttl":180}} | Error LIST_LIMIT | LIST_BAD | LIST_FULL | LIST_BUSY | LIST_UNVERIFIED
//! master -> server  {"ListVerify":{"proof":"<32 hex>","nonce":"<32 hex>"}}
//!                   <- {"ListInfo":{"nonce":..,"name":..,"version":..,"proto":2,"players":3,"rooms":1,"password":false}}
//! app -> master     {"ServerList":{"page":0}}
//!                   <- {"Servers":{"servers":[{"host":..,"port":..,"key":..,"name":..,"version":..,"proto":..,"players":..,
//!                       "rooms":..,"password":..}],"total":N,"page":0,"pages":M}} | Error LIST_LIMIT
//! ```
//! The app measures the ping to each server itself (a TCP connect to its lobby port) and sorts by it.

use std::collections::HashMap;
use std::io::Write;
use std::net::{IpAddr, SocketAddr, TcpListener, TcpStream, ToSocketAddrs};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};

use crate::lobby_chan as lc;
use crate::util::{hex, os_random, unhex};

pub const DEFAULT_MASTER_PORT: u16 = 26701;
pub const HEARTBEAT: Duration = Duration::from_secs(60);
pub const ENTRY_TTL: Duration = Duration::from_secs(180);
pub const PROBE_SPACING: Duration = Duration::from_secs(20);
pub const PROBE_TIMEOUT: Duration = Duration::from_secs(3);
pub const PROBES_MAX: usize = 8;
pub const PER_HOST_MAX: usize = 4;
pub const ENTRIES_DEFAULT: usize = 500;
pub const ENTRIES_BOUND: usize = 5000;
pub const PAGE_MAX: usize = 50;
pub const REG_BURST: f64 = 6.0;
pub const REG_EVERY_S: f64 = 10.0;
pub const LIST_BURST: f64 = 10.0;
pub const LIST_PER_S: f64 = 1.0;
pub const NAME_MAX: usize = 32;
pub const VERSION_MAX: usize = 16;
pub const PLAYERS_MAX: u32 = 8 * 64;
pub const ROOMS_MAX: u32 = 1000;
const CONNS_MAX: usize = 64;
const CONNS_PER_IP: usize = 8;
const READ_DEADLINE: Duration = Duration::from_secs(4);
const RATE_SLOTS: usize = 4096;

pub const ERR_LIMIT: &str = "Cok fazla istek; biraz sonra tekrar dene.";
pub const ERR_BAD: &str = "Gecersiz liste istegi.";
pub const ERR_FULL: &str = "Sunucu listesi dolu.";
pub const ERR_BUSY: &str = "Sunucu mesgul; biraz sonra tekrar dene.";
pub const ERR_UNVERIFIED: &str = "Sunucu dogrulanamadi.";
pub const ERR_NOT_MASTER: &str = "Burasi bir sunucu listesi; oda yok.";
pub const CODE_LIMIT: &str = "LIST_LIMIT";
pub const CODE_BAD: &str = "LIST_BAD";
pub const CODE_FULL: &str = "LIST_FULL";
pub const CODE_BUSY: &str = "LIST_BUSY";
pub const CODE_UNVERIFIED: &str = "LIST_UNVERIFIED";
pub const CODE_NOT_MASTER: &str = "NOT_A_SERVER";

/// The requests a master takes.
#[derive(Deserialize, Serialize, Debug, Clone, PartialEq, Eq)]
pub enum MasterRequest {
    ListRegister {
        port: u16,
        key: String,
        proof: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        host: Option<String>,
    },
    ServerList {
        #[serde(default)]
        page: u32,
    },
}

/// The master's probe to a listed server (served by a dedicated server with `--list-on`, before any password).
#[derive(Deserialize, Serialize, Debug, Clone, PartialEq, Eq)]
pub struct ListVerify {
    pub proof: String,
    pub nonce: String,
}

#[derive(Deserialize, Debug, Clone, PartialEq, Eq)]
pub enum ListVerifyReq {
    ListVerify(ListVerify),
}

/// A listed server's own facts (its answer to [`ListVerify`]).
#[derive(Deserialize, Serialize, Debug, Clone, PartialEq, Eq)]
pub struct ListInfo {
    pub nonce: String,
    pub name: String,
    pub version: String,
    pub proto: u32,
    pub players: u32,
    pub rooms: u32,
    pub password: bool,
}

/// One server of the list.
#[derive(Deserialize, Serialize, Debug, Clone, PartialEq, Eq)]
pub struct ServerEntryWire {
    pub host: String,
    pub port: u16,
    pub key: String,
    pub name: String,
    pub version: String,
    pub proto: u32,
    pub players: u32,
    pub rooms: u32,
    pub password: bool,
}

#[derive(Deserialize, Serialize, Debug, Clone, PartialEq, Eq)]
pub enum MasterResponse {
    ListAccepted { ttl: u32 },
    Servers { servers: Vec<ServerEntryWire>, total: u32, page: u32, pages: u32 },
}

/// An Error line in the lobby's shape (`message`, then `code`).
pub fn error_json(message: &str, code: &str) -> String {
    crate::srv_password::locked_json(message, code)
}

fn resp_json(r: &MasterResponse) -> String {
    serde_json::to_string(r).unwrap_or_default()
}

/// A version text within bounds: 1..=16 of `0-9 A-Z a-z . - +`; anything else is "?".
pub fn clean_version(v: &str) -> String {
    let ok = !v.is_empty() && v.len() <= VERSION_MAX && v.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'.' || b == b'-' || b == b'+');
    if ok { v.to_string() } else { "?".to_string() }
}

/// Is this an address a public list may carry?
pub fn is_public(ip: IpAddr) -> bool {
    match ip.to_canonical() {
        IpAddr::V4(v) => !(v.is_loopback() || v.is_private() || v.is_link_local() || v.is_unspecified() || v.is_broadcast() || v.is_multicast()
            || v.is_documentation() || (v.octets()[0] == 100 && (v.octets()[1] & 0xc0) == 64) || v.octets()[0] == 0),
        IpAddr::V6(v) => {
            let s = v.segments();
            !(v.is_loopback() || v.is_unspecified() || v.is_multicast() || (s[0] & 0xfe00) == 0xfc00 || (s[0] & 0xffc0) == 0xfe80 || s[0] == 0x2001 && s[1] == 0xdb8)
        }
    }
}

fn is_local_source(ip: IpAddr) -> bool {
    !is_public(ip)
}

// ------------------------------------------------------------------ the dedicated server's side

/// `--list-on HOST[:PORT] --list-name TEXT [--list-key HEX] [--list-host IP]`: the server registers with that master.
#[derive(Clone)]
pub struct ListOn {
    pub master: String,
    pub master_key: Option<[u8; 32]>,
    pub name: String,
    pub host: Option<IpAddr>,
    proof: [u8; 16],
}

impl std::fmt::Debug for ListOn {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "ListOn({}, {:?})", self.master, self.name) // never the proof
    }
}

impl ListOn {
    pub fn new(master: &str, name: &str, master_key: Option<[u8; 32]>, host: Option<IpAddr>) -> Self {
        let mut proof = [0u8; 16];
        os_random(&mut proof);
        ListOn { master: master.to_string(), master_key, name: name.to_string(), host, proof }
    }

    pub fn proof_hex(&self) -> String {
        hex(&self.proof)
    }

    /// The master's probe: the facts, when the proof is this run's own (else None: an unknown request for the asker).
    pub fn verify(&self, v: &ListVerify, facts: impl FnOnce() -> (u32, u32, bool)) -> Option<ListInfo> {
        let given = unhex(&v.proof)?;
        if !crate::srv_password::ct_eq(&given, &self.proof) {
            return None;
        }
        let nonce = unhex(&v.nonce).filter(|n| n.len() == 16)?;
        let (players, rooms, password) = facts();
        Some(ListInfo {
            nonce: hex(&nonce),
            name: self.name.clone(),
            version: clean_version(env!("CARGO_PKG_VERSION")),
            proto: crate::proto::lobby::NET_PROTO,
            players: players.min(PLAYERS_MAX),
            rooms: rooms.min(ROOMS_MAX),
            password,
        })
    }

    /// The register line for a server whose lobby listens on `port` with public key `key`.
    pub fn register_json(&self, port: u16, key: &[u8; 32]) -> String {
        serde_json::to_string(&MasterRequest::ListRegister { port, key: hex(key), proof: self.proof_hex(), host: self.host.map(|h| h.to_string()) })
            .unwrap_or_default()
    }
}

/// `--list-on`, `--list-name`, `--list-key`, `--list-host` (dedicated only; exit 2 on a bad value).
pub fn list_flags(args: &crate::util::Args, dedicated: bool) -> Option<ListOn> {
    let master = args.get("--list-on");
    let name = args.get("--list-name");
    let key = args.get("--list-key");
    let host = args.get("--list-host");
    let Some(master) = master.filter(|m| !m.trim().is_empty()) else {
        if name.is_some() || key.is_some() || host.is_some() {
            eprintln!("[blt2-server] --list-name / --list-key / --list-host need --list-on");
            std::process::exit(2);
        }
        return None;
    };
    if !dedicated {
        eprintln!("[blt2-server] --list-on needs --mode dedicated");
        std::process::exit(2);
    }
    let name = crate::stats_store::clean(name.as_deref().unwrap_or(""), NAME_MAX);
    if name.trim().is_empty() {
        eprintln!("[blt2-server] --list-on needs --list-name TEXT (1..{} characters)", NAME_MAX);
        std::process::exit(2);
    }
    let master_key = match key {
        None => None,
        Some(k) => match unhex(k.trim()).and_then(|v| <[u8; 32]>::try_from(v).ok()) {
            Some(k) => Some(k),
            None => {
                eprintln!("[blt2-server] --list-key: 64 hex digits");
                std::process::exit(2);
            }
        },
    };
    let host = match host {
        None => None,
        Some(h) => match h.trim().parse::<IpAddr>() {
            Ok(ip) => Some(ip),
            Err(_) => {
                eprintln!("[blt2-server] --list-host: an IP address");
                std::process::exit(2);
            }
        },
    };
    let m = master.trim();
    // HOST, HOST:PORT, IPv4[:PORT], [IPv6]:PORT; a bare IPv6 address or a name without a port gets the default master port
    let has_port = m.parse::<SocketAddr>().is_ok() || (m.matches(':').count() == 1 && m.rsplit_once(':').is_some_and(|(_, p)| p.parse::<u16>().is_ok()));
    let m = if has_port {
        m.to_string()
    } else if m.parse::<std::net::Ipv6Addr>().is_ok() {
        format!("[{}]:{}", m, DEFAULT_MASTER_PORT)
    } else {
        format!("{}:{}", m, DEFAULT_MASTER_PORT)
    };
    Some(ListOn::new(&m, &name, master_key, host))
}

/// One register: Ok(ttl) or the master's / the channel's refusal text.
pub fn register_once(lo: &ListOn, client: &mut Option<lc::Client>, port: u16, key: &[u8; 32]) -> Result<u32, String> {
    let addr = lo.master.to_socket_addrs().map_err(|e| format!("{}: {}", lo.master, e))?.next().ok_or_else(|| format!("{}: no address", lo.master))?;
    if client.is_none() {
        let pk = match lo.master_key {
            Some(k) => k,
            None => *lc::fetch_keys(addr, Duration::from_secs(5)).map_err(|e| format!("master key: {:?}", e))?.first().ok_or("master key: none")?,
        };
        let mut c = lc::Client::new(pk);
        c.timeout = PROBE_TIMEOUT + Duration::from_secs(4);
        *client = Some(c);
    }
    let c = client.as_mut().unwrap();
    match c.request(addr, &lo.register_json(port, key)) {
        Ok(text) => match serde_json::from_str::<MasterResponse>(&text) {
            Ok(MasterResponse::ListAccepted { ttl }) => Ok(ttl),
            _ => Err(text),
        },
        Err(e) => {
            if lo.master_key.is_none() && matches!(e, lc::ChanError::Auth | lc::ChanError::Refused(lc::E_UNKNOWN_KEY)) {
                *client = None; // a per-run master key changed: fetch it again next time
            }
            Err(format!("{:?}", e))
        }
    }
}

/// The listing thread of a dedicated server: registers at once and every [`HEARTBEAT`]; logs only changes.
pub fn spawn_lister(lo: ListOn, port: u16, key: [u8; 32], stop: Arc<AtomicBool>) {
    let _ = std::thread::Builder::new().name("blt2-list".into()).spawn(move || {
        let mut client: Option<lc::Client> = None;
        let mut last_ok: Option<bool> = None;
        // the lobby is up a moment after the relay; the first register waits for it
        std::thread::sleep(Duration::from_millis(500));
        while !stop.load(Ordering::SeqCst) {
            let r = register_once(&lo, &mut client, port, &key);
            let ok = r.is_ok();
            if last_ok != Some(ok) {
                match &r {
                    Ok(ttl) => eprintln!("[blt2-server] list: listed at {} (ttl {} s)", lo.master, ttl),
                    Err(e) => eprintln!("[blt2-server] list: not listed at {}: {}", lo.master, e),
                }
                last_ok = Some(ok);
            }
            let end = Instant::now() + if ok { HEARTBEAT } else { HEARTBEAT / 2 };
            while Instant::now() < end && !stop.load(Ordering::SeqCst) {
                std::thread::sleep(Duration::from_millis(250));
            }
        }
    });
}

/// A dedicated server's requests before its lobby (`lobby::process_request`): the master's [`ListVerify`] (only with `--list-on`
/// and this run's proof; before any password: the list says whether the server has one) and, on a password server, PwChallenge /
/// PwProve and the lock of every other request of a session that has not proved the password. None: the lobby answers.
/// `facts`: (players, rooms) now.
pub fn pre_request(
    text: &str,
    list_on: Option<&ListOn>,
    pw: Option<&crate::srv_password::PwGate>,
    sid: &[u8; 16],
    peer: IpAddr,
    facts: impl FnOnce() -> (u32, u32),
) -> Option<String> {
    use crate::srv_password as sp;
    let t = text.trim();
    if let Some(lo) = list_on {
        if let Ok(ListVerifyReq::ListVerify(v)) = serde_json::from_str::<ListVerifyReq>(t) {
            let info = lo.verify(&v, || {
                let (p, r) = facts();
                (p, r, pw.is_some())
            })?; // another proof: the lobby answers it as an unknown request
            return Some(serde_json::json!({ "ListInfo": info }).to_string());
        }
    }
    let g = pw?;
    if let Ok(r) = serde_json::from_str::<sp::PwRequest>(t) {
        return Some(g.answer(&r, sid, peer).json());
    }
    if g.open(sid) {
        None
    } else {
        Some(sp::locked_json(sp::ERR_LOCKED, sp::CODE_LOCKED))
    }
}

// ------------------------------------------------------------------ the master

#[derive(Clone, Debug)]
pub struct MasterConfig {
    pub max_entries: usize,
    pub allow_private: bool,
    pub rate_loopback: bool,
    pub ttl: Duration,
    pub probe_spacing: Duration,
    pub probe_timeout: Duration,
}

impl Default for MasterConfig {
    fn default() -> Self {
        MasterConfig {
            max_entries: ENTRIES_DEFAULT,
            allow_private: false,
            rate_loopback: false,
            ttl: ENTRY_TTL,
            probe_spacing: PROBE_SPACING,
            probe_timeout: PROBE_TIMEOUT,
        }
    }
}

#[derive(Clone, Debug)]
struct Entry {
    key: [u8; 32],
    info: ListInfo,
    expires: Instant,
}

/// Token buckets per source (exact per address, at most RATE_SLOTS sources).
struct Buckets {
    m: HashMap<IpAddr, (f64, u64)>,
    burst: f64,
    per_s: f64,
}

impl Buckets {
    fn new(burst: f64, per_s: f64) -> Self {
        Buckets { m: HashMap::new(), burst, per_s }
    }
    fn take(&mut self, now: u64, ip: IpAddr) -> bool {
        if self.m.len() >= RATE_SLOTS && !self.m.contains_key(&ip) {
            if let Some(old) = self.m.iter().min_by_key(|(_, (_, l))| *l).map(|(k, _)| *k) {
                self.m.remove(&old);
            }
        }
        let b = self.m.entry(ip).or_insert((0.0, 0));
        crate::util::bucket_take(b, now, self.burst, self.per_s)
    }
}

pub struct Master {
    pub cfg: MasterConfig,
    entries: Mutex<HashMap<(IpAddr, u16), Entry>>,
    last_probe: Mutex<HashMap<(IpAddr, u16), Instant>>,
    probing: AtomicUsize,
    reg_rate: Mutex<Buckets>,
    list_rate: Mutex<Buckets>,
    clock: crate::util::Clock,
}

impl Master {
    pub fn new(cfg: MasterConfig) -> Arc<Self> {
        Arc::new(Master {
            cfg,
            entries: Mutex::new(HashMap::new()),
            last_probe: Mutex::new(HashMap::new()),
            probing: AtomicUsize::new(0),
            reg_rate: Mutex::new(Buckets::new(REG_BURST, 1.0 / REG_EVERY_S)),
            list_rate: Mutex::new(Buckets::new(LIST_BURST, LIST_PER_S)),
            clock: crate::util::Clock::new(),
        })
    }

    fn limited(&self, which: &Mutex<Buckets>, peer: IpAddr) -> bool {
        if peer.is_loopback() && !self.cfg.rate_loopback {
            return false;
        }
        !which.lock().unwrap_or_else(|e| e.into_inner()).take(self.clock.now_us(), crate::util::limit_key(peer))
    }

    fn sweep(&self, now: Instant) {
        self.entries.lock().unwrap_or_else(|e| e.into_inner()).retain(|_, e| e.expires > now);
        self.last_probe.lock().unwrap_or_else(|e| e.into_inner()).retain(|_, t| now.duration_since(*t) < self.cfg.ttl);
    }

    /// The listed servers now (tests, the status line).
    pub fn listed(&self) -> usize {
        self.sweep(Instant::now());
        self.entries.lock().unwrap_or_else(|e| e.into_inner()).len()
    }

    /// Tests: an entry as a verified register would leave it (paging, caps).
    #[doc(hidden)]
    pub fn insert_for_tests(&self, host: IpAddr, port: u16, key: [u8; 32], info: ListInfo) {
        self.entries.lock().unwrap_or_else(|e| e.into_inner()).insert((host, port), Entry { key, info, expires: Instant::now() + self.cfg.ttl });
    }

    /// One request text from `peer` -> the answer text (no newline) and whether it was garbage (a strike).
    pub fn answer(&self, text: &str, peer: IpAddr) -> (String, bool) {
        let peer = peer.to_canonical();
        match serde_json::from_str::<MasterRequest>(text.trim()) {
            Ok(MasterRequest::ServerList { page }) => {
                if self.limited(&self.list_rate, peer) {
                    return (error_json(ERR_LIMIT, CODE_LIMIT), false);
                }
                (resp_json(&self.page(page)), false)
            }
            Ok(MasterRequest::ListRegister { port, key, proof, host }) => {
                if self.limited(&self.reg_rate, peer) {
                    return (error_json(ERR_LIMIT, CODE_LIMIT), false);
                }
                (self.register(peer, port, &key, &proof, host.as_deref()), false)
            }
            // a lobby request sent to a master (an app given the master's address as a server): told so, no strike; garbage: a strike
            Err(_) => (error_json(ERR_NOT_MASTER, CODE_NOT_MASTER), serde_json::from_str::<serde_json::Value>(text.trim()).is_err()),
        }
    }

    /// One page of the list (servers by players, then name, then address).
    pub fn page(&self, page: u32) -> MasterResponse {
        let now = Instant::now();
        self.sweep(now);
        let m = self.entries.lock().unwrap_or_else(|e| e.into_inner());
        let mut all: Vec<ServerEntryWire> = m
            .iter()
            .map(|((h, p), e)| ServerEntryWire {
                host: h.to_string(),
                port: *p,
                key: hex(&e.key),
                name: e.info.name.clone(),
                version: e.info.version.clone(),
                proto: e.info.proto,
                players: e.info.players,
                rooms: e.info.rooms,
                password: e.info.password,
            })
            .collect();
        drop(m);
        all.sort_by(|a, b| b.players.cmp(&a.players).then_with(|| a.name.cmp(&b.name)).then_with(|| a.host.cmp(&b.host)).then(a.port.cmp(&b.port)));
        let total = all.len();
        let pages = total.div_ceil(PAGE_MAX).max(1);
        let page = (page as usize).min(pages - 1);
        let servers: Vec<ServerEntryWire> = all.into_iter().skip(page * PAGE_MAX).take(PAGE_MAX).collect();
        MasterResponse::Servers { servers, total: total as u32, page: page as u32, pages: pages as u32 }
    }

    fn register(&self, peer: IpAddr, port: u16, key: &str, proof: &str, host: Option<&str>) -> String {
        let key: Option<[u8; 32]> = unhex(key).and_then(|v| v.try_into().ok());
        let proof_ok = unhex(proof).is_some_and(|v| v.len() == 16);
        let (Some(key), true, true) = (key, proof_ok, port != 0) else {
            return error_json(ERR_BAD, CODE_BAD);
        };
        let host = match host {
            None => peer,
            Some(h) => match h.parse::<IpAddr>() {
                // another host than the register's source only from the master's own machine or LAN (a master next to the server)
                Ok(ip) if ip.to_canonical() == peer || is_local_source(peer) => ip.to_canonical(),
                _ => return error_json(ERR_BAD, CODE_BAD),
            },
        };
        if !self.cfg.allow_private && !is_public(host) {
            return error_json(ERR_BAD, CODE_BAD);
        }
        let now = Instant::now();
        self.sweep(now);
        let id = (host, port);
        {
            let m = self.entries.lock().unwrap_or_else(|e| e.into_inner());
            let same_host = m.keys().filter(|(h, p)| *h == host && *p != port).count();
            if !m.contains_key(&id) && (same_host >= PER_HOST_MAX || m.len() >= self.cfg.max_entries) {
                return error_json(ERR_FULL, CODE_FULL);
            }
            // a heartbeat inside the probe spacing after a verified probe: the entry stands (same key), no new probe. The spacing
            // follows verified probes only, so a forged register for someone's address cannot hold the real server's register back
            let recent = self.last_probe.lock().unwrap_or_else(|e| e.into_inner()).get(&id).is_some_and(|t| now.duration_since(*t) < self.cfg.probe_spacing);
            if recent && m.get(&id).is_some_and(|e| e.key == key) {
                return resp_json(&MasterResponse::ListAccepted { ttl: self.cfg.ttl.as_secs() as u32 });
            }
        }
        if self.probing.fetch_add(1, Ordering::SeqCst) >= PROBES_MAX {
            self.probing.fetch_sub(1, Ordering::SeqCst);
            return error_json(ERR_BUSY, CODE_BUSY);
        }
        let r = probe(SocketAddr::new(host, port), &key, proof, self.cfg.probe_timeout);
        self.probing.fetch_sub(1, Ordering::SeqCst);
        match r {
            Some(info) => {
                let mut m = self.entries.lock().unwrap_or_else(|e| e.into_inner());
                if !m.contains_key(&id) && m.len() >= self.cfg.max_entries {
                    return error_json(ERR_FULL, CODE_FULL);
                }
                m.insert(id, Entry { key, info, expires: Instant::now() + self.cfg.ttl });
                self.last_probe.lock().unwrap_or_else(|e| e.into_inner()).insert(id, now);
                resp_json(&MasterResponse::ListAccepted { ttl: self.cfg.ttl.as_secs() as u32 })
            }
            None => error_json(ERR_UNVERIFIED, CODE_UNVERIFIED),
        }
    }
}

/// The master's probe: a B2L/3 session to `addr` with `key`, ListVerify, a checked ListInfo.
pub fn probe(addr: SocketAddr, key: &[u8; 32], proof: &str, timeout: Duration) -> Option<ListInfo> {
    let mut nonce = [0u8; 16];
    os_random(&mut nonce);
    let mut c = lc::Client::new(*key);
    c.timeout = timeout;
    let req = serde_json::json!({"ListVerify": {"proof": proof, "nonce": hex(&nonce)}}).to_string();
    let text = c.request(addr, &req).ok()?;
    #[derive(Deserialize)]
    enum Ans {
        ListInfo(ListInfo),
    }
    let Ans::ListInfo(mut info) = serde_json::from_str::<Ans>(&text).ok()?;
    if info.nonce != hex(&nonce) {
        return None;
    }
    info.name = crate::stats_store::clean(&info.name, NAME_MAX);
    if info.name.trim().is_empty() {
        return None;
    }
    info.version = clean_version(&info.version);
    info.players = info.players.min(PLAYERS_MAX);
    info.rooms = info.rooms.min(ROOMS_MAX);
    Some(info)
}

fn handle_conn(mut stream: TcpStream, master: &Master, chan: &lc::ServerChan, clock: &crate::util::Clock, strikes: &Mutex<crate::util::StrikeTable>) {
    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
    let _ = stream.set_nodelay(true);
    let peer = stream.peer_addr().map(|a| a.ip().to_canonical()).unwrap_or(IpAddr::from([127, 0, 0, 1]));
    let end = Instant::now() + READ_DEADLINE;
    let strike = |yes: bool| {
        if yes && !peer.is_loopback() {
            if let Ok(mut t) = strikes.lock() {
                t.strike(clock.now_us(), crate::util::limit_key(peer));
            }
        }
    };
    let mut st = lc::ConnState::default();
    loop {
        let (kind, body) = match lc::read_frame(&mut stream, end) {
            Ok(f) => f,
            Err(lc::ChanError::OldServer(_)) | Err(lc::ChanError::BadFrame) => {
                strike(true);
                return;
            }
            Err(_) => return,
        };
        match chan.on_frame(&mut st, kind, &body, crate::util::limit_key(peer), clock.now_us()) {
            lc::FrameOut::Reply(f) => {
                let _ = stream.write_all(&f);
            }
            lc::FrameOut::Request { sid, ctr, s2c, plain } => {
                let text = String::from_utf8_lossy(&plain);
                let (resp, garbage) = master.answer(&text, peer);
                strike(garbage);
                let f = lc::seal_response(&sid, ctr, &s2c, resp.as_bytes()).unwrap_or_else(|| lc::err_frame(lc::E_TOO_LARGE));
                let _ = stream.write_all(&f);
                return;
            }
            lc::FrameOut::Refuse { code, strike: s } => {
                let _ = stream.write_all(&lc::err_frame(code));
                strike(s);
                return;
            }
        }
    }
}

/// The master's accept loop (a thread per connection, capped globally and per source; banned sources closed at once).
pub fn serve_master(listener: TcpListener, master: Arc<Master>, chan: Arc<lc::ServerChan>) {
    let clock = crate::util::Clock::new();
    let strikes = Arc::new(Mutex::new(crate::util::StrikeTable::new(RATE_SLOTS, 20, 60_000_000, 60_000_000)));
    let global = Arc::new(AtomicUsize::new(0));
    let per_ip: Arc<Mutex<HashMap<IpAddr, usize>>> = Arc::new(Mutex::new(HashMap::new()));
    for stream in listener.incoming().flatten() {
        let Ok(a) = stream.peer_addr() else { continue };
        let key = crate::util::limit_key(a.ip().to_canonical());
        if strikes.lock().map_or(false, |t| t.banned(clock.now_us(), key)) {
            continue;
        }
        if global.load(Ordering::SeqCst) >= CONNS_MAX {
            continue;
        }
        {
            let mut m = per_ip.lock().unwrap_or_else(|e| e.into_inner());
            let c = m.entry(key).or_insert(0);
            if *c >= CONNS_PER_IP {
                continue;
            }
            *c += 1;
        }
        global.fetch_add(1, Ordering::SeqCst);
        let (m, ch, g, pi, sk, ck) = (master.clone(), chan.clone(), global.clone(), per_ip.clone(), strikes.clone(), clock);
        let _ = std::thread::Builder::new().name("blt2-master-conn".into()).spawn(move || {
            handle_conn(stream, &m, &ch, &ck, &sk);
            g.fetch_sub(1, Ordering::SeqCst);
            let mut t = pi.lock().unwrap_or_else(|e| e.into_inner());
            if let Some(c) = t.get_mut(&key) {
                *c = c.saturating_sub(1);
                if *c == 0 {
                    t.remove(&key);
                }
            }
        });
    }
}

/// `blt2-server --mode master [--bind IP] [--port N (26701)] [--lobby-key FILE]... [--master-max N (500)] [--master-private on|off]
/// [--rate-limit-loopback] [--run-secs S] [--pidfile PATH]`: returns the process exit code.
pub fn run_master(args: &crate::util::Args, term: &'static AtomicBool) -> i32 {
    let bind_ip = args.get("--bind").unwrap_or_else(|| "0.0.0.0".into());
    let port: u16 = args.parse("--port", DEFAULT_MASTER_PORT);
    let mut cfg = MasterConfig { max_entries: args.parse("--master-max", ENTRIES_DEFAULT).clamp(1, ENTRIES_BOUND), ..Default::default() };
    cfg.allow_private = match args.get("--master-private").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(_) => return 2,
    };
    cfg.rate_loopback = args.has("--rate-limit-loopback");
    let run_secs: u64 = args.parse("--run-secs", 0);
    let pidfile = args.get("--pidfile");
    let files = args.get_all("--lobby-key");
    let keys = if files.is_empty() {
        lc::ServerKeys::random()
    } else {
        if files.len() > lc::MAX_SERVER_KEYS {
            eprintln!("[blt2-server] --lobby-key: at most {} files", lc::MAX_SERVER_KEYS);
            return 2;
        }
        let mut s = Vec::new();
        for f in &files {
            match lc::read_key_file(f) {
                Ok(k) => s.push(k),
                Err(e) => {
                    eprintln!("[blt2-server] --lobby-key {}", e);
                    return 1;
                }
            }
        }
        lc::ServerKeys::from_secrets(&s)
    };
    let rest: Vec<String> = args.unused();
    if !rest.is_empty() {
        eprintln!("[blt2-server] --mode master: unknown arguments {:?}", rest);
        return 2;
    }
    let bind: SocketAddr = match format!("{}:{}", bind_ip, port).parse() {
        Ok(b) => b,
        Err(_) => return 2,
    };
    let listener = match TcpListener::bind(bind) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("[blt2-server] TCP {} acilamadi: {}", bind, e);
            return 1;
        }
    };
    let fps = keys.publics().iter().map(lc::fingerprint).collect::<Vec<_>>().join(",");
    let chan = Arc::new(lc::ServerChan::new(keys, lc::ChanLimits::default()));
    let master = Master::new(cfg.clone());
    println!(
        "[blt2-server] mode=master list=tcp {} lobby_key={} ({}) max={} private={} ttl={}s",
        bind,
        fps,
        if files.is_empty() { "per-run" } else { "file" },
        cfg.max_entries,
        if cfg.allow_private { "on" } else { "off" },
        cfg.ttl.as_secs()
    );
    if let Some(pf) = pidfile.as_ref() {
        let _ = std::fs::write(pf, format!("{}\n", std::process::id()));
    }
    let m2 = master.clone();
    let _ = std::thread::Builder::new().name("blt2-master".into()).spawn(move || serve_master(listener, m2, chan));
    let start = Instant::now();
    let mut last = usize::MAX;
    while !term.load(Ordering::SeqCst) && (run_secs == 0 || start.elapsed() < Duration::from_secs(run_secs)) {
        std::thread::sleep(Duration::from_millis(200));
        let n = master.listed();
        if n != last {
            println!("[blt2-server] master: {} server(s) listed", n);
            last = n;
        }
    }
    if let Some(pf) = pidfile.as_ref() {
        let _ = std::fs::remove_file(pf);
    }
    println!("[blt2-server] master: shutdown");
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn public_addresses() {
        for a in ["127.0.0.1", "10.1.2.3", "192.168.1.5", "172.16.0.1", "169.254.1.1", "100.64.0.1", "0.0.0.0", "::1", "fd00::1", "fe80::1", "203.0.113.5", "2001:db8::1"] {
            assert!(!is_public(a.parse().unwrap()), "{}", a);
        }
        for a in ["8.8.8.8", "46.1.2.3", "2a01:4f8::1", "::ffff:8.8.4.4"] {
            assert!(is_public(a.parse().unwrap()), "{}", a);
        }
    }

    #[test]
    fn versions() {
        assert_eq!(clean_version("3.7.0"), "3.7.0");
        assert_eq!(clean_version(""), "?");
        assert_eq!(clean_version("3.7 beta"), "?");
        assert_eq!(clean_version(&"9".repeat(17)), "?");
    }

    #[test]
    fn verify_only_the_own_proof() {
        let lo = ListOn::new("127.0.0.1:1", "Sunucu", None, None);
        let nonce = "ab".repeat(16);
        assert!(lo.verify(&ListVerify { proof: "00".repeat(16), nonce: nonce.clone() }, || (1, 1, false)).is_none());
        let i = lo.verify(&ListVerify { proof: lo.proof_hex(), nonce: nonce.clone() }, || (3, 2, true)).unwrap();
        assert_eq!((i.nonce.as_str(), i.players, i.rooms, i.password, i.name.as_str()), (nonce.as_str(), 3, 2, true, "Sunucu"));
        assert!(lo.verify(&ListVerify { proof: lo.proof_hex(), nonce: "00".into() }, || (0, 0, false)).is_none(), "a short nonce");
    }

    #[test]
    fn requests_parse() {
        let r: MasterRequest = serde_json::from_str(r#"{"ServerList":{}}"#).unwrap();
        assert_eq!(r, MasterRequest::ServerList { page: 0 });
        let r: MasterRequest = serde_json::from_str(r#"{"ListRegister":{"port":26700,"key":"aa","proof":"bb"}}"#).unwrap();
        assert!(matches!(r, MasterRequest::ListRegister { port: 26700, host: None, .. }));
        assert!(serde_json::from_str::<MasterRequest>(r#"{"ListRooms":null}"#).is_err());
    }
}
