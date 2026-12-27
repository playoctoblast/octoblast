//! 3.6 H-GUNLUK-YUKLE (docs/v36/H-GUNLUK-YUKLE.md): the lobby's log upload requests (`LogBegin`, `LogPart`).
//!
//! They are answered in `lobby::process_request` before the lobby's lock is taken (a part writes a file), from the server's
//! [`crate::log_store::LogStore`] (`LobbyConfig::logs`, `blt2-server --logs on`, dedicated mode only). Without a store every log
//! request gets `LOG_OFF` (a LAN server, or the switch off); a server before 3.6 does not know the requests at all and answers
//! "Gecersiz istek." with no code. Every field is hostile input; the store bounds and cleans each one. There is no request that
//! reads a stored log back: the owner reads the files over SSH. A source that the lobby exempts from its rate limits (loopback test
//! harnesses) is exempt from the per-source and per-device upload limits too; the server-wide limit, the disk quota and every size
//! cap hold for everyone.

use std::net::IpAddr;
use std::sync::Arc;

use crate::log_store::{BeginReq, LogErr, LogStore, Meta, PartOut, MATCHES_MAX, PART_MAX};
use crate::proto::lobby::*;
use crate::replay_store::Store;

pub const ERR_LOG_OFF: &str = "Bu sunucu gunluk kabul etmiyor.";
pub const ERR_LOG_BAD: &str = "Gecersiz gunluk istegi.";
pub const ERR_LOG_TOO_BIG: &str = "Gunluk cok buyuk.";
pub const ERR_LOG_LIMIT: &str = "Bu baglantidan cok fazla gunluk gonderildi; biraz sonra tekrar dene.";
pub const ERR_LOG_FULL: &str = "Sunucunun gunluk alani dolu.";
pub const ERR_LOG_BUSY: &str = "Sunucu mesgul; biraz sonra tekrar dene.";

fn error(message: &str, code: &str) -> ServerResponseExt {
    ServerResponseExt::Error { message: message.to_string(), code: Some(code.to_string()) }
}

/// The Error answer of a refusal.
pub fn refusal(e: LogErr) -> ServerResponseExt {
    match e {
        LogErr::Bad => error(ERR_LOG_BAD, LOG_BAD),
        LogErr::TooBig => error(ERR_LOG_TOO_BIG, LOG_TOO_BIG),
        LogErr::Limit => error(ERR_LOG_LIMIT, LOG_LIMIT),
        LogErr::Full => error(ERR_LOG_FULL, LOG_FULL),
        LogErr::Busy => error(ERR_LOG_BUSY, LOG_BUSY),
    }
}

/// LogBegin or LogPart.
pub fn is_log_request(req: &ClientRequest) -> bool {
    matches!(req, ClientRequest::LogBegin { .. } | ClientRequest::LogPart { .. })
}

/// The server replays of the same time as an upload: the ids of the stored matches (newest first, at most [`MATCHES_MAX`]) in which
/// a player of the upload's name took part and whose time overlaps the log's own time span (minutes of slack on both sides). A log with
/// no span of its own names the matches of the last six hours. Read only; the replay store is asked for at most five pages.
pub fn near_replays(store: &Store, meta: &Meta, now_unix: u64) -> Vec<String> {
    let (t0, t1) = if meta.t0 == 0 || meta.t1 < meta.t0 { (now_unix.saturating_sub(6 * 3600), now_unix) } else { (meta.t0, meta.t1) };
    let name = meta.player.to_lowercase();
    let mut out = Vec::new();
    for page in 0..5u32 {
        let (items, more, _) = store.list(page);
        let mut all_older = !items.is_empty();
        for it in &items {
            let end = it.created_unix;
            let start = end.saturating_sub(it.duration_ms / 1000);
            if end + 300 >= t0 {
                all_older = false;
            }
            let overlaps = end + 300 >= t0 && start <= t1 + 300;
            let mine = name.is_empty() || it.players.iter().any(|p| p.name.to_lowercase() == name);
            if overlaps && mine {
                out.push(it.id.clone());
                if out.len() >= MATCHES_MAX {
                    return out;
                }
            }
        }
        if !more || all_older {
            break;
        }
    }
    out
}

/// The answer of a log request, or None for every other request (the lobby handles those). `peer` = the connection's address,
/// `exempt` = the lobby's own rate exemption for it.
pub fn answer(req: &ClientRequest, store: Option<&Arc<LogStore>>, replays: Option<&Arc<Store>>, peer: IpAddr, exempt: bool) -> Option<ServerResponseExt> {
    answer_at(req, store, replays, peer, exempt, crate::event_store::unix_now_ms())
}

/// [`answer`] at a given wall-clock time (tests).
pub fn answer_at(req: &ClientRequest, store: Option<&Arc<LogStore>>, replays: Option<&Arc<Store>>, peer: IpAddr, exempt: bool, now_ms: u64) -> Option<ServerResponseExt> {
    if !is_log_request(req) {
        return None;
    }
    let Some(s) = store else {
        return Some(error(ERR_LOG_OFF, LOG_OFF));
    };
    let src = if exempt { None } else { Some(crate::util::limit_key(peer)) };
    let r = match req {
        ClientRequest::LogBegin { total, sha256, raw, player, room, dev, os, build, net, t0, t1, strip, files } => {
            let b = BeginReq { total: *total, sha256, raw: *raw, player, room, dev, os, build, net, t0: *t0, t1: *t1, strip, files };
            match s.begin(&b, src, now_ms) {
                Ok(up) => ServerResponseExt::LogReady { up, part_max: PART_MAX as u32, max_bytes: s.cfg.max_one },
                Err(e) => refusal(e),
            }
        }
        ClientRequest::LogPart { up, offset, data } => {
            let near = |m: &Meta| replays.map(|r| near_replays(r, m, now_ms / 1000)).unwrap_or_default();
            match s.part(up, *offset, data, &near, now_ms) {
                Ok(PartOut::Ack(next)) => ServerResponseExt::LogAck { up: up.clone(), next },
                Ok(PartOut::Done { id, bytes }) => ServerResponseExt::LogDone { up: up.clone(), id, bytes },
                Err(e) => refusal(e),
            }
        }
        _ => return None,
    };
    Some(r)
}
