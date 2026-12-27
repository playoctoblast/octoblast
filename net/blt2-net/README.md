# blt2-net

The WM-level network service for Bomberman Land Touch! 2 (PLAN
`docs/mp_netcode/PLAN.md`, decision D3): the B2W/2 UDP protocol, the relay
("virtual air": rooms, association, MP rounds, beacons, liveness), the
DataSharing sequencer of §3.6, network impairment, the lobby, and three
binaries (`blt2-server`, `netprobe`, `replay`). Milestone M1.

The wire format is specified in [PROTOCOL.md](PROTOCOL.md); byte-exact
vectors for the C++ client are in `tests/golden/b2w2_vectors.txt`.
The M1 gate evidence is in `docs/mp_netcode/m1/GATE_REPORT.md`.

## Crate layout decision

A **standalone package with its own `[workspace]` root**, not a member of a
new `bomberman-lt2/` workspace:

- M1 must not touch the launcher. A workspace root at `bomberman-lt2/`
  would change how `launcher/` builds (cargo would treat it as a member, or
  require an `exclude`), so it is deferred to M6.
- In M6 the launcher only needs `blt2-net = { path = "../net/blt2-net" }`
  and links the library (no GUI dependency flows back). The lobby JSON types
  are already in `blt2_net::proto::lobby`, wire-compatible with
  `launcher/src/protocol.rs` (tested by compiling that file in
  `tests/lobby_compat.rs`), so the launcher can drop its
  `#[path = "../protocol.rs"]` copy.
- `blt2-server` is a drop-in replacement for `bomberman-lobby-server`: it
  takes the same positional port argument, serves the same JSON lobby on TCP
  and answers `BLT2_DISCOVER_V1` in LAN mode.
- The libFuzzer harness is a separate package in `fuzz/` (own workspace),
  so `libfuzzer-sys` never enters the normal build.

Dependencies: `hmac 0.13`, `sha2 0.11` (hardware SHA-256 on aarch64 and
x86 SHA-NI at run time, software otherwise), `hkdf 0.13`, `getrandom 0.3`,
`serde`/`serde_json`; dev: `proptest`. Everything else is `std` only: one
`std::net::UdpSocket` relay thread, thread-per-connection lobby, no tokio,
no platform APIs, so the same code builds for macOS, Linux and Windows.

## Building and testing

Homebrew stable cargo/rustc (1.88 or newer); no rustup, no nightly.

```sh
cd net/blt2-net
cargo build --release                  # target/release/{blt2-server,netprobe,replay}
cargo test --release                   # unit + golden + lobby compat + proptest + relay scenarios + sim
cargo test --release --test sim_network -- --ignored gate_30min_sim   # 30 simulated minutes, ~10 s
B2W_REGEN=1 cargo test --test golden   # only after an intentional wire change
fuzz/run.sh decode 3600                # coverage-guided libFuzzer on stable (see fuzz/run.sh)
fuzz/run.sh relay 900                  # decode -> apply on a live relay with 8 sessions
fuzz/run.sh dsseq 900                  # sequencer invariants
```

`fuzz/run.sh` builds with SanitizerCoverage via stable `-C` flags
(`-Cpasses=sancov-module -Cllvm-args=-sanitizer-coverage-*`) for the host
triple and runs the target with `-max_total_time`; no `cargo fuzz`, no
nightly, no ASan (the crate has no `unsafe`).

x86_64 macOS (Intel Macs, macOS 11+): the rustup toolchain installed on
this Mac (`~/.rustup/toolchains/stable-aarch64-apple-darwin`, rustc 1.99,
not on PATH) has the x86_64-apple-darwin std, so

```sh
TC=~/.rustup/toolchains/stable-aarch64-apple-darwin/bin
PATH=$TC:$PATH RUSTC=$TC/rustc MACOSX_DEPLOYMENT_TARGET=11.0 \
  $TC/cargo test --release --offline --target x86_64-apple-darwin   # runs under Rosetta
```

builds and tests it (M1 fix: all tests pass; the binaries also ran on a
2015 Intel Mac, macOS 12.7.6).

Windows/Linux: no platform code (no `unsafe`, `std::os`, `cfg(target_os)`,
libc or winapi). On Windows a UDP `recv_from` returns `ConnectionReset`
(WSAECONNRESET) after an ICMP port-unreachable for an earlier send; the
relay's receive drain (`server::drain_datagrams`) counts such errors and
keeps receiving (unit test with a scripted error sequence on every
platform, plus a real-socket test compiled only on Windows). Socket
timeouts have millisecond granularity there, which only affects timer
precision, not forwarding (forwarding is driven by packet arrival).
**Not compiled yet** for Windows or Linux: no std for those targets is
installed here and installing one needs a download. Before M6/M8 build and
test `x86_64-pc-windows-msvc` (or `-gnu`) and `x86_64-unknown-linux-musl`
in CI or Docker; the Linux static musl build for the VPS is M8.

## Modules

| module | what |
|---|---|
| `proto::wire` | B2W/2 header, HELLO, 21 record types, strict canonical codec, `DatagramBuilder` |
| `proto::crypto` | tickets, HKDF-SHA256 per-session keys, 8-byte truncated HMAC-SHA256, constant-time verify |
| `proto::lobby` | lobby JSON (launcher-compatible + `serde(default)` extensions: player_token, ticket, role, net_mode, relay_addr, host_slot, net_state, rtt_ms) |
| `transport` | `Link`: datagram seq + 128-wide anti-replay window, RTT (t_tx/t_echo/t_held), R lane (rseq, cumulative ack + 32-bit SACK + SACK_EXT up to the 512-record window, RTO = max(2 SRTT, 30 ms) with backoff, TLP, RACK and echo-based loss detection, sparse repeats, 512-record/512 KB window, NOP tombstones), packing with a per-frame datagram budget |
| `relay` | sans-IO relay: sessions/tickets/HELLO freshness and O(1) HELLO rate limits, path validation + 3x anti-amplification, rooms (<= 8 stations, aids 1..7 + parent), epochs (reset with the parent session), association broker, beacon cache, round fan-out with per-child packet filtering, reply-per-round accounting, R backlog beyond the window, liveness, DataSharing integration, stats, added-latency histogram |
| `dsseq` | sequencer of PLAN §3.6 with I1-I3 checks (I4 by construction), 64-set resend window, late join, halt on member loss |
| `replaysim` | event simulation of stations + links through the real sequencer; `recommend_l` (PLAN §3.6 rule) |
| `client` | reference runner endpoint (what the C++ `wm_net.cpp` mirrors) |
| `impair` | per-direction delay, jitter, loss, Gilbert-Elliott, reorder, dup, periodic/Poisson outages (drop or hold) |
| `probe` | fake parent/children/DataSharing stations with end-to-end checks |
| `simnet` | deterministic in-memory network (relay + probes + impairers, virtual clock) |
| `server`, `lobby`, `discovery` | std::net IO shell: relay thread, lobby TCP, LAN discovery V1/V2 |
| `fuzzing`, `vectors` | fuzz/proptest harness; golden vector generator |

## Binaries

### blt2-server

```
blt2-server [PORT] [--mode lan|dedicated] [--bind IP] [--port N] [--no-lobby]
            [--dev-room NAME]... [--dev-secret TEXT] [--dev-stations N]
            [--t-drop-ms 5000] [--l 2|auto|N] [--l-max 9] [--set-redundancy 4] [--ds-recovery fast|legacy]
            [--sim SPEC] [--stats-json PATH] [--stats-log PATH] [--stats-interval S] [--run-secs S]
            [--advertise-ip IP] [--strict] [--log]
```

- `lan` (default): lobby + relay + discovery (V1 and V2, private sources
  only, rate limited).
- `dedicated`: discovery off, player IPs hidden, player tokens required.
- Input delay, both modes: `--l` defaults to `LPolicy::default_policy()`,
  the **automatic** rule of PLAN §8 Q2 / §3.6 (L in [2, `--l-max`] from
  every room member's history; good links get the native L = 2). `--l-max`
  (default 9 = 150 ms, the user's ceiling) and a fixed `--l N` (tests) are
  limited to 9.
- `--strict` is **test-only** (an I1-I3 sequencer violation panics the
  relay). Launch configurations (launcher LAN mode, dedicated servers) must
  never pass it (PLAN §8.1, M5 close ruling 5).
- `--sim` applies impairment per peer inside the server (both directions).
- `--stats-json` writes a `RelaySnapshot` (counters, added-latency
  histogram, per-session link stats, per-room sequencer state) periodically
  and at exit.
- `--hostmig on|off` (`BLT2_HOSTMIG=1|0`; default on in TEST builds, off
  with `live-release`) and `--hostmig-min-live N` (2): V3-HOSTMIG F2 host
  migration, relay and lobby together, per room (deviations 24, 25). Dev
  rooms follow the flag; lobby rooms only when the creator sends
  `caps.hostmig`.
- `--abuse on|off` (default on; no environment variable): v3 server30, PLAN
  §8.1 ruling 86 (`src/abuse.rs`, `blt2-2.0/docs/V3_SERVER30.md`). `off`
  makes every abuse limit permissive in one place, after the individual
  limit flags (it overrides them and names them on stderr): no strikes or
  bans, no per-IP connection/room/player caps, no request/create/join/chat
  rates, no per-source HELLO limit (relay and voice). Kept: the global caps
  (64 connections, 64 rooms), malformed-input handling, the relay's
  per-ticket HELLO bucket, the R-1..R-1d bounds, the voice bandwidth caps.
  The startup line ends with `abuse=on|off`; the live 3.0 unit on 26700
  passes `--abuse off` (`tools/pkg/server-kit-30`).

### netprobe

```
netprobe [--server HOST:PORT --dev-secret T --room NAME --server-stats PATH]
         [--mode lan|dedicated] [--stations 8] [--secs 60] [--lobby-secs 10]
         [--drain-secs 6] [--sim SPEC] [--sim-up SPEC] [--sim-down SPEC] [--w 1]
         [--late-join SLOT:SECS] [--rebind SLOT:SECS] [--attack] [--simulated]
         [--l 2|N|auto] [--l-max 9] [--server-stats-log PATH]
         [--set-redundancy N] [--seed N] [--report PATH] [--quiet]
         [--kill SLOT:SECS] [--hostmig on|off] [--hostmig-min-live N]
```

`--kill 0:SECS` (V3-HOSTMIG F2) kills the parent: the relay must make it a
host statue; the verdict line `HOSTMIG:` checks that every child saw aid 0
as the host statue recipe of the lead's record and the relay's empty
rounds, with no DISASSOC / DS_CLOSE / LOST (`--kill N:SECS`, N > 0, is the
K1 child statue as before).

Runs one parent and up to 7 children: HELLO, beacon/scan, association,
W-gated rounds (4 per frame in the lobby, 1 per frame in the match, content
checked per child), then DataSharing at 60 Hz with self-describing inputs.
Every station verifies R-lane order/loss/duplicates at application level,
F-lane continuity (each Step consumes exactly the previous set + 1, and K
first, by the station's own record; no station loses its DataSharing
session), I1 (every slot of set m was produced after consuming set m - L),
I2, I3, and the set hashes are compared across stations. The verdict also
fails on any server-side DataSharing halt, resend-window overrun, protocol
violation or queue cap. With an external server, `--server-stats` is read
at the end of the drain (drain > the server's `--stats-interval`), before
the server times out the stopped stations; `--server-stats-log` adds the
per-interval latency p99 to the report. `--attack`
injects garbage, spoofed (fresh seq, stale tag), replayed (same and other
address) datagrams and bad/stale/replayed HELLOs; `--rebind` moves a station
to a new source port (path validation). Without `--server` the relay runs in
process; `--simulated` uses the deterministic in-memory network. Exit code 0
only if every check passes.

### replay

```
replay --csv FILE [--stations N] [--l 2-9|N] [--pacing even|paired] [--secs S] [--aligned]
replay --synthetic BASE_MS,JIT_MS,OUTAGE_HZ [--stations N] [--l ...] [--seeds N]
replay --dump-csv FILE --synthetic ...
replay --model-check [--seeds 10]     # PLAN §1.5 / [R3] model figures
replay --l-table                      # PLAN §3.6 RTT -> L table (150 ms row capped at 9)
```

CSV: header `station,t_ms,up_ms,down_ms` or `station,t_ms,rtt_ms` (station
optional; a single series is replicated with random cyclic offsets);
empty/`nan`/negative = lost datagram (the data waits for the next one).
Output per L: speed (slowest station), ticks/s, stall-run histogram, the
loop criterion P(max_s loop_s > L*F), and the recommended L.

Impairment SPEC: `delay=MS,jitter=MS,jitter_exp=MS,loss=P,ge=P:R,geloss=AVG:BURST,reorder=P:MS,dup=P,outage=PERIOD_MS:LEN_MS[:hold],poutage=HZ:MIN:MAX[:hold],start=MS,stop=MS,fifo=1,seed=N`
(`start`/`stop`: outages only from/until MS after the link starts, e.g. a calm lobby, a spiky match, then calm again)
(the plan's `ge(p,r)` / `outage(period,len)` forms are accepted too).

### Event log (v2.1): `blt2-server --evlog`, `blt2-evlog`

```
blt2-server ... [--evlog off|stdout] [--event-log PATH] [--event-log-max-mb 16] [--event-log-keep 4]
blt2-evlog [FILE...] [--rooms | --ticks | --room ODA-007 [--run ID]] [--kind a,b] [--since MS] [--until MS] [--json]
```

One JSON line per room event (`src/evlog.rs`; schema, caps and the
systemd notes in `blt2-2.0/docs/SERVER_EVLOG.md`), so a field error can be
read back: who dropped when, statue or halt, which L and why, rematch.
Leading keys `{"v":1,"t":<unix ms>,"run":"<8 hex>","room":"ODA-007","rr":<relay room|null>,"ev":"<kind>",...}`,
at most 512 bytes. On by default on stdout with `--mode dedicated`
(journald), off with `--mode lan`. `--event-log` adds a size-rotated file
(PATH, PATH.1 ... PATH.3). Caps: ~50 lines/s (burst 500) and 2000 lines
per lobby room, each reported by one `suppressed` line. Observation only:
the relay records at state transitions (`RelayConfig::evlog`, default
off), nothing it sends or decides changes. Player names are the only
personal data; no IPs, ports, tokens, tickets, session ids, chat or room
names. `blt2-evlog` reads files (a rotated set oldest first) or stdin
(`journalctl -u <unit> -o cat | blt2-evlog --rooms`), skips other lines,
and prints a UTC timeline or one line per room.

U3I-7 (PLAN §8.1 ruling 53, "measure, do not act"; `src/ladapt.rs`,
`docs/SERVER_EVLOG.md` §12): the relay measures every running match's tick
ratio (game ticks / real time from its own composition times, the game's
pauses not counted) and writes `tick_ratio` (per 10-s window), `tick_round`
(per round boundary, with what the round mode would do) and `tick_match`
(per match: min / p10 / mean, L) -- `--tick-log on|off`, on by default;
`blt2-evlog --ticks` prints one line per match. L changes inside a match
only with `--l-adapt round` (one step at a round boundary, both directions,
at idle points: one all-absent set up, one idle input per member left out
down) or `--l-adapt live` (the 21 Oct raise); default `off`. The first game
of a lobby room picks `--l-first-step` (1) step more when its rule asks for
more than L = 2 (3.7 N-GECIKME: with late fill, not when every member's
lobby history is steady, `--l-first-steady-ms`, 12).

## Decisions and deviations from the plan (for review)

1. **Session id chosen by the client** in HELLO (random, non-zero) and used
   as the HELLO nonce; keys are derived per session (ticket secret +
   session id), so datagrams of one session never verify in another.
   HELLO freshness uses the client's wall clock (`client_time_ms` must grow
   per ticket) plus a list of retired session ids. U: a runner whose clock
   jumps backwards needs a fresh ticket from the lobby.
2. **F-lane set resend** (PLAN §4.1 says "resend the unacked window whenever
   a datagram arrives from that runner"): implemented as (a) up to 3 older
   unacked sets ride in every datagram that carries a new set (no extra
   packets), (b) echo-based and "overdue ack" detection on every runner
   ack, (c) a 2*SRTT timer. Resending the whole window on every arrival
   would send each set ~RTT/F times; (a)-(c) recover a lost datagram one
   frame later in the common case at a quarter of that cost.
   `--set-redundancy 1` disables (a).
   **M8 (PLAN §8.1 M5 close item):** (a) left the sets of a relay -> runner
   silence longer than 4 frames to (b)/(c), one RTT or more later, which cost
   ticks over lossy links. Now (a) is followed by a *fill* (every datagram
   that carries a set also carries the runner's other unacked sets that fit,
   least recently sent first); a runner whose set ack has been stuck for two
   frames while nothing carries a set to it gets its oldest unacked sets
   again on its next datagram (about once per frame, up to two datagrams'
   worth), and so does the first datagram after a >= 50 ms gap; the timer
   backs off at most 2x. Cost (netprobe, 120 s, 2/8 stations): clean
   50 +- 10 ms link +42 % / +0.4 % downlink bytes and no extra datagrams;
   2 % GE + outages +49 % / +22 % bytes, +3 % / +17 % datagrams.
   `--ds-recovery legacy` restores the M5/M6 rules (A/B tests).
3. **Parent budget** 4 x (1 + associated children) datagrams per frame
   instead of a flat 4: the parent receives one WM_REPLY per child per
   round, and the W gate already bounds that traffic. Children keep 4.
4. **Automatic L** runs on a worker thread every 10 s during the lobby
   (`Relay::take_l_jobs`), so DS_OPEN never blocks the relay (a synchronous
   replay of 60 s x 8 stations took ~60 ms). One-way delay = RTT/2 per
   datagram, datagrams missing from the seq stream count as lost (U: the
   real up/down split is unknown without clock sync). When no L meets the
   §3.6 targets (e.g. frequent 300 ms outages), the smallest L within 0.5%
   of the best achievable speed is chosen instead of always L_max.
5. **Sequencer**: only the L start sets may be empty; with no due member it
   stops (found by the fuzzer: an empty member set made it compose forever).
6. **R-lane RTO backoff** is capped at 250 ms (default `rto_max_us`) so that
   recovery after a 300 ms outage takes at most one more RTT.
7. Per-link queue flush on DISASSOC uses **NOP tombstones** that keep the
   rseq stream contiguous; receivers also drop stale-epoch records.
8. `PARENT_STATE LOST` (state 7) is relay-generated for a parent that went
   silent > T_drop; children take the beacon-loss path.
9. **Path migration revert**: a newer datagram from the previous validated
   address cancels an unvalidated migration, so an on-path attacker who
   re-sends a datagram that was lost in flight cannot hold a session.
10. Records with reserved bits set are rejected (strict, canonical); a
    future protocol change bumps `version`.
11. **Input acks ride along**: the relay's DS_ACK (next input index) is not
    latency critical (runners repeat unacked inputs every frame), so it is
    added to datagrams that go out anyway and only forces its own datagram
    after 50 ms. Sending it on every runner datagram doubled the packet
    rate towards each runner and made the 4-per-frame budget defer ~1% of
    datagrams (found in the first 30-minute gate run).
12. **Forwarding is per datagram**: the relay flushes after every received
    datagram (not once per receive batch), so nothing waits behind other
    peers' processing.
12a. **Deferred owner items are kept** (M3a fix round 1): a beacon, STATS
    record, echo reply or control record that the frame budget (or the
    anti-amplification cap) defers stays queued for the session's next
    flush and rides in a datagram that goes out anyway, instead of being
    dropped (latest wins for beacons; at most 64 kept per session, counters
    `items_kept` / `items_dropped`). A child's downlink at the lobby's 4
    rounds per frame plus acks spends the 4-per-frame budget, and nearly
    every lobby beacon was lost (the child's BEACON_RECV ran at 2 per ~5 s
    instead of one per beacon period; test
    `beacons_survive_a_round_saturated_child_downlink`).
12b. **Unclaimed OK ASSOC_RESP and stale child DISASSOC** (M3a fix round
    2): an OK ASSOC_RESP the relay does not apply (its request expired
    after T_connect, was cancelled, or the child left) is answered to the
    parent with DISASSOC origin RELAY_TIMEOUT for that aid and epoch,
    because the parent applied it before sending (counter
    `assoc_resp_unclaimed`; nothing is sent for a duplicate of an
    association in place or for an older BSS epoch). A child DISASSOC that
    names an older association is dropped as stale and no longer cancels
    the child's pending ASSOC_REQ; assoc_epoch 0 still cancels it. Tests
    `late_ok_assoc_resp_after_t_connect_disassociates_the_parent`,
    `stale_child_disassoc_keeps_the_pending_request`.

Changes from the M1 fix (`docs/mp_netcode/m1/GATE_REPORT.md` §0):

13. **R window 512 + SACK_EXT + relay backlog** instead of a 64-record cap
    that disconnected the member. PLAN §4.1 says the cap "should never
    trigger", but W = 15 already put 105 replies in flight on the parent's
    downlink, and the plan's own T_gate path (§3.4) keeps polling an
    unreachable child for up to T_drop (hundreds of rounds). Now: 512 in
    flight, exact acks across the window (SACK_EXT), the rest waits in a
    per-session FIFO backlog; its cap (16384 / 8 MiB) is a memory safety
    valve above the compliant worst case.
14. **Reply-per-round accounting**: a WM_REPLY with no round outstanding is
    the child's violation and is dropped, so an abusive child can no longer
    get the host disconnected by flooding replies.
15. **Epochs are scoped to the parent session**: replacing or losing the
    parent session resets the room's bss/ds epoch state (a restarted host
    runner may count from 1); ASSOC_REQs fail with NO_PARENT until the new
    parent starts its BSS; children forget DataSharing state on LOST,
    RESET, ENDED and their own DISASSOC.
16. **HELLO limiter**: ticket lookup first (unknown tickets: O(1), no
    state), then a fixed 4096-slot per-IP table and a per-ticket bucket;
    replaces a per-IP HashMap that grew without bound and ran `retain()`
    over all entries on every HELLO above 4096 entries. Discovery uses the
    same fixed table (1024 slots).
17. **Input delay**: `L_MAX` = 9 (150 ms) for automatic L and every CLI
    value; the default is L = 2 in every mode until Q2 is reconciled
    (see the blt2-server section).
18. **HELLO from a new address before WELCOME** migrates the session
    (path validation) instead of being ignored until the session times
    out.
19. **Lobby history for automatic L** is kept by time (65 s, at most 16384
    datagrams) instead of 9000 datagrams (under 60 s at LAN lobby rates).
    With less than 5 s of history the RTT-quantile rule is used; with 5 to
    60 s the replay runs on what exists (U: the plan asks for >= 60 s).
20. **A departing child's replies are delivered** (M3b, M3a VERIFY_FINAL
    review item 1): when the CHILD ends its association (its DISASSOC, a
    re-association, its BYE), its WM_REPLYs still queued on the parent's
    link are kept and reach the parent before the DISASSOC (the child's
    runner reported those packets SUCCESS when the replies went out; on air
    a reply precedes the deauthentication). Parent-initiated teardown,
    RESET/ENDED/implicit epoch changes and relay drops (T_drop, replaced
    session, violation) still void them. Counter
    `child_leave_replies_kept`.
21. **Reply order and window** (M3b, review item 2): besides "a round
    outstanding" (14), a child's reply must name a round newer than its
    previous reply, not newer than the newest round fanned out to it, and
    within `REPLY_WINDOW` = 1536 rounds of it; anything else is the child's
    violation (`replies_out_of_order`, `replies_out_of_window`). A modified
    client that banks credit by not answering can therefore put at most
    1536 replies per child on the parent's link (7 x 1536 < the 16384
    backlog cap) instead of disconnecting the parent with a burst.
22. **No cached-beacon push while the parent is stalled** (M3b beacon
    loss): the 1 Hz push of a room's cached beacon is skipped while the
    parent's session is stalled (silent > t_stall, 500 ms), so the children
    stop hearing a parent that stopped transmitting and take the native
    beacon-loss path instead of being kept alive by the cache until T_drop
    (`beacon_push_skipped_stalled`).
23. **Graceful DataSharing close with the final set, and the drain** (M6
    fix, PLAN §8.1 M6 ruling 1, m6/GATE_REPORT.md §5/§10): the parent's
    RESET/ENDED/newer STARTED closes DataSharing *before* the children's
    DISASSOC, and that DS_CLOSE (also the one for the parent's own End)
    carries FINAL = the last composed set (`ds_close_final`). Children that
    still miss sets up to it are *drained*: the closed ring stays and their
    missing sets are resent until acked or 2 s (`ds_drains`,
    `ds_drains_done`, `ds_drains_expired`, `ds_drain_resent`). Before, the
    DISASSOC came first, the children got no DS_CLOSE and the relay dropped
    the session's resend state, so a child lost the sets it had not yet
    consumed (the in-game Quit gave the other players "Communication
    error!"). Wire-compatible extension: the 8-byte legacy body (flags 0)
    decodes as before; golden vectors `data_ds_close_final`,
    `ds_close_unknown_flag`, `ds_close_final_truncated`.

24. **Host statue** (V3-HOSTMIG F2, `docs/V3_HOST_ROUNDOK_PLAN.md` §3 F2,
    §11; PROTOCOL.md §6 "Host statue"): a parent lost in a running
    DataSharing session is kept as aid 0 by the relay (records from the
    lead's record of the same set, flag2 frozen at the member set | 1,
    `dsseq::Sequencer::set_host_statue`), with relay-made empty WM_ROUNDs
    every 16,715 us and the cached beacon, so the children's MP lifetime
    and beacon-loss timers never fire and the match plays on to The Result.
    This reverses deviation 22 for such rooms (the beacon is kept while the
    parent is only stalled) and deviation 8 (no LOST for a statue). RESET
    stays native; an ENDED with DataSharing open is a drop; the parent's
    ticket is retired (REJECT ROOM_CLOSED); 2 live children at least.
    Per room (`Relay::open_room_hostmig`), counters `hostmig`, events
    `RelayEvent::HostStatue` / `ParentLost`, evlog `host_statue*`,
    `parent_state` (`evlog::KINDS_HOSTMIG`). Tests: relay_scenarios `hm_*`,
    party_relay `hm_*`, evlog `relay_hostmig_records`, netprobe `--kill 0:S`.
25. **Lobby host migration** (V3-HOSTMIG F2, same plan): only for a room
    whose creator sends `caps.hostmig` (finding 2): seats' caps
    `{parent, lan_server, lan_port, hostmig}` (request extension fields,
    `proto::lobby::request_ext` / `request_line`), the match parent fixed at
    StartGame (`launch_for` takes role and host slot from it), owner
    election at any time (left, 6 s absent, host statue; lowest present
    real slot with caps.parent), `RoomDetailExt.match`, chat lines,
    `rehome_of` in the room list, features `"hostmig"`, and `ROOM_MOVED`
    (`Error.code`) for LAN rooms after the server's own loop paused >= 5 s
    (`Lobby::heartbeat`, monotonic or wall clock). Other rooms answer byte
    for byte as before (`tests/hostmig_lobby.rs`).

## Known limits (M1)

- Added latency is measured from the return of `recv_from` for the causing
  datagram to the hand-off (`send_to` call) of the first transmission of
  what it caused, so it includes the send syscalls of earlier datagrams of
  the same burst. Kernel time before `recv_from` returns is not visible.
  `processing_us` in the snapshot is the CPU part alone (receive -> relay
  done, before any send). `--stats-log` writes both per interval.
- Latency measurements on a shared Mac depend on load and priority: zsh
  starts background jobs at nice +5 (`BG_NICE`), which alone pushed the
  p99 above 1 ms in the first gate run. Run measurement jobs with
  `unsetopt BG_NICE` (see `docs/mp_netcode/m1/GATE_REPORT.md` §5 and
  Appendix A).
- IPv4 and IPv6 sockets work (`--bind`), but the runner is IPv4-only in v1.
- The added-latency criterion (p99 <= 1 ms) is not robust on this Mac
  (GATE_REPORT §2.4, §5). Fix run F1 passed with p99 599 us over 30 min,
  but 78 of 346 five-second DataSharing intervals were above 1 ms. In an
  A/B of the same scenario, runs without other CPU load failed (p99
  1.1-1.6 ms) and runs with low-priority spinning load passed (0.1-0.2 ms):
  the processing p50 doubles from 7 to 15 us when the cores are otherwise
  idle (U: probably efficiency-core placement or clock-down). Treat it as
  provisional until it is measured on a rented Linux server (M8), and on a host
  Mac running the game if LAN embeds the relay (candidate: raise the relay
  thread's QoS there).
- No lobby TLS. A dedicated server with a lobby key (`--lobby-key`) has its
  own encrypted lobby channel instead (B2L/3, [PROTOCOL.md](PROTOCOL.md)).
  Without it, anyone on the same Wi-Fi or on the network path can
  read the lobby's tickets and impersonate a player in that room.
- Rate limits: HELLO 20 burst / 10 per second per source (4096-slot table)
  and per ticket, discovery 5/s per source, lobby 64 connections, 8 per
  IP, 4 KB lines. Someone who knows a live ticket id (an on-path observer)
  can exhaust that ticket's HELLO bucket and delay that player's
  reconnect. The full §4.4 checklist is gated in M8.
