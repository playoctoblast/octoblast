# B2W/3 wire protocol (blt2-net, M1; SEC-3 3.5: encrypted lanes)

Normative description of the UDP protocol between a runner (`nds_runner`,
C++ client, see PLAN §4) and the relay (`blt2-server`, or the relay embedded
in the launcher). The Rust implementation is `src/proto/wire.rs` and
`src/proto/crypto.rs`; byte-exact examples are in
`tests/golden/b2w2_vectors.txt` (checked by `cargo test --test golden`; the file keeps its 3.1 name and holds B2W/3).

**B2W/3 (3.5, SEC-3, ruling 161):** the record area of every datagram (and a HELLO's body after its ticket id) is
ChaCha20-Poly1305 encrypted; the header is the AAD. B2W/2 (3.1) had the same layout with a clear payload and an 8-byte
HMAC tag. The version byte (offset 2) is 3; a 3.1 datagram (version 2) is dropped as malformed. 3.1 apps never reach a
3.5 relay: the B2L/3 lobby (SEC-2) refuses them first with its own card.

All integers are **little-endian**. Sizes are in bytes.

## 1. Keys and tickets

A ticket is issued by the lobby (one per player per match) and given to the
runner out of band (launcher -> `NDS_WMNET_TICKET`):

```
text form:  b2t1.<ticket_id: 32 hex>.<ticket_secret: 64 hex>
ticket_id     16 bytes, sent in HELLO (public)
ticket_secret 32 bytes, sent only inside the encrypted lobby (B2L/3, SEC-2)
```

Per-session keys (session_id is chosen by the client, random, non-zero):

```
PRK   = HKDF-Extract(salt = "B2W/3 ticket", IKM = ticket_secret)        (SHA-256)
k_c2s = HKDF-Expand(PRK, "B2W/3 c2s" || ticket_id || u64le(session_id), 32)
k_s2c = HKDF-Expand(PRK, "B2W/3 s2c" || ticket_id || u64le(session_id), 32)
nonce = u32le(seq) || u64le(session_id)[0..7] || dir      (dir 0x01 c2s, 0x02 s2c; 12 bytes)
AAD   = the header (36 bytes); a HELLO: header + body bytes 36..56 (proto, flags, ticket_id)
datagram = AAD || ChaCha20-Poly1305(k_dir, nonce, AAD, rest) || tag[16]   (RFC 8439)
```

Runner -> relay datagrams use `k_c2s`, relay -> runner use `k_s2c`. Tags are
compared in constant time. A sender never reuses a seq under one key: a link
whose seq reached 2^32 - 1 sends nothing more (the session ends by the peer's
silence timeout; a new HELLO makes new keys); a REJECT (no session) uses a
random seq in the upper half (2^31 .. 2^32 - 2). Dev rooms (`--dev-room`) derive tickets from a
shared secret (`Ticket::dev`) and are accepted only from loopback/private
source addresses.

## 2. Datagram

```
off size field
0   2    magic       0x57B2 (bytes B2 57; never ASCII, so it cannot collide with "BLT2_DISCOVER")
2   1    version     3
3   1    flags       bits 0-1 kind (0 DATA, 1 HELLO; 2,3 invalid), bit 2 ECHO (t_echo/t_held valid),
                     bits 3-7 must be 0
4   8    session_id  non-zero
12  4    seq         datagram sequence per direction, starts at 1, +1 per datagram (also HELLO)
16  4    r_ack       next R-lane rseq the sender expects from the peer (all lower ones delivered)
20  4    r_sack      bit i set: R record (r_ack + 1 + i) received
24  4    t_tx        sender clock, microseconds, wrapping
28  4    t_echo      t_tx of the newest datagram received from the peer (0 unless ECHO)
32  4    t_held      us between receiving that datagram and sending this one (0 unless ECHO)
36  ...  payload     HELLO body, or records
-16 16   tag (Poly1305)
```

Constraints: total length 52..1200; HELLO exactly 256; seq != 0;
session_id != 0; without ECHO, t_echo and t_held are 0. RTT sample =
`now - t_echo - t_held` (wrapping u32 arithmetic, own clock). A framed
record (type, len, rseq, body) is at most MAX_RECORD = 1075 bytes (B2W/2: 1083), so that
a full SACK_EXT (73 bytes) always fits in front of it (§5).

Receiver order: structural header check -> session lookup (HELLO: ticket
lookup from the clear ticket id) -> anti-replay pre-check (128-wide window on `seq`) -> tag and decryption ->
commit seq -> acks (header SACK plus a leading SACK_EXT record, if any)
/RTT -> records. A datagram failing any step is dropped silently (no reply
to unauthenticated traffic).

## 3. HELLO (kind 1, 256 bytes)

```
36  2   proto          3                                   } clear (AAD)
38  2   flags          0
40  16  ticket_id                                          }
56  6   mac            runner's DS MAC                     } encrypted from here
62  2   reserved       0
64  8   build_hash     runner build id (all members of a room must match)
72  20  rom_sha1       (must match too)
92  8   client_time_ms Unix ms; a new session for a ticket must be newer than the last accepted one
100 140 zero padding
240 16  tag (k_c2s of this session_id)
```

The client resends HELLO every 250 ms (new seq each time) until WELCOME or
REJECT. The relay answers an authenticated HELLO with WELCOME (+
PATH_CHALLENGE) in a DATA datagram signed with `k_s2c`. A re-sent HELLO of
the live session (fresh seq) gets WELCOME again; when it is the newest
datagram and comes from a new address (the client's NAT mapping changed
before WELCOME arrived) it migrates the session like any datagram (§6
path validation). A replayed HELLO (seq already seen), a retired
session_id or an older client_time is ignored. A newer HELLO replaces the
live session (the old one gets BYE REPLACED and its association is torn
down).

Relay checks, cheapest first: decode -> ticket id lookup (unknown: dropped,
no state kept) -> per-source rate limit (fixed table of 4096 token buckets,
keyed hash of the IP, 20 burst / 10 per s) -> per-ticket rate limit (20
burst / 10 per s) -> dev tickets only from private sources -> key
derivation and tag. So a flood with unknown tickets from any number of
spoofed sources costs O(1) per datagram and no memory, and key
derivations are bounded per ticket.

## 4. Records

Each record: `type u8, len u16 (body length), [rseq u32 if R lane], body`.
Records of all lanes may be mixed in one datagram; they are processed in
order. The lane is implied by the type range:

| range | lane | delivery |
|---|---|---|
| 0x00-0x2F | R | reliable, ordered per link (rseq) |
| 0x30-0x3F | C | control, unreliable |
| 0x40-0x5F | F | frame-indexed window (own acks) |
| 0x60-0x7F | U | unreliable, latest wins |

Reserved fields must be 0 and every body must be consumed exactly, so the
encoding is canonical. Unknown types reject the datagram.

### R lane (rseq starts at 1 per direction)

| type | name | body |
|---|---|---|
| 0x00 | NOP | empty (tombstone of a flushed record; keeps rseq contiguous) |
| 0x01 | ASSOC_REQ | bss_epoch u32, assoc_epoch u32 (0 from child; relay fills), req_id u16, child_slot u8 (0xFF from child; relay fills), rsv u8, mac[6], ssid[24] |
| 0x02 | ASSOC_RESP | bss_epoch u32, assoc_epoch u32, req_id u16, child_slot u8, result u8 (0 OK,1 NO_ENTRY,2 OVER_MAX,3 REFUSED,4 STALE,5 TIMEOUT,6 NO_PARENT), aid u8 (<=7), rsv u8, parent_max u16 (<=512), child_max u16 (<=512) |
| 0x03 | DISASSOC | bss_epoch u32, assoc_epoch u32, aid u8 (<=7), origin u8 (0 parent,1 child,2 relay-timeout,3 relay-reset), reason u16, child_slot u8 (<=7 or 0xFF), rsv u8 |
| 0x04 | PARENT_STATE | bss_epoch u32, state u8 (1 STARTED,2 MP_STARTED,3 MP_ENDED,4 ENDED,5 RESET,6 ENTRY,7 LOST relay-only), entry_open u8 (0/1), max_entry u8 (<=7), rsv u8, parent_max u16, child_max u16, mac[6] |
| 0x05 | MEMBER_EVENT | slot u8, aid u8 (<=7 or 0xFF), event u8 (1 JOINED,2 STALLED,3 RESUMED,4 GONE,5 LEFT), reason u8, silent_ms u16, rsv u16, assoc_epoch u32 |
| 0x06 | WM_ROUND | bss_epoch u32, assoc_epoch u32 (0 from parent; child's on relay->child), round u32, flags u8 (0), n u8 (<=16), rsv u16, n x packet |
| 0x07 | WM_REPLY | bss_epoch u32, assoc_epoch u32, round u32, aid u8, n u8 (<=16), rsv u16, n x packet |
| 0x08 | DS_OPEN | ds_epoch u32, bss_epoch u32, port u8 (<16), aid u8, aid_bitmap u16 (<=0xFF), data_len u16, l u8 (<=16), flags u8 (bit 0 KIDS_AT_OPEN: the parent had an MP-ready child at its Start; set by the parent, copied by the relay into every member's DS_OPEN; other bits rejected; zero before M5 close), k u32, j u32 |
| 0x09 | DS_CLOSE | ds_epoch u32, aid u8, reason u8 (0 END,1 PARENT_CLOSED,2 HALTED,3 SUPERSEDED,4 RESET), flags u16 (bit 0 FINAL; other bits rejected; zero before the M6 fix), [final_n u32 if FINAL: the last set the relay composed in this session] |

`packet` = dest u16 (aid bitmap), port u8 (<16), prio u8 (<=3), len u16,
data[len]; the sum of all packet lengths in a round/reply is <= 512.
DS_OPEN requires `data_len >= 1` and
`data_len * popcount(aid_bitmap | 1<<aid) <= 508` (WM_DS_DATA_SIZE).

### C lane

| type | name | body |
|---|---|---|
| 0x30 | WELCOME | proto u16, role u8 (0 parent,1 child), slot u8, mode u8 (0 lan,1 dedicated), max_stations u8 (1..8), rsv u16, t_drop_ms u32, server_flags u32 (bit 0 PARTY: the relay takes PARTY_INPUT; V22, 0 before) |
| 0x31 | REJECT | reason u8 (1 VERSION,2 BAD_TICKET,3 EXPIRED,4 BUILD_MISMATCH,5 STALE_HELLO,6 ROOM_CLOSED,7 PROTOCOL), rsv[3] |
| 0x32 | BYE | reason u8 (0 QUIT,1 REPLACED,2 PROTOCOL,3 QUEUE_CAP,4 ROOM_CLOSED,5 TIMEOUT), rsv[3] |
| 0x33 | SACK_EXT | base u32 (= the header's r_ack), nbytes u8 (1..64), rsv u8, bitmap[nbytes] (bit i = byte i/8 bit i%8, LSB first: R record base+1+i received; last byte non-zero) |

### F lane

| type | name | body |
|---|---|---|
| 0x40 | DS_INPUT | ds_epoch u32, first_i u32, count u8 (>=1), rsv u8, data_len u16, data[count*data_len] |
| 0x41 | DS_SET | ds_epoch u32, n u32, recv_bitmap u16 (<=0xFF), data_len u16, data[popcount(recv_bitmap)*data_len] (slots in aid order, <= 508) |
| 0x42 | DS_ACK | ds_epoch u32, next u32, sack u32 |
| 0x43 | PARTY_INPUT | ds_epoch u32, first_i u32, count u8 (>=1), nv u8 (1..7), rsv u16, keys[count*nv] u16 (each & ~0x2FFF == 0, any other bit rejects the datagram). V22 online party, owner -> relay only: `keys[(i-first_i)*nv + v]` = virtual station v's raw DS key bits for the owner's DataSharing input i (index = the owner's DS_INPUT index; v = position in `LaunchInstruction.party`, ascending slot) |

### U lane

| type | name | body |
|---|---|---|
| 0x60 | BEACON | bss_epoch u32, version u32, flags u8 (bit0 active, bit1 entry open), rsv u8, pparam_len u16 (<=64), ginfo_len u16 (<=128), rsv u16, pparam, ginfo |
| 0x61 | STATS | rtt_us u32, rttvar_us u32, loss_ppm u32, n u8 (<=8), rsv[3], n x {slot u8, aid u8, flags u8, rsv u8, rtt_us u32} |
| 0x62 | ECHO | nonce u32, flags u8 (bit0 reply), rsv[3] |
| 0x63 | PATH_CHALLENGE | data[8] |
| 0x64 | PATH_RESPONSE | data[8] |

## 5. Lanes and timing

**R lane** (per link and direction): R_WINDOW = 512.
- The receiver buffers out-of-order records up to 511 beyond `r_ack` and
  delivers in rseq order; duplicates are dropped.
- The sender keeps at most 512 unacked records (and 512 KB) in flight on
  the link; further records wait in the sender's own queue, in order. The
  window is sized for the parent's downlink, which carries one WM_REPLY
  per child per round (W = 25, the top of the E0 sweep: 175 in flight).
- Acks: `r_ack` + 32-bit `r_sack` in every header. While the receiver holds
  a record more than 32 beyond `r_ack`, **every** DATA datagram it sends
  starts with a SACK_EXT record (base = r_ack) covering every buffered
  record. A DATA datagram without SACK_EXT therefore means "nothing buffered
  beyond r_ack + 32", and the sender's view of what arrived is exact
  across the whole window (no spurious retransmission of records the peer
  holds). SACK_EXT is accepted only as the first record and only with
  base == r_ack; elsewhere it is ignored.
- Retransmission: RTO = max(2*SRTT, 30 ms), doubled per consecutive
  timeout up to 250 ms; tail-loss probe after 2*SRTT; immediate retransmit
  when a record sent later was acked (RACK) or when the peer echoes a
  datagram sent later than the record's last transmission (+ SRTT/4)
  without acking it.
- Sparse records (association, PARENT_STATE, DS_OPEN/CLOSE, DISASSOC) are
  also copied into the next 2 datagrams. Acks are piggybacked; an ack-only
  datagram goes out 2 ms after an R record if nothing else did.
- Relay side: records beyond the window wait in a per-session backlog
  (FIFO). Its cap (16384 records / 8 MiB) is a memory safety valve above
  the compliant worst case (PLAN §3.4 T_gate path: the parent keeps
  polling a child that is unreachable for up to T_drop, up to 6 rounds per
  frame; or every child's replies while the parent's downlink is dead for
  T_drop); exceeding it disconnects that member (BYE QUEUE_CAP).

**F lane**:
- runner -> relay: every datagram (at least one per emulated frame) carries
  DS_ACK{next set needed, SACK of the following 32} and DS_INPUT with every
  input the relay has not acked yet;
- relay -> runner: new sets go out immediately; each datagram that carries a
  new set also carries up to 3 older unacked sets (same datagram, no extra
  packet); a set is resent when the runner's ack datagram echoes a later
  transmission, when an ack arrives more than SRTT + max(4*RTTVAR, F) + F
  after it was sent, or on a timer max(2*SRTT, 30 ms) with backoff; the last
  64 sets are kept. The relay's DS_ACK carries the next input index it needs.
- M8 (relay only, wire format unchanged; `blt2-server --ds-recovery legacy`
  restores the rules above):
  - **fill**: every datagram that carries a set (new or resent) fills its
    remaining space with the runner's other unacked, un-SACKed sets, least
    recently transmitted first (at most 32; it never adds a datagram). A
    relay -> runner silence longer than the 4-set redundancy is repaired by
    the first datagram after it.
  - **arrival / gap resend**: a datagram from a runner that has unacked
    sets, whose set ack has not moved for 2 F and to which no set went for
    F - 2 ms (it waits; nothing new can be composed for it), or the first
    datagram after >= 50 ms without one, makes its oldest unacked sets due
    at once (as many as fill 2 datagrams: every one in a 2-station room, 8
    in an 8-station room); the fill carries more where room is left. A
    waiting runner thus gets its window about once per frame, at the cadence
    of its own datagrams; on a clean link the rule stays silent.
  - the set resend timer backs off at most 2x (was 8x).

**U lane**: the relay pushes the cached beacon of the current bss_epoch to
every child on change and every second; STATS every second; older queued
beacons/stats are replaced.

**Budget**: at most 4 datagrams per DS frame (16.715 ms) per destination,
token bucket; the parent's budget is 4 x (1 + associated children) because
it receives one reply per child per round.

## 6. Relay semantics (summary)

- **Epochs**: `bss_epoch` per START_PARENT (from PARENT_STATE STARTED),
  `assoc_epoch` per association (assigned by the relay when it forwards
  ASSOC_REQ; echoed by the parent's ASSOC_RESP), `ds_epoch` per DS_OPEN
  (chosen by the parent, strictly increasing **within one parent
  session**). Records carrying an old epoch are dropped. On DISASSOC the
  relay turns queued WM_ROUND of that association (to the child) into NOP
  tombstones (and drops them from its backlog); the association's queued
  WM_REPLY (to the parent) are voided the same way when the parent ends the
  association (its DISASSOC, RESET/ENDED, a STARTED of a newer epoch) or the
  relay drops the child (T_drop, replaced session, violation), but **kept
  when the child leaves by itself** (its DISASSOC, a re-association, its
  BYE): they precede the DISASSOC on the parent's R lane, so the parent
  receives every reply the child's runner already reported as sent (M3b;
  README deviation 20).
- **Epoch scope**: bss_epoch and ds_epoch belong to the parent's session.
  When the parent session is replaced (the host's runner restarted: newer
  HELLO for the parent ticket) or lost (T_drop), the relay tears down every
  association and DataSharing session of that parent, sends the children
  PARENT_STATE LOST, and resets the room's epoch state, so the next parent
  session may count both from 1 again (the runner need not persist them).
  Until the new parent sends PARENT_STATE STARTED, an ASSOC_REQ (which can
  only refer to the old parent) fails at once with NO_PARENT. assoc_epoch
  keeps growing per room, so no association of the old parent can alias a
  new one. Residual (U): a child's ASSOC_REQ sent to the old parent that is
  still in flight after the new parent has started an equal bss_epoch would
  be forwarded; that needs the request to outlive the whole restart.
- **Association broker**: ASSOC_REQ is held until the parent is STARTED in
  that bss_epoch with entry open (up to T_connect = 10 s -> TIMEOUT/NO_PARENT);
  an older epoch gets STALE. RESET/ENDED (or a STARTED of a newer epoch)
  deauths every child (DISASSOC reason 3, origin PARENT), clears the beacon
  cache and closes DataSharing.
- **Rounds**: WM_ROUND goes to every associated child; each copy contains
  only the packets whose `dest` has that child's aid bit, plus the child's
  assoc_epoch. WM_REPLY must match the child's aid/assoc_epoch and is
  forwarded to the parent. Sizes are checked against PARENT_STATE's
  parent_max / child_max + 2. Per association the relay counts rounds sent
  and replies received: a child answers each round once (ARM7 auto-reply),
  so a WM_REPLY with no round outstanding is the child's protocol
  violation and is not forwarded (a child can never fill the parent's
  queue). M3b: a reply must also name a round newer than the child's
  previous reply, not newer than the newest round sent to it, and within
  REPLY_WINDOW (1536) rounds of that one (README deviation 21).
- **Liveness**: STALLED after 500 ms of silence, dropped after T_drop
  (default 5 s; `--t-drop-ms`): a child's parent gets DISASSOC origin
  RELAY_TIMEOUT, a lost parent's children get PARENT_STATE LOST
  (beacon-loss path). While the parent is stalled the relay does not push
  the room's cached beacon (M3b, README deviation 22), so the children's
  beacon-loss counter runs from the parent's last beacon, not from T_drop
  (exception: a host-migration room whose running match could take a host
  statue, see below).
  The runners' layer A takes the native paths on top of this (M3b): a
  child's MP lifetime (no MP frame for mpLifeTime: DISCONNECTED 0x8001), the
  parent's lifetime check per child, BEACON_LOST after beaconLostTh+1
  beacon periods; a relay DISASSOC with origin RELAY_TIMEOUT reaches the
  parent's game as DISCONNECTED with the lifetime code 0x8001.
- **DataSharing** (PLAN §3.6): DS_OPEN from the parent creates the
  sequencer; every member (parent + associated children in the bitmap) gets
  DS_OPEN{l, k, j}. Station s's i-th DS_INPUT lands in set J_s + i; sets are
  delivered from K_s. A late joiner gets K = newest + 1, J = K + L. Losing a
  member halts the sequencer and sends DS_CLOSE HALTED.
- **L raise inside a session (U3I-7, relay only, no wire change)**: with
  the automatic policy the relay may raise L while DataSharing runs: it
  sends k DS_SETs with `recv_bitmap` 0 (every slot absent, no data) right
  after an idle set, and from then on station s's i-th DS_INPUT lands in
  set J_s + k + i. A station needs no action: it consumes one set per Step
  and sends one input per consumed set as always (its own DS_OPEN L stays
  what it was bound with; only its own-lag diagnostics see the change).
- **Graceful close (M6 fix, PLAN §8.1 M6 ruling 1)**: when the parent ends
  the session -- its RESET/ENDED (or a STARTED of a newer epoch), or its
  own DS_CLOSE (End) -- the relay sends every member DS_CLOSE with FINAL =
  the last composed set, **before** the children's DISASSOC on the same R
  lane. A child that has not acked every set up to final_n keeps a *drain*:
  the closed session's ring is kept and its missing sets are resent (same
  resend rules as an open session, no redundancy) until it acks final_n + 1
  or 2 s pass (`DS_DRAIN_US`); its DS_ACKs of the closed epoch are accepted
  for the drain. A halt (member lost, invariant, window overrun) or a
  superseded session carries no FINAL and starts no drain.
- **Host statue (V3-HOSTMIG F2, relay only, no wire change, no
  PROTO_VERSION bump)**: in a room with host migration (the relay's
  `--hostmig` and, for lobby rooms, the creator's `caps.hostmig`), a parent
  lost while it is a member of the running DataSharing session -- silent
  for 4.5 s (`k1_drop_us`), its BYE, a violation or queue cap, or a
  PARENT_STATE ENDED that arrives while DataSharing is still open (no RESET
  before it) -- becomes a *host statue* when at least 2
  (`--hostmig-min-live`) live real children remain. Aid 0 stays a member:
  from its first missing input its record of set n is the K1 statue recipe
  of the record of the *lead* of set n (the lowest-aid member that is
  neither a statue nor driven and is due in n) with +0x0B = the member set
  | 1, frozen; K1 statues and V22 driven members take the same lead as
  their source. The relay keeps `started`, the beacon cache and every
  association, sends **no** PARENT_STATE LOST, DS_CLOSE or DISASSOC, and
  originates WM_ROUND {room bss_epoch, the child's assoc_epoch, round =
  the parent's last + 1, then + 1 per 16,715 us, flags = the parent's last
  round's, no packets} to every live child (the first in the same poll as
  the decision); the children's replies are counted and dropped. The cached
  beacon is pushed (1 s) under the statue and while such a parent is only
  stalled. A RESET always takes the native path above (the in-game Quit).
  The parent's ticket is retired: a later HELLO on it is answered REJECT
  ROOM_CLOSED. ASSOC_REQ under a statue is refused at once (REFUSED). A K1
  statue under it needs another live child; when the session closes
  (a native child loss halts it) the statue ends as a lost parent (LOST).
  Without host migration nothing of this happens: byte-identical to before.
- **Path validation**: a valid datagram with the newest seq from a new source
  address migrates the session; until PATH_RESPONSE echoes the challenge the
  relay sends at most 3x the bytes it received from that address; a newer
  datagram from the previous validated address undoes an unvalidated
  migration.

## 7. Runner obligations (what the C++ client must do)

Reference implementation: `src/client.rs` (`Client`), exercised by
`netprobe` and the tests.

1. Pick a random non-zero session_id, derive the keys, send HELLO every
   250 ms until WELCOME (or REJECT: stop and report the reason).
2. Keep one datagram sequence counter per session (HELLO included) and the
   128-wide replay window on received datagrams; echo the newest received
   t_tx with t_held in every datagram.
3. Send at least one datagram per emulated frame. While DataSharing is open
   it carries DS_ACK{ds_epoch, next set needed, SACK} and DS_INPUT with
   every input the relay has not acked (inputs are indexed from 0 at the
   station's own Start; the relay's DS_ACK.next drops them).
4. Send R records (rounds, replies, association, parent state, DS_OPEN) in
   the next datagram, immediately. Children answer a WM_ROUND at once from
   their queued reply (ARM7 auto-reply), never waiting for the frame.
5. Implement the R lane exactly as §5 (acks, SACK and SACK_EXT, RTO/TLP,
   reorder buffer of 512, sparse repeats). Never exceed 512 unacked R
   records (queue further records locally, in order). Every framed record
   is at most 1075 bytes (split DS_INPUT accordingly).
6. On DS_OPEN from the relay: remember ds_epoch, L, K, J; buffer DS_SET from
   K on even before the local WM_StartDataSharing; hand sets to the game
   strictly in order. DS_SET of an unknown ds_epoch is dropped (it is
   resent after DS_OPEN arrives).
7. Drop records whose bss_epoch / assoc_epoch / ds_epoch is not current.
   A child forgets its DataSharing state and current epochs on its own
   DISASSOC and on PARENT_STATE RESET / ENDED / LOST (§6 epoch scope).
   M6 fix: a DS_CLOSE with FINAL makes the child's session *closing*
   instead: it survives the relay's DISASSOC and PARENT_STATE RESET/ENDED
   that follow, keeps receiving, acking (DS_ACK only, no more DS_INPUT) and
   handing out sets up to final_n (later sets are stale), and is forgotten
   once final_n is handed out and acked, at its own deadline (the C++
   client: 2 s), or at once on PARENT_STATE LOST, a new association or a
   newer DS_OPEN. Layer A holds the relay's deauthentication until layer C
   consumed final_n, bounded at L + 8 frames of emulated time
   (layer A's rule).
   A child answers every WM_ROUND exactly once.
8. Answer PATH_CHALLENGE with PATH_RESPONSE (same 8 bytes) in the next
   datagram. Keep using the same session after a local address change; the
   relay validates the new path.
9. Respect the budget: at most 4 datagrams per frame (coalesce records).
10. BYE on orderly exit; otherwise the relay drops the session after T_drop.
11. (M3a note) The relay sends no keepalive: towards an idle session it is
    silent for up to ~1 s (STATS and the beacon push are 1 Hz). A runner
    that judges the relay link by silence (STALLED after 500 ms, PLAN §3.5)
    must probe it: the C++ client (`ndsrecomp/runner/src/wm_net.cpp`) sends
    an ECHO (nonce bit 31 set) whenever nothing authenticated arrived for
    150 ms, and the relay answers at once. A child answers a WM_ROUND only
    while its game is in MP (auto-reply on); before START_MP / after END_MP
    rounds stay unanswered, as on hardware, and the relay's per-association
    round/reply count tolerates that (it only refuses replies with no round
    outstanding).
12. (V22 online party, `docs/V22_PARTY_NET.md`) A runner that owns virtual
    stations (its lobby `LaunchInstruction.party` is non-empty, nv = its
    length) and whose WELCOME has server_flags PARTY sends, in every
    datagram that carries DS_INPUT [a,b], a PARTY_INPUT [a,b] with the same
    ds_epoch **before** that DS_INPUT (same datagram, so they are never
    split; a framed pair stays within MAX_RECORD). The relay's DS_ACK.next
    acks both: the keys of input i are fixed when the relay accepts DS_INPUT
    i (missing keys count as 0, `party_keys_missing`), later copies are
    ignored. A PARTY_INPUT whose nv differs from the owner's virtual count is
    dropped and counted (`party_nv_mismatch`), not a violation. A relay
    with the party flag off treats PARTY_INPUT as an unknown record (the
    datagram is rejected), as before V22; without the WELCOME flag a runner
    never sends it.

### V22 relay semantics (virtual stations)

- `RelayCmd::SetVirtuals` (from the lobby's StartGame, right after the
  room's OpenRoom) names the room's virtual stations: slot, owner slot,
  MBUserInfo name and color. A virtual station has no session and no
  ticket; it plays the Y1 virtual child (`app20/session/party.cpp`
  VChild) inside the relay: MAC `02:B1:2F:5A:00:<slot>`, ASSOC_REQ through
  the association broker (only after its owner associated in that
  bss_epoch; owner = parent: the Y1 timing), every WM_ROUND for its aid is
  answered at once on the K1 ghost path, it leaves with its owner.
- DataSharing: a virtual station is a sequencer member *driven by its
  owner*: the record of set n is `party_record(host_n, keys)` =
  `k1_statue_record(host_n, true)` with the keys LE at +0x08 (the Y1
  recipe), keys = owner PARTY_INPUT[n - J_owner] (0 while n < J_owner).
- K1 for a whole device: an owner lost in a running match makes the owner
  and its virtual stations statues in one step; lost outside a match, the
  parent gets a native DISASSOC for the owner and for each virtual station.

## 8. Lobby additions of 3.5 SEC-8 (private rooms and the host kick; PLAN §8.1 ruling 166)

All additive; a public room's lines are byte-identical to a server before SEC-8. The code and the answers that carry it travel only inside
the encrypted lobby (B2L/3); no log (event log, stderr) ever names a code. Rust: `src/lobby_private.rs`; C++ twin: `app20/lansrv/src/lobby_private.cpp`;
shared transcript: `app20/lansrv/vectors/lobby_private.txt` (generated), golden lines `tests/golden/lobby_private.txt`.

- `CreateRoom.private` (true) makes a private room: the creator's JoinedRoom (and the RoomState of every later request of the room's
  *current host*) carries `room.join_code` (6 symbols of `ABCDEFGHJKLMNPQRSTUVWXYZ23456789`, OS random). A guest's answers never carry it.
- `JoinRoom.code` and `SpectateRoom.code` (also mode "take") must equal the code (compared in constant time after upper-casing and dropping
  everything but letters and digits). Wrong or missing: `Error.code` `ROOM_CODE`. Wrong codes are throttled per source address (/64 for IPv6): five
  failures, one more per 15 s; a throttled source is refused WITHOUT looking at its code (`ROOM_CODE_RATE`). This limit is not part of `--abuse`.
- `RoomList`: a private room shows `room_name` "Ozel oda", `host_name` "" and `private: true`; `player_count` and `in_game` stay.
- `KickPlayer {room_id, slot, player_token, target}` (host only; not itself, not a party guest): the seat leaves exactly as with `LeaveRoom`
  (token revoked, chat line, `departed` entry with `why` "kicked"); the answer is the host's RoomState. The removed token is remembered (eight
  per room): its next request answers `Error.code` `KICKED` (a `LeaveRoom` of it is just answered). 3.5 ODA-AT (ruling 254; replaces the
  5-minute address block of SEC-8, which acted as a ban): the room counts the kicks of each source address (/64 for IPv6, loopback never,
  at most 32 addresses, bans kept first); after the 1st and the 2nd kick the address joins again at once; the 3rd kick bans it from THIS room:
  the kicked token answers `Error` "Bu odadan cikarildin ve geri donemezsin." with `code` `KICK_BANNED`, and so does every later `JoinRoom`
  and `SpectateRoom` mode "take" of that address to that room (watching stays open). The counts live with the room: a new room starts clean,
  a host migration / hand-over keeps them; a LAN room that re-homes to another device's server starts clean there (the new server never saw
  the kicks). An older app reads `KICK_BANNED` as an unknown code (a generic card with the message). In a running match nothing else happens
  at the relay: the kicked app leaves the match through its own
  leave path (a BYE, VI-1 "left"; K1: the others play on, the seat stands still).
  SEC-8B (ruling 191): the kick also drops the seat's REJOIN-1 return key, so a later `RejoinRoom` with it answers `REJOIN_ENDED`; a seat that
  merely dropped (not kicked) keeps its key. No relay eviction is added (ruling 193). The host may send the kick in the running match too.
- Per-source room and seat floors are the SEC-5 ones (4 rooms, 16 seats, also with `--abuse off`); a private room counts like any other.

## 9. Lobby additions of 3.5 ODA-YETKI (the owner closes the room or hands it on; PLAN §8.1 rulings 213 and 214)

Only a dedicated server with `--owner-ops on` (the default in `--mode dedicated`; a LAN server never, whatever the flag says) takes the
two requests and advertises them; every line of a server without the feature is byte-identical to a server before ODA-YETKI, and it
answers both requests as an unknown request (`{"Error":{"message":"Gecersiz istek."}}`, a strike). Rust: `src/lobby_owner.rs`; the C++ LAN
server never offers them. Tests: `tests/oda_yetki.rs`.

- Advertised: `RoomSummaryExt.features` += `"owner_ops"` in the list, `RoomDetailExt.owner_ops: true` (after `join_code`) in every JoinedRoom
  and RoomState. An app sends the requests only to a room whose state carries it.
- `CloseRoom {room_id, slot, player_token}` (the room's current owner only; in the lobby and during a match): the room is closed at once
  (the relay room closed, a running match's sessions get BYE ROOM_CLOSED; spectators' registrations go), every member's next request answers
  "Oda bulunamadi." (the apps' RoomClosed card), the room leaves the list. Answer: `LeftRoom`. Event log `room_close` `why` "owner_closed".
- `TransferHost {room_id, slot, player_token, target}` (the current owner only; no match running): `target` becomes the owner; it must be a
  real seat of the room (not the sender, not a party guest; spectators are never seats) that polled within the host-absent window (6 s) and,
  in a room with host migration, whose caps may be a match parent. The new owner has every owner power (start, settings, kick, close, transfer,
  a private room's code); the old one is an ordinary member. Chat "[Sistem] Oda sahibi artik X.". Answer: the sender's RoomState. Event log
  `host_change` (`slot`, `from`, `why` "transfer"). Refusals (messages): "Sadece oda sahibi odayi kapatabilir!", "Sadece oda sahibi sahipligi
  devredebilir!", "Sahiplik bu oyuncuya verilemez.", "Oyun suruyor; sahiplik oyundan sonra devredilir."; token errors as for every seat request.
- Unchanged: an owner who leaves or drops is handed on by host migration as before.

## 10. Lobby addition of 3.5 SURUM-BILDIRIM (the newest release in the room list; PLAN §8.1 ruling 265)

Only a dedicated server whose operator set the newest release announces it; every line of any other server (unset, or `--mode lan`
whatever is set) is byte-identical to a server before SURUM-BILDIRIM. Rust: `LatestVersion` (`src/proto/lobby.rs`), `extend_latest`
(`src/lobby_owner.rs`), the flags in `src/bin/blt2-server.rs`; the C++ LAN server never sends it. Tests: `tests/surum_bildirim.rs`,
golden lines `tests/golden/lobby_latest.txt` (read and re-emitted byte for byte by `app20/tests/app_tests/test_update_notice.cpp`).

- Settings: `--latest-version TEXT --latest-build N [--latest-download TEXT]`, or the environment `BLT2_LATEST_VERSION`,
  `BLT2_LATEST_BUILD`, `BLT2_LATEST_DOWNLOAD` (a flag wins over its variable; an empty value is unset). Version and build go together.
  Checked at start (a bad value stops the server with exit 2): version 1..16 of `0-9 A-Z a-z . - +` with inner spaces only; build
  1..2147483647 (the release's commit count, the number the apps show beside the version); download at most 120 characters, trimmed,
  no control character (C0, DEL, C1), line / paragraph separator, bidirectional control or zero-width / invisible format character.
- Wire: `RoomList.latest` = `{"version":"3.6","build":2001,"download":"..."}` after `rooms` (`download` absent when not set), in every
  room list. No request changes, no other answer changes, no NET_PROTO change.
- Older readers ignore the field (serde and the apps' JSON readers skip unknown keys); a 3.1 app never gets this far (B2L/3 refuses
  its plaintext before any list).
- The apps treat the text as untrusted (`app20/ui/update_notice.h`): a version or build outside the bounds drops the notice, a
  download line outside them drops the line; the line is drawn as text only (never opened, never a path or a command). An app shows
  the "Yeni sürüm var" card once per start when `build` is above its own build number.
