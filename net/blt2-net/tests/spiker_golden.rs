//! 3.7 Z-SUNUCU: the golden vectors of docs/v37/SPIKER_PROTOCOL.md. `BLT2_GOLDEN_REGEN=1` writes them. The same files are
//! read by `net/spiker/tests/test_spiker.py` (the program that has the lines written) and are meant for the app's client.
//! Every name is invented.

use std::path::PathBuf;

use blt2_net::lobby_spiker::*;
use blt2_net::proto::lobby::*;
use blt2_net::proto::spiker::*;

fn golden(name: &str, text: &str) {
    let path = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/golden").join(name);
    if std::env::var("BLT2_GOLDEN_REGEN").is_ok() {
        std::fs::write(&path, text).unwrap();
    }
    assert_eq!(text, std::fs::read_to_string(&path).expect("golden file (BLT2_GOLDEN_REGEN=1 writes it)"), "{name}");
}

/// A short match: a throw kill, the same way back, an unlucky holder and a freeloader, a scramble with a computer.
pub fn sample() -> Vec<Moment> {
    vec![
        Moment { g: 1, r: 2, n: 10_412, s: 27, k: vec![4], h: vec![[0, 3]], f: vec![[1, 12]], ..Default::default() },
        Moment { g: 1, r: 2, n: 12_930, s: 69, k: vec![16, 15], h: vec![[8, 0]], x: Some(5), c: 0x20, f: vec![[2, 3], [14, 0]], ..Default::default() },
        Moment { g: 1, r: 4, n: 20_511, s: 41, k: vec![4], h: vec![[3, 0]], ..Default::default() },
        Moment { g: 1, r: 9, n: 44_120, s: 9, k: vec![8], o: Some(1), c: 0x40, f: vec![[6, 6], [3, 6]], ..Default::default() },
        Moment { g: 1, r: 12, n: 60_702, s: 88, k: vec![5], x: Some(3), f: vec![[12, 31]], ..Default::default() },
    ]
}

#[test]
fn lobby_lines() {
    let id = "5f".repeat(32);
    let reqs = [
        ClientRequest::SpikerGet { id: id.clone() },
        ClientRequest::SpikerWrite { id: id.clone(), v: 1, m: sample() },
        ClientRequest::SpikerWrite { id: id.clone(), v: 1, m: vec![Moment { g: 1, r: 1, n: 700, s: 5, k: vec![0, 11], h: vec![[2, 6], [2, 2]], ..Default::default() }] },
    ];
    let err = |m: &str, c: &str| ServerResponseExt::Error { message: m.into(), code: Some(c.into()) };
    let list = |spiker| ServerResponseExt::ReplayList { items: vec![], page: 0, more: false, total: 0, upload: true, upload_points: true, spiker };
    let resps = [
        list(0),
        list(LIST_V),
        ServerResponseExt::SpikerState { id: id.clone(), state: SPIKER_NONE.into(), wait_ms: 0 },
        ServerResponseExt::SpikerState { id: id.clone(), state: SPIKER_WRITING.into(), wait_ms: blt2_net::spiker::WAIT_MS },
        ServerResponseExt::SpikerState { id: id.clone(), state: SPIKER_FAILED.into(), wait_ms: 0 },
        ServerResponseExt::SpikerLines {
            id: id.clone(),
            v: 1,
            style: "kuru".into(),
            lines: vec![
                Line { k: "g1r2d3".into(), s: None, tr: "Dov'a kargo var. Gönderen: Ali.".into(), en: "Delivery for Dov. Sender: Ali.".into() },
                Line { k: "g1r4d0".into(), s: None, tr: "İade kargo. Dov adresi unutmamış.".into(), en: "Return to sender. Dov kept the address.".into() },
            ],
        },
        err(ERR_SPIKER_OFF, SPIKER_OFF),
        err(ERR_SPIKER_BAD, SPIKER_BAD),
        err(ERR_SPIKER_NOT_FOUND, SPIKER_NOT_FOUND),
        err(ERR_SPIKER_LIMIT, SPIKER_LIMIT),
        err(ERR_SPIKER_BUSY, SPIKER_BUSY),
    ];
    let mut t = String::from("# 3.7 Z-SUNUCU lobby lines (docs/v37/SPIKER_PROTOCOL.md); REQ = app to server, RESP = server to app. Synthetic.\n");
    for r in &reqs {
        t += &format!("REQ  {}\n", serde_json::to_string(r).unwrap());
    }
    for r in &resps {
        t += &format!("RESP {}\n", serde_json::to_string(r).unwrap());
    }
    golden("lobby_spiker.txt", &t);
    for l in t.lines().filter(|l| !l.starts_with('#')) {
        let (k, j) = l.split_at(5);
        if k == "REQ  " {
            assert_eq!(serde_json::to_string(&serde_json::from_str::<ClientRequest>(j).unwrap()).unwrap(), j);
        } else {
            let r: ServerResponseExt = serde_json::from_str(j).unwrap();
            assert_eq!(serde_json::to_string(&r).unwrap(), j);
            // the plain view (the tools' type) keeps everything but an error's code
            let back = serde_json::to_string(&ServerResponse::from(r)).unwrap();
            assert!(back == j || j.starts_with("{\"Error\""), "{back}");
        }
    }
}

/// Z-DIL2: a style whose lines are a player's own words: `s` = the seat that says it, absent when it is not known. A file of its own:
/// the app's tests count the lines of lobby_spiker.txt.
#[test]
fn lines_with_a_speaker() {
    let l = |k: &str, s, tr: &str, en: &str| Line { k: k.into(), s, tr: tr.into(), en: en.into() };
    let r = ServerResponseExt::SpikerLines {
        id: "5f".repeat(32),
        v: 1,
        style: "magdur".into(),
        lines: vec![
            l("g1r2d3", Some(3), "Ta oradan attın, sayılmaz Ali!", "From over there? Doesn't count, Ali!"),
            l("g1r2d0", Some(0), "Yere koydum, düşürmedim! Bırak onu!", "I put it down, I didn't drop it! Leave it!"),
            l("g1r12x", None, "Onu ben tutuyordum!", "Hey, I was holding that!"),
        ],
    };
    let j = serde_json::to_string(&r).unwrap();
    golden("lobby_spiker_speaker.txt", &format!("# 3.7 Z-DIL2: SpikerLines of a style in which a player speaks (docs/v37/SPIKER_PROTOCOL.md section 2). Synthetic.\nRESP {j}\n"));
    assert_eq!(serde_json::from_str::<ServerResponseExt>(&j).unwrap(), r);
    // what is no seat names nobody; the line is read all the same
    for s in ["8", "-1", "1.5", "\"P1\"", "null", "[0]", "{}"] {
        let x: Line = serde_json::from_str(&format!("{{\"k\":\"g1r1x\",\"s\":{s},\"tr\":\"a\",\"en\":\"b\"}}")).unwrap();
        assert_eq!(x, l("g1r1x", None, "a", "b"), "{s}");
    }
}

/// `<OK|BAD> <keys, comma separated> <json of m>`: every list and the keys the server gives its moments. The recording has
/// 70,000 sets.
#[test]
fn list_and_keys() {
    let one = |f: &dyn Fn(&mut Moment)| {
        let mut m = sample().remove(0);
        f(&mut m);
        vec![m]
    };
    let mut lists: Vec<Vec<Moment>> = vec![
        sample(),
        one(&|m| m.h = vec![[4, 7], [4, 1], [1, 4]]),                    // the lowest seat that died
        one(&|m| (m.h, m.x) = (vec![[1, 6]], Some(1))),                  // a death goes before the exit
        one(&|m| (m.g, m.r) = (64, 99)),
        one(&|m| m.n = 73_599),
        // Z-DIL2: the new facts at both ends of their ranges, twelve of them, codes of a newer app (any number)
        one(&|m| m.f = vec![[8, 6], [16, 0], [17, 0], [18, 0], [19, 0]]),
        one(&|m| m.f = vec![[16, 3], [17, 2], [18, 7], [19, 799], [19, 315]]),
        one(&|m| m.f = (0..12).map(|i| [19, i * 50]).collect()),
        one(&|m| m.f = vec![[0, 0], [20, 5], [8, 6], [4_000_000_000, 4_294_967_295]]),
        // refused from here on
        vec![],
        one(&|m| m.g = 0),
        one(&|m| m.g = 65),
        one(&|m| m.r = 0),
        one(&|m| m.r = 100),
        one(&|m| m.s = 1000),
        one(&|m| m.n = 73_600),                                          // more than a minute behind the recording
        one(&|m| m.k = vec![]),
        one(&|m| m.k = vec![17]),
        one(&|m| m.k = vec![4, 4]),
        one(&|m| m.k = (0..9).collect()),
        one(&|m| m.h = vec![[0, 8]]),
        one(&|m| m.h = vec![[9, 0]]),
        one(&|m| m.h = vec![[0, 3], [1, 3]]),                            // nobody dies twice in a moment
        one(&|m| m.h = vec![]),                                          // no death, no exit, no scramble: no key
        one(&|m| m.x = Some(8)),
        one(&|m| m.c = 256),
        one(&|m| m.o = Some(1)),                                         // an ordinal without a scramble
        one(&|m| (m.k, m.h, m.o) = (vec![8], vec![], Some(10))),
        one(&|m| m.f = vec![[16, 4]]),
        one(&|m| m.f = vec![[17, 3]]),
        one(&|m| m.f = vec![[18, 8]]),
        one(&|m| m.f = vec![[19, 800]]),
        one(&|m| m.f = vec![[20, 1], [20, 1]]),
        one(&|m| m.f = vec![[1, 32]]),
        one(&|m| m.f = vec![[3, 1], [3, 1]]),
        one(&|m| m.f = (0..13).map(|i| [19, i]).collect()),
    ];
    let mut back = sample();
    back.swap(0, 2);
    lists.push(back); // not in the match's order
    let mut twice = sample();
    twice.insert(1, twice[0].clone());
    lists.push(twice); // one key twice
    let mut t = String::from("# 3.7 Z-SUNUCU: OK|BAD, the keys (- = refused), the list `m` (v 1, a recording of 70000 sets). Synthetic.\n");
    for (i, m) in lists.iter().enumerate() {
        let ok = list_valid(LIST_V, m, 70_000);
        assert_eq!(ok, i < 9, "list {i}");
        let k = if ok { keys(m).unwrap().join(",") } else { "-".into() };
        t += &format!("{} {} {}\n", if ok { "OK " } else { "BAD" }, k, serde_json::to_string(m).unwrap());
    }
    assert!(!list_valid(0, &sample(), 70_000) && !list_valid(2, &sample(), 70_000));
    golden("spiker_keys.txt", &t);
    // the longest list fits the request line, and 64 moments are the most
    let m: Vec<Moment> = (0..65)
        .map(|i| Moment {
            g: 64,
            r: 30 + i,
            n: 70_000,
            s: 999,
            k: (9..17).collect(),
            h: (0..8).map(|s| [8, s]).collect(),
            x: Some(7),
            o: None,
            c: 255,
            f: (0..12).map(|v| [19, 788 + v]).collect(),
        })
        .collect();
    assert!(list_valid(LIST_V, &m[..64], 70_000));
    assert!(!list_valid(LIST_V, &m, 70_000));
    let l = serde_json::to_string(&ClientRequest::SpikerWrite { id: "5f".repeat(32), v: 1, m: m[..64].to_vec() }).unwrap();
    assert!(l.len() < LINE_CAP, "{}", l.len());
}

/// `<OK|BAD> <json of the text>`: the check of one text; the match's names are the first line's.
#[test]
fn line_check() {
    let names: Vec<String> = ["Ali", "Dov", "ÇAĞLA", "ボン", "x_X", "P7"].map(String::from).to_vec();
    let ok = [
        "Dov'a kargo var. Gönderen: Ali.",
        "Return to sender. Dov kept the address.",
        "ÇAĞLA “çıktı”… işte bu kadar!",
        "Bilgisayar 3,5 saniye bekledi (belki 4).",
        "ボン geldi, gördü, gitti.",
        "x_X yine kapıda.",
        "P7 kapıyı buldu.",
        "Tam kırk beş harflik satır: aaaaaaaaaaaaaaaaa", // 45
        "50% off: Ali & Dov, today only.",
        "U.S.",
        "a",
    ];
    let bad = [
        "",
        "Bu satır tam olarak kırk altı harf uzunluğunda", // 46
        " başta boşluk",
        "sonda boşluk ",
        "iki\nsatır",
        "sekme\tvar",
        "renk \u{1b}[31m",
        "ters \u{202e}yazı",
        "sıfır\u{200b}genişlik",
        "http://ornek.example",
        "bak: www.ornek",
        "ornek.com adresine gel",
        "Bitti.Ama nasıl",
        "emoji \u{1f4a3}",
        "漢字",
        "<b>Ali</b>",
        "Ali@Dov",
        "#Ali",
        "{Ali}",
        "123 456",
        "P1 yine öldü",
        "B3 kazandı.",
        "Z\u{0351}algo",
    ];
    let mut t = format!("# 3.7 Z-SUNUCU: the check of one text; the names of the match: {}\n", serde_json::to_string(&names).unwrap());
    for (want, l) in ok.iter().map(|l| (true, l)).chain(bad.iter().map(|l| (false, l))) {
        assert_eq!(text_ok(l, &names), want, "{l:?} ({} letters)", l.chars().count());
        t += &format!("{} {}\n", if want { "OK " } else { "BAD" }, serde_json::to_string(l).unwrap());
    }
    golden("spiker_check.txt", &t);
    // of an answer: only the list's keys, the first of each, both texts good
    let l = |k: &str, tr: &str, en: &str| Line { k: k.into(), s: None, tr: tr.into(), en: en.into() };
    let ks: Vec<String> = ["g1r1d0", "g1r2x", "g1r3k1"].map(String::from).to_vec();
    let got = [l("g1r3k1", "üç", "three"), l("g9r9x", "yok", "none"), l("g1r1d0", "bir", "one"), l("g1r1d0", "yine", "again"), l("g1r2x", "iki", "tw\no")];
    assert_eq!(good_lines(&ks, &got, &names), vec![l("g1r1d0", "bir", "one"), l("g1r3k1", "üç", "three")]);
}
