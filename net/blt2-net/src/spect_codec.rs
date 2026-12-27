//! SEY-5 seam for the set codec, filled by SEY-6: what the relay's
//! spectator store needs from an encoder.
//!
//! The relay keeps ONE encoder per room and DataSharing session ("encode
//! once", SEY_PROTOCOL §6): every spectator gets the same batch bytes. The
//! store (`relay::spect`) decides the batch and chunk boundaries (§7.3):
//! it calls [`SetEncoder::reset`] at every chunk start, [`SetEncoder::push`]
//! for every composed set, reads [`SetEncoder::open_len`] after each set
//! (a batch closes at [`crate::spect_wire::BATCH_SOFT_MAX`]) and
//! [`SetEncoder::take_batch`] when a batch closes (time, chunk end, session
//! end, soft max, or before a live event).
//!
//! SEY-6: [`Splr1`] (codec id [`crate::spect_wire::CODEC_SPLR1`] = 1, the
//! format of [`crate::splr`]) is the product encoder ([`default_encoder`]).
//! [`Verbatim`] (codec id [`crate::spect_wire::CODEC_VERBATIM_STANDIN`] = 0)
//! is SEY-5's stand-in, kept for tests only: each set as
//! `u32 n | u16 bitmap | u16 data_len | data`; no product app accepts it.

/// One encoder per room and DataSharing session.
pub trait SetEncoder: Send {
    /// The SPEC_OPEN / SPEC_SETS codec value.
    fn codec_id(&self) -> u8;
    /// A chunk starts (the decoder resets before the next batch).
    fn reset(&mut self);
    /// Append one composed set to the open batch.
    fn push(&mut self, ds_epoch: u32, n: u32, bitmap: u16, data_len: u16, data: &[u8]);
    /// Bytes the open batch would have if it closed now.
    fn open_len(&self) -> usize;
    /// Close the open batch and return its bytes (whole codec records).
    fn take_batch(&mut self) -> Vec<u8>;
    /// SEY-6: true once a pushed set could not be encoded (the capture
    /// never produces one: its sets pass `ds_slots_ok`); the store then
    /// stops this session (`broken`).
    fn failed(&self) -> bool {
        false
    }
}

pub type EncoderFactory = fn() -> Box<dyn SetEncoder>;

/// The encoder new sessions get: SPLR v1.
pub fn default_encoder() -> Box<dyn SetEncoder> {
    Box::new(Splr1::default())
}

/// SEY-5's stand-in, for tests that want it (`RelaySpect::encoder`).
pub fn verbatim_encoder() -> Box<dyn SetEncoder> {
    Box::new(Verbatim::default())
}

/// SEY-6: SPLR v1 behind the seam. A batch is the encoder's output since
/// the last `take_batch`, its open run flushed at the batch end (§7.3).
#[derive(Default)]
pub struct Splr1 {
    enc: crate::splr::Encoder,
    buf: Vec<u8>,
    failed: bool,
}

impl SetEncoder for Splr1 {
    fn codec_id(&self) -> u8 {
        crate::spect_wire::CODEC_SPLR1
    }
    fn reset(&mut self) {
        debug_assert!(self.enc.pending_len() == 0 && self.buf.is_empty(), "chunk reset inside an open batch");
        self.enc.reset();
    }
    fn push(&mut self, ds_epoch: u32, n: u32, bitmap: u16, data_len: u16, data: &[u8]) {
        if self.failed {
            return;
        }
        if self.enc.push(ds_epoch, n, bitmap, data_len, data, &mut self.buf).is_err() {
            self.failed = true;
        }
    }
    fn open_len(&self) -> usize {
        self.buf.len() + self.enc.pending_len()
    }
    fn take_batch(&mut self) -> Vec<u8> {
        self.enc.flush(&mut self.buf);
        // an exact-size copy: the store counts len, and the stored block must
        // be that small (handing out the growing buffer, or shrinking it in
        // place, kept ~1 KiB blocks for ~600-byte batches: 64 MiB counted held
        // ~100 MiB resident on macOS); the buffer is reused for the next batch
        let v = self.buf.as_slice().to_vec();
        self.buf.clear();
        v
    }
    fn failed(&self) -> bool {
        self.failed
    }
}

/// SEY-5 stand-in codec (see the module doc).
#[derive(Default)]
pub struct Verbatim {
    buf: Vec<u8>,
}

/// Bytes of one set in the stand-in format.
pub const VERBATIM_HEAD: usize = 8;

impl SetEncoder for Verbatim {
    fn codec_id(&self) -> u8 {
        crate::spect_wire::CODEC_VERBATIM_STANDIN
    }
    fn reset(&mut self) {}
    fn push(&mut self, _ds_epoch: u32, n: u32, bitmap: u16, data_len: u16, data: &[u8]) {
        self.buf.extend_from_slice(&n.to_le_bytes());
        self.buf.extend_from_slice(&bitmap.to_le_bytes());
        self.buf.extend_from_slice(&data_len.to_le_bytes());
        self.buf.extend_from_slice(data);
    }
    fn open_len(&self) -> usize {
        self.buf.len()
    }
    fn take_batch(&mut self) -> Vec<u8> {
        std::mem::take(&mut self.buf)
    }
}

/// A decoded set of the stand-in format: (n, bitmap, data_len, data).
pub type VerbatimSet = (u32, u16, u16, Vec<u8>);

/// Decode `count` stand-in sets from `data` (consumed exactly; every set
/// must pass the members' slot rules, `ds_slots_ok`).
pub fn verbatim_decode(data: &[u8], count: usize) -> Option<Vec<VerbatimSet>> {
    let mut out = Vec::with_capacity(count);
    let mut p = 0usize;
    for _ in 0..count {
        let h = data.get(p..p + VERBATIM_HEAD)?;
        let n = u32::from_le_bytes([h[0], h[1], h[2], h[3]]);
        let bitmap = u16::from_le_bytes([h[4], h[5]]);
        let dl = u16::from_le_bytes([h[6], h[7]]);
        if bitmap != 0 && !crate::proto::wire::ds_slots_ok(bitmap, dl) {
            return None;
        }
        let len = bitmap.count_ones() as usize * dl as usize;
        let d = data.get(p + VERBATIM_HEAD..p + VERBATIM_HEAD + len)?.to_vec();
        p += VERBATIM_HEAD + len;
        out.push((n, bitmap, dl, d));
    }
    (p == data.len()).then_some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn verbatim_round_trip() {
        let mut e = Verbatim::default();
        e.push(1, 0, 0b101, 2, &[1, 2, 3, 4]);
        e.push(1, 1, 0b1, 2, &[9, 9]);
        assert_eq!(e.open_len(), 8 + 4 + 8 + 2);
        let b = e.take_batch();
        assert_eq!(e.open_len(), 0);
        let d = verbatim_decode(&b, 2).unwrap();
        assert_eq!(d[0], (0, 0b101, 2, vec![1, 2, 3, 4]));
        assert_eq!(d[1], (1, 1, 2, vec![9, 9]));
        assert!(verbatim_decode(&b, 1).is_none(), "data must be consumed exactly");
        assert!(verbatim_decode(&b, 3).is_none());
    }
}
