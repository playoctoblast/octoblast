//! 3.5 HIZ-KAPI (docs/v35/HIZ-KAPI.md; PLAN §8.1 rulings 200, 201): the speed gate of dedicated-server rooms. A child module of
//! `lobby`, like `lobby_private`.
//!
//! An app on a PC or a phone runs a short speed test (the headless 8-player battle, app20/app/speedtest.*) and sends its verdict with
//! `CreateRoom` / `JoinRoom` as `speed`: `true` = passed (a console, fixed hardware, sends `true` without a test), `false` = failed
//! or never done. A dedicated server (`--mode dedicated`, `--speed-gate on`, the default there) refuses a `CreateRoom` or `JoinRoom`
//! whose `speed` is not `true` with `Error.code` [`SPEED_GATE`]; the app shows its own card and offers the test. An app of 3.1 or
//! earlier sends no `speed` field: it reads as "not passed" and is refused the same way (it could not join a 3.5 room anyway: the
//! room identity changed, `BUILD_MISMATCH`, but the lobby answers first).
//!
//! What it is not: a security boundary. The verdict is the app's own word; a modified app can send `true`. It keeps honest slow
//! devices out of rooms they would hold back (every station waits for the slowest in lockstep), nothing more.
//! Not gated: `SpectateRoom` and `PollSpectate` (a spectator never holds the match back: lockstep ignores it), a LAN server
//! (`--mode lan`, the one the app starts for a LAN room: LAN rooms only warn, in the app), and every other request.
//! The C++ twin (`app20/lansrv`, LAN only) never refuses and ignores the field like any unknown one.

use super::*;

/// The refusal text (ASCII Turkish like every lobby refusal); the apps show their own text by the error code.
pub const ERR_SPEED_GATE: &str = "Cihaz hiz denemesini gecemedi: sunucu odalarina girilemez.";

impl Lobby {
    /// `Ok` unless this is a dedicated server with the gate on and the request's `speed` is not `true`.
    pub(super) fn check_speed(&mut self, ext: &RequestExt) -> Result<(), ServerResponse> {
        if !self.cfg.speed_gate || self.cfg.mode != crate::proto::wire::mode::DEDICATED || ext.speed == Some(true) {
            return Ok(());
        }
        self.evlog.reject(None, None, "speed_gate");
        Err(err(ERR_SPEED_GATE))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::proto::wire::mode;
    use std::net::Ipv4Addr;

    fn ip(n: u8) -> IpAddr {
        IpAddr::V4(Ipv4Addr::new(203, 0, 113, n))
    }

    fn lobby(mode_: u8, gate: bool) -> Lobby {
        let mut cfg = LobbyConfig::new(mode_, "192.0.2.1".into());
        cfg.rate_exempt_loopback = false;
        cfg.create_burst = 0.0;
        cfg.join_burst = 0.0;
        cfg.speed_gate = gate;
        Lobby::new(cfg, None)
    }

    fn call(l: &mut Lobby, req: &ClientRequest, ext: RequestExt, from: IpAddr) -> ServerResponseExt {
        let text = request_line(req, &ext);
        let parsed: ClientRequest = serde_json::from_str(&text).unwrap();
        let ext2 = request_ext(&text);
        let seat = voice_seat(&parsed);
        let r = l.handle_ext(parsed, ext2, from);
        let mut x = l.extend(r);
        l.extend_voice(&mut x, seat.clone());
        l.extend_private(&mut x, &seat);
        x
    }

    fn create_req() -> ClientRequest {
        ClientRequest::CreateRoom { room_name: "R".into(), player_name: "Host".into(), client_ip_override: None, client_build: None, net_proto: None }
    }

    fn join_req(room: &str) -> ClientRequest {
        ClientRequest::JoinRoom { room_id: room.into(), player_name: "G".into(), client_ip_override: None, client_build: None, net_proto: None }
    }

    fn err_code(x: &ServerResponseExt) -> Option<&str> {
        match x {
            ServerResponseExt::Error { code, .. } => code.as_deref(),
            _ => None,
        }
    }

    fn speed(v: Option<bool>) -> RequestExt {
        RequestExt { speed: v, ..Default::default() }
    }

    fn made(x: ServerResponseExt) -> String {
        match x {
            ServerResponseExt::JoinedRoom { room, .. } => room.room_id,
            o => panic!("{o:?}"),
        }
    }

    #[test]
    fn dedicated_gate_refuses_failed_missing_and_3_1_clients_and_lets_a_pass_in() {
        let mut l = lobby(mode::DEDICATED, true);
        // create: false, absent (a 3.1 app) -> refused with the code; true -> made
        for v in [Some(false), None] {
            let x = call(&mut l, &create_req(), speed(v), ip(1));
            assert_eq!(err_code(&x), Some(SPEED_GATE), "{x:?}");
        }
        let rid = made(call(&mut l, &create_req(), speed(Some(true)), ip(1)));
        // join: the same three cases; the refused one took no seat
        for v in [Some(false), None] {
            let x = call(&mut l, &join_req(&rid), speed(v), ip(2));
            assert_eq!(err_code(&x), Some(SPEED_GATE), "{x:?}");
        }
        let x = call(&mut l, &join_req(&rid), speed(Some(true)), ip(2));
        assert!(matches!(x, ServerResponseExt::JoinedRoom { .. }), "{x:?}");
        // the list shows one room with two players, not three
        match call(&mut l, &ClientRequest::ListRooms, RequestExt::default(), ip(9)) {
            ServerResponseExt::RoomList { rooms, .. } => {
                assert_eq!(rooms.len(), 1);
                assert_eq!(rooms[0].s.player_count, 2);
            }
            o => panic!("{o:?}"),
        }
    }

    #[test]
    fn the_gate_off_or_a_lan_server_never_refuses() {
        for (m, gate) in [(mode::DEDICATED, false), (mode::LAN, true), (mode::LAN, false)] {
            let mut l = lobby(m, gate);
            let rid = made(call(&mut l, &create_req(), speed(Some(false)), ip(1)));
            let x = call(&mut l, &join_req(&rid), speed(None), ip(2));
            assert!(matches!(x, ServerResponseExt::JoinedRoom { .. }), "mode {m} gate {gate}: {x:?}");
        }
    }

    #[test]
    fn the_flag_round_trips_through_the_request_line_and_old_lines_read_as_absent() {
        let c = create_req();
        assert_eq!(request_ext(&request_line(&c, &speed(Some(true)))).speed, Some(true));
        assert_eq!(request_ext(&request_line(&c, &speed(Some(false)))).speed, Some(false));
        assert_eq!(request_ext(&request_line(&c, &RequestExt::default())).speed, None);
        // without the flag the line is byte-identical to 3.1's; the field sits after the SEC-8 fields
        assert_eq!(request_line(&c, &RequestExt::default()), serde_json::to_string(&c).unwrap());
        let both = RequestExt { speed: Some(true), sim: Some("a".repeat(64)), private: true, ..Default::default() };
        let line = request_line(&c, &both);
        assert!(line.ends_with(",\"private\":true,\"speed\":true}}"), "{line}");
        // a non-boolean value reads as absent, a spectator's request never carries it
        assert_eq!(request_ext(r#"{"JoinRoom":{"room_id":"ODA-000","player_name":"A","speed":"yes"}}"#).speed, None);
    }

    #[test]
    fn the_refusal_carries_the_code_and_the_ascii_text() {
        let mut l = lobby(mode::DEDICATED, true);
        let rid = made(call(&mut l, &create_req(), speed(Some(true)), ip(1)));
        // the gate answers before anything else of a join; spectating is not gated (the check is in CreateRoom and JoinRoom only)
        let x = call(&mut l, &join_req(&rid), speed(Some(false)), ip(3));
        match x {
            ServerResponseExt::Error { message, code } => {
                assert_eq!(message, ERR_SPEED_GATE);
                assert_eq!(code.as_deref(), Some(SPEED_GATE));
            }
            o => panic!("{o:?}"),
        }
    }
}
