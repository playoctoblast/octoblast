//! SEC-5 / SEC1-10 (3.5): the `unsafe` inventory of the server crate. Every `unsafe` block or fn in `src/` must be on the
//! list below (file, count) and carry a `// SAFETY:` comment on the same line or within the 4 lines above it. A new
//! `unsafe` fails this test until its author reviews it, writes the SAFETY comment and adds it here. The list is the
//! SEC-1 review's result: libc/WinSock calls on the calling thread or on plain integers, no raw pointers owned by us.

use std::fs;
use std::path::{Path, PathBuf};

/// (path relative to src/, number of `unsafe` blocks) : the reviewed inventory.
const ALLOWED: &[(&str, usize)] = &[
    ("bin/blt2-evlog.rs", 1),    // signal(SIGPIPE, SIG_DFL)
    ("bin/blt2-server.rs", 1),   // signal(SIGTERM, on_sigterm): the handler does one atomic store
    ("relay_spect_mem.rs", 2),   // zeroed rusage + getrusage (a measuring helper, not used by the server loop)
    ("server.rs", 3),            // setpriority (linux), pthread_set_qos_class_self_np (macos), WSAPoll (windows)
];

fn walk(dir: &Path, out: &mut Vec<PathBuf>) {
    for e in fs::read_dir(dir).unwrap() {
        let p = e.unwrap().path();
        if p.is_dir() {
            walk(&p, out);
        } else if p.extension().is_some_and(|x| x == "rs") {
            out.push(p);
        }
    }
}

/// The code part of a line: no `//` comment, no string literal contents.
fn code_of(line: &str) -> String {
    let mut s = String::new();
    let mut in_str = false;
    let b: Vec<char> = line.chars().collect();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if in_str {
            if c == '\\' {
                i += 1;
            } else if c == '"' {
                in_str = false;
            }
        } else if c == '"' {
            in_str = true;
        } else if c == '/' && b.get(i + 1) == Some(&'/') {
            break;
        } else {
            s.push(c);
        }
        i += 1;
    }
    s
}

fn is_unsafe_token(code: &str) -> bool {
    let mut rest = code;
    while let Some(i) = rest.find("unsafe") {
        let before = rest[..i].chars().last();
        let after = rest[i + 6..].chars().next();
        let ident = |c: Option<char>| c.is_some_and(|c| c.is_alphanumeric() || c == '_');
        if !ident(before) && !ident(after) {
            return true;
        }
        rest = &rest[i + 6..];
    }
    false
}

#[test]
fn every_unsafe_is_listed_and_documented() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("src");
    let mut files = Vec::new();
    walk(&root, &mut files);
    let mut found: Vec<(String, usize)> = Vec::new();
    for f in files {
        let rel = f.strip_prefix(&root).unwrap().to_string_lossy().replace('\\', "/");
        let text = fs::read_to_string(&f).unwrap();
        let lines: Vec<&str> = text.lines().collect();
        let mut n = 0;
        for (i, l) in lines.iter().enumerate() {
            if !is_unsafe_token(&code_of(l)) {
                continue;
            }
            n += 1;
            let lo = i.saturating_sub(4);
            let ok = lines[lo..=i].iter().any(|x| x.contains("SAFETY:"));
            assert!(ok, "{rel}:{}: `unsafe` without a `// SAFETY:` comment within 4 lines above", i + 1);
        }
        if n > 0 {
            found.push((rel, n));
        }
    }
    found.sort();
    let mut want: Vec<(String, usize)> = ALLOWED.iter().map(|(p, n)| (p.to_string(), *n)).collect();
    want.sort();
    assert_eq!(found, want, "the unsafe inventory changed: review it (SEC-5) and update ALLOWED");
}

#[test]
fn the_crate_has_no_unsafe_outside_ffi_helpers() {
    // the protocol, lobby, relay, voice and store code is all safe Rust: none of it may appear on the list
    for (p, _) in ALLOWED {
        assert!(!(p.starts_with("relay.rs") || p.starts_with("lobby") || p.starts_with("voice/") || p.starts_with("proto/")
            || p.starts_with("replay_store") || p.starts_with("event_store")), "{p} must stay free of unsafe");
    }
}
