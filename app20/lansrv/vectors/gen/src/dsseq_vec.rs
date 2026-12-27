//! dsseq.txt: the DataSharing sequencer with K1 statues, V22 driven members, raise/lower (net/blt2-net
//! src/dsseq.rs). Each scenario starts with `open` and ends with `end`; every call's result follows `->`.
//! A composed-set list is `<count> [<n>:<recv_bitmap>:<hash>]*`.
//!   open <l> <bitmap> <data_len> <initial csv|-> <strict 0|1> -> <sets>
//!   inputs <aid> <first_i> <count> <item_len> <hex|-> -> <Ok|Err> <sets>
//!   statue <aid> -> <Ok|Err> <sets>
//!   owner <aid> <nv>
//!   driven <aid> <owner> <idx> -> <Ok|Err> <sets>
//!   keys <owner> <first_i> <nv> <csv|-> -> <Ok|Err> <took>
//!   join <aid> -> <Ok|Err> <k> <j>
//!   leave <aid>
//!   raise <k> -> <Ok|Err> <sets>
//!   arm -> <Ok|Err> <n>
//!   outcome -> - | done <n> <from> <to> <dropped> | cancelled <n>
//!   idle <hex> -> 0|1
//!   statue_rec <released 0|1> <hex> -> <hex>
//!   party_rec <keys> <hex> -> <hex>
//!   lq <rtt bits> -> <uncapped> <capped>
//!   state -> <l> <next_n> <members> <statues> <driven> <halted 0|1> <i1> <i2> <i3> <k/j/ack per aid> <stats>
//!   hstatue <min_live> -> Ok <flag2> <sets> | <Err> 0           (V3-HOSTMIG F2, fuzz runs 21..25)
//!   hstate -> <lead|-> <flag2|-> <host_statues> <host_statue_records> <host_lead_changes> <parent_last_flag2|->

use blt2_net::dsseq::*;
use blt2_net::rng::Rng;

use crate::{hexs, Out};

fn sets(v: &[ComposedSet]) -> String {
    let mut s = v.len().to_string();
    for x in v {
        s.push_str(&format!(" {}:{}:{}", x.n, x.recv_bitmap, x.hash));
    }
    s
}

fn res(r: Result<Vec<ComposedSet>, SeqError>) -> String {
    match r {
        Ok(v) => format!("Ok {}", sets(&v)),
        Err(e) => format!("{:?} 0", e),
    }
}

fn state(s: &Sequencer) -> String {
    let st = &s.stats;
    let kj: Vec<String> = (0..8u8)
        .map(|a| match (s.member_kj(a), s.input_ack(a)) {
            (Some((k, j)), Some(r)) => format!("{}/{}/{}", k, j, r),
            _ => "-".into(),
        })
        .collect();
    format!(
        "state -> {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}",
        s.l,
        s.next_n(),
        s.members_bitmap(),
        s.statues_bitmap(),
        s.driven_bitmap(),
        s.is_halted() as u8,
        s.asserts.i1,
        s.asserts.i2,
        s.asserts.i3,
        kj.join(","),
        st.inputs_rx,
        st.inputs_dup,
        st.inputs_buffered_ooo,
        st.inputs_refused,
        st.sets_composed,
        st.late_joins,
        st.statues,
        st.statue_records,
        st.statue_released,
        st.party_driven,
        st.party_records,
        st.party_keys_rx,
        st.party_keys_missing,
        st.party_keys_late,
        st.party_keys_refused,
        st.l_raises,
        st.l_raise_sets,
        st.l_lowers,
        st.l_lower_inputs,
        st.l_lower_cancelled
    )
}

/// A scenario driver that logs every call.
struct Drv<'a> {
    o: &'a mut Out,
    s: Sequencer,
}

impl<'a> Drv<'a> {
    fn open(o: &'a mut Out, l: u32, bm: u16, dl: usize, init: &[u8], strict: bool) -> Self {
        let (s, start) = Sequencer::open(l, bm, dl, init, strict);
        let i: Vec<String> = init.iter().map(|a| a.to_string()).collect();
        o.line(&format!(
            "open {} {} {} {} {} -> {}",
            l,
            bm,
            dl,
            if i.is_empty() { "-".into() } else { i.join(",") },
            strict as u8,
            sets(&start)
        ));
        Drv { o, s }
    }
    fn inputs(&mut self, aid: u8, first: u64, items: &[Vec<u8>]) {
        let refs: Vec<&[u8]> = items.iter().map(|v| v.as_slice()).collect();
        // the C++ API takes one item length: a scenario never mixes lengths within one call
        let len = items.first().map_or(self.s.data_len, |v| v.len());
        let all: Vec<u8> = items.iter().flatten().copied().collect();
        let r = self.s.add_inputs(aid, first, &refs);
        self.o.line(&format!(
            "inputs {} {} {} {} {} -> {}",
            aid,
            first,
            items.len(),
            len,
            if all.is_empty() { "-".into() } else { hexs(&all) },
            res(r)
        ));
    }
    /// Fuzz inputs whose records the reader regenerates (`gen` line: seed and idle bias; item k of the call
    /// is rec_for(aid, first + k), XOR 0x5A at +0x1F when bit k of `bad` is set, cut to `len` bytes).
    fn inputs_gen(&mut self, aid: u8, first: u64, items: &[Vec<u8>], bad: u32) {
        let refs: Vec<&[u8]> = items.iter().map(|v| v.as_slice()).collect();
        let len = items.first().map_or(self.s.data_len, |v| v.len());
        let r = self.s.add_inputs(aid, first, &refs);
        self.o.line(&format!("inputs {} {} {} {} @{} -> {}", aid, first, items.len(), len, bad, res(r)));
    }
    fn statue(&mut self, aid: u8) {
        let r = self.s.set_statue(aid);
        self.o.line(&format!("statue {} -> {}", aid, res(r)));
    }
    fn owner(&mut self, aid: u8, nv: u8) {
        self.s.set_party_owner(aid, nv);
        self.o.line(&format!("owner {} {}", aid, nv));
    }
    fn driven(&mut self, aid: u8, owner: u8, idx: u8) {
        let r = self.s.set_driven(aid, owner, idx);
        self.o.line(&format!("driven {} {} {} -> {}", aid, owner, idx, res(r)));
    }
    fn keys(&mut self, owner: u8, first: u64, nv: u8, keys: &[u16]) {
        let r = self.s.add_party_keys(owner, first, nv, keys);
        let k: Vec<String> = keys.iter().map(|x| x.to_string()).collect();
        self.o.line(&format!(
            "keys {} {} {} {} -> {}",
            owner,
            first,
            nv,
            if k.is_empty() { "-".into() } else { k.join(",") },
            match r {
                Ok(n) => format!("Ok {}", n),
                Err(e) => format!("{:?} 0", e),
            }
        ));
    }
    fn join(&mut self, aid: u8) {
        let r = self.s.join(aid);
        self.o.line(&format!(
            "join {} -> {}",
            aid,
            match r {
                Ok((k, j)) => format!("Ok {} {}", k, j),
                Err(e) => format!("{:?} 0 0", e),
            }
        ));
    }
    fn leave(&mut self, aid: u8) {
        self.s.leave(aid);
        self.o.line(&format!("leave {}", aid));
    }
    fn raise(&mut self, k: u32) {
        let r = self.s.raise_l(k);
        self.o.line(&format!("raise {} -> {}", k, res(r)));
    }
    fn arm(&mut self) {
        let r = self.s.arm_lower();
        self.o.line(&format!(
            "arm -> {}",
            match r {
                Ok(n) => format!("Ok {}", n),
                Err(e) => format!("{:?} 0", e),
            }
        ));
    }
    fn outcome(&mut self) {
        let r = self.s.take_lower_outcome();
        self.o.line(&format!(
            "outcome -> {}",
            match r {
                None => "-".to_string(),
                Some(LowerOutcome::Done { n, from, to, dropped }) => format!("done {} {} {} {}", n, from, to, dropped),
                Some(LowerOutcome::Cancelled { n }) => format!("cancelled {}", n),
            }
        ));
    }
    fn state(&mut self) {
        let l = state(&self.s);
        self.o.line(&l);
    }
    /// V3-HOSTMIG F2: the parent becomes a host statue (stage 2's set_host_statue).
    fn hstatue(&mut self, min_live: usize) {
        let r = self.s.set_host_statue(min_live);
        self.o.line(&format!(
            "hstatue {} -> {}",
            min_live,
            match r {
                Ok((v, f2)) => format!("Ok {} {}", f2, sets(&v)),
                Err(e) => format!("{:?} 0", e),
            }
        ));
    }
    /// V3-HOSTMIG F2: the host-statue state (lead of the next set, frozen flag2, counters, the parent's last flag2).
    fn hstate(&mut self) {
        let o = |v: Option<u8>| v.map_or("-".to_string(), |x| x.to_string());
        let st = &self.s.stats;
        self.o.line(&format!(
            "hstate -> {} {} {} {} {} {}",
            o(self.s.lead_aid()),
            o(self.s.host_statue_flag2()),
            st.host_statues,
            st.host_statue_records,
            st.host_lead_changes,
            o(self.s.parent_last_flag2())
        ));
    }
    fn end(self) {
        let l = state(&self.s);
        self.o.line(&l);
        self.o.line("end");
    }
}

fn input(aid: u8, i: u64) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[0] = aid;
    v[1..9].copy_from_slice(&i.to_le_bytes());
    v
}

/// dsseq.rs tests' host_rec: RNG word, flag bits, message when bit1, keys and touch set.
fn host_rec(i: u64, flag: u8) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[0..8].copy_from_slice(&[0x10, 0, 0x20, 0, 1, 0, 0, 0]);
    v[8] = 0x41;
    v[0x0A] = flag;
    v[0x0B] = 0x07;
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9)).to_le_bytes());
    for k in 0..16 {
        v[0x10 + k] = 0xA0 + k as u8;
    }
    v
}

/// An idle 32-byte record (no keys, flag without bits 1-2, TP released) with a varying RNG word.
fn idle_rec(i: u64, aid: u8) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[0..8].copy_from_slice(&[0, 0, 0, 0, 0, 0, 3, 0]);
    v[0x0A] = 0x09;
    v[0x0B] = if aid == 0 { 0x07 } else { 0 };
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9)).to_le_bytes());
    v
}

fn deterministic(o: &mut Out) {
    o.line("# open_compose_and_lag");
    let mut d = Drv::open(o, 3, 0x07, 32, &[0, 1, 2], true);
    for i in 0..10u64 {
        for a in 0..3u8 {
            d.inputs(a, i, &[input(a, i)]);
        }
    }
    d.end();
    o.line("# late_join_gets_lag_l");
    let mut d = Drv::open(o, 2, 0x03, 32, &[0], true);
    for i in 0..5u64 {
        d.inputs(0, i, &[input(0, i)]);
    }
    d.join(1);
    d.inputs(0, 5, &[input(0, 5), input(0, 6)]);
    d.inputs(0, 7, &[input(0, 7)]);
    d.inputs(1, 0, &[input(1, 0)]);
    d.join(1);
    d.join(5);
    d.end();
    o.line("# halt_on_member_loss");
    let mut d = Drv::open(o, 2, 0x03, 32, &[0, 1], true);
    d.leave(1);
    d.inputs(0, 0, &[input(0, 0)]);
    d.statue(1);
    d.end();
    o.line("# dup_and_causality_checks");
    let mut d = Drv::open(o, 2, 0x03, 32, &[0, 1], false);
    d.inputs(0, 0, &[input(0, 0)]);
    d.inputs(0, 0, &[input(0, 0)]);
    d.inputs(0, 0, &[input(9, 9)]);
    d.end();
    let mut d = Drv::open(o, 2, 0x03, 32, &[0, 1], false);
    d.inputs(1, 5, &[input(1, 5)]);
    d.inputs(1, 0, &[vec![0u8; 16]]);
    d.inputs(7, 0, &[input(7, 0)]);
    d.end();
    o.line("# k1_statue");
    let mut d = Drv::open(o, 2, 0x07, 32, &[0, 1, 2], true);
    for i in 0..5u64 {
        d.inputs(0, i, &[host_rec(i, 0x09)]);
        d.inputs(1, i, &[input(1, i)]);
        d.inputs(2, i, &[input(2, i)]);
    }
    d.inputs(2, 5, &[input(2, 5)]); // received, not yet composed: still composed as it is
    d.statue(2);
    d.statue(0);
    for i in 5..20u64 {
        d.inputs(0, i, &[host_rec(i, if i % 3 == 0 { 0x0B } else { 0x0D })]);
        d.inputs(1, i, &[input(1, i)]);
    }
    d.inputs(2, 30, &[input(2, 30)]);
    d.statue(2);
    d.end();
    o.line("# party");
    let mut d = Drv::open(o, 2, 0x1F, 32, &[0, 1, 2, 3, 4], true);
    d.owner(1, 2);
    d.driven(3, 1, 0);
    d.driven(4, 1, 1);
    d.driven(2, 0xFF, 0);
    d.driven(0, 1, 0);
    d.driven(3, 3, 0);
    for i in 0..12u64 {
        if i % 4 != 3 {
            d.keys(1, i, 2, &[(0x0001u32 << (i % 12)) as u16, 0xFFFF]);
        }
        d.inputs(0, i, &[host_rec(i, 0x09)]);
        d.inputs(1, i, &[input(1, i)]);
    }
    d.keys(1, 3, 2, &[1, 2]); // late
    d.keys(1, 200, 2, &[1, 2]); // refused (window)
    d.keys(1, 12, 3, &[1, 2, 3]); // bad nv
    d.keys(5, 12, 2, &[1, 2]); // not a member
    d.statue(1); // the owner's virtual stations go with it
    for i in 12..20u64 {
        d.inputs(0, i, &[host_rec(i, 0x0B)]);
    }
    d.end();
    let mut d = Drv::open(o, 3, 0x03, 32, &[0, 1], true);
    d.owner(0, 1);
    d.driven(1, 0, 0);
    for i in 0..6u64 {
        d.keys(0, i, 1, &[(i * 7) as u16]);
        d.inputs(0, i, &[host_rec(i, 0x09)]);
    }
    d.end();
    o.line("# raise_lower");
    let mut d = Drv::open(o, 2, 0x07, 32, &[0, 1, 2], true);
    d.raise(1); // refused: no idle point yet
    for i in 0..6u64 {
        for a in 0..3u8 {
            d.inputs(a, i, &[idle_rec(i, a)]);
        }
    }
    d.raise(10); // above L_MAX
    d.raise(0);
    d.raise(2);
    d.state();
    for i in 6..12u64 {
        for a in 0..3u8 {
            d.inputs(a, i, &[idle_rec(i, a)]);
        }
    }
    d.arm();
    d.arm(); // one armed already
    for a in 0..3u8 {
        d.inputs(a, 12, &[idle_rec(12, a)]);
    }
    d.outcome();
    d.state();
    d.arm();
    for a in 0..2u8 {
        d.inputs(a, 13, &[idle_rec(13, a)]);
    }
    d.inputs(2, 13, &[host_rec(13, 0x0B)]); // not idle: cancelled
    d.outcome();
    d.arm();
    d.raise(1); // a raise cancels an armed lowering (if the point is idle)
    d.outcome();
    d.statue(2);
    for i in 14..30u64 {
        for a in 0..2u8 {
            d.inputs(a, i, &[idle_rec(i, a)]);
        }
        if i % 5 == 0 {
            d.arm();
        }
        if i % 7 == 0 {
            d.raise(1);
        }
        d.outcome();
    }
    d.end();
    o.line("# record helpers");
    let mut r = Rng::new(5);
    for k in 0..24u64 {
        let mut b = if k % 3 == 0 { idle_rec(k, (k % 2) as u8) } else { host_rec(k, (k % 16) as u8) };
        if k % 4 == 1 {
            r.fill(&mut b[0..8]);
        }
        o.line(&format!("idle {} -> {}", hexs(&b), record_is_idle(&b) as u8));
        o.line(&format!("statue_rec {} {} -> {}", k % 2, hexs(&b), hexs(&k1_statue_record(&b, k % 2 == 1))));
        let keys = (r.next_u64() & 0xFFFF) as u16;
        o.line(&format!("party_rec {} {} -> {}", keys, hexs(&b), hexs(&party_record(&b, keys))));
    }
    for q in [0.0f64, 1.0, 9.0, 25.4, 33.3, 100.0, 141.9, 142.0, 500.0, -50.0] {
        o.line(&format!("lq {} -> {} {}", q.to_bits(), l_from_rtt_quantile_uncapped(q), l_from_rtt_quantile(q)));
    }
}

/// A seeded random run: stations send inputs as sets arrive (mostly in order, sometimes duplicated, out of
/// order, wrong or causality-violating), children drop into statues, party owners drive virtual stations,
/// stations join late, L is raised and lowered at idle points.
/// `hostmig`: V3-HOSTMIG F2 runs (new seeds only; the older runs draw exactly the same random stream): about 1 %
/// of the steps try to make the parent a host statue (min live 1 or 2), and every state line is followed by the
/// host-statue state.
fn fuzz(o: &mut Out, seed: u64, steps: usize, bad: f64, hostmig: bool) {
    o.line(&format!("# fuzz seed {} steps {} bad {}{}", seed, steps, bad, if hostmig { " hostmig" } else { "" }));
    let mut rng = Rng::new(seed);
    let n = 2 + rng.below(7) as u8; // 2..8 stations
    let bm: u16 = ((1u32 << n) - 1) as u16;
    let initial: Vec<u8> = (0..n).filter(|a| *a == 0 || rng.chance(0.8)).collect();
    let l = 2 + rng.below(4) as u32;
    let idle_bias = rng.uniform(0.3, 0.95);
    o.line(&format!("gen {} {}", seed, idle_bias.to_bits()));
    let mut d = Drv::open(o, l, bm, 32, &initial, false);
    // a station's input i is always the same record (re-sends are identical unless `bad` says otherwise)
    let rec_for = |aid: u8, i: u64| -> Vec<u8> {
        let mut r = Rng::derive(seed ^ ((aid as u64) << 40), i);
        if r.chance(idle_bias) {
            idle_rec(i, aid)
        } else {
            host_rec(i, r.below(16) as u8)
        }
    };
    let mut ever_owner = [false; 8];
    for step in 0..steps {
        let op = rng.below(1000);
        let aid = rng.below(n as u64) as u8;
        if op < 820 {
            // a station's next input(s), if it may send them
            let Some((k, _j)) = d.s.member_kj(aid) else { continue };
            let next = d.s.input_ack(aid).unwrap_or(0);
            let mut first = next;
            let r = rng.below(100);
            if r < 4 {
                first = next.saturating_sub(1 + rng.below(3)); // duplicate
            } else if r < 8 {
                first = next + 1 + rng.below(3); // out of order
            }
            let cnt = 1 + rng.below(3);
            let newest = d.s.next_n();
            let mut items = Vec::new();
            let mut badmask = 0u32;
            for x in 0..cnt {
                let i = first + x;
                if k + i >= newest && !rng.chance(bad) {
                    break; // keep causality (unless `bad`)
                }
                let mut rec = rec_for(aid, i);
                if rng.chance(bad) {
                    rec[0x1F] ^= 0x5A; // a re-send that differs (I3)
                    badmask |= 1 << x;
                }
                items.push(rec);
            }
            if items.is_empty() {
                continue;
            }
            if rng.chance(0.004) {
                for it in items.iter_mut() {
                    it.truncate(16); // bad length (the whole call)
                }
            }
            d.inputs_gen(aid, first, &items, badmask);
        } else if op < 828 {
            if aid != 0 {
                d.statue(aid);
            }
        } else if op < 856 {
            let nv = 1 + rng.below(3) as u8;
            if !ever_owner[aid as usize] {
                ever_owner[aid as usize] = true;
                d.owner(aid, nv);
            }
        } else if op < 880 {
            let owner = if rng.chance(0.1) { 0xFF } else { rng.below(n as u64) as u8 };
            d.driven(aid, owner, rng.below(3) as u8);
        } else if op < 930 {
            let first = d.s.input_ack(aid).unwrap_or(0) + rng.below(3);
            let nv = 1 + rng.below(3) as u8;
            let cnt = 1 + rng.below(3) as usize;
            let keys: Vec<u16> = (0..cnt * nv as usize).map(|_| (rng.next_u64() & 0x3FFF) as u16).collect();
            d.keys(aid, first, nv, &keys);
        } else if op < 945 {
            d.join(aid);
        } else if op < 965 {
            d.raise(1 + rng.below(2) as u32);
        } else if op < 985 {
            d.arm();
            d.outcome();
        } else if op < 986 && rng.chance(bad * 20.0) {
            d.leave(aid);
        } else if hostmig && op >= 990 {
            d.hstatue(1 + rng.below(2) as usize);
        } else {
            d.outcome();
        }
        if step % 97 == 96 {
            d.state();
            if hostmig {
                d.hstate();
            }
        }
    }
    if hostmig {
        d.hstate();
    }
    d.end();
}

/// V3-HOSTMIG F2, deterministic: stage 2's golden case `host_statue_lead_changes` with causal inputs (the golden
/// script sends the parent's input 8 while only sets 0..7 exist: an I1 violation halts it before any statue, so it
/// pins neither the dropped input past a gap nor the lead changes; docs/V3_LANSRV.md F2-1). Here: the parent's
/// input 7 arrives past a gap (6 never does) and is dropped; flag2 = member set | 1; a second call changes nothing;
/// the parent's later input is refused; the lead moves 1 -> 2 -> 3; the last live member is refused; then a halt.
fn deterministic_hostmig(o: &mut Out) {
    o.line("# hostmig_lead_changes (causal form of the golden case)");
    let mut d = Drv::open(o, 2, 0x0F, 32, &[0, 1, 2, 3], false);
    let rec = |aid: u8, i: u64| -> Vec<u8> {
        let mut r = host_rec(i, if i % 7 == 3 { 0x0B } else if i % 11 == 5 { 0x0D } else { 0x09 });
        if aid != 0 {
            r[0] = aid;
            r[1] = i as u8;
            r[8] = 0x50 + aid;
            r[0x0B] = 0;
        }
        r
    };
    for i in 0..6u64 {
        for a in 0..4u8 {
            d.inputs(a, i, &[rec(a, i)]);
        }
    }
    d.inputs(0, 7, &[rec(0, 7)]); // past a gap: input 6 never arrives
    for i in 6..8u64 {
        for a in 1..4u8 {
            d.inputs(a, i, &[rec(a, i)]);
        }
    }
    d.hstate();
    d.hstatue(2);
    d.hstate();
    d.hstatue(2);
    d.inputs(0, 9, &[rec(0, 9)]);
    for i in 8..20u64 {
        for a in 1..4u8 {
            d.inputs(a, i, &[rec(a, i)]);
        }
    }
    d.statue(1);
    d.hstate();
    for i in 20..30u64 {
        for a in 2..4u8 {
            d.inputs(a, i, &[rec(a, i)]);
        }
    }
    d.statue(2);
    for i in 30..40u64 {
        d.inputs(3, i, &[rec(3, i)]);
    }
    d.hstate();
    d.statue(3);
    d.hstate();
    d.state();
    d.leave(3);
    d.end();
}

pub fn gen() -> Out {
    let mut o = Out::new("dsseq", "dsseq.rs: K1 statues, V22 driven members, raise/lower, invariants, V3-HOSTMIG host statues");
    deterministic(&mut o);
    for (seed, steps, bad) in
        [(11u64, 1500usize, 0.0f64), (12, 1500, 0.0), (13, 2000, 0.0), (14, 1500, 0.0), (15, 2500, 0.0), (16, 1200, 0.002), (17, 2000, 0.0)]
    {
        fuzz(&mut o, seed, steps, bad, false);
    }
    // V3-HOSTMIG F2 (stage 2): host statues with K1 child statues, driven members, late joiners, raise/lower
    for (seed, steps, bad) in [(21u64, 1500usize, 0.0f64), (22, 2000, 0.0), (23, 2500, 0.0), (24, 1500, 0.002), (25, 3000, 0.0)] {
        fuzz(&mut o, seed, steps, bad, true);
    }
    deterministic_hostmig(&mut o);
    o
}

// ------------------------------------------------------------------ 3.5 BOT-2: takeover of a computer seat (BOT-1)

impl<'a> Drv<'a> {
    /// BOT-1: take_seat(com_mask, owner, from) -> Ok <aid> <first> <sets> | <Err> 0
    fn take(&mut self, com: u8, owner: u64, from: u64) {
        let r = self.s.take_seat(com, owner, from);
        self.o.line(&format!(
            "take {} {} {} -> {}",
            com,
            owner,
            from,
            match r {
                Ok((aid, first, v)) => format!("Ok {} {} {}", aid, first, sets(&v)),
                Err(e) => format!("{:?} 0", e),
            }
        ));
    }
    /// REJOIN-1 / BOT-1: rejoin_keys(owner, n, keys) -> 0|1
    fn rkeys(&mut self, owner: u64, n: u64, keys: u16) {
        let r = self.s.rejoin_keys(owner, n, keys);
        self.o.line(&format!("rkeys {} {} {} -> {}", owner, n, keys, r as u8));
    }
    /// 3.7 M-DONUS (RJ-TOUCH): rejoin_touch(owner, n, touch) -> 1 | 0
    fn rtouch(&mut self, owner: u64, n: u64, touch: u16) {
        let r = self.s.rejoin_touch(owner, n, touch);
        self.o.line(&format!("rtouch {} {} {} -> {}", owner, n, touch, r as u8));
    }
    /// BOT-1: take_done() -> <aid>:<owner>,... | -
    fn tdone(&mut self) {
        let d = self.s.take_done();
        let v: Vec<String> = d.iter().map(|(a, o)| format!("{}:{}", a, o)).collect();
        self.o.line(&format!("tdone -> {}", if v.is_empty() { "-".into() } else { v.join(",") }));
    }
    /// REJOIN-1: rejoin_stop(owner) -> <serde json of the drive> | -
    fn rstop(&mut self, owner: u64) {
        let r = self.s.rejoin_stop(owner);
        self.o.line(&format!("rstop {} -> {}", owner, r.map_or("-".to_string(), |x| serde_json::to_string(&x).unwrap())));
    }
    /// The drive of `aid` as serde writes it (relay_spect.rs REJOIN stop lines) | -
    fn rjson(&mut self, aid: u8) {
        let r = self.s.rejoin_of(aid).map_or("-".to_string(), |x| serde_json::to_string(x).unwrap());
        self.o.line(&format!("rjson {} -> {}", aid, r));
    }
    /// BOT-1's two statistics (absent from `state`)
    fn tstats(&mut self) {
        let st = serde_json::to_value(&self.s.stats).unwrap();
        let g = |k: &str| st.get(k).and_then(|v| v.as_u64()).unwrap_or(0);
        self.o.line(&format!("tstats -> {} {}", g("take_seats"), g("take_marked")));
    }
}

/// A parent record of input i with flag2 `f2` at +0x0B (the dsseq.rs tests' hr()).
fn host_rec_f2(i: u64, f2: u8) -> Vec<u8> {
    let mut v = host_rec(i, 0x09);
    v[0x0B] = f2;
    v
}

/// BOT-1's dsseq unit test `take_seat_marks_until_the_parent_names_the_seat` as a transcript, the refusals, a second
/// newcomer stopping before its seat is named, a host statue refusing, and seeded runs: a parent whose flag2 names
/// taken seats at random sets, newcomers taking / stopping, keys early, late and too far ahead, a child becoming a K1
/// statue (a second mark-free drive), the parent becoming a host statue.
fn take_deterministic(o: &mut Out) {
    o.line("# take_seat_marks_until_the_parent_names_the_seat");
    let mut d = Drv::open(o, 2, 0xFF, 32, &[0, 1], true);
    for i in 0..4u64 {
        d.inputs(0, i, &[host_rec_f2(i, 0x03)]);
        d.inputs(1, i, &[input(1, i)]);
    }
    d.take(0x02, 9, 0);
    d.take(0xFC, 77, 0);
    d.take(0xFC, 77, 0);
    d.take(0xFC, 78, 0);
    d.rjson(2);
    d.state();
    for i in 4..40u64 {
        d.rkeys(77, i + 8, 0x0001);
        d.inputs(1, i, &[input(1, i)]);
        d.inputs(0, i, &[host_rec_f2(i, if i >= 20 { 0x07 } else { 0x03 })]);
        if i % 9 == 0 {
            d.tdone();
            d.tstats();
        }
    }
    d.tdone();
    d.tdone();
    d.rjson(2);
    d.rjson(3);
    d.tstats();
    d.rstop(78);
    d.rstop(78);
    for i in 40..50u64 {
        d.inputs(1, i, &[input(1, i)]);
        d.inputs(0, i, &[host_rec_f2(i, 0x07)]);
    }
    d.rstop(77);
    d.tstats();
    d.end();

    // 3.6 A-YERINE-GEC (H-108): a set the newcomer's keys did not reach repeats the previous keys (REJOIN_REPEAT_MAX sets
    // in a row at most, then 0); a key that arrives again restarts the count; the drive counts missing and repeated
    o.line("# take: a gap in the newcomer's keys repeats the previous keys for a while, then 0");
    let mut g = Drv::open(o, 2, 0xFF, 32, &[0, 1], true);
    for i in 0..4u64 {
        g.inputs(0, i, &[host_rec_f2(i, 0x03)]);
        g.inputs(1, i, &[input(1, i)]);
    }
    g.take(0xFC, 77, 0);
    for i in 4..60u64 {
        let n = i + 8;
        if !(20..40).contains(&n) && !(44..46).contains(&n) {
            g.rkeys(77, n, if n < 20 { 0x0010 } else { 0x0020 });
        }
        g.inputs(1, i, &[input(1, i)]);
        g.inputs(0, i, &[host_rec_f2(i, 0x07)]);
    }
    g.rjson(2);
    g.rstop(77);
    g.end();

    o.line("# take_seat refused under a host statue");
    let mut h = Drv::open(o, 2, 0xFF, 32, &[0, 1, 2], true);
    for i in 0..4u64 {
        h.inputs(0, i, &[host_rec_f2(i, 0x07)]);
        h.inputs(1, i, &[input(1, i)]);
        h.inputs(2, i, &[input(2, i)]);
    }
    h.hstatue(1);
    h.take(0xF8, 5, 0);
    h.end();

    o.line("# take_seat refused: halted, other record length, no parent");
    let mut x = Drv::open(o, 2, 0xFF, 16, &[0, 1], true);
    x.take(0xFC, 5, 0);
    x.end();
    let mut y = Drv::open(o, 2, 0xFF, 32, &[1], true);
    y.take(0xFC, 5, 0);
    y.end();
    let mut z = Drv::open(o, 2, 0x07, 32, &[0, 1], true);
    z.leave(1);
    z.take(0x04, 5, 0);
    z.end();
}

fn take_fuzz(o: &mut Out, seed: u64, steps: usize) {
    take_fuzz_t(o, seed, steps, false)
}

/// `touch`: 3.7 M-DONUS (RJ-TOUCH) also sends the drives' touch next to their keys (dsseq_touch.txt); without it the random
/// sequence and every line are dsseq_take.txt's as before.
fn take_fuzz_t(o: &mut Out, seed: u64, steps: usize, touch: bool) {
    o.line(&format!("# take fuzz seed {} steps {}", seed, steps));
    let mut rng = Rng::new(seed);
    let n = 2 + rng.below(3) as u8; // 2..4 real stations
    let initial: Vec<u8> = (0..n).collect();
    let l = 2 + rng.below(3) as u32;
    let mut d = Drv::open(o, l, 0xFF, 32, &initial, false);
    let com: u8 = 0xFE & !(((1u16 << n) - 1) as u8);
    let mut named: u8 = 0x01 | (((1u16 << n) - 1) as u8);
    let mut owners: Vec<u64> = Vec::new();
    let mut hm = false;
    for step in 0..steps {
        let op = rng.below(1000);
        if op < 700 {
            // every live real station sends its next input when it may (the parent's flag2 = the stations it names)
            for aid in 0..n {
                if hm && aid == 0 {
                    continue;
                }
                let Some((k, _j)) = d.s.member_kj(aid) else { continue };
                if d.s.is_statue(aid) {
                    continue;
                }
                let next = d.s.input_ack(aid).unwrap_or(0);
                if k + next >= d.s.next_n() {
                    continue;
                }
                let rec = if aid == 0 { host_rec_f2(next, named) } else { input(aid, next) };
                d.inputs(aid, next, &[rec]);
            }
        } else if op < 760 {
            let owner = 1000 + rng.below(6);
            let from = d.s.next_n() + rng.below(4);
            let mask = if rng.chance(0.2) { (rng.next_u64() as u8) & 0xFE } else { com };
            d.take(mask, owner, from);
            if !owners.contains(&owner) {
                owners.push(owner);
            }
        } else if op < 860 {
            if let Some(&owner) = owners.get(rng.below(owners.len().max(1) as u64) as usize) {
                let nn = d.s.next_n();
                let n0 = match rng.below(10) {
                    0 => nn.saturating_sub(1 + rng.below(4)),
                    1 => nn + 40 + rng.below(200),
                    _ => nn + rng.below(8),
                };
                d.rkeys(owner, n0, (rng.next_u64() & 0x3FFF) as u16);
                if touch && rng.chance(0.7) {
                    // none, a malformed point (y >= 192), or a point of the bottom screen; sometimes for another set
                    let t = match rng.below(10) {
                        0..=2 => 0xFFFF,
                        3 => (rng.next_u64() as u16 & 0xFF) | ((192 + rng.below(63) as u16) << 8),
                        _ => (rng.next_u64() as u16 & 0xFF) | ((rng.below(192) as u16) << 8),
                    };
                    let nt = if rng.chance(0.15) { n0 + 1 + rng.below(3) } else { n0 };
                    d.rtouch(owner, nt, t);
                }
            }
        } else if op < 900 {
            // the parent names one more taken seat (its game made the seat a human one)
            let a = 1 + rng.below(7) as u8;
            if d.s.rejoin_of(a).is_some() {
                named |= 1 << a;
            }
        } else if op < 920 {
            if let Some(&owner) = owners.get(rng.below(owners.len().max(1) as u64) as usize) {
                d.rstop(owner);
            }
        } else if op < 930 {
            let a = 1 + rng.below((n - 1).max(1) as u64) as u8;
            if a < n && !d.s.is_statue(a) && rng.chance(0.3) {
                d.statue(a);
            }
        } else if op < 960 {
            d.tdone();
        } else if op < 962 && !hm && n >= 3 && rng.chance(0.3) {
            d.hstatue(1);
            hm = d.s.host_statue_flag2().is_some();
        } else if op < 980 {
            let a = 1 + rng.below(7) as u8;
            d.rjson(a);
        } else {
            d.tstats();
        }
        if step % 101 == 100 {
            d.state();
        }
    }
    d.tdone();
    d.tstats();
    d.end();
}

/// 3.5 BOT-2: dsseq_take.txt (the format of dsseq.txt plus `take`, `rkeys`, `tdone`, `rstop`, `rjson`, `tstats`).
/// 3.7 M-DONUS (RJ-TOUCH): dsseq.rs rejoin_touch / apply_rejoin_touch through the BOT-1 drive (the same fill path as REJOIN-1's)
pub fn gen_touch() -> Out {
    let mut o = Out::new("dsseq_touch", "dsseq.rs rejoin_touch (3.7 M-DONUS RJ-TOUCH) through the BOT-1 / REJOIN-1 drive");
    for (seed, steps) in [(41u64, 1500usize), (42, 2000), (43, 2500), (44, 1800)] {
        take_fuzz_t(&mut o, seed, steps, true);
    }
    o
}

pub fn gen_take() -> Out {
    let mut o = Out::new("dsseq_take", "dsseq.rs take_seat / TAKEOVER_MARK / take_done (BOT-1) with the REJOIN-1 drive");
    take_deterministic(&mut o);
    for (seed, steps) in [(31u64, 1500usize), (32, 2000), (33, 2500), (34, 1800)] {
        take_fuzz(&mut o, seed, steps);
    }
    o
}

// ------------------------------------------------------------------ 3.6 C-LAN-GEC: B15 late fill (dsseq_late.rs)

impl<'a> Drv<'a> {
    /// late <stale>: enable_late(stale)
    fn late(&mut self, stale: u64) {
        self.s.enable_late(stale);
        self.o.line(&format!("late {}", stale));
    }
    /// close -> Ok <count> <sets> | <Refusal> 0
    fn close(&mut self) {
        let r = self.s.close_late();
        self.o.line(&format!(
            "close -> {}",
            match r {
                Ok((v, c)) => format!("Ok {} {}", c, sets(&v)),
                Err(e) => format!("{:?} 0", e),
            }
        ));
    }
    /// lstats -> - | <sets_filled> <substituted> <late_inputs> <carried> <carry_unknown> <per aid: - | s/l/c/r/hist>
    /// (hist: the non-zero age buckets as bucket:count joined by '.', or '_')
    fn lstats(&mut self) {
        let Some(st) = self.s.late_stats() else {
            self.o.line("lstats -> -");
            return;
        };
        let mut s = format!("{} {} {} {} {}", st.sets_filled, st.substituted, st.late_inputs, st.carried, st.carry_unknown);
        for a in 0..8u8 {
            let m = self.s.late_member(a).expect("late on");
            let h: Vec<String> =
                m.age_hist.iter().enumerate().filter(|(_, c)| **c > 0).map(|(b, c)| format!("{}:{}", b, c)).collect();
            s.push_str(&format!(
                " {}/{}/{}/{}/{}",
                m.substituted,
                m.late_inputs,
                m.carried,
                m.run_max,
                if h.is_empty() { "_".to_string() } else { h.join(".") }
            ));
        }
        self.o.line(&format!("lstats -> {}", s));
    }
}

/// An idle record of `aid` at input i with keys `keys` (flag 0x08 | bit 0), touching when `touch`.
fn key_rec(i: u64, aid: u8, keys: u16, touch: bool) -> Vec<u8> {
    let mut v = idle_rec(i, aid);
    v[0x08..0x0A].copy_from_slice(&keys.to_le_bytes());
    if touch {
        v[0..8].copy_from_slice(&[0x30, 0, 0x40, 0, 1, 0, (i % 7) as u8, 0]);
    }
    v
}

fn late_deterministic(o: &mut Out) {
    o.line("# late_refusals");
    let mut d = Drv::open(o, 2, 0x07, 32, &[0, 1, 2], true);
    d.close(); // Off
    d.lstats();
    d.late(30);
    d.close(); // NoRealInput (nothing of set 2 is there)
    d.inputs(0, 0, &[idle_rec(0, 0)]);
    d.close(); // NoRecord (1 and 2 never sent)
    d.inputs(1, 0, &[idle_rec(0, 1)]);
    d.inputs(2, 0, &[host_rec(0, 0x0B)]); // complete: composed by add_inputs
    d.close(); // NoRealInput (set 3 has nothing)
    d.inputs(0, 1, &[idle_rec(1, 0)]);
    d.inputs(1, 1, &[idle_rec(1, 1)]);
    d.close(); // NotIdle: 2's newest carries bit 1
    d.inputs(2, 1, &[idle_rec(1, 2)]);
    d.inputs(0, 2, &[host_rec(2, 0x0D)]); // bit 2: the set is busy
    d.inputs(1, 2, &[idle_rec(2, 1)]);
    d.close(); // SetBusy
    d.inputs(2, 2, &[idle_rec(2, 2)]);
    d.inputs(0, 3, &[idle_rec(3, 0)]);
    d.inputs(1, 3, &[idle_rec(3, 1)]);
    d.close(); // Ok: 2 substituted
    d.close(); // NoRealInput
    d.lstats();
    d.state();
    d.end();
    let mut d = Drv::open(o, 2, 0x03, 16, &[0, 1], true);
    d.late(30);
    d.close(); // Shape
    d.end();
    let mut d = Drv::open(o, 2, 0x03, 32, &[0, 1], true);
    d.late(30);
    d.leave(1);
    d.close(); // Halted
    d.end();

    o.line("# late_fill_and_late_inputs");
    let mut d = Drv::open(o, 3, 0x07, 32, &[0, 1, 2], false); // non-strict as the relay: the differing late input below is an I3
    d.late(30);
    for i in 0..4u64 {
        for a in 0..3u8 {
            d.inputs(a, i, &[key_rec(i, a, if i % 2 == 0 { 0x0001 } else { 0 }, false)]);
        }
    }
    // station 2 falls silent: its last record holds key A released
    for i in 4..12u64 {
        d.inputs(0, i, &[key_rec(i, 0, 0, false)]);
        d.inputs(1, i, &[key_rec(i, 1, 0x0040, false)]);
        d.close();
        d.state();
    }
    d.lstats();
    // its real inputs arrive late, pressing B at 5 and A at 6..8 (carried into its next records)
    for i in 4..10u64 {
        let k = match i {
            5 => 0x0002,
            6..=8 => 0x0001,
            _ => 0,
        };
        d.inputs(2, i, &[key_rec(i, 2, k, false)]);
        d.state();
    }
    d.inputs(2, 4, &[key_rec(4, 2, 0, false)]); // a re-send of a late input
    for i in 12..20u64 {
        d.inputs(0, i, &[key_rec(i, 0, 0, false)]);
        d.inputs(1, i, &[key_rec(i, 1, 0, false)]);
        if i >= 10 {
            d.inputs(2, i - 2, &[key_rec(i - 2, 2, 0, false)]);
        }
        d.close();
    }
    d.lstats();
    d.state();
    d.inputs(2, 5, &[key_rec(5, 2, 0x0004, false)]); // a re-send that differs from the late input (I3: halts)
    d.close();
    d.end();

    o.line("# late_touch_repeated (C-DOKUNMA)");
    let mut d = Drv::open(o, 2, 0x03, 32, &[0, 1], true);
    d.late(30);
    for i in 0..3u64 {
        d.inputs(0, i, &[idle_rec(i, 0)]);
        d.inputs(1, i, &[key_rec(i, 1, 0x0100, true)]);
    }
    for i in 3..8u64 {
        d.inputs(0, i, &[idle_rec(i, 0)]);
        d.close();
    }
    d.lstats();
    d.end();

    o.line("# late_stale");
    let mut d = Drv::open(o, 2, 0x03, 32, &[0, 1], true);
    d.late(3);
    d.inputs(0, 0, &[idle_rec(0, 0)]);
    d.inputs(1, 0, &[idle_rec(0, 1)]);
    for i in 1..6u64 {
        // input 4's set waits (stale): input 5 is the last 0 may send
        d.inputs(0, i, &[idle_rec(i, 0)]);
        d.close();
    }
    d.lstats();
    d.state();
    d.end();

    o.line("# late_statue_and_join");
    let mut d = Drv::open(o, 2, 0x0F, 32, &[0, 1, 2], true);
    d.late(30);
    for i in 0..3u64 {
        for a in 0..3u8 {
            d.inputs(a, i, &[key_rec(i, a, 0x0010, false)]);
        }
    }
    d.statue(1);
    d.join(3);
    for i in 3..12u64 {
        d.inputs(0, i, &[key_rec(i, 0, 0, false)]);
        d.close();
        if i == 3 {
            // the joiner's first input (set k = 5 is composed now); then it falls silent
            d.inputs(3, 0, &[key_rec(0, 3, 0x0020, false)]);
        }
    }
    d.inputs(2, 3, &[key_rec(3, 2, 0x0008, false)]);
    d.lstats();
    d.state();
    d.end();

    o.line("# late_party");
    let mut d = Drv::open(o, 2, 0x1F, 32, &[0, 1, 2, 3, 4], true);
    d.late(30);
    d.owner(1, 2);
    d.driven(3, 1, 0);
    d.driven(4, 1, 1);
    for i in 0..4u64 {
        d.keys(1, i, 2, &[(1u16 << (i % 4)) as u16, 0x0040]);
        d.inputs(0, i, &[idle_rec(i, 0)]);
        d.inputs(1, i, &[idle_rec(i, 1)]);
        d.inputs(2, i, &[idle_rec(i, 2)]);
    }
    // the owner falls silent: its virtual stations take its newest keys
    for i in 4..9u64 {
        d.inputs(0, i, &[idle_rec(i, 0)]);
        d.inputs(2, i, &[idle_rec(i, 2)]);
        d.close();
    }
    d.lstats();
    for i in 4..9u64 {
        d.keys(1, i, 2, &[0x0002, if i == 6 { 0x0001 } else { 0x0040 }]);
        d.inputs(1, i, &[idle_rec(i, 1)]);
    }
    for i in 9..14u64 {
        d.keys(1, i, 2, &[0, 0]);
        d.inputs(0, i, &[idle_rec(i, 0)]);
        d.inputs(1, i, &[idle_rec(i, 1)]);
        d.inputs(2, i, &[idle_rec(i, 2)]);
    }
    d.lstats();
    d.state();
    d.end();

    o.line("# late helpers");
    let mut r = Rng::new(36);
    for k in 0..32u64 {
        let mut b = if k % 3 == 0 { idle_rec(k, (k % 2) as u8) } else { host_rec(k, (k % 16) as u8) };
        if k % 4 == 1 {
            r.fill(&mut b[0..12]);
        }
        o.line(&format!("lidle {} -> {}", hexs(&b), late::late_idle(&b) as u8));
        let mut seed = [0u8; 4];
        r.fill(&mut seed);
        let sd: &[u8] = if k % 11 == 7 { &seed[0..2] } else { &seed };
        let lb: &[u8] = if k % 13 == 5 { &b[0..20] } else { &b };
        o.line(&format!(
            "lsub {} {} -> {}",
            hexs(lb),
            if sd.is_empty() { "-".to_string() } else { hexs(sd) },
            hexs(&late::late_substitute(lb, sd))
        ));
    }
    for _ in 0..48 {
        let (base, last, mut p) = ((r.next_u64() & 0x2FFF) as u16, (r.next_u64() & 0x2FFF) as u16, (r.next_u64() & 0x2FFF) as u16);
        let p0 = p;
        let k = late::carry_full(base, last, &mut p);
        o.line(&format!("carry {} {} {} -> {} {}", base, last, p0, k, p));
    }
}

/// A seeded run with late fill: stations send in order (one of them often lags: its inputs arrive in bursts, after
/// the sets were closed with its substitutes), `close` every few steps, idle records with keys and touches mostly,
/// busy and not-idle records sometimes, K1 statues, party owners and driven members, late joins, raise / lower.
fn late_fuzz(o: &mut Out, seed: u64, steps: usize) {
    o.line(&format!("# late fuzz seed {} steps {}", seed, steps));
    let mut rng = Rng::new(seed);
    let n = 2 + rng.below(7) as u8; // 2..8 stations
    let bm: u16 = ((1u32 << n) - 1) as u16;
    let initial: Vec<u8> = (0..n).filter(|a| *a == 0 || rng.chance(0.85)).collect();
    let l = 2 + rng.below(4) as u32;
    let stale = 1 + rng.below(60);
    let slow = rng.below(n as u64) as u8;
    let mut d = Drv::open(o, l, bm, 32, &initial, false);
    d.late(stale);
    let rec_for = |aid: u8, i: u64| -> Vec<u8> {
        let mut r = Rng::derive(seed ^ ((aid as u64) << 40) ^ 0x1A7E, i);
        let x = r.below(100);
        if x < 85 {
            let keys = [0u16, 0, 0x0001, 0x0040, 0x0041, 0x0100, 0x2000, 0x8001][r.below(8) as usize];
            key_rec(i, aid, keys, r.chance(0.3))
        } else {
            host_rec(i, r.below(16) as u8)
        }
    };
    let mut ever_owner = [false; 8];
    for step in 0..steps {
        let op = rng.below(1000);
        let aid = rng.below(n as u64) as u8;
        if op < 700 {
            if aid == slow && rng.chance(0.7) {
                continue; // the slow station holds back (its inputs come in bursts)
            }
            let Some((k, _j)) = d.s.member_kj(aid) else { continue };
            let next = d.s.input_ack(aid).unwrap_or(0);
            let mut first = next;
            if rng.chance(0.03) {
                first = next.saturating_sub(1 + rng.below(3)); // a re-send
            }
            let cnt = if aid == slow { 1 + rng.below(6) } else { 1 + rng.below(2) };
            let newest = d.s.next_n();
            let mut items = Vec::new();
            for x in 0..cnt {
                let i = first + x;
                if k + i >= newest {
                    break;
                }
                items.push(rec_for(aid, i));
            }
            if items.is_empty() {
                continue;
            }
            d.inputs(aid, first, &items);
        } else if op < 860 {
            d.close();
        } else if op < 866 {
            if aid != 0 {
                d.statue(aid);
            }
        } else if op < 880 {
            let nv = 1 + rng.below(3) as u8;
            if !ever_owner[aid as usize] {
                ever_owner[aid as usize] = true;
                d.owner(aid, nv);
            }
        } else if op < 895 {
            let owner = rng.below(n as u64) as u8;
            d.driven(aid, owner, rng.below(3) as u8);
        } else if op < 940 {
            let first = d.s.input_ack(aid).unwrap_or(0) + rng.below(3);
            let nv = 1 + rng.below(3) as u8;
            let cnt = 1 + rng.below(3) as usize;
            let keys: Vec<u16> = (0..cnt * nv as usize).map(|_| (rng.next_u64() & 0x3FFF) as u16).collect();
            d.keys(aid, first, nv, &keys);
        } else if op < 952 {
            d.join(aid);
        } else if op < 965 {
            d.raise(1 + rng.below(2) as u32);
        } else if op < 980 {
            d.arm();
            d.outcome();
        } else {
            d.lstats();
        }
        if step % 97 == 96 {
            d.state();
            d.lstats();
        }
    }
    d.lstats();
    d.end();
}

/// 3.6 C-LAN-GEC: dsseq_late.txt (the format of dsseq.txt with hex inputs only, plus `late`, `close`, `lstats`,
/// `lidle`, `lsub`, `carry`).
pub fn gen_late() -> Out {
    let mut o = Out::new("dsseq_late", "dsseq_late.rs: B15 late fill (close_late, late inputs, carry, V22, C-DOKUNMA touch)");
    late_deterministic(&mut o);
    for (seed, steps) in [(61u64, 1500usize), (62, 2000), (63, 2500), (64, 1800), (66, 3000), (67, 2000)] {
        late_fuzz(&mut o, seed, steps);
    }
    o
}
