//! Golden vectors shared with the C++ client: the checked-in file must match
//! what the codec produces today, and every vector must decode (positive)
//! or be rejected (negative). `B2W_REGEN=1 cargo test --test golden`
//! rewrites the file after an intentional protocol change.

use blt2_net::proto::crypto::{LaneKey, Ticket, DIR_C2S, DIR_S2C};
use blt2_net::proto::wire::*;
use blt2_net::util::unhex;
use blt2_net::vectors::{build_vectors, render, sample_records, FIXED_SESSION};

const PATH: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/golden/b2w2_vectors.txt");

#[test]
fn golden_file_matches_codec() {
    let text = render(&build_vectors());
    if std::env::var("B2W_REGEN").is_ok() {
        std::fs::write(PATH, &text).unwrap();
    }
    let on_disk = std::fs::read_to_string(PATH).expect("golden file missing; run with B2W_REGEN=1");
    assert_eq!(on_disk, text, "golden vectors changed: protocol change? regenerate deliberately");
}

fn sections(text: &str) -> Vec<(String, String, Vec<(String, String)>)> {
    let mut out: Vec<(String, String, Vec<(String, String)>)> = Vec::new();
    for line in text.lines() {
        let l = line.trim();
        if l.is_empty() || l.starts_with('#') {
            continue;
        }
        if l.starts_with('[') && l.ends_with(']') {
            let inner = &l[1..l.len() - 1];
            let (k, n) = inner.split_once(' ').unwrap();
            out.push((k.to_string(), n.to_string(), Vec::new()));
        } else if let Some((k, v)) = l.split_once(" = ") {
            out.last_mut().unwrap().2.push((k.to_string(), v.to_string()));
        }
    }
    out
}

#[test]
fn golden_vectors_decode_and_verify() {
    let text = std::fs::read_to_string(PATH).unwrap();
    let secs = sections(&text);
    let keys = secs.iter().find(|s| s.0 == "keys").unwrap();
    let get = |f: &Vec<(String, String)>, k: &str| f.iter().find(|x| x.0 == k).unwrap().1.clone();
    let t = Ticket::parse(&get(&keys.2, "ticket_text")).unwrap();
    let (c2s, s2c) = t.derive_raw(FIXED_SESSION);
    assert_eq!(blt2_net::util::hex(&c2s), get(&keys.2, "k_c2s"));
    assert_eq!(blt2_net::util::hex(&s2c), get(&keys.2, "k_s2c"));
    let kc = LaneKey::new(&c2s, DIR_C2S);
    let ks = LaneKey::new(&s2c, DIR_S2C);
    let samples = sample_records();
    let mut n_pos = 0;
    let mut n_neg = 0;
    for (kind, name, f) in &secs {
        if kind == "keys" {
            continue;
        }
        let d = unhex(&get(f, "hex")).unwrap();
        let key = if get(f, "dir") == "c2s" { &kc } else { &ks };
        if kind == "datagram" {
            n_pos += 1;
            assert!(d.len() <= MAX_DATAGRAM);
            let h = Header::decode(&d).unwrap_or_else(|e| panic!("{}: {:?}", name, e));
            let d = key.open_datagram(&d).unwrap_or_else(|| panic!("{} tag", name));
            assert_eq!(blt2_net::util::hex(&d), get(f, "plain"), "{} plain", name);
            if h.kind == KIND_HELLO {
                assert_eq!(d.len(), HELLO_LEN);
                let hello = Hello::decode(payload_of(&d)).unwrap();
                // SEC-3 (G-3): the MAC, build and ROM hash are not readable on the wire, the ticket id is
                let wire = get(f, "hex");
                assert!(!wire.contains(&blt2_net::util::hex(&hello.mac)), "{}: MAC in clear", name);
                assert!(!wire.contains(&blt2_net::util::hex(&hello.rom_sha1)), "{}: ROM hash in clear", name);
                assert!(wire.contains(&blt2_net::util::hex(&hello.ticket_id)), "{}: ticket id clear", name);
                continue;
            }
            let frames = parse_records(payload_of(&d)).unwrap_or_else(|e| panic!("{}: {:?}", name, e));
            assert_eq!(reencode_payload(&frames), payload_of(&d).to_vec(), "{} canonical", name);
            if let Some(sn) = name.strip_prefix("data_") {
                if let Some(s) = samples.iter().find(|x| x.0 == sn) {
                    assert_eq!(frames.len(), 1);
                    assert_eq!(frames[0].rec, s.3, "{}", name);
                    assert_eq!(frames[0].rseq, s.2, "{}", name);
                }
            }
        } else {
            n_neg += 1;
            let expect = get(f, "expect");
            let res: Result<(), String> = (|| {
                let h = Header::decode(&d).map_err(|e| format!("{:?}", e))?;
                let Some(d) = key.open_datagram(&d) else {
                    return Err("BadTag".into());
                };
                if h.kind == KIND_HELLO {
                    Hello::decode(payload_of(&d)).map_err(|e| format!("{:?}", e))?;
                } else {
                    parse_records(payload_of(&d)).map_err(|e| format!("{:?}", e))?;
                }
                Ok(())
            })();
            let err = res.expect_err(name);
            assert!(
                expect.split('|').any(|e| err.starts_with(e)),
                "{}: expected {} got {}",
                name,
                expect,
                err
            );
        }
    }
    assert!(n_pos >= 25 && n_neg >= 9, "{} {}", n_pos, n_neg);
}
