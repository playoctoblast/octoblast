//! 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`): the cast forwarder's rules, the reference the C++ twin
//! (`app20/lansrv/src/cast_fwd.{h,cpp}`, raw records; the app's forwarder uses it) follows record for record.
//!
//! The LAN host's app watches its own LAN relay as a spectator (FROM_START) and gets the room's records in R order. The
//! forwarder keeps the ones a watcher needs (SPEC_OPEN, SPEC_ASSOC, SPEC_SETUP, SPEC_SETS and the match events CLOSE,
//! JOIN, LEFT, K1, HOST_STATUE, PARENT_LOST) and queues them, unchanged, on its uplink session to the internet relay (the
//! cast source, `crate::relay::spect::cast`).
//!
//! It never slows the LAN match: the local spectator session acks everything it receives whatever the uplink does (the
//! LAN relay's spectator fan-out runs after the members' datagrams and never changes them, SEY-5), and what the uplink
//! cannot take waits here, at most [`FWD_QUEUE_MAX`] bytes. Past that (a stalled or very slow uplink) the waiting records
//! are dropped and so is the rest of that DataSharing session: forwarding starts again with the next SPEC_OPEN, so the
//! internet watchers see the current game end and the next one from its start (the relay closes a session whose stream
//! stopped; a gap is never stored). The same happens after the uplink session itself was lost ([`CastFwd::link_lost`]).

use std::collections::VecDeque;

use crate::spect_wire::*;
use crate::transport::Link;

/// Records waiting for the uplink's R window, in bytes, at most.
pub const FWD_QUEUE_MAX: usize = 4 << 20;

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct FwdCounters {
    pub records_in: u64,
    pub records_up: u64,
    pub bytes_up: u64,
    pub dropped: u64,
    pub overflows: u64,
    pub skipped: u64,
}

#[derive(Default)]
pub struct CastFwd {
    pending: VecDeque<(u8, Vec<u8>)>,
    pending_bytes: usize,
    /// drop everything until the next SPEC_OPEN
    skip: bool,
    pub counters: FwdCounters,
}

/// A record the cast carries: the stream of a DataSharing session (the LAN relay's words to its own spectator, ROOM_END,
/// NO_HISTORY, the REJOIN events, are not the game's).
pub fn forwarded(rec: &SpectRecord) -> bool {
    match rec {
        SpectRecord::Open(_) | SpectRecord::Assoc(_) | SpectRecord::Setup(_) | SpectRecord::Sets(_) => true,
        SpectRecord::Event(e) => matches!(e.kind, ev::CLOSE | ev::JOIN | ev::LEFT | ev::K1 | ev::HOST_STATUE | ev::PARENT_LOST),
        SpectRecord::Req(_) => false,
    }
}

impl CastFwd {
    pub fn new() -> Self {
        Self::default()
    }

    /// One record of the local spectator session, in R order.
    pub fn push(&mut self, rec: &SpectRecord) {
        self.counters.records_in += 1;
        if !forwarded(rec) {
            return;
        }
        if self.skip {
            if !matches!(rec, SpectRecord::Open(_)) {
                self.counters.skipped += 1;
                return;
            }
            self.skip = false;
        }
        let body = rec.encode_body();
        if self.pending_bytes + body.len() > FWD_QUEUE_MAX {
            self.overflow();
            return;
        }
        self.pending_bytes += body.len();
        self.pending.push_back((rec.rtype(), body));
    }

    fn overflow(&mut self) {
        self.counters.overflows += 1;
        self.counters.dropped += self.pending.len() as u64 + 1;
        self.pending.clear();
        self.pending_bytes = 0;
        self.skip = true;
    }

    /// The uplink session was lost (BYE, timeout, a new session): what it had not delivered is gone, so the rest of the
    /// current DataSharing session is dropped too.
    pub fn link_lost(&mut self) {
        self.counters.dropped += self.pending.len() as u64;
        self.pending.clear();
        self.pending_bytes = 0;
        self.skip = true;
    }

    /// Move waiting records into the uplink's R window (as many as it takes now).
    pub fn pump(&mut self, link: &mut Link, now: u64) {
        while let Some((t, b)) = self.pending.front() {
            if link.queue_r_raw(*t, b, 0, now).is_err() {
                break;
            }
            self.counters.records_up += 1;
            self.counters.bytes_up += b.len() as u64;
            self.pending_bytes -= b.len();
            self.pending.pop_front();
        }
    }

    pub fn pending_bytes(&self) -> usize {
        self.pending_bytes
    }

    pub fn skipping(&self) -> bool {
        self.skip
    }
}
