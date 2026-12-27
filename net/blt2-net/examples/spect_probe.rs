//! SEY-7 evidence tool: one synthetic spectator on a real UDP socket, driven by a ticket the LOBBY issued
//! (`Spectating.launch.ticket`), against a local `blt2-server --spectate on` (127.0.0.1 only: refuses any other host).
//!
//! ```text
//! spect_probe --server 127.0.0.1:PORT --ticket b2t1.<id>.<secret> --watch8 <16 hex> [--rom <40 hex>] [--secs N]
//!             [--session-id N] [--from-start]
//! ```
//! It binds (HELLO with the watch8 and ROM the room's members announced; netprobe's stations announce build
//! `M1PROBE\0` and a zero ROM, so `--rom` defaults to zeros), asks for the stream from its start, runs `--secs`
//! seconds and prints one JSON line: the final state, the records and sets it decoded, any protocol error. Exit 0 only
//! when it bound, received at least one set and saw no protocol error. Used by `tools/sey7/spect_lobby_e2e.py tickets`.

use std::net::{SocketAddr, UdpSocket};
use std::time::Duration;

use blt2_net::proto::crypto::Ticket;
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::util::{unhex, Args, Clock};

fn main() {
    let args = Args::from_env();
    let server: SocketAddr = args.get("--server").and_then(|s| s.parse().ok()).unwrap_or_else(|| {
        eprintln!("--server 127.0.0.1:PORT");
        std::process::exit(2)
    });
    if !server.ip().is_loopback() {
        eprintln!("spect_probe talks to 127.0.0.1 only (never a remote server)");
        std::process::exit(2)
    }
    let ticket = args.get("--ticket").and_then(|t| Ticket::parse(&t)).unwrap_or_else(|| {
        eprintln!("--ticket b2t1.<id>.<secret>");
        std::process::exit(2)
    });
    let w8 = args.get("--watch8").and_then(|h| unhex(&h)).filter(|b| b.len() == 8).unwrap_or_else(|| {
        eprintln!("--watch8 <16 hex>");
        std::process::exit(2)
    });
    let mut watch8 = [0u8; 8];
    watch8.copy_from_slice(&w8);
    let mut rom = [0u8; 20];
    if let Some(r) = args.get("--rom").and_then(|h| unhex(&h)).filter(|b| b.len() == 20) {
        rom.copy_from_slice(&r);
    }
    let secs: f64 = args.get("--secs").and_then(|s| s.parse().ok()).unwrap_or(10.0);
    let sid: u64 = args.get("--session-id").and_then(|s| s.parse().ok()).unwrap_or(0x5EC7_0000_0007);
    let sock = UdpSocket::bind("127.0.0.1:0").expect("bind");
    sock.set_read_timeout(Some(Duration::from_millis(2))).expect("timeout");
    let mut c = SpectClient::new(SpectClientConfig::new(ticket, sid, blt2_net::util::unix_ms(), watch8, rom));
    let clock = Clock::new();
    let end = (secs * 1e6) as u64;
    let mut buf = vec![0u8; 2048];
    while clock.now_us() < end {
        let now = clock.now_us();
        for d in c.poll(now) {
            let _ = sock.send_to(&d, server);
        }
        if let Ok((n, from)) = sock.recv_from(&mut buf) {
            if from == server {
                c.on_datagram(clock.now_us(), &buf[..n]);
            }
        }
        if matches!(c.state, SpectClientState::Rejected(_) | SpectClientState::Closed(_)) {
            break;
        }
    }
    let sets: usize = c.sessions.iter().map(|s| s.set_hashes.len()).sum();
    let line = serde_json::json!({
        "state": format!("{:?}", c.state),
        "welcome_role": c.welcome.as_ref().map(|w| w.role),
        "records": c.records,
        "sessions": c.sessions.len(),
        "opens": c.sessions.iter().filter(|s| s.open.is_some()).count(),
        "sets": sets,
        "errors": c.errors,
        "room_end": c.room_end,
    });
    println!("{}", line);
    let ok = matches!(c.state, SpectClientState::Established) && sets > 0 && c.errors.is_empty();
    std::process::exit(if ok { 0 } else { 1 });
}
