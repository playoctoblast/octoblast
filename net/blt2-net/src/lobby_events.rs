//! EVT-SRV (3.5, ruling 164): the lobby's event calendar requests (`ListEvents`, `CreateEvent`, `EditEvent`,
//! `DeleteEvent`, `AnswerEvent`; docs/v35/EVT-SRV.md §3).
//!
//! They are answered in `lobby::process_request` before the lobby's lock is taken (a write syncs a file), from the
//! server's [`crate::event_store::EventStore`] (`LobbyConfig::events`, `blt2-server --events on`, dedicated mode only).
//! Without a store every event request gets `EVENT_OFF`; nothing else of the lobby changes. Every field is hostile
//! input; the store bounds and cleans each one. A source that the lobby exempts from its rate limits (loopback test
//! harnesses) is exempt from the per-source event limits too; the server-wide write budget and every size cap hold for
//! everyone.

use std::net::IpAddr;
use std::sync::Arc;

use crate::event_store::{EventStore, EvtErr};
use crate::proto::lobby::*;

pub const ERR_EVENT_OFF: &str = "Bu sunucuda etkinlik takvimi yok.";
pub const ERR_EVENT_BAD: &str = "Gecersiz etkinlik istegi.";
pub const ERR_EVENT_TIME: &str = "Etkinlik zamani gecmiste ya da 90 gunden ileride.";
pub const ERR_EVENT_NOT_FOUND: &str = "Etkinlik bulunamadi (silinmis olabilir).";
pub const ERR_EVENT_DENIED: &str = "Bu etkinligi yalnizca acan cihaz degistirebilir.";
pub const ERR_EVENT_FULL: &str = "Takvim dolu; daha sonra tekrar dene.";
pub const ERR_EVENT_ANSWERS_FULL: &str = "Bu etkinligin katilim listesi dolu.";
pub const ERR_EVENT_LIMIT: &str = "Bu baglantidan cok fazla etkinlik acildi; yarin tekrar dene.";
pub const ERR_EVENT_BUSY: &str = "Sunucu mesgul; biraz sonra tekrar dene.";

fn error(message: &str, code: &str) -> ServerResponseExt {
    ServerResponseExt::Error { message: message.to_string(), code: Some(code.to_string()) }
}

/// The Error answer of a refusal.
pub fn refusal(e: EvtErr) -> ServerResponseExt {
    match e {
        EvtErr::Bad => error(ERR_EVENT_BAD, EVENT_BAD),
        EvtErr::Time => error(ERR_EVENT_TIME, EVENT_TIME),
        EvtErr::NotFound => error(ERR_EVENT_NOT_FOUND, EVENT_NOT_FOUND),
        EvtErr::Denied => error(ERR_EVENT_DENIED, EVENT_DENIED),
        EvtErr::Full => error(ERR_EVENT_FULL, EVENT_FULL),
        EvtErr::AnswersFull => error(ERR_EVENT_ANSWERS_FULL, EVENT_ANSWERS_FULL),
        EvtErr::Limit => error(ERR_EVENT_LIMIT, EVENT_LIMIT),
        EvtErr::Busy => error(ERR_EVENT_BUSY, EVENT_BUSY),
    }
}

/// One of the five event requests.
pub fn is_event_request(req: &ClientRequest) -> bool {
    matches!(
        req,
        ClientRequest::ListEvents { .. }
            | ClientRequest::CreateEvent { .. }
            | ClientRequest::EditEvent { .. }
            | ClientRequest::DeleteEvent { .. }
            | ClientRequest::AnswerEvent { .. }
    )
}

/// The answer of an event request, or None for every other request (the lobby handles those). `peer` = the connection's
/// address, `exempt` = the lobby's own rate exemption for it.
pub fn answer(req: &ClientRequest, store: Option<&Arc<EventStore>>, peer: IpAddr, exempt: bool) -> Option<ServerResponseExt> {
    answer_at(req, store, peer, exempt, crate::event_store::unix_now_ms())
}

/// [`answer`] at a given wall-clock time (tests).
pub fn answer_at(req: &ClientRequest, store: Option<&Arc<EventStore>>, peer: IpAddr, exempt: bool, now_ms: u64) -> Option<ServerResponseExt> {
    if !is_event_request(req) {
        return None;
    }
    let Some(s) = store else {
        return Some(error(ERR_EVENT_OFF, EVENT_OFF));
    };
    let src = if exempt { None } else { Some(crate::util::limit_key(peer)) };
    let r = match req {
        ClientRequest::ListEvents { page, key, maybe } => match s.list_for(*page, key.as_deref(), *maybe, now_ms) {
            Ok((items, more, total)) => ServerResponseExt::EventList { items, page: *page, more, total, now_unix: now_ms / 1000, maybe: *maybe },
            Err(e) => refusal(e),
        },
        ClientRequest::CreateEvent { title, start_unix, room, text, name } => match s.create(title, *start_unix, room, text, name, src, now_ms) {
            Ok((event, token)) => ServerResponseExt::EventSaved { event, token: Some(token) },
            Err(e) => refusal(e),
        },
        ClientRequest::EditEvent { id, token, title, start_unix, room, text, name, maybe } => {
            match s.edit_for(id, token, title, *start_unix, room, text, name, *maybe, src, now_ms) {
                Ok(event) => ServerResponseExt::EventSaved { event, token: None },
                Err(e) => refusal(e),
            }
        }
        ClientRequest::DeleteEvent { id, token } => match s.delete(id, token, src, now_ms) {
            Ok(()) => ServerResponseExt::EventDeleted { id: id.clone() },
            Err(e) => refusal(e),
        },
        ClientRequest::AnswerEvent { id, key, name, answer, maybe } => match s.answer_for(id, key, name, *answer, *maybe, src, now_ms) {
            Ok(event) => ServerResponseExt::EventSaved { event, token: None },
            Err(e) => refusal(e),
        },
        _ => return None,
    };
    Some(r)
}
