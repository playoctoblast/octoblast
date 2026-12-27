//! Sliding anti-replay window over datagram sequence numbers (128 wide,
//! RFC 4303 §3.4.3 style). A datagram is checked before the (costly) tag
//! verification and committed only after the tag verified.

#[derive(Clone, Debug, Default)]
pub struct ReplayWindow {
    highest: u32,
    /// bit i set => sequence (highest - i) was accepted.
    bits: u128,
}

impl ReplayWindow {
    pub const SIZE: u32 = 128;

    pub fn new() -> Self {
        Self::default()
    }

    pub fn highest(&self) -> u32 {
        self.highest
    }

    /// Would `seq` be accepted?
    pub fn check(&self, seq: u32) -> bool {
        if seq == 0 {
            return false;
        }
        if seq > self.highest {
            return true;
        }
        let off = self.highest - seq;
        if off >= Self::SIZE {
            return false;
        }
        self.bits & (1u128 << off) == 0
    }

    /// Commit `seq` (must have passed `check`). Returns true if it is the
    /// new highest.
    pub fn accept(&mut self, seq: u32) -> bool {
        debug_assert!(self.check(seq));
        if seq > self.highest {
            let shift = seq - self.highest;
            self.bits = if shift >= Self::SIZE {
                0
            } else {
                self.bits << shift
            };
            self.bits |= 1;
            self.highest = seq;
            true
        } else {
            self.bits |= 1u128 << (self.highest - seq);
            false
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn window() {
        let mut w = ReplayWindow::new();
        assert!(!w.check(0));
        assert!(w.check(1));
        w.accept(1);
        assert!(!w.check(1));
        assert!(w.check(3));
        w.accept(3);
        assert!(w.check(2));
        w.accept(2);
        assert!(!w.check(2));
        w.accept(200);
        assert!(!w.check(72)); // 128 behind
        assert!(w.check(73));
        w.accept(73);
        assert!(!w.check(73));
        assert!(!w.check(3));
    }
}
