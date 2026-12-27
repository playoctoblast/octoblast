//! LAN discovery on UDP 26700 (shared with B2W/2; told apart by the ASCII
//! prefix, B2W/2 datagrams start with 0xB2 0x57). LAN mode only.
//!
//! - V1 (today's launcher): `BLT2_DISCOVER_V1` -> `BLT2_SERVER=<ip>:<port>`.
//! - V2: `BLT2_DISCOVER_V2 <nonce>` -> JSON (<= 200 B)
//!   `{"v":2,"nonce":..,"lobby":port,"relay":port,"proto":2,"mode":"lan","rooms":n}`.
//!   Clients should use the packet's source IP (fixes the multi-NIC bug).
//!
//! Replies go only to loopback/private sources and are rate limited per IP
//! (no reflection to the internet).

use std::net::{SocketAddr, UdpSocket};

use crate::proto::lobby::{DISCOVERY_MAGIC, DISCOVERY_MAGIC_V2, NET_PROTO};
use crate::relay::is_private;
use crate::util::RateTable;

pub fn is_discovery(data: &[u8]) -> bool {
    data.starts_with(b"BLT2_DISCOVER")
}

pub struct Discovery {
    pub advertise_ip: String,
    pub port: u16,
    /// 5 replies burst, 5/s per source; fixed size (1024 slots), O(1).
    limit: RateTable,
    pub replies: u64,
    pub refused: u64,
}

impl Discovery {
    pub fn new(advertise_ip: String, port: u16) -> Self {
        Discovery {
            advertise_ip,
            port,
            limit: RateTable::new(1024, 5.0, 5.0),
            replies: 0,
            refused: 0,
        }
    }

    /// Reply payload for a discovery probe, if any.
    pub fn handle(&mut self, now: u64, src: SocketAddr, data: &[u8], rooms: usize) -> Option<Vec<u8>> {
        if !is_private(src.ip()) || !self.limit.allow(now, src.ip()) {
            self.refused += 1;
            return None;
        }
        let text = std::str::from_utf8(data).ok()?.trim();
        if text == DISCOVERY_MAGIC {
            self.replies += 1;
            return Some(format!("BLT2_SERVER={}:{}", self.advertise_ip, self.port).into_bytes());
        }
        if let Some(rest) = text.strip_prefix(DISCOVERY_MAGIC_V2) {
            let nonce: String = rest
                .trim()
                .chars()
                .filter(|c| c.is_ascii_alphanumeric())
                .take(16)
                .collect();
            self.replies += 1;
            let j = format!(
                "{{\"v\":2,\"nonce\":\"{}\",\"lobby\":{},\"relay\":{},\"proto\":{},\"mode\":\"lan\",\"rooms\":{}}}",
                nonce, self.port, self.port, NET_PROTO, rooms
            );
            return Some(j.into_bytes());
        }
        None
    }
}

/// Best-effort local IPv4 (default-route trick, no packet is sent).
pub fn detect_local_ip() -> Option<String> {
    let sock = UdpSocket::bind("0.0.0.0:0").ok()?;
    sock.connect("8.8.8.8:80").ok()?;
    Some(sock.local_addr().ok()?.ip().to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn v1_v2_and_refusal() {
        let mut d = Discovery::new("192.168.1.5".into(), 26700);
        let lan: SocketAddr = "192.168.1.9:5555".parse().unwrap();
        let wan: SocketAddr = "8.8.4.4:5555".parse().unwrap();
        assert_eq!(
            d.handle(1, lan, b"BLT2_DISCOVER_V1", 0).unwrap(),
            b"BLT2_SERVER=192.168.1.5:26700".to_vec()
        );
        let r = d.handle(2, lan, b"BLT2_DISCOVER_V2 abc123", 3).unwrap();
        let v: serde_json::Value = serde_json::from_slice(&r).unwrap();
        assert_eq!(v["nonce"], "abc123");
        assert_eq!(v["rooms"], 3);
        assert!(r.len() <= 200);
        assert!(d.handle(3, wan, b"BLT2_DISCOVER_V1", 0).is_none());
    }
}
