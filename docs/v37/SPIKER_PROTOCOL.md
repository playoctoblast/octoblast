# The commentator's protocol (3.7, row O-054, rulings 453-458)

Written by Z-SUNUCU. Z-FILM (the film) and Z-ANAHTAR (the player's own key) are built against it. Version 1.
Z-DIL2 (25 Dec 2026, rulings 464-466) added, without a new version: the speaker `s` of a line (§2), facts 16-19, up to twelve facts, codes of a
newer app ignored (§3), any style's word (§5), `istem.json` format 2 (§6). A list without the new facts and an answer without `s` are as good as before.

- Code: `net/blt2-net/src/proto/spiker.rs` (types, key, checks), `lobby_spiker.rs` (the answers), `spiker.rs` (store, hand-over).
- Prompt and texts for Claude: `net/spiker/istem.json` (one file, embedded unchanged by the app for the player's own key), built into
  a request by the rules of §6; `net/spiker/blt2_spiker.py` is the server's program.
- Golden vectors, all synthetic, in `net/blt2-net/tests/golden/`:
  `lobby_spiker.txt` (every line of §2), `lobby_spiker_speaker.txt` (lines with `s`), `spiker_keys.txt` (a list -> its keys, or refused), `spiker_check.txt` (the check of
  one text), `spiker_prompt.txt` (a list, names and a style -> the exact text sent to Claude).

## 1. Does this server have it?

The app learns it from an answer it already asks for: `ReplayList` carries `"spiker":1`, the version of the list the server takes.

- Absent: the server does not have it, or cannot offer anything now (its writing program is missing, switched off or has no key,
  and no stored match has lines). **Never send the two requests then**: a 3.6 server counts an unknown line against the address.
- The app sends a list of version min(its own, the server's).
- An older app ignores the word. A server without the feature sends the old answer byte for byte (first `RESP` line of
  `lobby_spiker.txt`).
- A LAN host's server and a console's (`app20/lansrv`) never say it: the feature is the dedicated internet server's only.

## 2. The two requests

Over the existing encrypted lobby channel, one JSON line each, like every lobby request. `id` = the match id (64 hex, `ReplayItem.id`).

```
-> {"SpikerGet":{"id":"<64 hex>"}}                       give me the lines of this match
-> {"SpikerWrite":{"id":"<64 hex>","v":1,"m":[...]}}     write them, here is the list (§3); the line is at most 16 KiB
```

Both get one of these at once. The server never waits for the writing.

| Answer | Meaning | What the app does |
|---|---|---|
| `{"SpikerLines":{"id","v","style","lines":[{"k","s"?,"tr","en"},...]}}` | the lines, final | use them, keep them with the replay |
| `{"SpikerState":{"id","state":"none"}}` | the server has the match, nobody has asked yet | `SpikerWrite` |
| `{"SpikerState":{"id","state":"writing","wait_ms":2000}}` | being written | `SpikerGet` again after `wait_ms`, up to the app's own limit |
| `{"SpikerState":{"id","state":"failed"}}` | it was tried and nothing usable came | today's texts; do not ask again for this film |
| `Error` `SPIKER_NOT_FOUND` | the server does not hold that match | own key, or today's texts |
| `Error` `SPIKER_OFF` | nothing is written on this server now | the same |
| `Error` `SPIKER_LIMIT` | this address asked too often, or the day's / the month's cap is reached | the same |
| `Error` `SPIKER_BUSY` | too many matches at once | the same, or ask later |
| `Error` `SPIKER_BAD` | a field is wrong (an app error) | the same |

- **`s` (optional, 0..7) = the seat whose own words the line is.** It comes only in a style in which a player speaks (`magdur`: the one who was
  harmed, `eden`: the one who did it); the app shows that seat's name over the bubble (as it was at the moment: a computer is "bilgisayar" /
  "the computer"). Absent: the commentator speaks, or nobody could be named; the line is shown as any other. An app that does not know it
  ignores it. The server only sends a seat that the moment names: in `h`, `x` or a fact.
- `SpikerWrite` for a match that has lines answers the lines; for one being written, `writing`. The first list counts: two devices that
  ask at the same moment cause one writing and both get its lines. The app may therefore start with `SpikerGet` or go straight to
  `SpikerWrite`.
- Lines are written **once per match** and never change. They are removed with the replay (age, size cap, the owner's tool, the
  server's own recording replacing an uploaded one). A match whose lines were delivered and went this way, and which is stored again,
  is written once more (never a third time), inside the caps.
- Fewer lines than moments is normal: a line that failed a check is left out. A moment without a line shows today's text.
- How long it takes is **not measured** (a guess: 20-90 s). The server gives a match up after 15 minutes; the state is `none` again.
- Limits: 10 new matches per hour per address (an IPv6 address is its /64), 60 per hour in all, 8 at once; then the writer's own money
  caps. `SpikerGet` costs nothing.
- An unknown `state` or an unknown error code of a later server: treat as `failed`.

## 3. The list (`m`, version 1)

1 to 64 moments, **all ★ moments of the analysis** (not only those of one film), in the match's order (game, round, `n`). More than 64: the
64 best by the app's own rank. **Every field is a number.** A number outside its range refuses the whole list (`SPIKER_BAD`); a fact
with an unknown code does not.

| Field | Range | Meaning |
|---|---|---|
| `g` | 1..64 | the game of the recording, counted from 1 in order (a recording with one game: 1) |
| `r` | 1..99 | round |
| `n` | below the recording's `sets` + 3600 | set number (DataSharing n) of the moment's last event |
| `s` | 0..999 | seconds since the round began |
| `k` | 1..8 different, 0..16 | kinds, in time order (below) |
| `h` | 0..8 pairs `[who, whom]` | every death of the moment, in time order. `whom` 0..7, each once. `who` 0..7; = `whom`: his own bomb; 8: nobody in particular |
| `x` | 0..7, optional | the seat that went through the exit |
| `o` | 1..9, only with kind 8 | which key scramble of the round this is (1 = the first); needed when the moment has no death and no exit |
| `c` | 0..255, 0 = left out | which seats were **computer players at that moment** (bit = seat) |
| `f` | 0..12 pairs `[code, value]` | optional facts (below); the same pair not twice |

A **seat** is the bomber 0..7 = the DS aid = `ReplayItem.players[].aid`. Names are never sent: the server takes them from its own
record. A seat with its bit in `c`, and a seat the record has no name for, is "bilgisayar" / "the computer". Several computers stay apart by
their seat (trap of the trial: shooter and leaver were the same computer; the film's caption did not show it). Two seats may have the
same name.

**Kinds** (the numbers of `highlights.h` `Kind`, frozen here; a new kind is a new list version):
0 double_death, 1 multi_kill, 2 streak, 3 kick_kill, 4 throw_kill, 5 steal_exit, 6 steal_exit_last, 7 triple_death, 8 key_scramble,
9 kick_duel, 10 mutual_kill, 11 take_along, 12 thief_killed, 13 mixed_combo, 14 last_standing, 15 freeloader, 16 unlucky.

**Facts.** Send only what the analysis is sure of; a missing fact is fine, a wrong one makes a wrong joke. **Fact 8 belongs in every moment**
(ruling 464): with it Claude is told in every scene how many died and how many live. A code the server does not know is a newer app's: any
number below 2^32 is taken as its value, and it is left out of the prompt.

| Code | Value | Meaning |
|---|---|---|
| 1 | 0..31 | tiles between who did it and the first victim |
| 2 | 0..31 | tiles from the first victim to the exit |
| 3 | seat | stood on the exit |
| 4 | seat | waited beside the exit |
| 5 | 1 | the key stayed on the ground |
| 6 | 2..99 | how often the key changed hands |
| 7 | seat | the last one standing |
| 8 | 0..8 | players still alive afterwards |
| 9 | 1 | the bomb lay between the two |
| 10 | seat | was far away and had no part in it |
| 11 | 2..99 | kicks and throws of the bomb |
| 12 | 0..50 | tenths of a second from the steal to the exit |
| 13 | seat | had stolen the key |
| 14 | seat | had the key when it died |
| 15 | 2..8 | players queueing at the exit |
| 16 | 0..3 | where the fire came from, on the screen, as the **first** victim (`h[0]`) sees it: 0 left, 1 right, 2 top, 3 bottom |
| 17 | 0..2 | the round after the moment: 0 goes on, 1 ended by the exit of this moment (`x`), 2 ended without an exit |
| 18 | seat | the key was stolen from this seat (the last steal of the moment) |
| 19 | 0..799 | 100 * seat + rounds that seat had won in this game **before this round**; at most a few seats: those the moment is about |

Where the new ones can come from (read in the sources of `app20/app/replay`, not built or run):

| Code | Sure from the analysis? |
|---|---|
| 17 | 1: yes, the moment has the round's goal. 0: yes, when a later event of the same round follows (a death, a steal, the goal). 2, or nothing follows: only when the analysis knows the round's end; else leave it out |
| 18 | Yes, from an analysis with scenes (version 8): the one seat in `Scene::holders` right before the steal. None or two holders: leave it out |
| 19 | Yes in a game that the recording has from its first round: count the goals of the earlier rounds of the same game (or the card's `wins` as they stood when the round began). A recording that begins in the middle, or a rule in which a round is won without the exit and the card was not read: leave it out |
| 16 | **Not yet: it needs positions.** The scenes know where the seats and the exit are, not where the bomb or the flame was. Never take it from the killer's place: a thrown or kicked bomb comes from elsewhere. Needs the exploding bomb's (or the flame's) tile at the death |

## 4. The key of a moment

A line is found by its key, a short text made **by both sides from the list's own fields** (never sent in a request):

```
g<game>r<round> then   d<seat>      the LOWEST seat number that died in the moment (smallest `whom` of `h`)
                       else  x      the round's exit (`x` present)
                       else  k<o>   the round's o-th key scramble
```

`g1r3d2` = "the moment of round 3 in which seat 2 died". Why it holds still:

- A seat dies once per round and a round has one exit, so the key names one real event, and says nothing about time. Two devices whose
  clocks for the same event are a few sets apart, or see two deaths in the other order, make the same key.
- A newer analysis that renames a moment, adds a kind or a fact, or moves its borders makes the same key. If it really puts other
  deaths together, a moment may lose its line (today's text is shown), but a line still speaks about a death or an exit of its own moment.
- Two moments of a list with the same key: only the first in time is sent (the list is refused with a key twice).

The app looks for `lines[].k` equal to its moment's key. It must not guess by time.
Not covered: a recording that begins in the middle of a match counts its games from its own first one.

## 5. The check of a line

Done by the writing program, again by the game server, and by the app with its own key (`spiker_check.txt`). **Nothing is repaired**: a line
that fails is left out. A line counts when its key is in the list, it is the first of its key, and both texts pass:

1. 1 to 45 characters (Unicode code points), no space at either end, at least one letter.
2. Every character is a Latin letter (A-Z, a-z, U+00C0..U+024F without × ÷), a digit, a space, one of `. , ! ? : ; ' " ( ) - + / % &`,
   one of « » – — ‘ ’ “ ” …, or occurs in a player's name of this match. Control, bidi, zero-width and separator
   characters (`event_store::is_dropped`) never, not even from a name.
3. No link: no `//`, no `www.`, no dot with a letter or digit before it and two letters (A-Z) after it.
4. No seat code of the prompt standing alone (`P1`..`P8`, `B1`..`B8`), unless a name contains it.

The app draws the text as it is: never as a format string, never as markup.

The speaker of a line (`s`, §2) is checked too, but costs only the name: Claude answers the seat's code of the prompt (`P3`, `B6`); if the scene
has no such code, or the style is one without speakers, `s` is dropped and the line stays. The game server drops it again if the moment does not name the seat.

`style` is today one of `kuru`, `futbol`, `belgesel`, `arabesk`, `magdur`, `eden`, `gomme`, chosen at random once per match and kept with the lines
(only the owner's trial, `spiker.sh ... dene [style]`, names one; that never passes the game server). The list stands in `istem.json` alone: the
game server and the app take any word of 1 to 32 characters `a-z 0-9 _ -`. Never write the styles into the app.

## 6. The request to Claude (server and own key alike)

`net/spiker/istem.json` holds everything that is not code: the model, the sizes, the system text, the seven styles, the words of the kinds
and the facts, the output schema. The user text is built from it, the list and the names; `spiker_prompt.txt` has an example to the byte.
The exact rules are in the file's own `_bicim` notes and in `blt2_spiker.py` (`user_text`).

**The player's own key** (Z-ANAHTAR; `app20/app/replay/spiker_own.cpp`, the twin of `blt2_spiker.py`): the same file, the same user text (`spiker_prompt.txt`) and the
same reading of the answer (`spiker_answer.txt`: Claude's answer -> the lines that stay, with their speakers). The names come from the recording, the style is drawn
on the device, the request goes from the device to Claude, the lines never come to a server. When it is used: every answer of §2 that says "own key", no server at all,
and a recording without a match id; not after `failed`.

`effort` (`medium` or `high`, default `medium`) is the owner's setting on the server (`ayar.json`, `spiker.sh ... effort`); `max_tokens` goes with it,
because the thinking counts towards it. The own key uses the default.
