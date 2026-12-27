//! W1-F-SHUTDOWN (CILA-SRV): `blt2-server` stopped by SIGTERM (systemctl stop, the launcher ending a LAN server) leaves through
//! the normal shutdown path: exit code 0, pidfile removed, the event log's `shutdown` record written. Before the fix the
//! process was killed outright: no `shutdown` line, the pidfile left behind.

#![cfg(unix)]

use std::io::{BufRead, BufReader};
use std::net::TcpListener;
use std::process::{Command, Stdio};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

fn free_port() -> u16 {
    TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port()
}

#[test]
fn sigterm_ends_the_server_through_the_shutdown_path() {
    let dir = std::env::temp_dir().join(format!("blt2-sigterm-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let ev = dir.join("events.jsonl");
    let pid = dir.join("server.pid");
    let port = free_port();
    let mut child = Command::new(env!("CARGO_BIN_EXE_blt2-server"))
        .args(["--mode", "dedicated", "--bind", "127.0.0.1", "--port", &port.to_string(), "--evlog", "off"])
        .args(["--event-log", ev.to_str().unwrap(), "--pidfile", pid.to_str().unwrap()])
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .expect("spawn blt2-server");
    let out = Arc::new(Mutex::new(Vec::<String>::new()));
    {
        let r = child.stdout.take().unwrap();
        let w = out.clone();
        thread::spawn(move || {
            for l in BufReader::new(r).lines().map_while(Result::ok) {
                w.lock().unwrap().push(l);
            }
        });
    }
    let t0 = Instant::now();
    while !out.lock().unwrap().iter().any(|l| l.starts_with("[blt2-server] limits:")) {
        assert!(t0.elapsed() < Duration::from_secs(10), "blt2-server did not start");
        thread::sleep(Duration::from_millis(20));
    }
    assert!(pid.exists(), "the pidfile is written at start");
    assert_eq!(unsafe { libc::kill(child.id() as libc::pid_t, libc::SIGTERM) }, 0);
    let t1 = Instant::now();
    let status = loop {
        if let Some(st) = child.try_wait().unwrap() {
            break st;
        }
        if t1.elapsed() > Duration::from_secs(8) {
            let _ = child.kill();
            panic!("blt2-server did not stop within 8 s of SIGTERM");
        }
        thread::sleep(Duration::from_millis(20));
    };
    assert!(status.success(), "exit status {:?}", status);
    thread::sleep(Duration::from_millis(100));
    assert!(!pid.exists(), "the pidfile is removed");
    let text = std::fs::read_to_string(&ev).unwrap();
    assert!(text.lines().any(|l| l.contains("\"ev\":\"shutdown\"") || l.contains("\"shutdown\"")), "no shutdown record in:\n{}", text);
    assert!(out.lock().unwrap().iter().any(|l| l.contains("SIGTERM")));
    let _ = std::fs::remove_dir_all(&dir);
}
