//! Per-link transport state shared by the relay (one per session) and the
//! runner-side client: datagram sequencing and anti-replay, tag
//! verification, RTT, the R lane (reliable, ordered, RTO/TLP/RACK), ack
//! scheduling and the per-destination datagram budget.

pub mod antireplay;
pub mod link;
pub mod rtt;

pub use antireplay::ReplayWindow;
pub use link::*;
pub use rtt::RttEstimator;
