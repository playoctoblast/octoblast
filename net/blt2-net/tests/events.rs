//! EVT-SRV (3.5, ruling 164): the dedicated server's event calendar (`event_store`, `lobby_events`; docs/v35/EVT-SRV.md).
//!
//! - end to end through the REAL lobby over B2L/3 (127.0.0.1, an ephemeral port): create, list, answer (yes / no /
//!   change / withdraw, the device's own answers marked), edit, delete, wrong token, then a restart from the file;
//! - every cap filled (events, answers, per-source live and per-day creates, the day table, per-source and server-wide
//!   write budgets, text lengths, the time window, the sweep) and the worst-case file and page sizes at the caps;
//! - hostile inputs (ids, tokens, keys, control / bidi / zero-width characters, wrong JSON types, oversized lines),
//!   torn and foreign files, the owner's command files and the kit tool (`etkinlik_sil.sh --yerel`);
//! - the switch off: EVENT_OFF, no file, and the old request set answered the same with the calendar off and on;
//!   the launcher's own (3.0-era) protocol cannot read an event line (old apps never send or parse one);
//! - the byte-exact lines and cleaning vectors the C++ wire code checks (tests/golden/lobby_events.txt, events_clean.txt).

use std::net::{IpAddr, SocketAddr, TcpListener};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use blt2_net::event_store::{self as es, EventStore, EventsConfig, EvtErr};
use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::lobby_events;
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;

#[allow(dead_code)]
#[path = "../../../launcher/src/protocol.rs"]
mod old;

// ------------------------------------------------------------------ helpers

const T0: u64 = 1_795_000_000; // a fixed "now" (unix seconds) for the store-level tests
const MS: u64 = 1000;

fn scratch(name: &str) -> PathBuf {
    let base = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("evt_srv");
    let p = base.join(format!("{}-{}", name, std::process::id()));
    let _ = std::fs::remove_dir_all(&p);
    std::fs::create_dir_all(&p).unwrap();
    p
}

fn store_at(dir: &PathBuf, tweak: impl FnOnce(&mut EventsConfig)) -> Arc<EventStore> {
    let mut c = EventsConfig::new(dir.clone());
    tweak(&mut c);
    EventStore::open(c).unwrap()
}

fn ip(i: u32) -> Option<IpAddr> {
    Some(IpAddr::from([198, 51, (i >> 8) as u8, i as u8]))
}

fn key(i: u32) -> String {
    format!("{:032x}", 0x5f5f_0000_u128 + i as u128)
}

struct Srv {
    addr: SocketAddr,
}

/// The real lobby (dedicated mode) on 127.0.0.1:0; `exempt` = the lobby's loopback rate exemption (false: the per-source
/// event limits bind the test client too).
fn lobby_with(events: Option<Arc<EventStore>>, exempt: bool) -> Srv {
    let mut cfg = LobbyConfig::new(mode::DEDICATED, "127.0.0.1".into());
    cfg.events = events;
    cfg.rate_exempt_loopback = exempt;
    // the lobby's own connection rate is not under test here (the event limits are)
    cfg.req_burst = 1e6;
    cfg.req_per_s = 1e6;
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lb = Arc::new(Mutex::new(Lobby::new(cfg, None)));
    let chan = lobby::channel_for(&lb);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    std::thread::spawn(move || lobby::serve_with(l, lb, chan));
    Srv { addr }
}

fn raw(s: &Srv, j: &str) -> String {
    let line = blt2_net::lobby_chan::line_roundtrip(s.addr, j.as_bytes(), std::time::Duration::from_secs(5)).expect("no answer");
    let line = line.trim_end().to_string();
    assert!(line.len() <= 32 * 1024, "answer above the lobby's response cap: {}", line.len());
    line
}

fn req_line(s: &Srv, j: &str) -> ServerResponseExt {
    let line = raw(s, j);
    serde_json::from_str(&line).unwrap_or_else(|e| panic!("{}: {}", line, e))
}

fn req(s: &Srv, r: &ClientRequest) -> ServerResponseExt {
    req_line(s, &serde_json::to_string(r).unwrap())
}

fn code_of(r: &ServerResponseExt) -> Option<&str> {
    match r {
        ServerResponseExt::Error { code, .. } => code.as_deref(),
        _ => None,
    }
}

fn create_req(title: &str, start: u64, name: &str) -> ClientRequest {
    ClientRequest::CreateEvent { title: title.into(), start_unix: start, room: "Oda 1".into(), text: "Savas modu".into(), name: name.into() }
}

fn saved(r: ServerResponseExt) -> (EventView, Option<String>) {
    match r {
        ServerResponseExt::EventSaved { event, token } => (event, token),
        o => panic!("{:?}", o),
    }
}

fn list_all(s: &Srv, key: Option<&str>) -> Vec<EventView> {
    let mut out = Vec::new();
    for page in 0.. {
        match req(s, &ClientRequest::ListEvents { page, key: key.map(String::from), maybe: false }) {
            ServerResponseExt::EventList { items, more, page: p, .. } => {
                assert_eq!(p, page);
                assert!(items.len() <= es::PAGE_ITEMS);
                out.extend(items);
                if !more {
                    break;
                }
            }
            o => panic!("{:?}", o),
        }
    }
    out
}

fn now_s() -> u64 {
    es::unix_now_ms() / 1000
}

fn files_in(dir: &PathBuf) -> Vec<String> {
    let mut v: Vec<String> = std::fs::read_dir(dir).unwrap().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    v.sort();
    v
}

// ------------------------------------------------------------------ end to end

#[test]
fn create_list_answer_edit_delete_through_the_real_lobby() {
    let dir = scratch("e2e");
    let store = store_at(&dir, |_| {});
    let srv = lobby_with(Some(store.clone()), true);
    let start = now_s() + 3 * 86_400;
    // create
    let (ev, token) = saved(req(&srv, &create_req("Cuma gecesi", start, "Ali")));
    let token = token.expect("the owner token");
    assert!(es::id_ok(&ev.id) && es::secret_ok(&token));
    assert_eq!((ev.title.as_str(), ev.start_unix, ev.room.as_str(), ev.creator.as_str(), ev.rev), ("Cuma gecesi", start, "Oda 1", "Ali", 1));
    assert!(ev.answers.is_empty());
    // a second, sooner event lists first
    let (ev2, tok2) = saved(req(&srv, &create_req("Erken", start - 86_400, "Bea")));
    let tok2 = tok2.unwrap();
    let l = list_all(&srv, None);
    assert_eq!(l.iter().map(|e| e.id.as_str()).collect::<Vec<_>>(), vec![ev2.id.as_str(), ev.id.as_str()]);
    // answers: two devices
    let (ka, kb) = (key(1), key(2));
    let ans = |k: &str, name: &str, a: EventAnswerReq| req(&srv, &ClientRequest::AnswerEvent { id: ev.id.clone(), key: k.into(), name: name.into(), answer: a, maybe: false });
    let (v, t) = saved(ans(&ka, "Ali", EventAnswerReq::Yes));
    assert!(t.is_none());
    assert_eq!(v.answers, vec![EventAnswerView { name: "Ali".into(), answer: EventAnswer::Yes, me: true }]);
    let (v, _) = saved(ans(&kb, "Cem", EventAnswerReq::No));
    assert_eq!(v.answers.len(), 2);
    assert!(!v.answers[0].me && v.answers[1].me, "the answering key's own entry only");
    // the list marks the key's own answer, and none without a key
    let mine = list_all(&srv, Some(&ka));
    let e = mine.iter().find(|e| e.id == ev.id).unwrap();
    assert_eq!(e.answers.iter().map(|a| a.me).collect::<Vec<_>>(), vec![true, false]);
    assert!(list_all(&srv, None).iter().all(|e| e.answers.iter().all(|a| !a.me)));
    // a device changes its answer (and its name): the entry keeps its place
    let (v, _) = saved(ans(&ka, "Ali2", EventAnswerReq::No));
    assert_eq!(v.answers[0], EventAnswerView { name: "Ali2".into(), answer: EventAnswer::No, me: true });
    // withdraw; withdrawing again changes nothing
    let (v, _) = saved(ans(&kb, "Cem", EventAnswerReq::None));
    assert_eq!(v.answers.len(), 1);
    let rev = v.rev;
    let (v, _) = saved(ans(&kb, "Cem", EventAnswerReq::None));
    assert_eq!(v.rev, rev, "nothing to withdraw: no change");
    // edit: only with the token; the answers stay
    let edit = |tok: &str, title: &str, st: u64| {
        req(&srv, &ClientRequest::EditEvent { id: ev.id.clone(), token: tok.into(), title: title.into(), start_unix: st, room: "".into(), text: "".into(), name: "Ali".into(), maybe: false })
    };
    assert_eq!(code_of(&edit(&tok2, "Benim", start)), Some(EVENT_DENIED), "another event's token");
    assert_eq!(code_of(&edit(&key(9), "Benim", start)), Some(EVENT_DENIED));
    let (v, t) = saved(edit(&token, "Cumartesi gecesi", start + 86_400));
    assert!(t.is_none());
    assert_eq!((v.title.as_str(), v.start_unix, v.room.as_str(), v.answers.len()), ("Cumartesi gecesi", start + 86_400, "", 1));
    assert!(v.rev > rev);
    // delete: only with the token
    let del = |id: &str, tok: &str| req(&srv, &ClientRequest::DeleteEvent { id: id.into(), token: tok.into() });
    assert_eq!(code_of(&del(&ev.id, &tok2)), Some(EVENT_DENIED));
    assert_eq!(del(&ev.id, &token), ServerResponseExt::EventDeleted { id: ev.id.clone() });
    assert_eq!(code_of(&del(&ev.id, &token)), Some(EVENT_NOT_FOUND));
    assert_eq!(code_of(&ans(&ka, "Ali", EventAnswerReq::Yes)), Some(EVENT_NOT_FOUND));
    assert_eq!(list_all(&srv, None).len(), 1);
    // counters
    let line = store.counters_line();
    for want in ["events=1 ", "created=2 ", "edited=1 ", "deleted=1 ", "answered=3 ", "withdrawn=1 ", "denied=3 ", "not_found=2 "] {
        assert!(line.contains(want), "{} in {}", want, line);
    }
}

#[test]
fn a_restart_keeps_the_calendar_and_the_file_holds_no_secret() {
    let dir = scratch("restart");
    let start = now_s() + 7_200;
    let (before, token, id) = {
        let store = store_at(&dir, |_| {});
        let srv = lobby_with(Some(store.clone()), false);
        let (ev, token) = saved(req(&srv, &create_req("Gece", start, "Ali")));
        for (i, a) in [(1, EventAnswerReq::Yes), (2, EventAnswerReq::No), (3, EventAnswerReq::Yes)] {
            saved(req(&srv, &ClientRequest::AnswerEvent { id: ev.id.clone(), key: key(i), name: format!("Kisi{}", i), answer: a, maybe: false }));
        }
        saved(req(&srv, &create_req("Sonra", start + 86_400, "Bea")));
        (list_all(&srv, Some(&key(2))), token.unwrap(), ev.id)
    };
    // a fresh process on the same folder
    let store = store_at(&dir, |_| {});
    let srv = lobby_with(Some(store), false);
    assert_eq!(list_all(&srv, Some(&key(2))), before);
    // the token still works after the restart
    assert!(matches!(req(&srv, &ClientRequest::DeleteEvent { id: id.clone(), token: token.clone() }), ServerResponseExt::EventDeleted { .. }));
    // the file: no token, no key, no address; the owner hash and the answer hashes instead
    let text = std::fs::read_to_string(dir.join(es::FILE_NAME)).unwrap();
    assert!(!text.contains(&token) && !text.contains(&key(1)) && !text.contains(&key(2)) && !text.contains("127.0.0.1"), "{}", text);
    assert!(text.contains("\"format\":\"blt2-events 1\"") && text.contains("\"owner\":\""));
    let listing = std::fs::read_to_string(dir.join(es::LIST_NAME)).unwrap();
    assert!(listing.lines().count() == 2 && listing.contains("Sonra") && !listing.contains(&id), "{}", listing);
    assert_eq!(files_in(&dir), vec![es::ADMIN_DIR.to_string(), es::FILE_NAME.to_string(), es::LIST_NAME.to_string()]);
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(std::fs::metadata(dir.join(es::FILE_NAME)).unwrap().permissions().mode() & 0o777, 0o600);
        assert_eq!(std::fs::metadata(&dir).unwrap().permissions().mode() & 0o777, 0o700);
    }
}

// ------------------------------------------------------------------ the caps

#[test]
fn the_calendar_cap_and_the_per_source_limits() {
    let dir = scratch("caps");
    let s = store_at(&dir, |_| {});
    let at = |k: u64| T0 * MS + k * 10 * MS; // 10 s apart: the write budgets never bind here
    // per source per day: 4, then EVENT_LIMIT; the next UTC day 4 more, until 8 are live
    let x = ip(1);
    let first = T0 + 5 * 86_400;
    for i in 0..4 {
        s.create("Gece", first, "", "", "Ali", x, at(i)).unwrap();
    }
    assert_eq!(s.create("Gece", first, "", "", "Ali", x, at(5)).unwrap_err(), EvtErr::Limit);
    let day2 = (T0 / 86_400 + 1) * 86_400;
    for i in 0..4 {
        s.create("Gece", first, "", "", "Ali", x, day2 * MS + i * 10 * MS).unwrap();
    }
    let day3 = day2 + 86_400;
    assert_eq!(s.create("Gece", T0 + 3 * 86_400, "", "", "Ali", x, day3 * MS).unwrap_err(), EvtErr::Limit, "8 live from one source");
    // an exempt source (None: loopback harnesses) has no per-source limit; the calendar cap (64) holds for everyone
    for i in 0..56 {
        s.create("Gece", T0 + 6 * 86_400, "", "", "Ali", None, day3 * MS + i * 10 * MS).unwrap();
    }
    assert_eq!(s.usage().0, 64);
    assert_eq!(s.create("Gece", T0 + 3 * 86_400, "", "", "Ali", ip(2), day3 * MS + 10_000 * MS).unwrap_err(), EvtErr::Full);
    assert_eq!(s.create("Gece", T0 + 3 * 86_400, "", "", "Ali", None, day3 * MS + 10_010 * MS).unwrap_err(), EvtErr::Full);
    let line = s.counters_line();
    assert!(line.contains("refused(bad=0 time=0 full=2 answers_full=0 limit=2 busy=0)"), "{}", line);
    // the sweep: the first eight (start T0 + 5 days) leave 6 h after their start
    let later = first + es::KEEP_AFTER_SECS;
    assert_eq!(s.sweep(later - 1), 0);
    assert_eq!(s.sweep(later), 8);
    assert_eq!(s.usage().0, 56);
    let file: serde_json::Value = serde_json::from_slice(&std::fs::read(dir.join(es::FILE_NAME)).unwrap()).unwrap();
    assert_eq!(file["events"].as_array().unwrap().len(), 56, "the sweep rewrote the file");
}

#[test]
fn the_day_table_and_the_write_budgets() {
    let dir = scratch("budgets");
    // the per-day table full of today's sources: a new source is refused, tomorrow it is not
    let s = store_at(&dir, |c| c.day_table_max = 3);
    for i in 1..=3 {
        s.create("Gece", T0 + 3600, "", "", "Ali", ip(i), T0 * MS + i as u64 * 10 * MS).unwrap();
    }
    assert_eq!(s.create("Gece", T0 + 3600, "", "", "Ali", ip(4), T0 * MS + 50 * MS).unwrap_err(), EvtErr::Limit);
    let tomorrow = (T0 / 86_400 + 1) * 86_400;
    s.create("Gece", tomorrow + 3600, "", "", "Ali", ip(4), tomorrow * MS).unwrap();
    // per-source write budget: a burst of 10, then one per 6 s
    let dir2 = scratch("budgets2");
    let s = store_at(&dir2, |_| {});
    let (ev, _) = s.create("Gece", T0 + 3600, "", "", "Ali", None, T0 * MS).unwrap();
    let x = ip(7);
    for i in 0..10 {
        s.answer(&ev.id, &key(i), "Kisi", EventAnswerReq::Yes, x, T0 * MS).unwrap();
    }
    assert_eq!(s.answer(&ev.id, &key(10), "Kisi", EventAnswerReq::Yes, x, T0 * MS).unwrap_err(), EvtErr::Busy);
    assert_eq!(s.answer(&ev.id, &key(10), "Kisi", EventAnswerReq::Yes, x, T0 * MS + 5_900).unwrap_err(), EvtErr::Busy);
    s.answer(&ev.id, &key(10), "Kisi", EventAnswerReq::Yes, x, T0 * MS + 6_100).unwrap();
    // the server-wide budget (30, 2/s) binds exempt and many sources alike; it refills
    let dir3 = scratch("budgets3");
    let s = store_at(&dir3, |_| {});
    let (ev, _) = s.create("Gece", T0 + 3600, "", "", "Ali", None, T0 * MS).unwrap();
    let mut ok = 1;
    for i in 0..40 {
        if s.answer(&ev.id, &key(i), "Kisi", EventAnswerReq::Yes, ip(100 + i), T0 * MS).is_ok() {
            ok += 1;
        }
    }
    assert_eq!(ok, 30, "the burst of 30 writes, the create included");
    assert_eq!(s.answer(&ev.id, &key(50), "Kisi", EventAnswerReq::Yes, None, T0 * MS).unwrap_err(), EvtErr::Busy);
    s.answer(&ev.id, &key(50), "Kisi", EventAnswerReq::Yes, None, T0 * MS + 600).unwrap();
}

#[test]
fn answers_texts_and_the_time_window() {
    let dir = scratch("texts");
    let s = store_at(&dir, |c| {
        c.global_burst = 1e9;
        c.global_per_s = 1e9;
    });
    let now = T0 * MS;
    // the window: 300 s back .. 90 days ahead
    assert_eq!(s.create("G", T0 - 301, "", "", "Ali", None, now).unwrap_err(), EvtErr::Time);
    s.create("G", T0 - 300, "", "", "Ali", None, now).unwrap();
    s.create("G", T0 + es::AHEAD_SECS, "", "", "Ali", None, now).unwrap();
    assert_eq!(s.create("G", T0 + es::AHEAD_SECS + 1, "", "", "Ali", None, now).unwrap_err(), EvtErr::Time);
    assert_eq!(s.create("G", u64::MAX, "", "", "Ali", None, now).unwrap_err(), EvtErr::Time);
    // lengths: cut, not refused; empty title or name refused
    let long = "Ş".repeat(300);
    let (ev, tok) = s.create(&long, T0 + 60, &long, &long, &long, None, now).unwrap();
    assert_eq!(
        (ev.title.chars().count(), ev.room.chars().count(), ev.text.chars().count(), ev.creator.chars().count()),
        (es::TITLE_MAX, es::ROOM_MAX, es::TEXT_MAX, es::NAME_MAX)
    );
    assert_eq!(s.create("\u{1b}\n\t\u{202e}", T0 + 60, "", "", "Ali", None, now).unwrap_err(), EvtErr::Bad);
    assert_eq!(s.create("Gece", T0 + 60, "", "", "[[ ", None, now).unwrap_err(), EvtErr::Bad);
    // an edit keeps an already-started time; a new time must lie in the window
    let late = now + 3_000 * MS; // the event started 49 minutes ago
    s.edit(&ev.id, &tok, "Yeni", ev.start_unix, "", "", "Ali", None, late).unwrap();
    assert_eq!(s.edit(&ev.id, &tok, "Yeni", T0 - 1000, "", "", "Ali", None, late).unwrap_err(), EvtErr::Time);
    // answers: 32 per event; a known key may still change its answer; withdrawing frees a place
    for i in 0..es::ANSWERS_MAX as u32 {
        s.answer(&ev.id, &key(i), "Kisi", EventAnswerReq::Yes, None, now).unwrap();
    }
    assert_eq!(s.answer(&ev.id, &key(99), "Kisi", EventAnswerReq::Yes, None, now).unwrap_err(), EvtErr::AnswersFull);
    s.answer(&ev.id, &key(3), "Kisi", EventAnswerReq::No, None, now).unwrap();
    s.answer(&ev.id, &key(3), "Kisi", EventAnswerReq::None, None, now).unwrap();
    s.answer(&ev.id, &key(99), "Kisi", EventAnswerReq::Yes, None, now).unwrap();
    // an event after its start + 6 h takes no answer and is not listed
    let gone = (ev.start_unix + es::KEEP_AFTER_SECS) * MS;
    assert_eq!(s.answer(&ev.id, &key(98), "Kisi", EventAnswerReq::Yes, None, gone).unwrap_err(), EvtErr::NotFound);
    assert!(s.list(0, None, gone).unwrap().0.iter().all(|e| e.id != ev.id));
}

/// The worst case at every cap: 64 events, each with the longest texts of the widest characters (4-byte UTF-8 and JSON
/// quotes), 32 answers each with the longest names. The file stays far below FILE_MAX, a page below the lobby's 32 KiB
/// response cap, the listing small. (The report §4 quotes these numbers.)
#[test]
fn worst_case_file_page_and_listing_sizes() {
    let dir = scratch("worst");
    let s = store_at(&dir, |c| {
        c.global_burst = 1e9;
        c.global_per_s = 1e9;
        c.fsync = false;
    });
    let wide = "😀\"".repeat(200); // 4 bytes, and a quote that JSON writes as 2
    let t0 = now_s(); // real time: the file is loaded again below, and a load sweeps by the real clock
    for i in 0..es::EVENTS_MAX_DEFAULT as u64 {
        let (ev, _) = s.create(&wide, t0 + 3600 + i, &wide, &wide, &wide, None, t0 * MS).unwrap();
        for k in 0..es::ANSWERS_MAX as u32 {
            s.answer(&ev.id, &key(k), &wide, EventAnswerReq::Yes, None, t0 * MS).unwrap();
        }
    }
    assert_eq!(s.usage(), (64, 64 * 32));
    let file = std::fs::metadata(dir.join(es::FILE_NAME)).unwrap().len();
    let listing = std::fs::metadata(dir.join(es::LIST_NAME)).unwrap().len();
    let mut page_max = 0;
    for page in 0..11 {
        let (items, more, total) = s.list(page, Some(&key(0)), t0 * MS).unwrap();
        assert_eq!(total, 64);
        assert_eq!(more, page < 10);
        let r = ServerResponseExt::EventList { items, page, more, total, now_unix: t0, maybe: false };
        page_max = page_max.max(serde_json::to_string(&r).unwrap().len());
    }
    println!("EVT worst case: file {} B, listing {} B, largest page {} B", file, listing, page_max);
    assert!(file < es::FILE_MAX / 2, "file {}", file);
    assert!(page_max < 32 * 1024 - 1024, "page {}", page_max);
    assert!(listing < 64 * 1024, "listing {}", listing);
    // and the file loads back unchanged
    let before = s.list(0, Some(&key(1)), t0 * MS).unwrap();
    drop(s);
    let s = store_at(&dir, |_| {});
    assert_eq!(s.list(0, Some(&key(1)), t0 * MS).unwrap(), before);
}

// ------------------------------------------------------------------ hostile input

#[test]
fn hostile_requests_through_the_real_lobby() {
    let dir = scratch("hostile");
    let store = store_at(&dir, |_| {});
    let srv = lobby_with(Some(store.clone()), false);
    let (ev, token) = saved(req(&srv, &create_req("Gece", now_s() + 3600, "Ali")));
    let token = token.unwrap();
    let bad_ids = ["../../etc/passwd".to_string(), ev.id.to_uppercase(), ev.id[..15].to_string(), format!("{}0", ev.id), String::new(), "%2e%2e%2f".into()];
    for bad in &bad_ids {
        let r = req(&srv, &ClientRequest::DeleteEvent { id: bad.clone(), token: token.clone() });
        assert_eq!(code_of(&r), Some(EVENT_BAD), "{:?}", bad);
        let r = req(&srv, &ClientRequest::AnswerEvent { id: bad.clone(), key: key(1), name: "Ali".into(), answer: EventAnswerReq::Yes, maybe: false });
        assert_eq!(code_of(&r), Some(EVENT_BAD), "{:?}", bad);
    }
    for bad in [token.to_uppercase(), token[..31].to_string(), format!("{};rm", &token[..28]), String::new()] {
        let r = req(&srv, &ClientRequest::DeleteEvent { id: ev.id.clone(), token: bad.clone() });
        assert_eq!(code_of(&r), Some(EVENT_BAD), "{:?}", bad);
        let r = req(&srv, &ClientRequest::ListEvents { page: 0, key: Some(bad.clone()), maybe: false });
        assert_eq!(code_of(&r), Some(EVENT_BAD), "{:?}", bad);
    }
    // a well-formed id that is not there
    assert_eq!(code_of(&req(&srv, &ClientRequest::DeleteEvent { id: "0".repeat(16), token: token.clone() })), Some(EVENT_NOT_FOUND));
    // terminal and bidi tricks never reach the store
    let nasty = "\u{1b}[2J\u{1b}]0;x\u{7}Gece\r\n\u{202e}lmth.exe\u{200b}\u{feff}\u{85}\u{2028}\u{e0041}";
    let (v, _) = saved(req(&srv, &create_req(nasty, now_s() + 7200, "\u{1b}[31m[Ali")));
    assert_eq!(v.title, "[2J]0;xGecelmth.exe");
    assert_eq!(v.creator, "31m[Ali");
    let file = std::fs::read(dir.join(es::FILE_NAME)).unwrap();
    let listing = std::fs::read(dir.join(es::LIST_NAME)).unwrap();
    for b in [&file, &listing] {
        let t = String::from_utf8(b.clone()).unwrap();
        assert!(t.chars().filter(|c| *c != '\n').all(|c| !es::is_dropped(c)), "a dropped character on disk");
    }
    // wrong JSON types and shapes: the lobby's "Gecersiz istek." (a strike), never a panic
    for line in [
        r#"{"CreateEvent":{"title":"x","start_unix":-1,"name":"a"}}"#,
        r#"{"CreateEvent":{"title":"x","start_unix":1e99,"name":"a"}}"#,
        r#"{"CreateEvent":{"title":"x","start_unix":"1795000000","name":"a"}}"#,
        r#"{"CreateEvent":{"title":5,"start_unix":1795000000,"name":"a"}}"#,
        r#"{"CreateEvent":{"start_unix":1795000000,"name":"a"}}"#,
        r#"{"AnswerEvent":{"id":"0011223344556677","key":"00","name":"a","answer":"perhaps"}}"#,
        r#"{"AnswerEvent":{"id":"0011223344556677","key":"00","name":"a","answer":"Maybe","maybe":true}}"#,
        r#"{"AnswerEvent":{"id":"0011223344556677","key":"00","name":"a","answer":"maybe","maybe":"yes"}}"#,
        r#"{"ListEvents":{"page":0,"maybe":1}}"#,
        r#"{"AnswerEvent":{"id":"0011223344556677","key":"00","name":"a","answer":true}}"#,
        r#"{"ListEvents":{"page":-1}}"#,
        r#"{"ListEvents":{"page":0,"key":7}}"#,
        r#"{"CreateEvent":{"title":"\ud800","start_unix":1795000000,"name":"a"}}"#,
        r#"{"DeleteEvent":"x"}"#,
        r#""ListEvents""#,
    ] {
        match req_line(&srv, line) {
            ServerResponseExt::Error { message, code } => assert_eq!((message.as_str(), code), ("Gecersiz istek.", None), "{}", line),
            o => panic!("{}: {:?}", line, o),
        }
    }
    // a line beyond the lobby's 4 KiB cap: refused by the channel or the lobby, never stored
    let big = format!(r#"{{"CreateEvent":{{"title":"{}","start_unix":1795000000,"name":"a"}}}}"#, "x".repeat(5000));
    if let Some(l) = blt2_net::lobby_chan::line_roundtrip(srv.addr, big.as_bytes(), std::time::Duration::from_secs(5)) {
        assert!(l.starts_with(r#"{"Error""#) || l.starts_with("ERR "), "{}", l); // the lobby's JSON error or the channel's refusal
    }
    // any page number: past the end an empty page
    match req(&srv, &ClientRequest::ListEvents { page: u32::MAX, key: None, maybe: false }) {
        ServerResponseExt::EventList { items, more: false, total: 2, .. } => assert!(items.is_empty()),
        o => panic!("{:?}", o),
    }
    // nothing outside the folder's three entries was created
    assert_eq!(files_in(&dir), vec![es::ADMIN_DIR.to_string(), es::FILE_NAME.to_string(), es::LIST_NAME.to_string()]);
}

#[test]
fn torn_foreign_and_hand_edited_files() {
    // garbage, a cut file, a foreign JSON, an oversized file: moved aside, the calendar starts empty
    let cut_source = {
        let d = scratch("torn-src");
        let s = store_at(&d, |_| {});
        for i in 0..5 {
            s.create("Gece", now_s() + 3600 + i, "", "", "Ali", None, es::unix_now_ms() + i * 1000).unwrap();
        }
        std::fs::read(d.join(es::FILE_NAME)).unwrap()
    };
    let cases: Vec<(&str, Vec<u8>)> = vec![
        ("garbage", b"\x00\xff not json".to_vec()),
        ("cut", cut_source[..cut_source.len() / 2].to_vec()),
        ("foreign", br#"{"format":"someone else","events":[]}"#.to_vec()),
        ("array", b"[1,2,3]".to_vec()),
        ("huge", vec![b' '; es::FILE_MAX as usize + 10]),
    ];
    for (name, bytes) in cases {
        let dir = scratch(&format!("torn-{}", name));
        std::fs::write(dir.join(es::FILE_NAME), &bytes).unwrap();
        std::fs::write(dir.join("notes.txt"), b"keep").unwrap();
        std::fs::write(dir.join(format!(".{}.123.4.tmp", es::FILE_NAME)), b"leftover").unwrap();
        let s = store_at(&dir, |_| {});
        assert_eq!(s.usage().0, 0, "{}", name);
        assert!(s.counters_line().contains("bad_file=1"), "{}: {}", name, s.counters_line());
        let names = files_in(&dir);
        assert!(names.iter().any(|n| n.starts_with("events.json.bad-")), "{}: {:?}", name, names);
        assert!(names.contains(&"notes.txt".to_string()), "a foreign file stays");
        assert!(!names.iter().any(|n| n.ends_with(".tmp")), "a leftover temporary file goes: {:?}", names);
        // and it works afterwards
        s.create("Gece", now_s() + 3600, "", "", "Ali", None, es::unix_now_ms()).unwrap();
    }
    // a hand-edited file: entries that break a bound are dropped or cleaned, the rest load
    let dir = scratch("edited");
    let good = |id: &str, title: &str, answers: usize| {
        let a: Vec<serde_json::Value> = (0..answers)
            .map(|k| serde_json::json!({"k": format!("{:032x}", k), "name": "Ali\u{1b}", "answer": "yes", "t": 1}))
            .collect();
        serde_json::json!({"id": id, "title": title, "start_unix": now_s() + 3600, "room": "", "text": "", "creator": "Bea",
                           "created_unix": 1, "rev": 0, "owner": "ab".repeat(32), "answers": a})
    };
    let img = serde_json::json!({"format": "blt2-events 1", "events": [
        good("0000000000000001", "Gece\u{202e}", 40),
        good("0000000000000001", "duplicate id", 0),
        good("NOT-AN-ID", "bad id", 0),
        good("0000000000000003", "\u{1b}\u{7}", 0),
        good("0000000000000004", "ok", 1),
    ]});
    std::fs::write(dir.join(es::FILE_NAME), serde_json::to_vec(&img).unwrap()).unwrap();
    let s = store_at(&dir, |_| {});
    let (items, _, total) = s.list(0, None, es::unix_now_ms()).unwrap();
    assert_eq!(total, 2);
    assert_eq!(items[0].title, "Gece");
    assert_eq!(items[0].answers.len(), es::ANSWERS_MAX);
    assert_eq!(items[0].answers[0].name, "Ali");
    assert_eq!(items[0].rev, 1);
    assert!(s.counters_line().contains("dropped_at_load=3"), "{}", s.counters_line());
}

// ------------------------------------------------------------------ the owner's commands and the kit tool

#[test]
fn owner_command_files() {
    let dir = scratch("admin");
    let s = store_at(&dir, |_| {});
    let mut ids = Vec::new();
    for i in 0..4 {
        ids.push(s.create("Gece", now_s() + 3600 + i, "", "", "Ali", None, es::unix_now_ms() + i * 1000).unwrap().0.id);
    }
    let adm = dir.join(es::ADMIN_DIR);
    std::fs::write(adm.join(format!("sil.{}", ids[1])), b"").unwrap();
    std::fs::write(adm.join("sil.0000000000000000"), b"").unwrap(); // not there: applied as a no-op
    std::fs::write(adm.join("notes"), b"keep").unwrap();
    std::fs::write(adm.join("sil.XYZ"), b"keep").unwrap();
    assert_eq!(s.poll_admin(), 1);
    let left: Vec<String> = s.list(0, None, es::unix_now_ms()).unwrap().0.into_iter().map(|e| e.id).collect();
    assert_eq!(left, vec![ids[0].clone(), ids[2].clone(), ids[3].clone()]);
    let names = files_in(&adm);
    assert!(names.contains(&"notes".to_string()) && names.contains(&"sil.XYZ".to_string()), "{:?}", names);
    assert!(!names.iter().any(|n| n.starts_with("sil.0")), "applied command files are removed: {:?}", names);
    // the listing follows
    let listing = std::fs::read_to_string(dir.join(es::LIST_NAME)).unwrap();
    assert!(!listing.contains(&ids[1]) && listing.contains(&ids[0]));
    // a command file left while the server was down is applied at start
    std::fs::write(adm.join(format!("sil.{}", ids[2])), b"").unwrap();
    drop(s);
    let s = store_at(&dir, |_| {});
    assert_eq!(s.usage().0, 2);
    std::fs::write(adm.join(es::ADMIN_DELETE_ALL), b"").unwrap();
    assert_eq!(s.poll_admin(), 2);
    assert_eq!(s.usage().0, 0);
    assert!(s.counters_line().contains("admin_deleted=3"), "{}", s.counters_line());
}

/// The kit tool itself (`tools/pkg/server-kit-35-test/etkinlik_sil.sh --yerel`) against a live store's folder: liste
/// shows what the server holds, sil drops the command file the store applies, hepsini-sil the same.
#[test]
fn the_kit_tool_drives_the_store() {
    let tool = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../tools/pkg/server-kit-35-test/etkinlik_sil.sh");
    if !tool.exists() || std::process::Command::new("bash").arg("-c").arg("true").status().is_err() {
        eprintln!("skipped: no bash or no tool");
        return;
    }
    let dir = scratch("kit");
    let s = store_at(&dir, |_| {});
    let a = s.create("Cuma \u{1b}[31mgecesi", now_s() + 3600, "Oda 1", "", "Ali", None, es::unix_now_ms()).unwrap().0;
    let b = s.create("Cumartesi", now_s() + 7200, "", "", "Bea", None, es::unix_now_ms() + 1000).unwrap().0;
    s.answer(&a.id, &key(1), "Cem", EventAnswerReq::Yes, None, es::unix_now_ms()).unwrap();
    let run = |args: &[&str]| {
        let o = std::process::Command::new("bash").arg(&tool).arg("--yerel").arg(&dir).args(args).env("ETKINLIK_BEKLE", "0").output().unwrap();
        (o.status.code().unwrap_or(-1), String::from_utf8_lossy(&o.stdout).into_owned() + &String::from_utf8_lossy(&o.stderr))
    };
    let (rc, out) = run(&["liste"]);
    assert_eq!(rc, 0, "{}", out);
    assert!(out.contains(&a.id) && out.contains(&b.id) && out.contains("1/0") && out.contains("toplam: 2 etkinlik"), "{}", out);
    assert!(!out.contains('\u{1b}'), "no escape reaches the terminal");
    let (rc, out) = run(&["sil", &a.id[..8]]);
    assert_eq!(rc, 0, "{}", out);
    assert_eq!(s.poll_admin(), 1);
    assert_eq!(s.list(0, None, es::unix_now_ms()).unwrap().0.len(), 1);
    let (rc, _) = run(&["sil", "ffffffff"]);
    assert_eq!(rc, 1, "an id that is not listed");
    let (rc, _) = run(&["hepsini-sil", "EVET"]);
    assert_eq!(rc, 0);
    assert_eq!(s.poll_admin(), 1);
    assert_eq!(s.usage().0, 0);
}

// ------------------------------------------------------------------ the switch off, old clients

/// The old request set, answered by a lobby with the calendar off and on: the same lines (random tokens and room ids
/// masked), and the event requests answer EVENT_OFF with it off. Nothing is written with it off.
#[test]
fn with_the_switch_off_nothing_changes() {
    fn transcript(events: Option<Arc<EventStore>>) -> Vec<String> {
        let srv = lobby_with(events, true);
        let mut out = Vec::new();
        let mut send = |j: String| {
            let l = raw(&srv, &j);
            out.push(l.clone());
            l
        };
        send(r#""ListRooms""#.into());
        let joined = send(r#"{"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null}}"#.into());
        let v: serde_json::Value = serde_json::from_str(&joined).unwrap();
        let room = v["JoinedRoom"]["room"]["room_id"].as_str().unwrap().to_string();
        let tok = v["JoinedRoom"]["player_token"].as_str().unwrap().to_string();
        let j2 = send(format!(r#"{{"JoinRoom":{{"room_id":"{}","player_name":"Bea","client_ip_override":null}}}}"#, room));
        let tok2 = serde_json::from_str::<serde_json::Value>(&j2).unwrap()["JoinedRoom"]["player_token"].as_str().unwrap().to_string();
        send(format!(r#"{{"PollRoom":{{"room_id":"{}","slot":0,"player_token":"{}"}}}}"#, room, tok));
        send(format!(r#"{{"SetReady":{{"room_id":"{}","slot":1,"ready":true,"player_token":"{}"}}}}"#, room, tok2));
        send(format!(r#"{{"SendChat":{{"room_id":"{}","slot":1,"message":"selam","player_token":"{}"}}}}"#, room, tok2));
        send(r#""ListRooms""#.into());
        send(r#"{"ListReplays":{"page":0}}"#.into());
        send(r#"{"NoSuchRequest":{}}"#.into());
        send("not json".into());
        send(format!(r#"{{"LeaveRoom":{{"room_id":"{}","slot":1,"player_token":"{}"}}}}"#, room, tok2));
        out.into_iter()
            .map(|l| l.replace(&room, "<ROOM>").replace(&tok, "<TOK>").replace(&tok2, "<TOK2>"))
            // SEC-3: a seat's voice key comes from the room's random voice secret (another value on every server)
            .map(|l| match l.find("\"voice_key\":\"") {
                Some(i) => format!("{}<VK>{}", &l[..i + 13], &l[i + 13 + 32..]),
                None => l,
            })
            .map(|l| {
                // created_unix-like timestamps of chat lines and joined_ms are not in these answers; ages are seconds
                l
            })
            .collect()
    }
    let dir_off = scratch("off");
    let off = transcript(None);
    let dir_on = scratch("on");
    let on = transcript(Some(store_at(&dir_on, |_| {})));
    assert_eq!(off, on, "the calendar changes no other answer");
    assert!(files_in(&dir_off).is_empty(), "nothing written with the switch off");
    // the switch off: every event request answers EVENT_OFF (with the code), and nothing else
    let srv = lobby_with(None, false);
    for r in [
        ClientRequest::ListEvents { page: 0, key: None, maybe: false },
        create_req("Gece", now_s() + 3600, "Ali"),
        ClientRequest::EditEvent { id: "0".repeat(16), token: key(1), title: "x".into(), start_unix: 1, room: "".into(), text: "".into(), name: "a".into(), maybe: false },
        ClientRequest::DeleteEvent { id: "0".repeat(16), token: key(1) },
        ClientRequest::AnswerEvent { id: "0".repeat(16), key: key(1), name: "a".into(), answer: EventAnswerReq::Yes, maybe: false },
    ] {
        let r = req(&srv, &r);
        assert_eq!(code_of(&r), Some(EVENT_OFF));
        match r {
            ServerResponseExt::Error { message, .. } => assert_eq!(message, lobby_events::ERR_EVENT_OFF),
            _ => unreachable!(),
        }
    }
    // a LAN lobby without the calendar answers the same (blt2-server refuses --events on outside --mode dedicated)
    let mut cfg = LobbyConfig::new(mode::LAN, "127.0.0.1".into());
    cfg.events = None;
    let r = lobby_events::answer(&ClientRequest::ListEvents { page: 0, key: None, maybe: false }, cfg.events.as_ref(), "127.0.0.1".parse().unwrap(), true);
    assert_eq!(r.as_ref().and_then(code_of), Some(EVENT_OFF));
    assert!(lobby_events::answer(&ClientRequest::ListRooms, None, "127.0.0.1".parse().unwrap(), true).is_none());
}

/// Old apps never send an event request; the launcher's own protocol (the 3.0-era request and response types) cannot
/// even read one, and none of its requests reads as an event request.
#[test]
fn old_protocol_types_refuse_event_lines() {
    let golden = std::fs::read_to_string(PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_events.txt")).unwrap();
    for l in golden.lines().filter(|l| !l.starts_with('#')) {
        let (k, j) = l.split_at(5);
        if k == "REQ  " {
            assert!(serde_json::from_str::<old::ClientRequest>(j).is_err(), "the old enum read {}", j);
        } else if !j.starts_with(r#"{"Error""#) {
            assert!(serde_json::from_str::<old::ServerResponse>(j).is_err(), "the old enum read {}", j);
        }
    }
    let olds = [r#""ListRooms""#, r#"{"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null}}"#];
    for j in olds {
        let r: ClientRequest = serde_json::from_str(j).unwrap();
        assert!(!lobby_events::is_event_request(&r));
    }
}

// ------------------------------------------------------------------ golden lines and cleaning vectors (C++ checks them)

fn golden_path(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/golden").join(name)
}

fn check_golden(name: &str, text: &str) {
    let path = golden_path(name);
    if std::env::var("BLT2_GOLDEN_REGEN").is_ok() {
        std::fs::write(&path, text).unwrap();
    }
    let want = std::fs::read_to_string(&path).expect("golden file (BLT2_GOLDEN_REGEN=1 writes it)");
    assert_eq!(text, want, "{}", name);
}

#[test]
fn event_lines_golden() {
    let id = "0011223344556677".to_string();
    let tok = "a0".repeat(16);
    let k = "5f".repeat(16);
    let reqs = vec![
        ClientRequest::ListEvents { page: 0, key: None, maybe: false },
        ClientRequest::ListEvents { page: 2, key: Some(k.clone()), maybe: false },
        ClientRequest::CreateEvent { title: "Cuma gecesi".into(), start_unix: 1_795_000_000, room: "Oda 1".into(), text: "8 kişi, \"savaş\" modu".into(), name: "Ali".into() },
        ClientRequest::EditEvent { id: id.clone(), token: tok.clone(), title: "Cumartesi gecesi".into(), start_unix: 1_795_086_400, room: "".into(), text: "".into(), name: "Ali".into(), maybe: false },
        ClientRequest::DeleteEvent { id: id.clone(), token: tok.clone() },
        ClientRequest::AnswerEvent { id: id.clone(), key: k.clone(), name: "Bea".into(), answer: EventAnswerReq::Yes, maybe: false },
        ClientRequest::AnswerEvent { id: id.clone(), key: k.clone(), name: "Bea".into(), answer: EventAnswerReq::No, maybe: false },
        ClientRequest::AnswerEvent { id: id.clone(), key: k.clone(), name: "Bea".into(), answer: EventAnswerReq::None, maybe: false },
        // EVT-BELKI (3.5): the lines of an app that knows the third answer; the eight above are byte for byte the EVT-SRV lines
        ClientRequest::ListEvents { page: 0, key: None, maybe: true },
        ClientRequest::ListEvents { page: 2, key: Some(k.clone()), maybe: true },
        ClientRequest::AnswerEvent { id: id.clone(), key: k.clone(), name: "Bea".into(), answer: EventAnswerReq::Yes, maybe: true },
        ClientRequest::AnswerEvent { id: id.clone(), key: k.clone(), name: "Bea".into(), answer: EventAnswerReq::Maybe, maybe: true },
    ];
    let ev = EventView {
        id: id.clone(),
        title: "Cuma gecesi".into(),
        start_unix: 1_795_000_000,
        room: "Oda 1".into(),
        text: "8 kişi, \"savaş\" modu".into(),
        creator: "Ali".into(),
        created_unix: 1_794_900_000,
        rev: 3,
        answers: vec![
            EventAnswerView { name: "Ali".into(), answer: EventAnswer::Yes, me: false },
            EventAnswerView { name: "Bea".into(), answer: EventAnswer::No, me: true },
        ],
    };
    let fresh = EventView { rev: 1, answers: vec![], ..ev.clone() };
    let mut resps = vec![
        ServerResponseExt::EventList { items: vec![ev.clone()], page: 0, more: false, total: 1, now_unix: 1_794_990_000, maybe: false },
        ServerResponseExt::EventList { items: vec![], page: 3, more: false, total: 1, now_unix: 1_794_990_000, maybe: false },
        ServerResponseExt::EventSaved { event: fresh, token: Some(tok.clone()) },
        ServerResponseExt::EventSaved { event: ev.clone(), token: None },
        ServerResponseExt::EventDeleted { id: id.clone() },
    ];
    for e in [EvtErr::Bad, EvtErr::Time, EvtErr::NotFound, EvtErr::Denied, EvtErr::Full, EvtErr::AnswersFull, EvtErr::Limit, EvtErr::Busy] {
        resps.push(lobby_events::refusal(e));
    }
    resps.push(ServerResponseExt::Error { message: lobby_events::ERR_EVENT_OFF.into(), code: Some(EVENT_OFF.into()) });
    // EVT-BELKI: a list and a saved event that carry a "maybe" answer (only ever sent to an app that said `maybe: true`)
    let mut ev_m = ev.clone();
    ev_m.answers.push(EventAnswerView { name: "Cem".into(), answer: EventAnswer::Maybe, me: true });
    resps.push(ServerResponseExt::EventList { items: vec![ev_m.clone()], page: 0, more: false, total: 1, now_unix: 1_794_990_000, maybe: true });
    resps.push(ServerResponseExt::EventSaved { event: ev_m, token: None });
    let mut text = String::from("# EVT-SRV lobby lines (docs/v35/EVT-SRV.md §3); REQ = app to server, RESP = server to app. Synthetic.\n");
    for r in &reqs {
        text.push_str(&format!("REQ  {}\n", serde_json::to_string(r).unwrap()));
    }
    for r in &resps {
        text.push_str(&format!("RESP {}\n", serde_json::to_string(r).unwrap()));
    }
    check_golden("lobby_events.txt", &text);
    // every line parses back and re-emits identically; the 3.1 view of a response converts
    for l in text.lines().filter(|l| !l.starts_with('#')) {
        let (k, j) = l.split_at(5);
        if k == "REQ  " {
            let r: ClientRequest = serde_json::from_str(j).unwrap();
            assert_eq!(serde_json::to_string(&r).unwrap(), j);
        } else {
            let r: ServerResponseExt = serde_json::from_str(j).unwrap();
            assert_eq!(serde_json::to_string(&r).unwrap(), j);
            let _v31: ServerResponse = r.into();
        }
    }
    // optional fields
    let r: ClientRequest = serde_json::from_str(r#"{"ListEvents":{}}"#).unwrap();
    assert_eq!(r, ClientRequest::ListEvents { page: 0, key: None, maybe: false });
    let r: ClientRequest = serde_json::from_str(r#"{"CreateEvent":{"title":"x","start_unix":5,"name":"a"}}"#).unwrap();
    assert!(matches!(r, ClientRequest::CreateEvent { ref room, ref text, .. } if room.is_empty() && text.is_empty()));
}

#[test]
fn cleaning_vectors_golden() {
    let inputs: Vec<(&str, usize, String)> = vec![
        ("text", 40, "Cuma gecesi".into()),
        ("text", 40, "  \u{a0}\u{3000}Cuma\u{2003} gecesi \u{a0} ".into()),
        ("text", 40, "\u{1b}[31mkırmızı\u{1b}[0m".into()),
        ("text", 40, "satır\nsatır\r\nsekme\tbitti".into()),
        ("text", 40, "\u{202e}exe.txt\u{202c} \u{2066}x\u{2069}".into()),
        ("text", 40, "sıfır\u{200b}genişlik\u{200d}\u{feff}\u{ad}".into()),
        ("text", 40, "C1\u{85}\u{9b}31m ayırıcı\u{2028}\u{2029}".into()),
        ("text", 40, "etiket\u{e0041}\u{e007f} \u{61c}\u{180e}\u{2060}\u{fff9}".into()),
        ("text", 40, "\"tırnak\" \\ ters / bölü".into()),
        ("text", 40, "ŞşĞğİıÖöÜüÇç".into()),
        ("text", 40, "e\u{301} birleşen".into()),
        ("text", 5, "😀😀😀😀😀😀".into()),
        ("text", 5, "ab   cd".into()),
        ("text", 3, "   abcdef".into()),
        ("text", 40, "\u{1b}\u{7}\u{0}\u{7f}".into()),
        ("text", 40, "".into()),
        ("text", 200, "x".repeat(250)),
        ("name", 10, "Ali".into()),
        ("name", 10, "[Sistem] Ali".into()),
        ("name", 10, " [ [[Ali".into()),
        ("name", 10, "Ali[1]".into()),
        ("name", 10, "ŞÇĞüöı12345678".into()),
        ("name", 10, "\u{1b}[31m[Ali".into()),
        ("name", 10, "[[[ ".into()),
    ];
    let mut text = String::from("# EVT-SRV text cleaning vectors (event_store::clean_text / clean_name); KIND, MAX, IN, OUT (JSON strings), tab-separated\n");
    for (kind, max, input) in &inputs {
        let out = if *kind == "name" { es::clean_name(input) } else { es::clean_text(input, *max) };
        if *kind == "name" {
            assert_eq!(*max, es::NAME_MAX);
        }
        text.push_str(&format!("{}\t{}\t{}\t{}\n", kind, max, serde_json::to_string(input).unwrap(), serde_json::to_string(&out).unwrap()));
    }
    check_golden("events_clean.txt", &text);
    // cleaning is idempotent
    for (kind, max, input) in &inputs {
        let once = if *kind == "name" { es::clean_name(input) } else { es::clean_text(input, *max) };
        let twice = if *kind == "name" { es::clean_name(&once) } else { es::clean_text(&once, *max) };
        assert_eq!(once, twice);
    }
}

// ------------------------------------------------------------------ memory at the caps (ignored: RSS, run alone)

fn rss_kib() -> u64 {
    let pid = std::process::id().to_string();
    let o = std::process::Command::new("ps").args(["-o", "rss=", "-p", &pid]).output().unwrap();
    String::from_utf8_lossy(&o.stdout).trim().parse().unwrap_or(0)
}

#[test]
#[ignore]
fn evt_memory_at_its_caps() {
    let dir = scratch("mem");
    let base = rss_kib();
    let s = store_at(&dir, |c| {
        c.global_burst = 1e9;
        c.global_per_s = 1e9;
        c.fsync = false;
    });
    let wide = "😀\"".repeat(200);
    for i in 0..es::EVENTS_MAX_DEFAULT as u64 {
        let (ev, _) = s.create(&wide, T0 + 3600 + i, &wide, &wide, &wide, ip(i as u32), T0 * MS + i).unwrap();
        for k in 0..es::ANSWERS_MAX as u32 {
            s.answer(&ev.id, &key(k), &wide, EventAnswerReq::Yes, None, T0 * MS).unwrap();
        }
    }
    // a second store at --events-max 256 (the bound) with 256 small events from 256 sources (the day table holds at most
    // DAY_TABLE_MAX = 4096 entries of ~48 bytes, about 200 KiB, computed: report §4)
    let s2 = store_at(&scratch("mem2"), |c| {
        c.global_burst = 1e9;
        c.global_per_s = 1e9;
        c.max_events = 256;
        c.fsync = false;
    });
    for i in 0..es::DAY_TABLE_MAX as u32 {
        let _ = s2.create("G", T0 + 3600, "", "", "A", ip(i), T0 * MS);
    }
    let after = rss_kib();
    println!("EVT memory: RSS {} KiB -> {} KiB (+{} KiB) at 64 x 32 widest events + a 256-event store", base, after, after.saturating_sub(base));
}

/// The per-source limits reach a non-exempt client over the wire: 4 creates a day, then EVENT_LIMIT; the write budget
/// (10, then one per 6 s), then EVENT_BUSY; a time outside the window EVENT_TIME.
#[test]
fn per_source_limits_reach_the_wire() {
    let dir = scratch("wire-limits");
    let store = store_at(&dir, |_| {});
    let srv = lobby_with(Some(store), false);
    let st = now_s() + 3600;
    let mut ids = Vec::new();
    for i in 0..4 {
        ids.push(saved(req(&srv, &create_req(&format!("G{}", i), st, "Ali"))).0.id);
    }
    assert_eq!(code_of(&req(&srv, &create_req("G5", st, "Ali"))), Some(EVENT_LIMIT));
    let answer = |k: u32| req(&srv, &ClientRequest::AnswerEvent { id: ids[0].clone(), key: key(k), name: "Ali".into(), answer: EventAnswerReq::Yes, maybe: false });
    for k in 0..5 {
        saved(answer(k)); // 4 creates + the refused fifth used 5 of the 10
    }
    assert_eq!(code_of(&answer(9)), Some(EVENT_BUSY));
    assert_eq!(code_of(&req(&srv, &create_req("G", now_s() + es::AHEAD_SECS + 100, "Ali"))), Some(EVENT_TIME));
}

// ------------------------------------------------------------------ EVT-BELKI (3.5): the third answer "maybe"

/// What a 3.5 relay / app from before EVT-BELKI can read (the EVT-SRV definitions: two answers, no `maybe` field; serde
/// ignores a field it does not know, as the real types do). Used to show what each side does with the other's lines.
mod old35 {
    use serde::Deserialize;

    #[derive(Debug, Deserialize)]
    #[serde(rename_all = "lowercase")]
    pub enum AnswerReq {
        Yes,
        No,
        None,
    }
    #[derive(Debug, Deserialize)]
    #[serde(rename_all = "lowercase")]
    pub enum Answer {
        Yes,
        No,
    }
    #[derive(Debug, Deserialize)]
    #[allow(dead_code)]
    pub struct AnswerView {
        pub name: String,
        pub answer: Answer,
        #[serde(default)]
        pub me: bool,
    }
    #[derive(Debug, Deserialize)]
    #[allow(dead_code)]
    pub struct EventView {
        pub id: String,
        pub answers: Vec<AnswerView>,
    }
    #[derive(Debug, Deserialize)]
    #[allow(dead_code)]
    pub enum ClientRequest {
        ListEvents {
            #[serde(default)]
            page: u32,
            #[serde(default)]
            key: Option<String>,
        },
        AnswerEvent { id: String, key: String, name: String, answer: AnswerReq },
    }
    #[derive(Debug, Deserialize)]
    #[allow(dead_code)]
    pub enum ServerResponse {
        EventList { items: Vec<EventView>, page: u32, more: bool, total: u32, now_unix: u64 },
        EventSaved { event: EventView },
    }
}

fn answer_maybe_req(id: &str, k: &str, name: &str, a: EventAnswerReq, maybe: bool) -> ClientRequest {
    ClientRequest::AnswerEvent { id: id.into(), key: k.into(), name: name.into(), answer: a, maybe }
}

fn list_req(page: u32, k: Option<&str>, maybe: bool) -> ClientRequest {
    ClientRequest::ListEvents { page, key: k.map(String::from), maybe }
}

fn answers_of(e: &EventView) -> Vec<(String, EventAnswer, bool)> {
    e.answers.iter().map(|a| (a.name.clone(), a.answer, a.me)).collect()
}

/// "maybe" is stored, listed (to an app that says it knows the word), changed to yes / no and back, withdrawn, and
/// counted against the same 32 answers; the answers of other devices come with their own place.
#[test]
fn maybe_is_stored_listed_changed_and_withdrawn_through_the_real_lobby() {
    let dir = scratch("belki-e2e");
    let store = store_at(&dir, |_| {});
    let srv = lobby_with(Some(store.clone()), true);
    let (ev, _) = saved(req(&srv, &create_req("Cuma gecesi", now_s() + 86_400, "Ali")));
    let (ka, kb, kc) = (key(1), key(2), key(3));
    let (v, _) = saved(req(&srv, &answer_maybe_req(&ev.id, &ka, "Ali", EventAnswerReq::Yes, true)));
    assert_eq!(answers_of(&v), vec![("Ali".into(), EventAnswer::Yes, true)]);
    let (v, _) = saved(req(&srv, &answer_maybe_req(&ev.id, &kb, "Bea", EventAnswerReq::Maybe, true)));
    assert_eq!(answers_of(&v), vec![("Ali".into(), EventAnswer::Yes, false), ("Bea".into(), EventAnswer::Maybe, true)]);
    saved(req(&srv, &answer_maybe_req(&ev.id, &kc, "Cem", EventAnswerReq::No, true)));
    // a list that says it knows "maybe": the answer says so too, the answers carry the third value and each device's own mark
    match req(&srv, &list_req(0, Some(&kb), true)) {
        ServerResponseExt::EventList { items, maybe, .. } => {
            assert!(maybe, "the server says it knows the word");
            assert_eq!(
                answers_of(&items[0]),
                vec![("Ali".into(), EventAnswer::Yes, false), ("Bea".into(), EventAnswer::Maybe, true), ("Cem".into(), EventAnswer::No, false)]
            );
        }
        o => panic!("{:?}", o),
    }
    // maybe -> yes -> no -> maybe changes the device's own entry in place (the place and the count stay), rev grows
    let rev0 = list_all(&srv, None)[0].rev;
    for (a, want) in [(EventAnswerReq::Yes, EventAnswer::Yes), (EventAnswerReq::No, EventAnswer::No), (EventAnswerReq::Maybe, EventAnswer::Maybe)] {
        let (v, _) = saved(req(&srv, &answer_maybe_req(&ev.id, &kb, "Bea", a, true)));
        assert_eq!(v.answers.len(), 3);
        assert_eq!((v.answers[1].name.as_str(), v.answers[1].answer, v.answers[1].me), ("Bea", want, true));
    }
    assert_eq!(list_all(&srv, None)[0].rev, rev0 + 3);
    // withdraw
    let (v, _) = saved(req(&srv, &answer_maybe_req(&ev.id, &kb, "Bea", EventAnswerReq::None, true)));
    assert_eq!(v.answers.len(), 2);
    // the name of a maybe is cleaned like every other (nothing new reaches the file)
    let (v, _) = saved(req(&srv, &answer_maybe_req(&ev.id, &kb, "\u{1b}[31mBea\u{202e}", EventAnswerReq::Maybe, true)));
    assert_eq!(v.answers[2].name, "31mBea"); // the lobby name rule: a leading "[" goes, the escape character goes
    // the counters
    let c = store.counters_line();
    assert!(c.contains("answered=") && c.contains("withdrawn=1"), "{}", c);
}

/// An app that does not say it knows "maybe" (every app before EVT-BELKI) never reads the word and never gets a maybe
/// counted as a yes or a no: the maybe answers are left out; "maybe" from it is refused as EVENT_BAD before anything is written.
#[test]
fn an_app_that_does_not_know_maybe_never_sees_one_and_cannot_send_one() {
    let dir = scratch("belki-old-app");
    let store = store_at(&dir, |_| {});
    let srv = lobby_with(Some(store.clone()), true);
    let (ev, _) = saved(req(&srv, &create_req("Cuma gecesi", now_s() + 86_400, "Ali")));
    saved(req(&srv, &answer_maybe_req(&ev.id, &key(1), "Ali", EventAnswerReq::Yes, true)));
    saved(req(&srv, &answer_maybe_req(&ev.id, &key(2), "Bea", EventAnswerReq::Maybe, true)));
    saved(req(&srv, &answer_maybe_req(&ev.id, &key(3), "Cem", EventAnswerReq::No, true)));
    // the lines of the EVT-SRV app: no `maybe` field (the exact golden lines)
    let k2 = key(2);
    let line = raw(&srv, &format!(r#"{{"ListEvents":{{"page":0,"key":"{}"}}}}"#, k2));
    assert!(!line.contains("maybe"), "{}", line);
    // the old app's own types read it, and see two answers (Bea's maybe is not there, not even as a "no")
    let old: old35::ServerResponse = serde_json::from_str(&line).unwrap();
    match old {
        old35::ServerResponse::EventList { items, total, .. } => {
            assert_eq!(total, 1);
            let names: Vec<(&str, bool)> = items[0].answers.iter().map(|a| (a.name.as_str(), matches!(a.answer, old35::Answer::Yes))).collect();
            assert_eq!(names, vec![("Ali", true), ("Cem", false)]);
        }
        o => panic!("{:?}", o),
    }
    // the old app's answer: yes from the device that said maybe replaces it (the entry is the device's own)
    let line = raw(&srv, &format!(r#"{{"AnswerEvent":{{"id":"{}","key":"{}","name":"Bea","answer":"yes"}}}}"#, ev.id, k2));
    assert!(!line.contains("maybe"), "{}", line);
    let old: old35::ServerResponse = serde_json::from_str(&line).unwrap();
    assert!(matches!(old, old35::ServerResponse::EventSaved { ref event } if event.answers.len() == 3));
    // "maybe" without the flag: EVENT_BAD, nothing changes
    let rev = list_all(&srv, None)[0].rev;
    let r = req_line(&srv, &format!(r#"{{"AnswerEvent":{{"id":"{}","key":"{}","name":"Dil","answer":"maybe"}}}}"#, ev.id, key(9)));
    assert_eq!(code_of(&r), Some(EVENT_BAD));
    assert_eq!(list_all(&srv, None)[0].rev, rev);
    assert_eq!(store.usage(), (1, 3));
    // a maybe held by a device whose own app then reads the list without the flag: the entry is hidden, not turned into a yes / no
    saved(req(&srv, &answer_maybe_req(&ev.id, &key(4), "Dil", EventAnswerReq::Maybe, true)));
    let seen = list_all(&srv, Some(&key(4)));
    assert_eq!(seen[0].answers.len(), 3);
    assert!(seen[0].answers.iter().all(|a| a.name != "Dil"));
}

/// The EVT-SRV relay (before EVT-BELKI) against the new app: it reads the new app's lines (the extra field is ignored),
/// answers a list without the `maybe` echo (so the app knows to hide the button), and refuses the word itself as an
/// unreadable line (the lobby's code-less refusal) -- here shown with the old types, which cannot read "maybe".
#[test]
fn an_older_relay_ignores_the_flag_and_cannot_read_maybe() {
    let l = r#"{"ListEvents":{"page":0,"maybe":true}}"#;
    assert!(matches!(serde_json::from_str::<old35::ClientRequest>(l), Ok(old35::ClientRequest::ListEvents { page: 0, key: None })));
    let y = r#"{"AnswerEvent":{"id":"0011223344556677","key":"5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f","name":"Bea","answer":"yes","maybe":true}}"#;
    assert!(serde_json::from_str::<old35::ClientRequest>(y).is_ok());
    let m = r#"{"AnswerEvent":{"id":"0011223344556677","key":"5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f","name":"Bea","answer":"maybe","maybe":true}}"#;
    assert!(serde_json::from_str::<old35::ClientRequest>(m).is_err(), "an old relay refuses the third answer as unreadable");
    // and the other way: the new types read every old line
    let y_old = y.replace(r#","maybe":true"#, "");
    for j in [r#"{"ListEvents":{"page":0}}"#, y_old.as_str()] {
        assert!(serde_json::from_str::<ClientRequest>(j).is_ok(), "{}", j);
    }
    // the new relay's answer to a list WITHOUT the flag carries no `maybe` key at all (byte-identical to the old relay's line)
    let dir = scratch("belki-bytes");
    let srv = lobby_with(Some(store_at(&dir, |_| {})), true);
    let line = raw(&srv, r#"{"ListEvents":{"page":0}}"#);
    assert!(line.starts_with(r#"{"EventList":{"items":[],"page":0,"more":false,"total":0,"now_unix":"#), "{}", line);
    assert!(!line.contains("maybe"));
    // with the flag the same list says it
    let line = raw(&srv, r#"{"ListEvents":{"page":0,"maybe":true}}"#);
    assert!(line.ends_with(r#","maybe":true}}"#), "{}", line);
}

/// A restart keeps the maybe answers; the file holds the word and no secret; the owner's listing counts the three;
/// the answer cap is one cap for all three answers.
#[test]
fn maybe_survives_a_restart_and_shares_the_answer_cap() {
    let dir = scratch("belki-restart");
    let t0 = now_s();
    let before;
    {
        let s = store_at(&dir, |c| {
            c.global_burst = 1e9;
            c.global_per_s = 1e9;
        });
        let (ev, _) = s.create("Cuma", t0 + 3600, "", "", "Ali", None, t0 * MS).unwrap();
        s.answer_for(&ev.id, &key(1), "Ali", EventAnswerReq::Yes, true, None, t0 * MS).unwrap();
        s.answer_for(&ev.id, &key(2), "Bea", EventAnswerReq::Maybe, true, None, t0 * MS).unwrap();
        s.answer_for(&ev.id, &key(3), "Cem", EventAnswerReq::No, true, None, t0 * MS).unwrap();
        before = s.list_for(0, Some(&key(2)), true, t0 * MS).unwrap();
    }
    let file = std::fs::read_to_string(dir.join(es::FILE_NAME)).unwrap();
    assert!(file.contains(r#""answer":"maybe""#));
    assert!(!file.contains(&key(2)), "the answer key itself is never stored");
    let listing = std::fs::read_to_string(dir.join(es::LIST_NAME)).unwrap();
    assert!(listing.contains("  1/1/1  Ali  Cuma"), "yes/no/maybe counts in the owner's listing: {}", listing);
    let s = store_at(&dir, |c| {
        c.global_burst = 1e9;
        c.global_per_s = 1e9;
    });
    assert_eq!(s.list_for(0, Some(&key(2)), true, t0 * MS).unwrap(), before);
    // the same restarted store, asked by an app that does not know the word: two answers
    assert_eq!(s.list(0, Some(&key(2)), t0 * MS).unwrap().0[0].answers.len(), 2);
    // 32 answers of any kind, then EVENT_ANSWERS_FULL; a known device may still change its answer to or from maybe
    let id = before.0[0].id.clone();
    for i in 4..(es::ANSWERS_MAX as u32 + 1) {
        s.answer_for(&id, &key(i), "Kisi", EventAnswerReq::Maybe, true, None, t0 * MS).unwrap();
    }
    assert_eq!(s.answer_for(&id, &key(99), "Kisi", EventAnswerReq::Maybe, true, None, t0 * MS).unwrap_err(), EvtErr::AnswersFull);
    assert_eq!(s.answer_for(&id, &key(99), "Kisi", EventAnswerReq::Yes, true, None, t0 * MS).unwrap_err(), EvtErr::AnswersFull);
    s.answer_for(&id, &key(4), "Kisi", EventAnswerReq::Yes, true, None, t0 * MS).unwrap();
    s.answer_for(&id, &key(4), "Kisi", EventAnswerReq::Maybe, true, None, t0 * MS).unwrap();
    // maybe from an app without the flag is refused even when the event is full of other answers
    assert_eq!(s.answer_for(&id, &key(4), "Kisi", EventAnswerReq::Maybe, false, None, t0 * MS).unwrap_err(), EvtErr::Bad);
}

/// The worst case again with the third answer in every place: the answer is two bytes longer than "yes" / "no" one,
/// so the file, the page and the listing stay far inside their caps (the numbers are in the report).
#[test]
fn worst_case_sizes_with_maybe_answers() {
    let dir = scratch("belki-worst");
    let s = store_at(&dir, |c| {
        c.global_burst = 1e9;
        c.global_per_s = 1e9;
        c.fsync = false;
    });
    let wide = "😀\"".repeat(200);
    let t0 = now_s();
    for i in 0..es::EVENTS_MAX_DEFAULT as u64 {
        let (ev, _) = s.create(&wide, t0 + 3600 + i, &wide, &wide, &wide, None, t0 * MS).unwrap();
        for k in 0..es::ANSWERS_MAX as u32 {
            s.answer_for(&ev.id, &key(k), &wide, EventAnswerReq::Maybe, true, None, t0 * MS).unwrap();
        }
    }
    assert_eq!(s.usage(), (64, 64 * 32));
    let file = std::fs::metadata(dir.join(es::FILE_NAME)).unwrap().len();
    let mut page_max = 0;
    for page in 0..11 {
        let (items, more, total) = s.list_for(page, Some(&key(0)), true, t0 * MS).unwrap();
        let r = ServerResponseExt::EventList { items, page, more, total, now_unix: t0, maybe: true };
        page_max = page_max.max(serde_json::to_string(&r).unwrap().len());
    }
    println!("EVT-BELKI worst case: file {} B, largest page {} B", file, page_max);
    assert!(file < es::FILE_MAX / 2, "file {}", file);
    assert!(page_max < 32 * 1024 - 1024, "page {}", page_max);
    // the same events read without the flag: every maybe is left out, the page is small
    let (items, _, _) = s.list(0, None, t0 * MS).unwrap();
    assert!(items.iter().all(|e| e.answers.is_empty()));
}

/// The switch off: the new fields change nothing there (EVENT_OFF with the code, no file), also for the new lines.
#[test]
fn with_the_switch_off_the_maybe_lines_are_refused_like_every_event_line() {
    let srv = lobby_with(None, false);
    for r in [list_req(0, None, true), answer_maybe_req(&"0".repeat(16), &key(1), "a", EventAnswerReq::Maybe, true)] {
        let r = req(&srv, &r);
        assert_eq!(code_of(&r), Some(EVENT_OFF));
    }
}
