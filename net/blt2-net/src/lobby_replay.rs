//! B5-1 (3.5): the lobby's replay requests (`ListReplays`, `GetReplay`; B5 addendum `docs/v35/B5_PROTOCOL.md` §B.4).
//!
//! They are answered in `lobby::process_request` before the lobby's lock is taken (a download part reads a file),
//! from the server's [`crate::replay_store::Store`] (`LobbyConfig::replays`, `blt2-server --replays on`). Without a
//! store every replay request gets `REPLAY_OFF`; nothing else of the lobby changes. Every field is hostile input: the
//! page is a number (any value; past the end = an empty page), the id must be 64 lower-case hex AND an id this server
//! stored (a file name is only ever built from the index key), the offset must lie inside that file. Each part is at
//! most [`crate::replay_store::PART_MAX`] bytes and is charged to the server's download budget (stays on with
//! `--abuse off`); over it the answer is `REPLAY_BUSY` and the app retries later.

//!
//! 3.7 P-YEREL (B5_PROTOCOL §B.9): `ReplayUpBegin` / `ReplayUpPart` upload a LAN match into the same store
//! ([`crate::replay_upload`]); ListReplays says `upload: true` on a server that takes them.

use std::net::IpAddr;
use std::sync::Arc;

use crate::proto::lobby::*;
use crate::replay_store::{PartError, Store};
use crate::replay_upload::{PartOut, UpErr, Uploads, PART_MAX as UP_PART_MAX};

pub const ERR_REPLAY_OFF: &str = "Bu sunucuda tekrar kaydi yok.";
pub const ERR_REPLAY_NOT_FOUND: &str = "Tekrar bulunamadi (silinmis olabilir).";
pub const ERR_REPLAY_BUSY: &str = "Sunucu mesgul; biraz sonra tekrar dene.";
pub const ERR_REPLAY_BAD: &str = "Gecersiz tekrar istegi.";
// 3.7 P-YEREL: the server's ASCII copy (the apps show their own text by `code`)
pub const ERR_UP_OFF: &str = "Bu sunucu tekrar yuklemesi kabul etmiyor.";
pub const ERR_UP_BAD: &str = "Gecersiz tekrar yuklemesi.";
pub const ERR_UP_TOO_BIG: &str = "Tekrar cok buyuk.";
pub const ERR_UP_LIMIT: &str = "Bu baglantidan cok fazla tekrar gonderildi; biraz sonra tekrar dene.";
pub const ERR_UP_BUSY: &str = "Sunucu mesgul; biraz sonra tekrar dene.";
pub const ERR_UP_INVALID: &str = "Tekrar dosyasi okunamadi.";

fn error(message: &str, code: &str) -> ServerResponseExt {
    ServerResponseExt::Error { message: message.to_string(), code: Some(code.to_string()) }
}

/// ListReplays or GetReplay.
pub fn is_replay_request(req: &ClientRequest) -> bool {
    matches!(req, ClientRequest::ListReplays { .. } | ClientRequest::GetReplay { .. })
}

/// The answer of a replay request, or None for every other request (the lobby handles those).
pub fn answer(req: &ClientRequest, store: Option<&Arc<Store>>) -> Option<ServerResponseExt> {
    answer_with(req, store, None)
}

/// [`answer`] on a server that may take uploads (3.7 P-YEREL: ReplayList's `upload`).
pub fn answer_with(req: &ClientRequest, store: Option<&Arc<Store>>, uploads: Option<&Arc<Uploads>>) -> Option<ServerResponseExt> {
    answer_full(req, store, uploads, None)
}

/// [`answer_with`] on a server that may have the commentator (3.7 Z-SUNUCU: ReplayList's `spiker`).
pub fn answer_full(
    req: &ClientRequest,
    store: Option<&Arc<Store>>,
    uploads: Option<&Arc<Uploads>>,
    spiker: Option<&Arc<crate::spiker::Spiker>>,
) -> Option<ServerResponseExt> {
    let r = match req {
        ClientRequest::ListReplays { page } => match store {
            None => error(ERR_REPLAY_OFF, REPLAY_OFF),
            Some(s) => {
                let (items, more, total) = s.list(*page);
                ServerResponseExt::ReplayList {
                    items,
                    page: *page,
                    more,
                    total,
                    upload: uploads.is_some(),
                    upload_points: uploads.is_some_and(|u| u.cfg.points), // 3.7 Y-LANESIT
                    spiker: if spiker.is_some_and(|s| s.offered()) { crate::proto::spiker::LIST_V } else { 0 }, // 3.7 Z-SUNUCU
                }
            }
        },
        ClientRequest::GetReplay { id, offset, points, talk } => match store {
            None => error(ERR_REPLAY_OFF, REPLAY_OFF),
            Some(_) if *points && *talk => error(ERR_REPLAY_BAD, REPLAY_BAD),
            // G-SUNUCU-NOKTA: `points` = the match's round points (`<id>.b5p`), same parts, its own total and hash;
            // G-ONE-CIKAN-2: `talk` = its voice activity markers (`<id>.b5t`), the same way
            Some(s) => match if *talk { s.read_talk_part(id, *offset) } else { s.read_part_of(id, *offset, *points) } {
                Ok(p) => ServerResponseExt::ReplayPart {
                    id: p.id,
                    offset: p.offset,
                    total: p.total,
                    sha256: p.sha256,
                    data: crate::util::hex(&p.data),
                },
                Err(PartError::Bad) => error(ERR_REPLAY_BAD, REPLAY_BAD),
                Err(PartError::NotFound) => error(ERR_REPLAY_NOT_FOUND, REPLAY_NOT_FOUND),
                Err(PartError::Busy) => error(ERR_REPLAY_BUSY, REPLAY_BUSY),
            },
        },
        _ => return None,
    };
    Some(r)
}

/// 3.7 P-YEREL: ReplayUpBegin or ReplayUpPart.
pub fn is_upload_request(req: &ClientRequest) -> bool {
    matches!(req, ClientRequest::ReplayUpBegin { .. } | ClientRequest::ReplayUpPart { .. })
}

/// The Error answer of a refused upload request.
pub fn up_refusal(e: UpErr) -> ServerResponseExt {
    match e {
        UpErr::Bad => error(ERR_UP_BAD, REPLAY_UP_BAD),
        UpErr::TooBig => error(ERR_UP_TOO_BIG, REPLAY_UP_TOO_BIG),
        UpErr::Limit => error(ERR_UP_LIMIT, REPLAY_UP_LIMIT),
        UpErr::Busy => error(ERR_UP_BUSY, REPLAY_UP_BUSY),
        UpErr::Invalid => error(ERR_UP_INVALID, REPLAY_UP_INVALID),
    }
}

/// 3.7 P-YEREL: the answer of an upload request, or None for every other request. `peer` = the connection's address, `exempt`
/// = the lobby's own rate exemption for it (loopback harnesses skip the per-source limits only).
pub fn answer_upload(req: &ClientRequest, uploads: Option<&Arc<Uploads>>, peer: IpAddr, exempt: bool) -> Option<ServerResponseExt> {
    answer_upload_at(req, uploads, peer, exempt, crate::event_store::unix_now_ms())
}

/// [`answer_upload`] at a given wall-clock time (tests).
pub fn answer_upload_at(req: &ClientRequest, uploads: Option<&Arc<Uploads>>, peer: IpAddr, exempt: bool, now_ms: u64) -> Option<ServerResponseExt> {
    if !is_upload_request(req) {
        return None;
    }
    let Some(u) = uploads else {
        return Some(error(ERR_UP_OFF, REPLAY_UP_OFF));
    };
    let src = if exempt { None } else { Some(crate::util::limit_key(peer)) };
    Some(match req {
        ClientRequest::ReplayUpBegin { total, sha256, src: kind, by, points } => match u.begin_with_points(*total, *points, sha256, kind, by, src, now_ms) {
            Ok(up) => ServerResponseExt::ReplayUpReady { up, part_max: UP_PART_MAX as u32, max_bytes: u.max_upload(*points > 0) },
            Err(e) => up_refusal(e),
        },
        ClientRequest::ReplayUpPart { up, offset, data } => match u.part(up, *offset, data, now_ms) {
            Ok(PartOut::Ack(next)) => ServerResponseExt::ReplayUpAck { up: up.clone(), next },
            Ok(PartOut::Done { id, stored, points }) => ServerResponseExt::ReplayUpDone { up: up.clone(), id, stored, points },
            Err(e) => up_refusal(e),
        },
        _ => return None,
    })
}
