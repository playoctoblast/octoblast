//! Small helpers: hex, OS randomness, monotonic clock, rate limiting.

use std::hash::BuildHasher;
use std::net::{IpAddr, Ipv6Addr};
use std::time::Instant;

/// v3 public server (round 2, F6): the key every per-source limit table
/// uses (connection caps, request/create/join/HELLO rates, strikes and
/// bans, rooms and players per source). An IPv4 address, also one that a
/// dual-stack (`[::]`) listener reports as `::ffff:a.b.c.d`, is itself. An
/// IPv6 address is its /64: one subscriber line usually holds a whole /64
/// and can pick a new address in it at will, so a per-address limit would
/// not bind. Exemptions (loopback) are decided on the real address, never
/// on this key (`::1` keys as `::`).
pub fn limit_key(ip: IpAddr) -> IpAddr {
    match ip.to_canonical() {
        IpAddr::V6(v6) => {
            let s = v6.segments();
            IpAddr::V6(Ipv6Addr::new(s[0], s[1], s[2], s[3], 0, 0, 0, 0))
        }
        v4 => v4,
    }
}

pub fn hex(data: &[u8]) -> String {
    const D: &[u8; 16] = b"0123456789abcdef";
    let mut s = String::with_capacity(data.len() * 2);
    for &b in data {
        s.push(D[(b >> 4) as usize] as char);
        s.push(D[(b & 15) as usize] as char);
    }
    s
}

pub fn unhex(s: &str) -> Option<Vec<u8>> {
    let s: String = s.chars().filter(|c| !c.is_whitespace()).collect();
    if s.len() % 2 != 0 {
        return None;
    }
    let mut out = Vec::with_capacity(s.len() / 2);
    let b = s.as_bytes();
    for i in (0..b.len()).step_by(2) {
        let hi = (b[i] as char).to_digit(16)?;
        let lo = (b[i + 1] as char).to_digit(16)?;
        out.push((hi * 16 + lo) as u8);
    }
    Some(out)
}

/// Cryptographically secure randomness from the OS (getrandom crate:
/// getentropy on macOS, getrandom(2) on Linux, ProcessPrng on Windows).
pub fn os_random(out: &mut [u8]) {
    getrandom::fill(out).expect("OS random source unavailable");
}

pub fn os_random_u64() -> u64 {
    let mut b = [0u8; 8];
    os_random(&mut b);
    u64::from_le_bytes(b)
}

/// Monotonic microsecond clock anchored at construction.
#[derive(Clone, Copy, Debug)]
pub struct Clock {
    start: Instant,
}

impl Clock {
    pub fn new() -> Self {
        Clock {
            start: Instant::now(),
        }
    }
    /// Microseconds since the clock was created. Starts at 1 so that 0 can
    /// mean "never".
    pub fn now_us(&self) -> u64 {
        self.start.elapsed().as_micros() as u64 + 1
    }
}

impl Default for Clock {
    fn default() -> Self {
        Self::new()
    }
}

/// Wrapping difference of two u32 microsecond timestamps, as signed.
pub fn wrap_diff_u32(a: u32, b: u32) -> i64 {
    a.wrapping_sub(b) as i32 as i64
}

/// Minimal command-line parser (`--key value`, `--flag`, positionals).
pub struct Args {
    pub items: Vec<String>,
    used: std::cell::RefCell<Vec<bool>>,
}

impl Args {
    pub fn from_env() -> Self {
        Self::new(std::env::args().skip(1).collect())
    }

    pub fn new(items: Vec<String>) -> Self {
        let n = items.len();
        Args {
            items,
            used: std::cell::RefCell::new(vec![false; n]),
        }
    }

    /// Value of `--key value` or `--key=value` (last occurrence).
    pub fn get(&self, key: &str) -> Option<String> {
        let mut out = None;
        let eq = format!("{}=", key);
        for i in 0..self.items.len() {
            if self.items[i] == key && i + 1 < self.items.len() {
                self.used.borrow_mut()[i] = true;
                self.used.borrow_mut()[i + 1] = true;
                out = Some(self.items[i + 1].clone());
            } else if let Some(v) = self.items[i].strip_prefix(&eq) {
                self.used.borrow_mut()[i] = true;
                out = Some(v.to_string());
            }
        }
        out
    }

    /// All values of a repeated `--key value`.
    pub fn get_all(&self, key: &str) -> Vec<String> {
        let mut out = Vec::new();
        for i in 0..self.items.len() {
            if self.items[i] == key && i + 1 < self.items.len() {
                self.used.borrow_mut()[i] = true;
                self.used.borrow_mut()[i + 1] = true;
                out.push(self.items[i + 1].clone());
            }
        }
        out
    }

    pub fn has(&self, flag: &str) -> bool {
        let mut f = false;
        for i in 0..self.items.len() {
            if self.items[i] == flag {
                self.used.borrow_mut()[i] = true;
                f = true;
            }
        }
        f
    }

    pub fn parse<T: std::str::FromStr>(&self, key: &str, default: T) -> T {
        match self.get(key) {
            Some(v) => match v.parse() {
                Ok(x) => x,
                Err(_) => {
                    eprintln!("bad value for {}: {}", key, v);
                    std::process::exit(2);
                }
            },
            None => default,
        }
    }

    /// Arguments not consumed by get/has (call after all lookups).
    pub fn unused(&self) -> Vec<String> {
        let u = self.used.borrow();
        self.items
            .iter()
            .enumerate()
            .filter(|(i, _)| !u[*i])
            .map(|(_, s)| s.clone())
            .collect()
    }
}

/// Unix time in milliseconds (wall clock; HELLO freshness).
pub fn unix_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// Token bucket `(tokens, last_us)`: refill `per_s` up to `burst`, take
/// one. A bucket with `last_us == 0` starts full.
pub fn bucket_take(b: &mut (f64, u64), now: u64, burst: f64, per_s: f64) -> bool {
    if b.1 == 0 {
        b.0 = burst;
    } else {
        let dt = now.saturating_sub(b.1) as f64 / 1e6;
        b.0 = (b.0 + dt * per_s).min(burst);
    }
    b.1 = now.max(1);
    if b.0 >= 1.0 {
        b.0 -= 1.0;
        true
    } else {
        false
    }
}

/// Fixed-size per-source rate limiter: `slots` token buckets indexed by a
/// keyed hash of the IP address (SipHash with a per-process random key, so
/// an attacker cannot aim at a victim's slot). O(1) per packet and constant
/// memory whatever the number of (spoofed) sources; addresses that share a
/// slot share its bucket.
pub struct RateTable {
    buckets: Vec<(f64, u64)>,
    hasher: std::collections::hash_map::RandomState,
    burst: f64,
    per_s: f64,
}

impl RateTable {
    pub fn new(slots: usize, burst: f64, per_s: f64) -> Self {
        RateTable {
            buckets: vec![(0.0, 0); slots.max(1)],
            hasher: std::collections::hash_map::RandomState::new(),
            burst,
            per_s,
        }
    }

    pub fn allow(&mut self, now: u64, ip: IpAddr) -> bool {
        let i = (self.hasher.hash_one(ip) % self.buckets.len() as u64) as usize;
        bucket_take(&mut self.buckets[i], now, self.burst, self.per_s)
    }

    pub fn slots(&self) -> usize {
        self.buckets.len()
    }
}

/// v3 public server (ACIK_ISLER V3-PUB): a fixed-size per-source strike
/// counter with temporary bans. The lobby counts a strike for garbage, an
/// oversized line or a slow sender; `limit` strikes inside
/// `window_us` ban the source for `ban_us` (its connections are closed
/// before a thread or a parse is spent on them). Exact per address: a slot
/// holds one address, a colliding address takes the slot over unless the
/// holder is banned (the newcomer is then simply not tracked), so a ban
/// never falls on an innocent address that only shares a slot. Memory is
/// `slots` entries whatever the number of sources. `limit == 0` = off.
pub struct StrikeTable {
    slots: Vec<Option<StrikeSlot>>,
    hasher: std::collections::hash_map::RandomState,
    pub limit: u32,
    pub window_us: u64,
    pub ban_us: u64,
    /// Bans started since creation (stats, tests).
    pub bans: u64,
}

#[derive(Clone, Copy)]
struct StrikeSlot {
    ip: IpAddr,
    count: u32,
    window_start: u64,
    banned_until: u64,
}

impl StrikeTable {
    pub fn new(slots: usize, limit: u32, window_us: u64, ban_us: u64) -> Self {
        StrikeTable {
            slots: vec![None; slots.max(1)],
            hasher: std::collections::hash_map::RandomState::new(),
            limit,
            window_us,
            ban_us,
            bans: 0,
        }
    }

    fn index(&self, ip: IpAddr) -> usize {
        (self.hasher.hash_one(ip) % self.slots.len() as u64) as usize
    }

    /// `ip` is banned at `now`.
    pub fn banned(&self, now: u64, ip: IpAddr) -> bool {
        if self.limit == 0 {
            return false;
        }
        matches!(self.slots[self.index(ip)], Some(s) if s.ip == ip && now < s.banned_until)
    }

    /// Count one strike for `ip`; true when this strike started a ban.
    pub fn strike(&mut self, now: u64, ip: IpAddr) -> bool {
        if self.limit == 0 {
            return false;
        }
        let i = self.index(ip);
        let fresh = StrikeSlot { ip, count: 0, window_start: now, banned_until: 0 };
        let mut s = match self.slots[i] {
            Some(s) if s.ip == ip => s,
            Some(s) if now < s.banned_until => return false, // the slot belongs to another, banned source
            _ => fresh,
        };
        if now < s.banned_until {
            return false; // already banned
        }
        if now.saturating_sub(s.window_start) > self.window_us {
            s.count = 0;
            s.window_start = now;
        }
        s.count += 1;
        let ban = s.count >= self.limit;
        if ban {
            s.banned_until = now.saturating_add(self.ban_us).max(now + 1);
            s.count = 0;
            s.window_start = now;
            self.bans += 1;
        }
        self.slots[i] = Some(s);
        ban
    }

    pub fn slots(&self) -> usize {
        self.slots.len()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn strike_table_bans_after_the_limit_and_expires() {
        let mut t = StrikeTable::new(64, 3, 1_000_000, 2_000_000);
        let a: IpAddr = "203.0.113.7".parse().unwrap();
        let b: IpAddr = "203.0.113.8".parse().unwrap();
        assert!(!t.strike(10, a));
        assert!(!t.strike(20, a));
        assert!(!t.banned(30, a));
        assert!(t.strike(30, a), "third strike bans");
        assert!(t.banned(40, a));
        assert!(!t.banned(40, b), "another source is not banned");
        assert!(!t.strike(50, a), "no double ban");
        assert!(t.banned(2_000_029, a));
        assert!(!t.banned(2_000_031, a), "ban expired");
        // strikes spread wider than the window do not add up
        let mut t = StrikeTable::new(64, 3, 1_000_000, 2_000_000);
        for k in 0..10u64 {
            assert!(!t.strike(1 + k * 600_000, b));
        }
        assert!(!t.banned(10_000_000, b));
        // off
        let mut t = StrikeTable::new(64, 0, 1_000_000, 2_000_000);
        for _ in 0..100 {
            assert!(!t.strike(5, a));
        }
        assert!(!t.banned(6, a));
        // a million distinct sources: bounded memory; colliding sources never lift a ban
        let mut t = StrikeTable::new(64, 2, 1_000_000_000, 1_000_000_000);
        t.strike(1, a);
        assert!(t.strike(2, a));
        for k in 0..1_000_000u32 {
            let ip = IpAddr::V4(std::net::Ipv4Addr::from(k.wrapping_mul(2_654_435_761)));
            t.strike(3 + k as u64, ip);
        }
        assert_eq!(t.slots(), 64);
        assert!(t.banned(2_000_000, a));
    }

    #[test]
    fn limit_key_is_the_ipv4_address_or_the_ipv6_slash_64() {
        let k = |s: &str| limit_key(s.parse::<IpAddr>().unwrap()).to_string();
        assert_eq!(k("203.0.113.7"), "203.0.113.7");
        assert_eq!(k("::ffff:203.0.113.7"), "203.0.113.7", "a dual-stack listener's IPv4 client");
        assert_eq!(k("2001:db8:1:2:aaaa:bbbb:cccc:dddd"), "2001:db8:1:2::");
        assert_eq!(k("2001:db8:1:2::1"), k("2001:db8:1:2:ffff:ffff:ffff:ffff"), "one /64, one key");
        assert_ne!(k("2001:db8:1:2::1"), k("2001:db8:1:3::1"), "the next /64 is another source");
        assert_eq!(k("::1"), "::");
        // a whole /64 rotating addresses is one source for the tables
        let mut t = RateTable::new(64, 5.0, 0.0);
        let ok = (0..50u16)
            .filter(|i| t.allow(1_000, limit_key(IpAddr::V6(Ipv6Addr::new(0x2001, 0xdb8, 7, 7, *i, 1, 2, 3)))))
            .count();
        assert_eq!(ok, 5, "the burst of one source, not 50 bursts");
        let mut st = StrikeTable::new(64, 3, 1_000_000, 2_000_000);
        for i in 0..3u16 {
            st.strike(10 + i as u64, limit_key(IpAddr::V6(Ipv6Addr::new(0x2001, 0xdb8, 7, 7, i, 0, 0, 9))));
        }
        assert!(st.banned(20, limit_key("2001:db8:7:7:dead:beef:0:1".parse().unwrap())), "the /64 is banned");
        assert!(!st.banned(20, limit_key("2001:db8:7:8::1".parse().unwrap())), "the next /64 is not");
    }

    #[test]
    fn rate_table_is_bounded_and_limits_one_source() {
        let mut t = RateTable::new(64, 5.0, 5.0);
        let ip: IpAddr = "192.168.1.9".parse().unwrap();
        let ok = (0..20).filter(|_| t.allow(1_000, ip)).count();
        assert_eq!(ok, 5, "burst");
        assert!(t.allow(1_000 + 200_000, ip), "refilled after 200 ms");
        // a million distinct sources: memory stays at 64 buckets
        for k in 0..1_000_000u32 {
            let ip = IpAddr::V4(std::net::Ipv4Addr::from(k.wrapping_mul(2_654_435_761)));
            t.allow(2_000_000 + k as u64, ip);
        }
        assert_eq!(t.slots(), 64);
    }
}
