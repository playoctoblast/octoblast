//! Golden test vectors for the C++ client (`tests/golden/b2w2_vectors.txt`;
//! the file keeps its 3.1 name, its content is B2W/3 since SEC-3).
//!
//! Everything is derived from fixed inputs, so the file is reproducible:
//! `cargo test --test golden` checks the checked-in file byte for byte and
//! decodes every vector; `B2W_REGEN=1 cargo test --test golden` rewrites it.
//!
//! File format (line oriented, for a trivial C++ parser):
//! ```text
//! # comment
//! [section-kind name]
//! key = value
//! ```
//! Section kinds: `keys` (ticket, session, derived keys), `datagram`
//! (a valid datagram: `dir` c2s|s2c tells which key seals it, `hex`, and
//! `plain`: the same datagram with its payload decrypted, tag bytes kept),
//! `negative` (must be rejected: `expect` names the error class, `hex`).

use crate::proto::crypto::{LaneKey, Ticket, DIR_C2S, DIR_S2C};
use crate::proto::wire::*;
use crate::util::hex;

pub struct Vector {
    pub kind: &'static str,
    pub name: String,
    pub fields: Vec<(String, String)>,
}

pub fn fixed_ticket() -> Ticket {
    let mut id = [0u8; 16];
    let mut secret = [0u8; 32];
    for (i, b) in id.iter_mut().enumerate() {
        *b = i as u8;
    }
    for (i, b) in secret.iter_mut().enumerate() {
        *b = 0xA0u8.wrapping_add(i as u8);
    }
    Ticket { id, secret }
}

pub const FIXED_SESSION: u64 = 0x1122_3344_5566_7788;

fn header(seq: u32, echo: bool) -> Header {
    Header {
        kind: KIND_DATA,
        echo,
        session_id: FIXED_SESSION,
        seq,
        r_ack: 7,
        r_sack: 0x0000_0005,
        t_tx: 0x0102_0304,
        t_echo: if echo { 0x0A0B_0C0D } else { 0 },
        t_held: if echo { 1500 } else { 0 },
    }
}

fn datagram(key: &LaneKey, seq: u32, frames: &[(Option<u32>, Record)]) -> Vec<u8> {
    let mut b = DatagramBuilder::new(&header(seq, true));
    for (rs, r) in frames {
        assert!(b.push(&encode_framed(*rs, r)));
    }
    b.finish(key)
}

fn pkt(dest: u16, port: u8, prio: u8, n: usize, seed: u8) -> WmPacket {
    WmPacket {
        dest,
        port,
        prio,
        data: (0..n).map(|i| seed.wrapping_add(i as u8)).collect(),
    }
}

/// All records used by the vectors, with the direction that signs them.
pub fn sample_records() -> Vec<(&'static str, &'static str, Option<u32>, Record)> {
    let mut ssid = [0u8; SSID_LEN];
    for (i, b) in ssid.iter_mut().enumerate() {
        *b = 0x30 + i as u8;
    }
    vec![
        ("nop", "s2c", Some(1), Record::Nop),
        (
            "assoc_req",
            "c2s",
            Some(1),
            Record::AssocReq(AssocReq {
                bss_epoch: 2,
                assoc_epoch: 0,
                req_id: 0x0102,
                child_slot: NO_SLOT,
                mac: [0x00, 0x09, 0xBF, 0x11, 0x22, 0x33],
                ssid,
            }),
        ),
        (
            "assoc_resp",
            "s2c",
            Some(2),
            Record::AssocResp(AssocResp {
                bss_epoch: 2,
                assoc_epoch: 9,
                req_id: 0x0102,
                child_slot: 3,
                result: assoc_result::OK,
                aid: 1,
                parent_max: 0x200,
                child_max: 0x30,
            }),
        ),
        (
            "disassoc",
            "s2c",
            Some(3),
            Record::Disassoc(Disassoc {
                bss_epoch: 2,
                assoc_epoch: 9,
                aid: 1,
                origin: disassoc_origin::PARENT,
                reason: 3,
                child_slot: 3,
            }),
        ),
        (
            "parent_state",
            "c2s",
            Some(4),
            Record::ParentState(ParentState {
                bss_epoch: 2,
                state: parent_state::STARTED,
                entry_open: true,
                max_entry: 7,
                parent_max: 0x200,
                child_max: 0x30,
                mac: [0x00, 0x09, 0xBF, 0xAA, 0xBB, 0xCC],
            }),
        ),
        (
            "member_event",
            "s2c",
            Some(5),
            Record::MemberEvent(MemberEvent {
                slot: 4,
                aid: 2,
                event: member_event::STALLED,
                reason: 0,
                silent_ms: 600,
                assoc_epoch: 11,
            }),
        ),
        (
            "wm_round",
            "c2s",
            Some(6),
            Record::WmRound(WmRound {
                bss_epoch: 2,
                assoc_epoch: 0,
                round: 1000,
                flags: 0,
                pkts: vec![pkt(0xFFFF, 1, 1, 6, 0x10), pkt(0x0002, 14, 2, 40, 0x80)],
            }),
        ),
        (
            "wm_reply",
            "c2s",
            Some(7),
            Record::WmReply(WmReply {
                bss_epoch: 2,
                assoc_epoch: 9,
                round: 1000,
                aid: 1,
                pkts: vec![pkt(0x0001, 1, 1, 8, 0x40)],
            }),
        ),
        (
            "ds_open_parent",
            "c2s",
            Some(8),
            Record::DsOpen(DsOpen {
                ds_epoch: 1,
                bss_epoch: 3,
                port: 15,
                aid: 0,
                aid_bitmap: 0x00FF,
                data_len: 32,
                l: 0,
                flags: 0,
                k: 0,
                j: 0,
            }),
        ),
        (
            "ds_open_notify",
            "s2c",
            Some(9),
            Record::DsOpen(DsOpen {
                ds_epoch: 1,
                bss_epoch: 3,
                port: 15,
                aid: 2,
                aid_bitmap: 0x00FF,
                data_len: 32,
                l: 5,
                // M5 close: the host's kids_at_open, copied by the relay
                flags: ds_open_flags::KIDS_AT_OPEN,
                k: 120,
                j: 125,
            }),
        ),
        (
            "ds_close",
            "s2c",
            Some(10),
            Record::DsClose(DsClose {
                ds_epoch: 1,
                aid: 2,
                reason: ds_close_reason::HALTED,
                final_n: None,
            }),
        ),
        (
            "welcome",
            "s2c",
            None,
            Record::Welcome(Welcome {
                proto: PROTO_VERSION,
                role: role::CHILD,
                slot: 3,
                mode: mode::DEDICATED,
                max_stations: 8,
                t_drop_ms: 5000,
                server_flags: 0,
            }),
        ),
        ("reject", "s2c", None, Record::Reject(Reject { reason: reject_reason::BUILD_MISMATCH })),
        ("bye", "c2s", None, Record::Bye(Bye { reason: bye_reason::QUIT })),
        (
            "ds_input",
            "c2s",
            None,
            Record::DsInput(DsInput {
                ds_epoch: 1,
                first_i: 41,
                count: 2,
                data_len: 32,
                data: (0..64u8).collect(),
            }),
        ),
        (
            "ds_set",
            "s2c",
            None,
            Record::DsSet(DsSet {
                ds_epoch: 1,
                n: 130,
                recv_bitmap: 0x0007,
                data_len: 32,
                data: (0..96u8).map(|x| x.wrapping_mul(3)).collect(),
            }),
        ),
        (
            "ds_ack_c2s",
            "c2s",
            None,
            Record::DsAck(DsAck {
                ds_epoch: 1,
                next: 131,
                sack: 0b101,
            }),
        ),
        (
            "ds_ack_s2c",
            "s2c",
            None,
            Record::DsAck(DsAck {
                ds_epoch: 1,
                next: 43,
                sack: 0,
            }),
        ),
        (
            "beacon",
            "c2s",
            None,
            Record::Beacon(Beacon {
                bss_epoch: 3,
                version: 17,
                flags: 3,
                pparam: (0..64u8).collect(),
                ginfo: (0..48u8).map(|x| 0xFF - x).collect(),
            }),
        ),
        (
            "stats",
            "s2c",
            None,
            Record::Stats(Stats {
                rtt_us: 101_000,
                rttvar_us: 9_000,
                loss_ppm: 20_000,
                entries: vec![
                    StatsEntry {
                        slot: 0,
                        aid: 0,
                        flags: 0,
                        rtt_us: 99_000,
                    },
                    StatsEntry {
                        slot: 3,
                        aid: NO_AID,
                        flags: 1,
                        rtt_us: 120_000,
                    },
                ],
            }),
        ),
        (
            "echo",
            "c2s",
            None,
            Record::Echo(Echo {
                nonce: 0xCAFEBABE,
                reply: false,
            }),
        ),
        ("path_challenge", "s2c", None, Record::PathChallenge(*b"chal-123")),
        ("path_response", "c2s", None, Record::PathResponse(*b"chal-123")),
        // appended last so the earlier vectors keep their bytes; base = the
        // header's r_ack (7); records 8, 10 and 40 received
        (
            "sack_ext",
            "c2s",
            None,
            Record::SackExt(SackExt {
                base: 7,
                bits: vec![0x05, 0x00, 0x00, 0x00, 0x01],
            }),
        ),
        // M6 fix (appended last, earlier vectors keep their bytes): a graceful
        // close with the last composed set (flags FINAL + final_n), sent ahead
        // of the children's deauthentication
        (
            "ds_close_final",
            "s2c",
            Some(11),
            Record::DsClose(DsClose {
                ds_epoch: 7,
                aid: 1,
                reason: ds_close_reason::RESET,
                final_n: Some(12_871),
            }),
        ),
    ]
}

pub fn build_vectors() -> Vec<Vector> {
    let t = fixed_ticket();
    let (c2s, s2c) = t.derive_raw(FIXED_SESSION);
    let kc = LaneKey::new(&c2s, DIR_C2S);
    let ks = LaneKey::new(&s2c, DIR_S2C);
    let mut v = Vec::new();
    v.push(Vector {
        kind: "keys",
        name: "fixed".into(),
        fields: vec![
            ("ticket_id".into(), hex(&t.id)),
            ("ticket_secret".into(), hex(&t.secret)),
            ("ticket_text".into(), t.encode()),
            ("session_id".into(), format!("{:016x}", FIXED_SESSION)),
            ("hkdf_salt".into(), hex(crate::proto::crypto::HKDF_SALT)),
            ("info_c2s".into(), {
                let mut i = crate::proto::crypto::INFO_C2S.to_vec();
                i.extend_from_slice(&t.id);
                i.extend_from_slice(&FIXED_SESSION.to_le_bytes());
                hex(&i)
            }),
            ("k_c2s".into(), hex(&c2s)),
            ("k_s2c".into(), hex(&s2c)),
            // SEC-3: "abc" sealed with no clear part under k_c2s, session_id, seq 1 (ciphertext | tag)
            ("aead_c2s_seq1_abc".into(), {
                let mut b = b"abc".to_vec();
                kc.seal(FIXED_SESSION, 1, &mut b, 0);
                hex(&b)
            }),
            ("nonce_c2s_seq1".into(), hex(&crate::proto::crypto::lane_nonce(DIR_C2S, FIXED_SESSION, 1))),
        ],
    });
    // HELLO
    let hh = Header {
        kind: KIND_HELLO,
        echo: false,
        session_id: FIXED_SESSION,
        seq: 1,
        r_ack: 0,
        r_sack: 0,
        t_tx: 0x0102_0304,
        t_echo: 0,
        t_held: 0,
    };
    let hello = Hello {
        proto: PROTO_VERSION,
        ticket_id: t.id,
        mac: [0x00, 0x09, 0xBF, 0x11, 0x22, 0x33],
        build_hash: *b"BUILD001",
        rom_sha1: [0x5A; 20],
        client_time_ms: 1_760_000_000_000,
    };
    let hd = build_hello(&hh, &hello, &kc);
    v.push(Vector {
        kind: "datagram",
        name: "hello".into(),
        fields: vec![
            ("dir".into(), "c2s".into()),
            ("desc".into(), "HELLO, 256 bytes, kind=1, zero padding".into()),
            ("hex".into(), hex(&hd)),
        ],
    });
    // one DATA datagram per record type
    for (i, (name, dir, rs, rec)) in sample_records().into_iter().enumerate() {
        let key = if dir == "c2s" { &kc } else { &ks };
        let d = datagram(key, 100 + i as u32, &[(rs, rec.clone())]);
        v.push(Vector {
            kind: "datagram",
            name: format!("data_{}", name),
            fields: vec![
                ("dir".into(), dir.into()),
                ("desc".into(), format!("DATA with one {} record", rec.name())),
                ("hex".into(), hex(&d)),
            ],
        });
    }
    // a coalesced datagram: R + F + U records together
    let recs = sample_records();
    let pick = |n: &str| recs.iter().find(|x| x.0 == n).unwrap().clone();
    let a = pick("wm_reply");
    let b = pick("ds_input");
    let c = pick("ds_ack_c2s");
    let e = pick("echo");
    let d = datagram(&kc, 200, &[(a.2, a.3), (b.2, b.3), (c.2, c.3), (e.2, e.3)]);
    v.push(Vector {
        kind: "datagram",
        name: "data_coalesced".into(),
        fields: vec![
            ("dir".into(), "c2s".into()),
            ("desc".into(), "WM_REPLY(R) + DS_INPUT(F) + DS_ACK(F) + ECHO(U) in one datagram".into()),
            ("hex".into(), hex(&d)),
        ],
    });
    // ack-only datagram without echo
    let d = DatagramBuilder::new(&header(201, false)).finish(&kc);
    v.push(Vector {
        kind: "datagram",
        name: "data_ack_only".into(),
        fields: vec![
            ("dir".into(), "c2s".into()),
            ("desc".into(), "header only (acks), no echo".into()),
            ("hex".into(), hex(&d)),
        ],
    });
    // negatives
    let good = datagram(&kc, 300, &[(None, pick("ds_input").3)]);
    let mut negs: Vec<(&str, &str, Vec<u8>)> = Vec::new();
    let mut x = good.clone();
    x[0] = 0x00;
    negs.push(("bad_magic", "BadMagic", x));
    let mut x = good.clone();
    x[2] = 1;
    negs.push(("bad_version", "BadVersion", x));
    let mut x = good.clone();
    x[3] |= 0x80;
    negs.push(("reserved_flag", "BadFlags", x));
    let mut x = good.clone();
    let n = x.len();
    x[n - 1] ^= 1;
    negs.push(("bad_tag", "BadTag", x));
    negs.push(("too_short", "TooShort", good[..HEADER_LEN + TAG_LEN - 1].to_vec()));
    // record-level negatives (validly tagged, so only the record parser rejects them)
    let resign = |mut body: Vec<u8>| -> Vec<u8> {
        let l = body.len();
        body.truncate(l - TAG_LEN);
        kc.seal_datagram(&mut body);
        body
    };
    // DS_SET whose data does not match popcount(recv_bitmap) * data_len
    {
        let mut w = Writer::new();
        header(301, true).encode(&mut w);
        w.u8(rt::DS_SET);
        w.u16(12 + 64);
        w.u32(1);
        w.u32(5);
        w.u16(0x0007); // 3 slots
        w.u16(32);
        w.zeros(64); // only 2 slots of data
        w.zeros(TAG_LEN);
        negs.push(("ds_set_length_mismatch", "BadField|Truncated|BadLength", resign(w.buf)));
    }
    // ASSOC_RESP with aid 8
    {
        let mut rec = encode_framed(Some(1), &pick("assoc_resp").3);
        // body offset: type(1) len(2) rseq(4); aid at body+12
        rec[7 + 12] = 8;
        let mut w = Writer::new();
        header(302, true).encode(&mut w);
        w.bytes(&rec);
        w.zeros(TAG_LEN);
        negs.push(("assoc_resp_aid_8", "BadField", resign(w.buf)));
    }
    // DS_OPEN with an undefined flag bit (M5 close: only KIDS_AT_OPEN is defined)
    {
        let mut rec = encode_framed(Some(1), &pick("ds_open_notify").3);
        // body offset 7; flags at body+15 (after ds_epoch, bss_epoch, port, aid, aid_bitmap, data_len, l)
        rec[7 + 15] = 0x02;
        let mut w = Writer::new();
        header(307, true).encode(&mut w);
        w.bytes(&rec);
        w.zeros(TAG_LEN);
        negs.push(("ds_open_unknown_flag", "BadField", resign(w.buf)));
    }
    // DS_CLOSE with an undefined flag bit (M6 fix: only FINAL is defined)
    {
        let mut rec = encode_framed(Some(1), &pick("ds_close").3);
        // body offset 7; flags (u16) at body+6
        rec[7 + 6] = 0x02;
        let mut w = Writer::new();
        header(308, true).encode(&mut w);
        w.bytes(&rec);
        w.zeros(TAG_LEN);
        negs.push(("ds_close_unknown_flag", "BadField", resign(w.buf)));
    }
    // DS_CLOSE with FINAL set but no final_n (8-byte body)
    {
        let mut rec = encode_framed(Some(1), &pick("ds_close").3);
        rec[7 + 6] = 0x01;
        let mut w = Writer::new();
        header(309, true).encode(&mut w);
        w.bytes(&rec);
        w.zeros(TAG_LEN);
        negs.push(("ds_close_final_truncated", "Truncated|BadLength", resign(w.buf)));
    }
    // unknown record type
    {
        let mut w = Writer::new();
        header(303, true).encode(&mut w);
        w.u8(0x7F);
        w.u16(0);
        w.zeros(TAG_LEN);
        negs.push(("unknown_record", "UnknownRecord", resign(w.buf)));
    }
    // record length running past the payload
    {
        let mut w = Writer::new();
        header(304, true).encode(&mut w);
        w.u8(rt::ECHO);
        w.u16(200);
        w.u32(1);
        w.zeros(TAG_LEN);
        negs.push(("record_overrun", "Truncated", resign(w.buf)));
    }
    // HELLO with non-zero padding
    {
        let mut hx = kc.open_datagram(&hd).unwrap(); // SEC-3: change the plaintext, then seal again
        hx[HELLO_LEN - TAG_LEN - 1] = 1;
        let l = hx.len();
        hx.truncate(l - TAG_LEN);
        kc.seal_datagram(&mut hx);
        negs.push(("hello_padding", "HelloPadding", hx));
    }
    // SACK_EXT whose bitmap ends in a zero byte (not canonical)
    {
        let mut w = Writer::new();
        header(305, true).encode(&mut w);
        w.u8(rt::SACK_EXT);
        w.u16(6 + 2);
        w.u32(7);
        w.u8(2);
        w.u8(0);
        w.u8(0x01);
        w.u8(0x00);
        w.zeros(TAG_LEN);
        negs.push(("sack_ext_trailing_zero", "BadField", resign(w.buf)));
    }
    // a record larger than MAX_RECORD (room for a full SACK_EXT is reserved)
    {
        let mut w = Writer::new();
        header(306, true).encode(&mut w);
        let count = 34u8;
        let dl = 32u16;
        w.u8(rt::DS_INPUT);
        w.u16(12 + count as u16 * dl);
        w.u32(1);
        w.u32(0);
        w.u8(count);
        w.u8(0);
        w.u16(dl);
        w.zeros(count as usize * dl as usize);
        w.zeros(TAG_LEN);
        negs.push(("record_over_max_record", "BadLength", resign(w.buf)));
    }
    for (name, expect, bytes) in negs {
        v.push(Vector {
            kind: "negative",
            name: name.into(),
            fields: vec![("expect".into(), expect.into()), ("dir".into(), "c2s".into()), ("hex".into(), hex(&bytes))],
        });
    }
    // M3a (appended last so every earlier vector keeps its bytes): the
    // development tickets of `blt2-server --dev-room`, which runners derive
    // themselves (C++ wmnet: NDS_WMNET_ROOM / NDS_WMNET_DEV_SECRET /
    // NDS_WMNET_SLOT).
    for (secret, room, slot) in [("blt2-dev", "m3a", 0u8), ("blt2-dev", "m3a", 7u8), ("s3cr3t", "room with spaces", 3u8)] {
        let t = Ticket::dev(secret.as_bytes(), room, slot);
        v.push(Vector {
            kind: "keys",
            name: format!("dev_ticket_{}_{}", room.replace(' ', "_"), slot),
            fields: vec![
                ("dev_secret".into(), secret.into()),
                ("room".into(), room.into()),
                ("slot".into(), slot.to_string()),
                ("ticket_text".into(), t.encode()),
            ],
        });
    }
    // V22 online party (appended last so every earlier vector keeps its
    // bytes): PARTY_INPUT alone, the datagram shape of PROTOCOL.md §7 item 12
    // (PARTY_INPUT [a,b] before DS_INPUT [a,b], then DS_ACK), WELCOME with
    // server_flags PARTY, and the negatives of the PARTY_INPUT decoder.
    let pi = party_input_sample();
    let d = datagram(&kc, 400, &[(None, pi.clone())]);
    v.push(Vector {
        kind: "datagram",
        name: "party_input".into(),
        fields: vec![
            ("dir".into(), "c2s".into()),
            ("desc".into(), "DATA with one PARTY_INPUT record (count 2, nv 3)".into()),
            ("hex".into(), hex(&d)),
        ],
    });
    let din = Record::DsInput(DsInput {
        ds_epoch: 4,
        first_i: 77,
        count: 2,
        data_len: 32,
        data: (0..64u8).map(|x| x ^ 0x5A).collect(),
    });
    let ack = Record::DsAck(DsAck { ds_epoch: 4, next: 80, sack: 0 });
    let d = datagram(&kc, 401, &[(None, pi.clone()), (None, din), (None, ack)]);
    v.push(Vector {
        kind: "datagram",
        name: "party_input_with_ds_input".into(),
        fields: vec![
            ("dir".into(), "c2s".into()),
            ("desc".into(), "PARTY_INPUT [77,78] + DS_INPUT [77,78] + DS_ACK in one datagram (owner obligation)".into()),
            ("hex".into(), hex(&d)),
        ],
    });
    let wel = Record::Welcome(Welcome {
        proto: PROTO_VERSION,
        role: role::CHILD,
        slot: 2,
        mode: mode::DEDICATED,
        max_stations: 8,
        t_drop_ms: 5000,
        server_flags: server_flags::PARTY,
    });
    let d = datagram(&ks, 402, &[(None, wel)]);
    v.push(Vector {
        kind: "datagram",
        name: "welcome_party".into(),
        fields: vec![
            ("dir".into(), "s2c".into()),
            ("desc".into(), "WELCOME with server_flags bit 0 (PARTY)".into()),
            ("hex".into(), hex(&d)),
        ],
    });
    let party_neg = |seq: u32, nv: u8, rsv: u16, keys: &[u16]| -> Vec<u8> {
        let mut w = Writer::new();
        header(seq, true).encode(&mut w);
        w.u8(rt::PARTY_INPUT);
        w.u16(12 + 2 * keys.len() as u16);
        w.u32(4);
        w.u32(77);
        w.u8(1);
        w.u8(nv);
        w.u16(rsv);
        for k in keys {
            w.u16(*k);
        }
        w.zeros(TAG_LEN);
        resign(w.buf)
    };
    let pn: Vec<(&str, &str, Vec<u8>)> = vec![
        ("party_input_nv_0", "BadField", party_neg(410, 0, 0, &[])),
        ("party_input_nv_8", "BadField", party_neg(411, 8, 0, &[0; 8])),
        ("party_input_key_bit_12", "BadField", party_neg(412, 1, 0, &[0x1001])),
        ("party_input_reserved", "Reserved", party_neg(413, 1, 1, &[0x0001])),
        ("party_input_short", "Truncated|BadLength", party_neg(414, 2, 0, &[0x0001])),
    ];
    for (name, expect, bytes) in pn {
        v.push(Vector {
            kind: "negative",
            name: name.into(),
            fields: vec![("expect".into(), expect.into()), ("dir".into(), "c2s".into()), ("hex".into(), hex(&bytes))],
        });
    }
    // SEC-3: every valid datagram also as its opened form (the C++ side checks its decryption byte for byte)
    for x in v.iter_mut().filter(|x| x.kind == "datagram") {
        let get = |k: &str| x.fields.iter().find(|f| f.0 == k).map(|f| f.1.clone()).unwrap();
        let d = crate::util::unhex(&get("hex")).unwrap();
        let key = if get("dir") == "c2s" { &kc } else { &ks };
        let plain = key.open_datagram(&d).expect("own vector opens");
        x.fields.push(("plain".into(), hex(&plain)));
    }
    v
}

/// V22: the PARTY_INPUT of the golden vectors (inputs 77, 78 of ds_epoch 4,
/// three virtual stations; every DS key bit appears once, bit 13 included).
pub fn party_input_sample() -> Record {
    Record::PartyInput(PartyInput {
        ds_epoch: 4,
        first_i: 77,
        count: 2,
        nv: 3,
        keys: vec![0x0001, 0x0010, 0x0000, 0x2000 | 0x0800, 0x0400 | 0x0003, 0x00E0],
    })
}

pub fn render(v: &[Vector]) -> String {
    let mut s = String::new();
    s.push_str("# B2W/3 golden vectors (generated by blt2-net src/vectors.rs; do not edit). SEC-3, 3.5: the file keeps\n");
    s.push_str("# its 3.1 name. All integers little-endian. dir=c2s: sealed with k_c2s; dir=s2c: sealed with k_s2c.\n");
    s.push_str("# nonce = u32le(seq) | session_id_le64[0..7] | dir (01 c2s, 02 s2c); AAD = header (+ 20 HELLO body bytes);\n");
    s.push_str("# the rest is ChaCha20-Poly1305 ciphertext, 16-byte tag appended. plain = the opened datagram (tag kept).\n");
    for x in v {
        s.push_str(&format!("\n[{} {}]\n", x.kind, x.name));
        for (k, val) in &x.fields {
            s.push_str(&format!("{} = {}\n", k, val));
        }
    }
    s
}
