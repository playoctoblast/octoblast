//! 3.7 Z-SUNUCU (row O-054, rulings 453-458): the commentator's wire types: the versioned, bounded list of moments an app
//! sends, the key of a moment, and the check of one written line. The protocol is `docs/v37/SPIKER_PROTOCOL.md`; its golden
//! vectors are `tests/golden/lobby_spiker.txt` (the lobby lines), `spiker_keys.txt` (list -> keys) and `spiker_check.txt`
//! (the line check, shared with `net/spiker/blt2_spiker.py` and, later, the app).
//!
//! Nothing here is text from the client: every field of a [`Moment`] is a number. Names come from the server's own record.

use serde::{Deserialize, Serialize};

/// The list version this server takes; `ReplayList.spiker` says it (absent = a server without the feature).
pub const LIST_V: u32 = 1;
/// Moments in one list at most.
pub const MOMENTS_MAX: usize = 64;
/// The lobby's request-line cap for a SpikerWrite (64 worst-case moments with twelve facts of [`FACTS`] are 15.4 KiB).
pub const LINE_CAP: usize = 16 * 1024;
pub const GAMES_MAX: u32 = 64;
pub const ROUNDS_MAX: u32 = 99;
/// Seconds since the round began.
pub const SECS_MAX: u32 = 999;
/// `app20/app/replay/highlights.h` Kind, frozen here as the protocol's numbers.
pub const KIND_MAX: u32 = 16;
pub const KINDS_MAX: usize = 8;
pub const HITS_MAX: usize = 8;
pub const FACTS_MAX: usize = 12;
/// `h`'s first number when nobody in particular did it.
pub const NOBODY: u32 = 8;
pub const KIND_SCRAMBLE: u32 = 8;
/// Set numbers a moment may lie behind the server's own recording (a device's recording can be a little longer): 60 s.
pub const N_SLACK: u32 = 3600;

/// (code, least value, greatest value) of the facts; docs/v37/SPIKER_PROTOCOL.md §3. A code that is not here is a newer app's: it is
/// handed on as it is and the writing program leaves out what it does not know either.
pub const FACTS: [(u32, u32, u32); 19] = [
    (1, 0, 31),  // tiles between who did it and the first victim
    (2, 0, 31),  // tiles from the first victim to the exit
    (3, 0, 7),   // seat that stood on the exit
    (4, 0, 7),   // seat that waited beside the exit
    (5, 1, 1),   // the key stayed on the ground
    (6, 2, 99),  // how often the key changed hands
    (7, 0, 7),   // seat that is the last one standing
    (8, 0, 8),   // players still alive afterwards
    (9, 1, 1),   // the bomb lay between the two
    (10, 0, 7),  // seat that was far away and had no part in it
    (11, 2, 99), // kicks and throws of the bomb
    (12, 0, 50), // tenths of a second from the steal to the exit
    (13, 0, 7),  // seat that had stolen the key
    (14, 0, 7),  // seat that had the key when it died
    (15, 2, 8),  // players queueing at the exit
    (16, 0, 3),  // where the fire came from as the first victim sees it on the screen: 0 left, 1 right, 2 top, 3 bottom
    (17, 0, 2),  // the round after the moment: 0 goes on, 1 ended by this exit, 2 ended without an exit
    (18, 0, 7),  // seat the key was stolen from
    (19, 0, 799), // 100 * seat + rounds that seat had won in this game before this round
];

/// The seat a fact names.
fn fact_seat(f: &[u32; 2]) -> Option<u32> {
    match f[0] {
        3 | 4 | 7 | 10 | 13 | 14 | 18 => Some(f[1]),
        19 => Some(f[1] / 100),
        _ => None,
    }
}

/// One moment of the list. All numbers; a number outside its range makes the whole list `SPIKER_BAD`.
#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq, Eq)]
pub struct Moment {
    /// the game of the recording, 1.. in order (a recording with one game: 1)
    pub g: u32,
    /// the round, 1..
    pub r: u32,
    /// the set number (DataSharing n) of the moment's last event
    pub n: u32,
    /// seconds since the round began
    pub s: u32,
    /// kinds, in time order, each once
    pub k: Vec<u32>,
    /// [who, whom] of every death of the moment, in time order; who = whom: his own bomb; who = 8: nobody in particular
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub h: Vec<[u32; 2]>,
    /// the seat that went through the exit
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub x: Option<u32>,
    /// the ordinal of a key scramble in its round, 1..=9 (only a moment without a death and without an exit needs it)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub o: Option<u32>,
    /// the seats that were computer players at that moment (bit = seat)
    #[serde(default, skip_serializing_if = "is_zero")]
    pub c: u32,
    /// optional facts: [code, value]
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub f: Vec<[u32; 2]>,
}

fn is_zero(v: &u32) -> bool {
    *v == 0
}

/// One written line: the moment's key, the seat that says it (only in a style whose lines are a player's own words) and the two texts.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Line {
    pub k: String,
    /// 0..=7; anything else in its place reads as "nobody named": the line stays
    #[serde(default, skip_serializing_if = "Option::is_none", deserialize_with = "seat_or_none")]
    pub s: Option<u32>,
    pub tr: String,
    pub en: String,
}

fn seat_or_none<'de, D: serde::Deserializer<'de>>(d: D) -> Result<Option<u32>, D::Error> {
    Ok(serde_json::Value::deserialize(d)?.as_u64().filter(|s| *s < NOBODY as u64).map(|s| s as u32))
}

/// A style's code: a short plain word. Which styles there are is known in ONE place, `net/spiker/istem.json`: the server and the app
/// take any (a style that comes or goes needs no new server, and lines written in one that is gone stay readable).
pub fn style_ok(s: &str) -> bool {
    (1..=32).contains(&s.len()) && s.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_' || b == b'-')
}

impl Moment {
    /// Every number in its range, and enough to make a key.
    pub fn valid(&self) -> bool {
        let ranges = (1..=GAMES_MAX).contains(&self.g) && (1..=ROUNDS_MAX).contains(&self.r) && self.s <= SECS_MAX && self.c <= 0xFF;
        let kinds = (1..=KINDS_MAX).contains(&self.k.len())
            && self.k.iter().all(|k| *k <= KIND_MAX)
            && self.k.iter().enumerate().all(|(i, k)| !self.k[..i].contains(k));
        let hits = self.h.len() <= HITS_MAX
            && self.h.iter().all(|h| h[0] <= NOBODY && h[1] < NOBODY)
            && self.h.iter().enumerate().all(|(i, h)| self.h[..i].iter().all(|o| o[1] != h[1]));
        let facts = self.f.len() <= FACTS_MAX
            && self.f.iter().all(|f| FACTS.iter().all(|(c, lo, hi)| f[0] != *c || (*lo..=*hi).contains(&f[1])))
            && self.f.iter().enumerate().all(|(i, f)| !self.f[..i].contains(f));
        let exit = self.x.is_none_or(|x| x < NOBODY);
        let ord = self.o.is_none_or(|o| (1..=9).contains(&o) && self.k.contains(&KIND_SCRAMBLE));
        ranges && kinds && hits && facts && exit && ord && self.key().is_some()
    }

    /// Every seat the moment names (bit = seat): who did it, who died, who left, the seats of its facts. One of them may speak its line.
    pub fn seats(&self) -> u32 {
        let of = self.h.iter().flatten().copied().chain(self.x).chain(self.f.iter().filter_map(fact_seat));
        of.filter(|s| *s < NOBODY).fold(0, |m, s| m | 1 << s)
    }

    /// The moment's key, "g<game>r<round>" and what the moment is about, by facts that do not move with the clock:
    /// "d<seat>" the lowest seat that died in it, else "x" its round's exit, else "k<ordinal>" the round's key scramble.
    pub fn key(&self) -> Option<String> {
        let what = if let Some(d) = self.h.iter().map(|h| h[1]).min() {
            format!("d{d}")
        } else if self.x.is_some() {
            "x".to_string()
        } else {
            format!("k{}", self.o?)
        };
        Some(format!("g{}r{}{}", self.g, self.r, what))
    }
}

/// A whole list: its version, 1..=64 valid moments, in time order, no key twice, none far behind the recording's end.
pub fn list_valid(v: u32, m: &[Moment], sets: u32) -> bool {
    v == LIST_V
        && (1..=MOMENTS_MAX).contains(&m.len())
        && m.iter().all(|x| x.valid() && x.n < sets.saturating_add(N_SLACK))
        && m.windows(2).all(|w| (w[0].g, w[0].r, w[0].n) <= (w[1].g, w[1].r, w[1].n))
        && keys(m).is_some()
}

/// The keys of a list, or None when one is missing or comes twice.
pub fn keys(m: &[Moment]) -> Option<Vec<String>> {
    let mut out: Vec<String> = Vec::with_capacity(m.len());
    for x in m {
        let k = x.key()?;
        if out.contains(&k) {
            return None;
        }
        out.push(k);
    }
    Some(out)
}

/// Letters of one line at most (Unicode scalar values, spaces included).
pub const TEXT_MAX: usize = 45;

fn char_ok(c: char) -> bool {
    let u = c as u32;
    c.is_ascii_alphanumeric()
        || " .,!?:;'\"()-+/%&".contains(c)
        || ((0xC0..=0x24F).contains(&u) && u != 0xD7 && u != 0xF7)
        || matches!(u, 0xAB | 0xBB | 0x2013 | 0x2014 | 0x2018 | 0x2019 | 0x201C | 0x201D | 0x2026)
}

/// One text of a line, as it will stand on the screen. Nothing is repaired: a text that fails is left out.
/// 1..=45 characters, no space at either end, at least one letter; every character a Latin letter, a digit or plain
/// punctuation, or one that occurs in a player's name of the match and is not a control, bidi or zero-width character;
/// no link ("//", "www.", a dot between a letter or digit and two letters); no seat code of the prompt (P1..P8, B1..B8).
pub fn text_ok(s: &str, names: &[String]) -> bool {
    let v: Vec<char> = s.chars().collect();
    if v.is_empty() || v.len() > TEXT_MAX || v[0] == ' ' || v[v.len() - 1] == ' ' || !v.iter().any(|c| c.is_alphabetic()) {
        return false;
    }
    if v.iter().any(|c| crate::event_store::is_dropped(*c) || !(char_ok(*c) || names.iter().any(|n| n.contains(*c)))) {
        return false;
    }
    let low: String = s.to_ascii_lowercase();
    if low.contains("//") || low.contains("www.") {
        return false;
    }
    for i in 1..v.len().saturating_sub(2) {
        if v[i] == '.' && v[i - 1].is_alphanumeric() && v[i + 1].is_ascii_alphabetic() && v[i + 2].is_ascii_alphabetic() {
            return false;
        }
    }
    // a bare seat code: the model wrote the prompt's code instead of the name
    let word = |c: Option<&char>| c.is_some_and(|c| c.is_alphanumeric());
    for i in 0..v.len().saturating_sub(1) {
        let code = matches!(v[i], 'P' | 'B') && ('1'..='8').contains(&v[i + 1]) && !word(v.get(i + 2)) && !(i > 0 && word(v.get(i - 1)));
        if code && !names.iter().any(|n| n.contains(&v[i..=i + 1].iter().collect::<String>())) {
            return false;
        }
    }
    true
}

/// The lines of an answer that may be kept: of a key of the list, the first of its key, both texts good; in the list's order.
pub fn good_lines(keys: &[String], got: &[Line], names: &[String]) -> Vec<Line> {
    keys.iter().filter_map(|k| got.iter().find(|l| l.k == *k)).filter(|l| text_ok(&l.tr, names) && text_ok(&l.en, names)).cloned().collect()
}
