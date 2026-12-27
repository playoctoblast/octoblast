//! 3.7 Z-SUNUCU (row O-054; docs/v37/SPIKER_PROTOCOL.md): the lobby's commentator requests (`SpikerGet`, `SpikerWrite`).
//!
//! Answered in `lobby::process_request` before the lobby's lock is taken (a line file is read), from [`crate::spiker::Spiker`]
//! (`LobbyConfig::spiker`, `blt2-server --spiker`, dedicated mode only). Without it both requests get `SPIKER_OFF` and the
//! ReplayList has no `spiker`; nothing else of the lobby changes. No request ever waits for the program that writes the lines.

use std::net::IpAddr;
use std::sync::Arc;

use crate::proto::lobby::*;
use crate::spiker::{Got, Refused, Spiker};

// the server's ASCII copies (an app shows today's film, no message)
pub const ERR_SPIKER_OFF: &str = "Bu sunucuda spiker yok.";
pub const ERR_SPIKER_BAD: &str = "Gecersiz spiker istegi.";
pub const ERR_SPIKER_NOT_FOUND: &str = "Tekrar bulunamadi (silinmis olabilir).";
pub const ERR_SPIKER_LIMIT: &str = "Spiker siniri doldu; daha sonra tekrar dene.";
pub const ERR_SPIKER_BUSY: &str = "Sunucu mesgul; biraz sonra tekrar dene.";

fn error(message: &str, code: &str) -> ServerResponseExt {
    ServerResponseExt::Error { message: message.to_string(), code: Some(code.to_string()) }
}

/// The Error answer of a refusal.
pub fn refusal(r: Refused) -> ServerResponseExt {
    match r {
        Refused::Off => error(ERR_SPIKER_OFF, SPIKER_OFF),
        Refused::Bad => error(ERR_SPIKER_BAD, SPIKER_BAD),
        Refused::NotFound => error(ERR_SPIKER_NOT_FOUND, SPIKER_NOT_FOUND),
        Refused::Limit => error(ERR_SPIKER_LIMIT, SPIKER_LIMIT),
        Refused::Busy => error(ERR_SPIKER_BUSY, SPIKER_BUSY),
    }
}

pub fn is_spiker_request(req: &ClientRequest) -> bool {
    matches!(req, ClientRequest::SpikerGet { .. } | ClientRequest::SpikerWrite { .. })
}

/// The answer of a commentator request, or None for every other request. `peer` = the connection's address, `exempt` = the
/// lobby's own rate exemption for it (loopback harnesses skip the per-source limit only).
pub fn answer(req: &ClientRequest, sp: Option<&Arc<Spiker>>, peer: IpAddr, exempt: bool) -> Option<ServerResponseExt> {
    if !is_spiker_request(req) {
        return None;
    }
    let Some(sp) = sp else { return Some(refusal(Refused::Off)) };
    let src = if exempt { None } else { Some(crate::util::limit_key(peer)) };
    let (id, r) = match req {
        ClientRequest::SpikerGet { id } => (id, sp.get(id)),
        ClientRequest::SpikerWrite { id, v, m } => (id, sp.write(id, *v, m, src, crate::util::unix_ms())),
        _ => return None,
    };
    let state = |s: &str, wait_ms: u32| ServerResponseExt::SpikerState { id: id.clone(), state: s.to_string(), wait_ms };
    Some(match r {
        Ok(Got::Lines(f)) => ServerResponseExt::SpikerLines { id: id.clone(), v: f.v, style: f.style, lines: f.lines },
        Ok(Got::None) => state(SPIKER_NONE, 0),
        Ok(Got::Writing) => state(SPIKER_WRITING, crate::spiker::WAIT_MS),
        Ok(Got::Failed) => state(SPIKER_FAILED, 0),
        Err(e) => refusal(e),
    })
}
