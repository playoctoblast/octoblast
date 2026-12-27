//! SEY-7 / K11 (from SEC-2, mirrors SEY-6 KI-3): the spectator HELLO (`relay::spect::spect_hello`) follows SEC-5's two
//! HELLO rules, as the members' HELLO does (`tests/relay_scenarios.rs`):
//!
//! 1. the per-ticket verified-HELLO bucket is charged only AFTER the tag verified; HELLOs whose tag fails are charged to
//!    a separate failed-tag budget (peeked before the check, for every source), so forged HELLOs naming a known ticket
//!    id bound the tag checks (burst 20, 10/s) without eating the holder's verified-HELLO budget;
//! 2. on the dedicated relay a HELLO whose `client_time_ms` is more than `hello_future_ms` (15 min) ahead of the relay's
//!    clock is answered REJECT STALE_HELLO and never stored (so it cannot lock the holder out); `hello_future_ms` 0
//!    (the LAN relay's value) leaves the bound off.

use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::client::{Client, ClientConfig};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LPolicy, Relay, RelayConfig};
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::spect_wire::*;

const SECRET: &[u8] = b"spect hello hardening";
const WATCH: [u8; 8] = *b"WATCH-K1";
const ROM: [u8; 20] = [0x5A; 20];

struct Rig {
    relay: Relay,
    room: u32,
    member: Client,
    now: u64,
}

impl Rig {
    fn new(cfg: RelayConfig) -> Rig {
        let mut cfg = cfg;
        cfg.spectate = true;
        cfg.l_policy = LPolicy::Fixed(3);
        let mut relay = Relay::new_seeded(cfg, 7);
        relay.spect_seed(8);
        let room = relay.open_room(1, "K11", &[(Ticket::dev(SECRET, "K11", 0), 0, 0)], 600_000_000, true);
        assert!(relay.set_spect(room, WATCH, host_engine::INTERP));
        let mut cc = ClientConfig::new(Ticket::dev(SECRET, "K11", 0), 0x100, 10);
        cc.build_hash = [0x77; 8];
        cc.rom_sha1 = ROM;
        let mut rig = Rig { relay, room, member: Client::new(cc), now: 1_000 };
        rig.run(200_000, &mut []);
        rig
    }

    fn run(&mut self, us: u64, specs: &mut [(SocketAddr, &mut SpectClient)]) {
        let end = self.now + us;
        let maddr = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 7, 0, 1)), 21000);
        while self.now < end {
            let now = self.now;
            for d in self.member.poll(now) {
                self.relay.on_datagram(now, maddr, &d);
            }
            for (a, s) in specs.iter_mut() {
                for d in s.poll(now) {
                    self.relay.on_datagram(now, *a, &d);
                }
            }
            self.relay.poll(now);
            self.relay.flush(now);
            for o in self.relay.take_out() {
                if o.dst == maddr {
                    self.member.on_datagram(now, &o.bytes);
                } else if let Some((_, s)) = specs.iter_mut().find(|(a, _)| *a == o.dst) {
                    s.on_datagram(now, &o.bytes);
                }
            }
            self.now += 1_000;
        }
    }
}

fn spect_ticket() -> Ticket {
    Ticket::dev(SECRET, "SPECT", 0)
}

fn src(k: u32) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 8, (k / 200) as u8, (k % 200) as u8 + 1)), 22000)
}

fn forged(ticket_id: [u8; 16], sid: u64, t_ms: u64) -> Vec<u8> {
    let wrong = Ticket { id: ticket_id, secret: [0x42; 32] };
    let keys = wrong.session_keys(sid);
    let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1, r_ack: 0, r_sack: 0, t_tx: 1, t_echo: 0, t_held: 0 };
    let hello = SpectHello { proto: PROTO_VERSION, ticket_id, watch8: WATCH, rom_sha1: ROM, client_time_ms: t_ms };
    hello_datagram(&h, &hello, &keys.c2s)
}

fn client(sid: u64, t_ms: u64) -> SpectClient {
    SpectClient::new(SpectClientConfig::new(spect_ticket(), sid, t_ms, WATCH, ROM))
}

/// Rule 1a: forged HELLOs on a known spectator ticket id: the tag checks are bounded by the failed-tag budget (burst
/// 20), the rest is refused before any key derivation, and the real holder gets in once the budget has refilled.
#[test]
fn forged_spectator_hellos_are_bounded_and_do_not_lock_the_holder_out() {
    let mut rig = Rig::new(RelayConfig::dedicated());
    let t = spect_ticket();
    assert!(rig.relay.add_spectator(rig.now, rig.room, 0, t.clone()));
    let before = rig.relay.spect_counters().clone();
    for k in 0..200u32 {
        rig.relay.on_datagram(rig.now, src(k), &forged(t.id, 0xF000 + k as u64, 99));
    }
    let c = rig.relay.spect_counters();
    assert_eq!(c.hello_bad_tag - before.hello_bad_tag, 20, "the failed-tag budget (burst 20) bounds the tag checks");
    assert_eq!(c.hello_rate_limited - before.hello_rate_limited, 180);
    // the holder reconnects: its first HELLO meets the empty budget, a retransmission after the refill (10/s) gets in
    let mut me = client(0x9001, 500);
    rig.run(1_500_000, &mut [(SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, 1)), 23000), &mut me)]);
    assert_eq!(me.state, SpectClientState::Established, "the holder is not locked out by the flood");
    assert_eq!(rig.relay.spect_counters().hello_ok, 1);
}

/// Rule 1b: a forged HELLO is charged to the failed-tag budget only. 19 forged HELLOs leave one failed-tag charge and
/// the holder's verified-HELLO bucket untouched: the holder then makes five verified HELLOs in a row (a new session
/// each, replacing the last). Before K11 the forged HELLOs drained the verified bucket (20), so only one of the five
/// got through.
#[test]
fn forged_hellos_do_not_drain_the_verified_hello_bucket() {
    let mut rig = Rig::new(RelayConfig::dedicated());
    let t = spect_ticket();
    assert!(rig.relay.add_spectator(rig.now, rig.room, 0, t.clone()));
    for k in 0..19u32 {
        rig.relay.on_datagram(rig.now, src(k), &forged(t.id, 0xF000 + k as u64, 99));
    }
    assert_eq!(rig.relay.spect_counters().hello_bad_tag, 19);
    assert_eq!(rig.relay.spect_counters().hello_rate_limited, 0);
    let a = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, 1)), 23000);
    for i in 0..5u64 {
        let mut me = client(0x9100 + i, 500 + i);
        // one HELLO each (the first poll sends it), delivered at the same instant: no refill in between
        for d in me.poll(rig.now) {
            rig.relay.on_datagram(rig.now, a, &d);
        }
    }
    let c = rig.relay.spect_counters();
    assert_eq!(c.hello_ok, 5, "five verified HELLOs pass: the forged ones did not drain the verified bucket");
    assert_eq!(c.hello_rate_limited, 0);
    assert_eq!(c.hello_bad_tag, 19, "a verified HELLO is not charged to the failed-tag budget");
}

/// Rule 1c: the verified-HELLO bucket still bounds a holder that is itself too fast (20 burst, then 10/s): the 21st
/// verified HELLO in the same instant is refused.
#[test]
fn verified_hellos_still_have_their_own_bucket() {
    let mut rig = Rig::new(RelayConfig::dedicated());
    let t = spect_ticket();
    assert!(rig.relay.add_spectator(rig.now, rig.room, 0, t.clone()));
    let a = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, 1)), 23000);
    for i in 0..25u64 {
        let mut me = client(0x9200 + i, 500 + i);
        for d in me.poll(rig.now) {
            rig.relay.on_datagram(rig.now, a, &d);
        }
    }
    let c = rig.relay.spect_counters();
    assert_eq!(c.hello_ok, 20);
    assert_eq!(c.hello_rate_limited, 5);
    assert_eq!(c.hello_bad_tag, 0);
}

/// Rule 2: a time far ahead of the relay's clock is refused with REJECT STALE_HELLO on the dedicated relay and never
/// stored (the next HELLO with a sane time still binds); 14 minutes ahead is fine; with the bound off (0, the LAN
/// relay's value) any time passes.
#[test]
fn far_future_spectator_hello_time_is_refused_on_the_dedicated_relay() {
    let now_ms = blt2_net::util::unix_ms();
    assert!(RelayConfig::dedicated().hello_future_ms > 0);
    let a = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, 1)), 23000);
    let mut rig = Rig::new(RelayConfig::dedicated());
    let t = spect_ticket();
    assert!(rig.relay.add_spectator(rig.now, rig.room, 0, t.clone()));
    // 16 minutes ahead: REJECT STALE_HELLO, nothing stored
    let mut far = client(0x9301, now_ms + 16 * 60_000);
    rig.run(100_000, &mut [(a, &mut far)]);
    assert_eq!(far.state, SpectClientState::Rejected(reject_reason::STALE_HELLO));
    assert_eq!(rig.relay.spect_counters().hello_ok, 0);
    assert!(rig.relay.spect_counters().hello_stale >= 1);
    // the real holder, a sane time: binds (the far-future HELLO did not park its time)
    let mut me = client(0x9302, now_ms + 1_000);
    rig.run(300_000, &mut [(a, &mut me)]);
    assert_eq!(me.state, SpectClientState::Established);
    // 14 minutes ahead (clocks are often off): accepted
    let mut ahead = client(0x9303, now_ms + 14 * 60_000);
    rig.run(300_000, &mut [(a, &mut ahead)]);
    assert_eq!(ahead.state, SpectClientState::Established);
    assert_eq!(rig.relay.spect_counters().hello_ok, 2);

    // bound off (0): the same 16 minutes ahead binds
    let mut cfg = RelayConfig::dedicated();
    cfg.hello_future_ms = 0;
    let mut rig = Rig::new(cfg);
    let t = spect_ticket();
    assert!(rig.relay.add_spectator(rig.now, rig.room, 0, t));
    let mut far = client(0x9401, now_ms + 16 * 60_000);
    rig.run(300_000, &mut [(a, &mut far)]);
    assert_eq!(far.state, SpectClientState::Established, "no bound, no refusal");
}
