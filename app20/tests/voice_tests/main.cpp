// app20/tests/voice_tests/main.cpp -- [v3-voice] tests of the voice layer (docs/V3_VOICE.md):
//
//   unit   SHA-256 / HMAC / HKDF vectors; the B2V/1 golden vectors of the Rust server (net/blt2-net/tests/golden/
//          b2v1_vectors.txt: keys, every datagram byte for byte, tags, bodies); the jitter buffer (order, reorder, loss,
//          END, depth cap, adaptive prefill); Opus at 24 kbps (size, energy, decode); [v3-voice2] the "Hep açık"
//          toggle gesture (hold timing, one toggle per press, the trigger cancel, focus, the toggle key); the heartbeat
//          gate (voice/ui_heartbeat.h on a fake clock: fresh / stale, the mark, no time paid in advance, 60 / 20 Hz loops
//          lose no frame, a gap stops and a drawn frame resumes) and a real engine in loopback behind it (no frame without
//          a drawn one, none without the mark in "Hep açık", stops within the window, 60 / 20 Hz lose none)
//   dsp    (`voice_tests dsp`, [v3-voice2]) the capture chain: resampler, limiter, gains, the echo reference's alignment,
//          echo cancellation (ERLE on a synthetic room), near-end speech kept, AGC (dsp_tests.cpp)
//   e2e    (`voice_tests e2e`, needs blt2-server: BLT2_SERVER_BIN) two and four engines with injected tone bursts in a
//          LAN room on 127.0.0.1: voice arrives, the latency from the injected burst to the playout hand-off (p50/p95),
//          push-to-talk gates the sending, a muted seat is never played, voice off sends nothing at all; [v3-voice2]
//          "Hep açık" next to loud speakers: the echo of what the device plays does not open the gate with the echo
//          canceller on (the whole path: tap_reference -> EchoRef -> CaptureDsp), and does with it off. Every sending
//          engine gets its UI's heartbeat from a pump (UiPump: a drawn frame every 16 ms, with the mark for "Hep açık").
//   switch_e2e ([v3-switch-voice], needs blt2-server; docs/V3_SWITCH_VOICE.md gate G-M4) the Switch voice host's portable
//          parts (host/switch: the per-frame decisions, the audin:u capture owner, the audout room output owner) driving a
//          real engine in a 127.0.0.1 room, against real-time fakes of the two Switch audio services: ZL talks and stops,
//          the room's voice plays through the room output, ZL + ZR switches "Hep açık" on (sending on speech without a
//          press), a resume stops the capture and makes the voice link again, a Switch with nothing listed only listens;
//          [v3-voice2] the heartbeat gate: the Switch station reports each emulated frame (with the mark when its UI
//          would show it); a frame gap (the keyboard applet, a short HOME, a session construct) stops the sending within
//          the window without the host's specific code (before_system_keyboard, on_resume), and frames resume it.
//   seven  ([v3.1 VOICE8], needs blt2-server; also the last step of e2e) 7 voice bots (bots.h: lobby seats, synthetic
//          speech, Opus 24 kbps) and one listening engine in a room of 8 on a server with --voice-talkers 7: with the
//          desktop's decode cap (7) the listener plays all 7 streams; with the cap at 4 (the Switch's voice4) it decodes
//          at most 4 per frame and the 4 loud bots take the places from 3 quiet ones that started first. Prints the
//          decode cost per frame by the number of streams decoded (the per-stream cost of this machine).
//   bots   ([v3.1 VOICE8]) `voice_tests bots --server HOST:PORT [--n 7] ...`: the bots on their own, in a real room (the
//          owner's console check, docs/v31/w1_VOICE8.md); `voice_tests bots --help`
// The real microphone is never opened: every engine here uses an injected test source.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "app/net_sock.h"   // [v3/voice-fix] playout_e2e delay proxy
#include "voice/codec.h"
#include "voice/crypto.h"
#include "voice/engine.h"
#include "voice/jitter.h"
#include "voice/open_mic.h"
#include "voice/ui_heartbeat.h"
#include "voice/wire.h"
#include "synth.h"
#include "playout_sim.h"   // [v3/voice-fix] AIR30-V1 reproduction (playout_sim mode)
#include "voice/stream_pick.h"   // [v3.1 VOICE8]
#include "voice/mix_step.h"      // [3.6 J-SESLI]
#include "bots.h"                // [v3.1 VOICE8] voice bots (`voice_tests bots`, the seven-talker e2e)

// [v3-switch-voice] the Switch voice host's portable parts, compiled into this test for switch_e2e (no CMake change:
// app20/CMakeLists.txt is a room identity input; host/switch is not)
#include "host/switch/voice_capture_owner.cpp"
#include "host/switch/voice_out_owner.cpp"
#include "host/switch/voice_pcm.cpp"
#include "host/switch/voice_switch_core.cpp"

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>   // [v3 win] ServerProcess (e2e, switch_e2e) on Windows
#endif

using namespace blt2;
using namespace blt2::voice;

namespace {

int g_fail = 0;
#define CHECK(c)                                                              \
  do {                                                                        \
    if (!(c)) {                                                               \
      ++g_fail;                                                               \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
    }                                                                         \
  } while (0)

std::string hex(const uint8_t* p, size_t n) { return to_hex(p, n); }
std::string hexv(const std::vector<uint8_t>& v) { return to_hex(v.data(), v.size()); }

// ───────────────────────────────────────────── unit ─────────────────────────────────────────────

void test_crypto() {
  uint8_t o[32];
  sha256("abc", 3, o);
  CHECK(hex(o, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, o);
  CHECK(hex(o, 32) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  uint8_t ikm[22];
  std::memset(ikm, 0x0b, sizeof ikm);
  const uint8_t salt[13] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  const uint8_t info[10] = {0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9};
  uint8_t prk[32], okm[42];
  hkdf_extract(salt, sizeof salt, ikm, sizeof ikm, prk);
  CHECK(hkdf_expand(prk, info, sizeof info, okm, sizeof okm));
  CHECK(hex(okm, 42) == "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
  // SEC-3 (B2V/2): RFC 8439 §2.8.2 through the lane nonce (seq 7, session bytes 40..46, direction 0x47)
  std::vector<uint8_t> key, buf, ct;
  CHECK(from_hex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", &key));
  CHECK(from_hex("50515253c0c1c2c3c4c5c6c7", &buf));
  const char* text = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
  buf.insert(buf.end(), text, text + std::strlen(text));
  const LaneKey lk(key.data(), 0x47);
  uint8_t tag[16];
  lk.seal(0x46454443424140ull, 7, buf.data(), buf.size(), 12, tag);
  CHECK(hex(tag, 16) == "1ae10b594f09e26a7e902ecbd0600691");
  CHECK(hex(buf.data() + 12, 16) == "d31a8d34648e60db7b86afbc53ef7ec2");
  buf.insert(buf.end(), tag, tag + 16);
  CHECK(lk.open(0x46454443424140ull, 7, buf.data(), buf.size(), 12));
  CHECK(std::memcmp(buf.data() + 12, text, std::strlen(text)) == 0);
}

std::map<std::string, std::string> read_golden(const std::string& path) {
  std::map<std::string, std::string> kv;
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    const size_t eq = line.find(" = ");
    if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 3);
  }
  return kv;
}

void test_golden(const std::string& path) {
  auto g = read_golden(path);
  CHECK(!g.empty());
  if (g.empty()) {
    std::fprintf(stderr, "  golden file %s missing\n", path.c_str());
    return;
  }
  const std::string token = g["token"], room = g["room"];
  const uint8_t slot = uint8_t(std::atoi(g["slot"].c_str()));
  const uint64_t sid = std::strtoull(g["session"].c_str(), nullptr, 16);
  uint8_t c2s[32], s2c[32];
  derive_raw(token, room, slot, sid, c2s, s2c);
  CHECK(hex(c2s, 32) == g["k_c2s"]);
  CHECK(hex(s2c, 32) == g["k_s2c"]);
  const Keys k = derive_keys(token, room, slot, sid);
  // re-encode every vector and compare byte for byte
  Hello h;
  h.room_id = room;
  h.slot = slot;
  h.client_time_ms = 1761000000123ull;
  CHECK(hexv(seal(kind::Hello, sid, 1, h.encode(), k.c2s)) == g["hello"]);
  Frame f;
  f.frame_seq = 42;
  f.flags = frame_flag::Start;
  f.level = 200;
  f.t_send_us = 0xDEADBEEF;
  f.opus = {0xF8, 0xFF, 0xFE};
  CHECK(hexv(seal(kind::Frame, sid, 2, f.encode(), k.c2s)) == g["frame"]);
  Frame e;
  e.frame_seq = 43;
  e.flags = frame_flag::End;
  e.t_send_us = 7;
  CHECK(hexv(seal(kind::Frame, sid, 3, e.encode(), k.c2s)) == g["frame_end"]);
  CHECK(hexv(seal(kind::Ping, sid, 4, ping_body(77, true), k.c2s)) == g["ping"]);
  CHECK(hexv(seal(kind::Bye, sid, 5, code_body(bye::Quit), k.c2s)) == g["bye"]);
  // decode what the server sends
  auto dec = [&](const std::string& key, uint8_t want_kind) -> std::vector<uint8_t> {
    std::vector<uint8_t> d;
    CHECK(from_hex(g[key], &d));
    auto hd = parse_header(d.data(), d.size());
    CHECK(hd && hd->kind == want_kind && hd->session_id == sid);
    CHECK(!verify(d.data(), d.size(), k.c2s));
    CHECK(open(d.data(), d.size(), k.s2c));   // SEC-3: the body is read from the opened datagram
    return std::vector<uint8_t>(d.begin() + kHdrLen, d.end() - kTagLen);
  };
  auto wb = dec("welcome", kind::Welcome);
  auto w = Welcome::decode(wb.data(), wb.size());
  CHECK(w && w->proto == kProto && w->frame_ms == 20 && w->max_speakers == 4 && w->member_kbps == 64 && w->members == 0x09 &&
        w->room_kbps == 2048);
  auto fb = dec("frame_fwd", kind::FrameFwd);
  auto fw = decode_fwd(fb.data(), fb.size());
  CHECK(fw && fw->first == 5 && fw->second.frame_seq == 42 && fw->second.opus.size() == 3 && fw->second.level == 200);
  auto pb = dec("pong", kind::Pong);
  auto p = decode_pong(pb.data(), pb.size());
  CHECK(p && p->nonce == 77 && p->members == 0x28 && p->talking == 0x20);
  auto rb = dec("reject", kind::Reject);
  CHECK(decode_code(rb.data(), rb.size()) == std::optional<uint8_t>(reject::Full));
  // non-canonical bodies are refused
  std::vector<uint8_t> bad = f.encode();
  bad[4] = 0x80;
  CHECK(!Frame::decode(bad.data(), bad.size()));
  ReplayWindow rw;
  CHECK(rw.check(1) && rw.commit(1) && !rw.check(1) && rw.check(70) && rw.commit(70) && !rw.check(6));
}

void test_jitter() {
  // [v3/voice-fix] pop() is one tick of the engine's own 20 ms clock (voice/playout.h): it never waits for the device
  const uint8_t op[3] = {1, 2, 3};
  uint64_t t = 1'000'000;
  {   // in order: prefill 2 on a quiet link (one frame of slack), then one frame per tick, END drains and stops
    JitterBuffer j;
    j.push(t, 10, frame_flag::Start, 50, op, 3);
    CHECK(!j.ready(t));
    auto p = j.pop(t);
    CHECK(p.out == JitterBuffer::Out::None);   // buffering
    t += 20000;
    j.push(t, 11, 0, 50, op, 3);
    CHECK(j.ready(t));
    p = j.pop(t);
    CHECK(p.out == JitterBuffer::Out::Frame && p.reset_decoder);
    for (uint32_t s = 12; s < 20; ++s) {
      t += 20000;
      j.push(t + (s % 3) * 4000, s, 0, 50, op, 3);   // up to 8 ms late: the slack absorbs it
      p = j.pop(t + 1000);
      CHECK(p.out == JitterBuffer::Out::Frame && !p.reset_decoder);
    }
    j.push(t, 20, frame_flag::End, 0, nullptr, 0);
    p = j.pop(t + 20000);
    CHECK(p.out == JitterBuffer::Out::Frame);   // the last buffered frame
    p = j.pop(t + 40000);
    CHECK(p.out == JitterBuffer::Out::None && !j.active());
    CHECK(j.played == 10 && j.concealed == 0 && j.late_drops == 0 && j.slips == 0);
  }
  {   // reorder inside the window and a lost frame -> concealed (later frames are here: it is lost, not late)
    JitterBuffer j;
    j.push(t, 100, frame_flag::Start, 1, op, 3);
    j.push(t, 102, 0, 1, op, 3);
    j.push(t, 101, 0, 1, op, 3);
    j.push(t, 104, 0, 1, op, 3);   // 103 lost
    int frames = 0, conceal = 0;
    for (int i = 0; i < 5; ++i) {
      auto p = j.pop(t + uint64_t(i) * 20000);
      frames += p.out == JitterBuffer::Out::Frame;
      conceal += p.out == JitterBuffer::Out::Conceal && !p.slip;
    }
    CHECK(frames == 4 && conceal == 1 && j.slips == 0);
    CHECK(j.pop(t + 100000).slip);   // 105 not here yet and nothing behind it: waited for, not given up
    j.push(t, 99, 0, 1, op, 3);   // late
    CHECK(j.late_drops == 1);
  }
  {   // AIR30-V1: a frame a few ms late with nothing behind it is waited for (a slip: PLC, no frame given up), then
      // plays; the delay it added is kept, never more than kMaxSlip frames
    JitterBuffer j;
    uint64_t tt = t;
    j.push(tt, 1, frame_flag::Start, 100, op, 3);
    j.push(tt, 2, 0, 100, op, 3);
    CHECK(j.pop(tt).out == JitterBuffer::Out::Frame);   // 1
    tt += 20000;
    CHECK(j.pop(tt).out == JitterBuffer::Out::Frame);   // 2
    tt += 20000;
    auto p = j.pop(tt);                                  // 3 is 9 ms late
    CHECK(p.out == JitterBuffer::Out::Conceal && p.slip && j.slip_frames() == 1);
    j.push(tt + 9000, 3, 0, 100, op, 3);
    j.push(tt + 29000, 4, 0, 100, op, 3);
    tt += 20000;
    CHECK(j.pop(tt).out == JitterBuffer::Out::Frame);   // 3 plays one tick later
    tt += 20000;
    CHECK(j.pop(tt).out == JitterBuffer::Out::Frame);   // 4 was here 11 ms early
    CHECK(j.late_drops == 0 && j.concealed == 0 && j.slips == 1);
    // a long silence of the link: kMaxSlip slips, then conceals that give frames up; 200 ms without anything: idle
    int slips = 0, conceals = 0;
    for (int i = 0; i < 12; ++i) {
      tt += 20000;
      p = j.pop(tt);
      slips += p.out == JitterBuffer::Out::Conceal && p.slip;
      conceals += p.out == JitterBuffer::Out::Conceal && !p.slip;
    }
    CHECK(slips == JitterBuffer::kMaxSlip - 1 && conceals >= 1 && !j.active());
  }
  {   // the shrink: a delay that is not needed (every frame here > 26 ms before its tick for 1 s) goes, one quiet frame
      // at a time, never below what the arrivals need
    JitterBuffer j;
    uint64_t tt = t;
    // arrivals every 20 ms; the buffer starts with 4 frames (as after a 60 ms hold-up): 60 ms more than needed
    for (uint32_t s = 1; s <= 4; ++s) j.push(tt, s, s == 1 ? frame_flag::Start : 0, 10, op, 3);
    uint32_t next = 5;
    for (int i = 0; i < 400; ++i) {
      CHECK(j.pop(tt).out == JitterBuffer::Out::Frame);
      tt += 20000;
      j.push(tt - 1000, next, 0, 10, op, 3);   // each arrives 1 ms before the tick that would play it right away
      ++next;
    }
    CHECK(j.shrinks == 2);   // 61 ms of margin -> 21 ms (a third would leave 1 ms, under the 6 ms headroom)
    CHECK(j.slips == 0 && j.concealed == 0 && j.late_drops == 0);
    CHECK(j.depth() == 2);
  }
  {   // a shrink prefers a quiet frame (the sender's level byte) and hands the skipped frame over for the decoder
    JitterBuffer j;
    uint64_t tt = t;
    for (uint32_t s = 1; s <= 4; ++s) j.push(tt, s, s == 1 ? frame_flag::Start : 0, 200, op, 3);
    uint32_t next = 5;
    int quiet_skips = 0, loud_skips = 0;
    for (int i = 0; i < 140; ++i) {
      const auto p = j.pop(tt);
      if (p.skipped) {
        CHECK(p.skipped->size() == 3);
        (i >= 80 && i < 95 ? quiet_skips : loud_skips) += 1;
      }
      tt += 20000;
      j.push(tt - 1000, next, 0, (next >= 90 && next < 95) ? 10 : 200, op, 3);   // a quiet 100 ms once the window is full
      ++next;
    }
    CHECK(quiet_skips == 1 && loud_skips == 0);   // the loud frames before it waited; after it, kLoudWait more
  }
  {   // too far ahead: the oldest go (the buffer never holds more than kSlots frames)
    JitterBuffer j;
    j.push(t, 1, frame_flag::Start, 1, op, 3);
    j.push(t, 2, 0, 1, op, 3);
    CHECK(j.pop(t).out == JitterBuffer::Out::Frame && j.playing());
    for (uint32_t s = 3; s < 3 + 2 * JitterBuffer::kSlots; ++s) j.push(t, s, 0, 1, op, 3);
    CHECK(j.depth() <= JitterBuffer::kSlots);
    CHECK(j.overflow_drops > 0);
  }
  {   // a jittery link grows the prefill
    JitterBuffer j;
    uint64_t tt = t;
    for (uint32_t s = 1; s < 200; ++s) {
      tt += (s % 2) ? 5000 : 35000;   // 20 ms average, +-15 ms
      j.push(tt, s, s == 1 ? frame_flag::Start : 0, 1, op, 3);
      j.pop(tt);
    }
    CHECK(j.prefill() >= 3);
  }
}

// [v3/voice-fix] the playout clock and the device meter (voice/playout.h) on a fake clock
void test_playout_clock() {
  using Tick = PlayoutClock::Tick;
  CHECK(pull_need(1.0, 480, 48000) == 480);
  CHECK(pull_need(1.0, 1024, 33513982 / 1024) >= 1500 && pull_need(1.0, 1024, 33513982 / 1024) <= 1502);
  CHECK(pull_need(0.5, 2, 32000) == 2);   // 0.5 + 1.5 -> 2 pops (mix_into's resampler)
  {   // the meter: pulls, a short pull while voice played, the rhythm, and every frame's slack (tick -> the pull that
      // reads its first sample)
    DeviceMeter dm;
    uint64_t tt = 1'000'000, rpos = 0;
    dm.queued(0, tt - 3000);      // frame A at ring position 0, queued 3 ms before the first pull
    dm.queued(960, tt + 15000);   // frame B at 960, queued 15 ms later
    dm.on_pull(tt, rpos, 480, 1920, false);   // reads [0, 480): A's first sample -> slack 3 ms
    rpos += 480;
    tt += 10000;
    dm.on_pull(tt, rpos, 480, 1440, true);    // reads [480, 960): no first sample
    rpos += 480;
    tt += 10000;
    dm.on_pull(tt, rpos, 480, 960, true);     // reads [960, 1440): B's -> slack 5 ms
    rpos += 480;
    for (int i = 0; i < 18; ++i, tt += 10000) dm.on_pull(tt + 10000, rpos, 480, 480, true);
    dm.on_pull(tt + 10000, rpos, 480, 100, true);   // a gap
    PullStats d = dm.take();
    CHECK(d.pulls == 22 && d.shorts == 1 && d.frames == 2 && d.slack_min_us == 3000 && d.need == 480);
    CHECK(d.period_us > 9900 && d.period_us < 10100);
    CHECK(d.early_us >= 3300);   // a young rhythm (< 48 pulls): a pull may come a third of the period early
    d = dm.take();
    CHECK(d.pulls == 0 && d.shorts == 0 && d.frames == 0 && d.slack_min_us == PullStats::kNoSlack && d.need == 480);
    dm.on_pull(tt + 20000, rpos, 480, 0, false);   // the end of a spurt (no voice queued before): not a gap
    d = dm.take();
    CHECK(d.pulls == 1 && d.shorts == 0 && d.slack_min_us == PullStats::kNoSlack);
    tt += 20000;
    for (int i = 0; i < 60; ++i) dm.on_pull(tt += 10000, rpos, 480, 0, false);
    d = dm.take();
    CHECK(d.early_us < 100);   // a steady 10 ms device: no early pull
    dm.on_pull(tt += 4000, rpos, 480, 0, false);   // one 6 ms early
    d = dm.take();
    CHECK(d.early_us > 5500 && d.early_us < 6100);
    DeviceMeter full;   // a device that never reads: the notes stop at kMarks, nothing grows
    for (int i = 0; i < DeviceMeter::kMarks + 10; ++i) full.queued(uint64_t(i) * 960, tt);
    CHECK(full.marks_dropped() == 10);
  }
  {   // start: the silence lead depends on when the device pulls next (the worst pull finds need + 5 ms)
    PlayoutClock c;
    PullStats d;
    d.pulls = 1;
    d.need = 1502;
    d.last_us = 1'000'000;
    d.period_us = 31290;
    c.update(1'000'000, 0, d);
    CHECK(!c.running());
    const uint32_t pad_now = c.start(1'000'000, 0);   // the next pull in 31.3 ms
    CHECK(c.running() && c.due(1'000'000));
    CHECK(pad_now >= 250 && pad_now <= 290);   // 1502 + 240 - 48 * (31.29 - 0.5) ms
    c.stop();
    const uint32_t pad_late = c.start(1'030'000, 0);   // the next pull in 1.3 ms
    CHECK(pad_late >= 1502 + 240 - 80 && pad_late <= 1502 + 240);
    c.stop();
    PlayoutClock fresh;   // never pulled: the worst case of a 10 ms device
    CHECK(fresh.start(5'000'000, 100) == PlayoutClock::kDefaultNeed + 240 - 100);
  }
  {   // ticks every 20 ms; the trim: too much slack -> longer period, too little -> shorter; a whole tick too much: hold
    PlayoutClock c;
    PullStats d;
    d.need = 480;
    d.last_us = 1'000'000;
    d.period_us = 10000;
    uint64_t tt = 1'000'000;
    c.update(tt, 0, d);
    c.start(tt, 0);
    int holds = 0;
    auto window = [&](int32_t slack_us, size_t ring) {
      for (int i = 0; i < PlayoutClock::kWindowTicks; ++i) {
        CHECK(c.due(c.next_us()));
        tt = c.next_us();
        PullStats w;
        w.pulls = 2;
        w.frames = 1;
        w.slack_min_us = slack_us;
        w.need = 480;
        c.update(tt, ring, w);
        holds += c.tick(tt, ring) == Tick::Hold;
      }
    };
    for (int w = 0; w < PlayoutClock::kHistory - 1; ++w) {
      window(15000, 2000);   // 10 ms too much: the first 2 s of a spurt never take slack away
      CHECK(c.period_us() == 20000.0);
    }
    window(15000, 2000);   // with 2 s seen: the period grows (0.5 % at most)
    CHECK(holds == 0 && c.period_us() > 20000.0 && c.period_us() <= 20100.0 + 1e-6);
    window(1000, 1000);    // 4 ms too little: shorter at once
    CHECK(c.period_us() < 20000.0 && c.period_us() >= 19900.0 - 1e-6);
    PlayoutClock c2;   // a whole tick too much over 2 s: one tick holds
    c2.update(tt, 0, d);
    c2.start(tt, 0);
    int holds2 = 0;
    for (int i = 0; i < PlayoutClock::kHistory * PlayoutClock::kWindowTicks; ++i) {
      tt = c2.next_us();
      PullStats w;
      w.pulls = 2;
      w.frames = 1;
      w.slack_min_us = 26000;
      c2.update(tt, 2500, w);
      holds2 += c2.tick(tt, 2500) == Tick::Hold;
    }
    CHECK(holds2 == 1 && c2.holds == 1);
    // a gap while running: the lead is padded back at once
    PullStats g;
    g.pulls = 1;
    g.shorts = 1;
    g.need = 480;
    g.last_us = tt;
    g.period_us = 10000;
    CHECK(c.update(tt + 100, 0, g) > 0 && c.repads == 1);
    // the device stopped pulling: the ring far above any need -> every tick holds
    tt = c.next_us();
    CHECK(c.tick(tt, 20000) == Tick::Hold);
    // a thread held up for 300 ms: one tick, no burst of 15
    const uint64_t late = c.next_us() + 300000;
    int burst = 0;
    while (c.due(late) && burst < 20) {
      c.tick(late, 1000);
      ++burst;
    }
    CHECK(burst <= PlayoutClock::kResyncTicks + 1 && c.resyncs == 1);
  }
}

void test_opus() {
  auto enc = Encoder::create(24000, 5);
  auto dec = Decoder::create();
  CHECK(enc && dec);
  if (!enc || !dec) return;
  std::vector<int16_t> pcm(kFrameSamples);
  size_t bytes = 0;
  double energy = 0;
  float out[kFrameSamples];
  for (int fr = 0; fr < 50; ++fr) {
    for (int i = 0; i < kFrameSamples; ++i)
      pcm[size_t(i)] = int16_t(8000.0 * std::sin(2.0 * 3.14159265358979 * 440.0 * double(fr * kFrameSamples + i) / kRate));
    uint8_t pkt[400];
    const int n = enc->encode(pcm.data(), pkt, sizeof pkt);
    CHECK(n > 0);
    bytes += size_t(n > 0 ? n : 0);
    const int m = dec->decode(pkt, n, out);
    CHECK(m == kFrameSamples);
    if (fr > 5) {
      for (float v : out) energy += double(v) * double(v);
    }
  }
  const double kbps = double(bytes) * 8.0 / 1.0 / 1000.0;   // 50 frames = 1 s
  std::fprintf(stderr, "  opus %s: 440 Hz tone at 24 kbps -> %.1f kbps, rms %.3f\n", opus_version(), kbps,
               std::sqrt(energy / (44.0 * kFrameSamples)));
  CHECK(kbps > 12 && kbps < 40);
  CHECK(std::sqrt(energy / (44.0 * kFrameSamples)) > 0.1);
  CHECK(dec->decode(nullptr, 0, out) == kFrameSamples);   // PLC
}

// [v3-voice2] ruling 75: the "Hep açık" toggle gesture (voice/open_mic.h), driven frame by frame at 60 Hz
void test_open_mic() {
  using voice::OpenMicGesture;
  using voice::OpenMicInput;
  using voice::OpenMicOutput;
  const double dt = 1.0 / 60.0;
  auto hold = [&](OpenMicGesture& g, OpenMicInput in, double from, double secs, int* toggles, bool* cancelled, bool* started) {
    double t = from;
    for (; t < from + secs - 1e-9; t += dt) {
      const OpenMicOutput o = g.update(in, t);
      if (o.toggle >= 0) {
        ++*toggles;
        in.always_on = o.toggle == 1;
      }
      if (cancelled) *cancelled = *cancelled || o.cancel_triggers;
      if (started) *started = *started || o.cancel_started;
    }
    return t;
  };
  OpenMicInput both;
  both.both_triggers = both.any_trigger = true;
  OpenMicInput none;
  // 1. held 0.45 s: no toggle, but the press is the gesture's (the triggers' other actions are cancelled)
  {
    OpenMicGesture g;
    int n = 0;
    bool c = false, st = false;
    double t = hold(g, both, 0, 0.45, &n, &c, &st);
    CHECK(n == 0 && c && st);
    const OpenMicOutput o = g.update(none, t);
    CHECK(o.toggle == -1 && !o.cancel_triggers);
  }
  // 2. held 0.5 s and on: exactly one toggle (no repeat while held); released and held again: the next toggle
  {
    OpenMicGesture g;
    int n = 0;
    double t = hold(g, both, 0, 2.0, &n, nullptr, nullptr);
    CHECK(n == 1);
    t = hold(g, none, t, 0.1, &n, nullptr, nullptr);
    OpenMicInput b2 = both;
    b2.always_on = true;
    int n2 = 0;
    hold(g, b2, t, 0.6, &n2, nullptr, nullptr);
    CHECK(n2 == 1);
  }
  // 3. the toggle goes both ways (open -> push-to-talk) and the progress fills 0..1
  {
    OpenMicGesture g;
    OpenMicInput b = both;
    b.always_on = true;
    OpenMicOutput o = g.update(b, 0.0);
    CHECK(o.progress == 0.0f && o.cancel_started);
    o = g.update(b, 0.25);
    CHECK(o.progress > 0.49f && o.progress < 0.51f && o.toggle == -1);
    o = g.update(b, 0.5);
    CHECK(o.toggle == 0 && o.progress == 1.0f);
  }
  // 4. one trigger released (the other still held): the press ends without a toggle and does not re-arm until both
  //    are up; the cancelling lasts while any trigger is held
  {
    OpenMicGesture g;
    (void)g.update(both, 0.0);
    OpenMicInput one;
    one.any_trigger = true;
    OpenMicOutput o = g.update(one, 0.3);
    CHECK(o.toggle == -1 && o.cancel_triggers);
    o = g.update(both, 0.4);   // the released one comes back: still the same press, it does not arm again
    CHECK(!o.cancel_started);
    o = g.update(both, 1.5);
    CHECK(o.toggle == -1);
    o = g.update(none, 1.6);
    CHECK(!o.cancel_triggers);
    o = g.update(both, 1.7);
    CHECK(o.cancel_started);
    o = g.update(both, 2.25);
    CHECK(o.toggle == 1);
  }
  // 5. focus: lost while holding = nothing; the desktop keeps the "Hep açık" setting across focus loss, the Switch's
  //    off_on_focus_loss turns it off once; the desktop's open microphone stops while unfocused (RV-E2)
  {
    OpenMicGesture g;
    (void)g.update(both, 0.0);
    OpenMicInput away = both;
    away.focused = false;
    OpenMicOutput o = g.update(away, 0.3);
    CHECK(o.toggle == -1 && !o.cancel_triggers);
    o = g.update(away, 1.0);
    CHECK(o.toggle == -1);
    OpenMicGesture desk(false), sw(true);
    OpenMicInput open_in;
    open_in.always_on = true;
    (void)desk.update(open_in, 0);
    (void)sw.update(open_in, 0);
    open_in.focused = false;
    CHECK(desk.update(open_in, 0.1).toggle == -1);
    CHECK(sw.update(open_in, 0.1).toggle == 0);
    CHECK(sw.update(open_in, 0.2).toggle == -1);   // once
    // RV-E2 (ruling 75: the open microphone stops on focus loss): the desktop's setting stayed (no toggle above), but
    // the engine's always_on is off while the window lacks the focus (nobody can see the "Mikrofon açık" mark) and on
    // again with it; push-to-talk mode is unaffected; an injected test source (no microphone) is not held
    CHECK(voice::open_mic_live(true, true, false));
    CHECK(!voice::open_mic_live(true, false, false));
    CHECK(voice::open_mic_live(true, false, true));
    CHECK(!voice::open_mic_live(false, true, false) && !voice::open_mic_live(false, false, true));
    // V5R-P1: a window nobody can see (the lock screen, Show Desktop, covered) waits even with the focus, a test source
    // too; seen is the default (the Switch)
    CHECK(!voice::open_mic_live(true, true, false, false));
    CHECK(!voice::open_mic_live(true, true, true, false) && !voice::open_mic_live(true, false, true, false));
    CHECK(voice::open_mic_live(true, true, false, true) && voice::open_mic_live(true, false, true, true));
  }
  // 6. the toggle key: one toggle per press; a key held while the focus comes back is not a press; voice off = nothing
  {
    OpenMicGesture g;
    OpenMicInput k;
    k.key_down = true;
    CHECK(g.update(k, 0).toggle == 1);
    CHECK(g.update(k, 0.1).toggle == -1);
    k.key_down = false;
    CHECK(g.update(k, 0.2).toggle == -1);
    k.key_down = true;
    k.always_on = true;
    CHECK(g.update(k, 0.3).toggle == 0);
    OpenMicGesture h;
    OpenMicInput away;
    away.focused = false;
    away.key_down = true;
    (void)h.update(away, 0);
    away.focused = true;
    CHECK(h.update(away, 0.1).toggle == -1);
    OpenMicGesture off;
    OpenMicInput dis = both;
    dis.enabled = false;
    dis.key_down = true;
    const OpenMicOutput o = off.update(dis, 0);
    CHECK(o.toggle == -1 && !o.cancel_triggers && !o.cancel_started);
    CHECK(off.update(dis, 1.0).toggle == -1);
  }
}

// [v3-r-app] PLAN 8.1 ruling 84 (2) (RV2-P5 confirmed): on the desktop a focus loss PAUSES "Hep açık" and it resumes on
// return, frame by frame as voice_host.cpp computes it (the gesture keeps the mode; the engine's always_on is
// open_mic_live of it); the Switch's HOME (off_on_focus_loss) turns this run's open microphone off once instead. And
// ruling 82: the gesture does not care which trigger push-to-talk uses (it reads both / any trigger only).
void test_open_mic_focus_round_trip() {
  using voice::OpenMicGesture;
  using voice::OpenMicInput;
  const double dt = 1.0 / 60.0;
  for (bool switch_host : {false, true}) {
    OpenMicGesture g(switch_host);
    bool mode = true;   // "Hep açık" in effect (Ayarlar' choice or this run's toggle)
    double t = 0;
    int live_frames = 0, frames = 0;
    auto frame = [&](bool focused) {
      OpenMicInput in;
      in.focused = focused;
      in.always_on = mode;
      const int toggle = g.update(in, t).toggle;
      if (toggle >= 0) mode = toggle == 1;
      t += dt;
      ++frames;
      const bool live = voice::open_mic_live(mode, focused, false);   // the engine's always_on this frame
      if (live) ++live_frames;
      return live;
    };
    for (int i = 0; i < 30; ++i) CHECK(frame(true));        // focused: listening and sending on speech
    for (int i = 0; i < 120; ++i) CHECK(!frame(false));     // alt-tab / HOME: nothing listens, nothing is sent
    bool back = false;
    for (int i = 0; i < 30; ++i) back = frame(true);
    if (switch_host) {
      CHECK(!mode && !back);   // HOME turned this run's open microphone off: push-to-talk until ZL+ZR or the next start
    } else {
      CHECK(mode && back);     // the desktop resumes with the focus, the mode never changed
      CHECK(live_frames == 60);
    }
    CHECK(frames == 180);
  }
  // the toggle by both triggers is the same press whichever trigger push-to-talk is bound to (LT since ruling 82)
  for (int first : {0, 1}) {
    OpenMicGesture g;
    OpenMicInput one;
    one.any_trigger = true;   // the push-to-talk trigger alone (LT now, RT before)
    (void)g.update(one, 0.0);
    OpenMicInput both;
    both.any_trigger = both.both_triggers = true;
    const voice::OpenMicOutput o = g.update(both, first ? 0.05 : 0.1);
    CHECK(o.cancel_started && o.cancel_triggers);   // from here the triggers are the gesture's: push-to-talk stops
    CHECK(g.update(both, (first ? 0.05 : 0.1) + 0.5).toggle == 1);
  }
}

// [v3-voice2] the heartbeat gate (voice/ui_heartbeat.h) on a fake clock: the main session's invariant "voice frames are
// sent only while the UI has, within the last ~250 ms, finished drawing a frame that showed this device's mic mark"
void test_ui_heartbeat() {
  using voice::UiHeartbeat;
  constexpr uint64_t W = UiHeartbeat::kWindowUs;
  const uint64_t T = 10'000'000;
  // 1. nothing drawn yet: closed in both modes
  {
    UiHeartbeat h;
    CHECK(!h.open(false, T) && !h.open(true, T));
  }
  // 2. a frame without the mark: push-to-talk may send for the window, "Hep açık" may not; with the mark both may
  {
    UiHeartbeat h;
    h.drawn(false, T, T);
    CHECK(h.open(false, T) && h.open(false, T + W) && !h.open(false, T + W + 1));
    CHECK(!h.open(true, T) && !h.open(true, T + 1000));
    h.drawn(true, T + 100'000, T + 100'000);
    CHECK(h.open(true, T + 100'000 + W) && !h.open(true, T + 100'001 + W));
    CHECK(h.open(false, T + 100'000 + W));
    // a frame drawn after the reader took its clock is fresh (the net thread reads its clock before the main thread writes)
    CHECK(h.open(true, T + 50'000));
    // the mark goes (the next frames show none): "Hep açık" closes a window after the last frame that had it
    for (uint64_t t = T + 116'000; t < T + 600'000; t += 16'000) h.drawn(false, t, t);
    CHECK(!h.open(true, T + 400'000) && h.open(false, T + 590'000));
  }
  // 3. no time paid in advance: a heartbeat stamped ahead of the clock counts as the moment it was reported
  {
    UiHeartbeat h;
    h.drawn(true, T + 60'000'000, T);
    CHECK(h.mark_us() == T && h.frame_us() == T);
    CHECK(h.open(true, T + W) && !h.open(true, T + W + 1) && !h.open(false, T + 30'000'000));
    h.drawn(true, 0, T);   // a zero time reports nothing
    CHECK(h.mark_us() == T);
  }
  // 4. normal play: a loop drawing at 60 Hz or at 20 Hz (a slow machine), with jitter, loses no 20 ms voice frame in
  //    either mode; a 3 Hz loop (333 ms per frame) is slower than the window and does
  {
    struct Case {
      double hz;
      uint64_t jitter_us;
      bool lossless;
    } cases[] = {{60.0, 3000, true}, {20.0, 12'000, true}, {3.0, 0, false}};
    for (const Case& k : cases) {
      for (bool always_on : {false, true}) {
        UiHeartbeat h;
        const uint64_t period = uint64_t(1e6 / k.hz);
        uint64_t next_frame = T, rng = 1;
        int sent = 0, lost = 0;
        for (uint64_t t = T + 7000; t < T + 10'000'000; t += 20'000) {   // the voice frames, every 20 ms
          while (next_frame <= t) {   // the frames the loop finished before this voice frame
            rng = rng * 6364136223846793005ull + 1442695040888963407ull;
            const uint64_t j = k.jitter_us ? (rng >> 33) % (2 * k.jitter_us + 1) : k.jitter_us;
            const uint64_t at = next_frame + j - (k.jitter_us ? k.jitter_us : 0);
            h.drawn(true, at, at);
            next_frame += period;
          }
          (h.open(always_on, t) ? sent : lost) += 1;
        }
        CHECK(sent > 300);
        CHECK(k.lossless ? lost == 0 : lost > 0);
        if (k.lossless != (lost == 0)) std::fprintf(stderr, "  ui_heartbeat %.0f Hz always_on %d: sent %d lost %d\n", k.hz, int(always_on), sent, lost);
      }
    }
  }
  // 5. a gap (the loop blocked: a dialog, a keyboard applet, a session construct): closed from a window after the last
  //    frame until the next frame is drawn; open again at once after it
  {
    UiHeartbeat h;
    for (uint64_t t = T; t <= T + 1'000'000; t += 16'667) h.drawn(true, t, t);
    const uint64_t last = h.mark_us();
    CHECK(h.open(true, last + W));
    for (uint64_t t = last + W + 1; t < last + 3'000'000; t += 20'000) CHECK(!h.open(true, t) && !h.open(false, t));
    h.drawn(true, last + 3'000'000, last + 3'000'000);
    CHECK(h.open(true, last + 3'000'000) && h.open(true, last + 3'000'000 + 20'000));
  }
}

// [v3.1 VOICE8] the stream picker (voice/stream_pick.h) tick by tick
void test_stream_picker() {
  using SP = StreamPicker;
  auto bits = [](std::initializer_list<int> l) {
    uint8_t b = 0;
    for (int s : l) b = uint8_t(b | (1u << s));
    return b;
  };
  std::array<uint8_t, 8> lv{};
  for (int s = 1; s < 8; ++s) lv[size_t(s)] = uint8_t(210 - 10 * s);   // slot 1 loudest (200) .. slot 7 quietest (140)
  const uint8_t all7 = bits({1, 2, 3, 4, 5, 6, 7});
  // 1. at most `cap` talking: every stream decoded every tick, nothing skipped, no reset (the 3.0 engine)
  {
    SP p(7);
    for (int k = 0; k < 50; ++k) CHECK(p.pick(all7, all7, lv) == all7);
    CHECK(p.skipped == 0 && p.swaps == 0 && p.most == 7);
    for (int s = 0; s < 8; ++s) CHECK(!p.need_reset(s));
    SP q(4);
    const uint8_t three = bits({2, 5, 6});
    for (int k = 0; k < 50; ++k) CHECK(q.pick(three, three, lv) == three);
    CHECK(q.skipped == 0);
  }
  // 2. cap 4, 7 talking: the 4 loudest; they keep their places tick after tick
  SP p(4);
  const uint8_t loud4 = bits({1, 2, 3, 4});
  CHECK(p.pick(all7, all7, lv) == loud4);
  for (int s = 0; s < 8; ++s) CHECK(!p.need_reset(s));
  for (int k = 0; k < 10; ++k) CHECK(p.pick(all7, all7, lv) == loud4);
  CHECK(p.skipped == 3u * 11u && p.swaps == 0);
  // 3. a brief loud burst of a waiting stream (20 ticks = 400 ms < the 500 ms window) takes no place
  lv[7] = 255;
  for (int k = 0; k < 20; ++k) CHECK(p.pick(all7, all7, lv) == loud4);
  lv[7] = 140;
  for (int k = 0; k < 40; ++k) CHECK(p.pick(all7, all7, lv) == loud4);   // its smoothed level falls back
  CHECK(p.swaps == 0);
  // 4. a waiting stream that stays ~7.5 dB above the quietest decoded one takes its place after 500 ms, from a reset decoder
  lv[7] = 255;
  int swapped_at = -1;
  bool reset_seen = false;
  for (int k = 0; k < 80; ++k) {
    const uint8_t d = p.pick(all7, all7, lv);
    if (swapped_at < 0 && (d >> 7) & 1u) {
      swapped_at = k;
      reset_seen = p.need_reset(7);
      CHECK(d == bits({1, 2, 3, 7}));   // the quietest decoded one (slot 4) gave its place
    }
  }
  CHECK(swapped_at >= SP::kSwapTicks && swapped_at <= SP::kSwapTicks + 20);   // the level's rise + the window
  CHECK(reset_seen);
  CHECK(p.swaps == 1);
  // 5. a decoded stream stops: the loudest waiting one takes the free place at once, its decoder reset (it was skipped)
  const uint8_t no1 = uint8_t(all7 & ~bits({1}));
  const uint8_t d5 = p.pick(no1, no1, lv);
  CHECK(d5 == bits({2, 3, 4, 7}));
  CHECK(p.need_reset(4) && !p.need_reset(2) && !p.need_reset(7));
  // ... and when it comes back it waits (the places are taken) until one frees
  CHECK(p.pick(all7, all7, lv) == bits({2, 3, 4, 7}));
  // 6. a stream with audio but no frame this tick (a concealment: no level) keeps its place and its level
  const uint8_t conceal = uint8_t(all7 & ~bits({2}));
  CHECK(p.pick(all7, conceal, lv) == bits({2, 3, 4, 7}));
  // 7. the cap lowered: the quietest decoded ones go first; raised: the waiting ones come back, the loudest first
  p.set_cap(2);
  CHECK(p.pick(all7, all7, lv) == bits({2, 7}));
  p.set_cap(7);
  CHECK(p.pick(all7, all7, lv) == all7);
  CHECK(p.need_reset(1) && p.need_reset(3) && p.need_reset(5) && !p.need_reset(2));
  // 8. the speaking level: a decoded talker's pause (silent frames, < 1 s) costs it nothing; after 1 s of silence it
  //    counts as quiet and the loudest waiting talker takes its place 500 ms later
  p.set_cap(4);
  CHECK(p.pick(all7, all7, lv) == bits({1, 2, 3, 7}));   // the quietest decoded ones (6, 5, 4) give their places
  lv[7] = 10;                                           // ~-58 dBFS: below the speech level
  for (int k = 0; k < 45; ++k) CHECK(p.pick(all7, all7, lv) == bits({1, 2, 3, 7}));
  const uint64_t sw0 = p.swaps;
  int took = -1;
  for (int k = 45; k < 100 && took < 0; ++k) {
    const uint8_t d = p.pick(all7, all7, lv);
    if (!((d >> 7) & 1u)) {
      took = k;
      CHECK(d == bits({1, 2, 3, 4}) && p.need_reset(4));
    }
  }
  CHECK(took >= SP::kSilentTicks + SP::kSwapTicks - 2 && took <= SP::kSilentTicks + SP::kSwapTicks + 2);
  CHECK(p.swaps == sw0 + 1);
  CHECK(p.level(7) == 0 && p.level(1) == 200);
  // ... a quiet talker's speech (above the speech level) does not count as silence
  SP q(1);
  std::array<uint8_t, 8> l2{};
  l2[1] = 70;
  l2[2] = 200;
  CHECK(q.pick(bits({1}), bits({1}), l2) == bits({1}));
  for (int k = 0; k < 200; ++k) CHECK(q.pick(bits({1, 2}), bits({1, 2}), l2) == (k < SP::kSwapTicks - 1 ? bits({1}) : bits({2})));
  // 9. bounds
  SP z(0), big(9);
  CHECK(z.cap() == 1 && big.cap() == SP::kMaxCap);
  CHECK(z.pick(0, 0, lv) == 0 && z.skipped == 0);
}

// ───────────────────── [3.6 J-SESLI] the pre-roll, the catch-up, the picker's cut, the mix step ─────────────────────
// (docs/v36/J-SESLI.md: VOICE8-3/4/5, RV-VOICE8-B, VF-4, VF-R1)

// a frame whose 4 bytes are its seq (the fake decoder below plays it back as a constant)
std::array<uint8_t, 4> seq_bytes(uint32_t s) { return {uint8_t(s), uint8_t(s >> 8), uint8_t(s >> 16), uint8_t(s >> 24)}; }
uint32_t seq_of_bytes(const std::vector<uint8_t>* v) {
  if (!v || v->size() != 4) return 0xFFFFFFFFu;
  return uint32_t((*v)[0]) | uint32_t((*v)[1]) << 8 | uint32_t((*v)[2]) << 16 | uint32_t((*v)[3]) << 24;
}

void test_preroll() {
  uint64_t t = 5'000'000;
  auto push = [](JitterBuffer& j, uint64_t at, uint32_t s, uint8_t level, uint8_t flags = 0) {
    const auto b = seq_bytes(s);
    j.push(at, s, flags, level, b.data(), b.size());
  };
  {   // a stream skipped since its spurt began (5 ticks) gets a place: rewound to its first frame, decoder reset by the
      // spurt itself; the 5 ticks of delay go again at the next quiet frames (one per tick)
    JitterBuffer j;
    push(j, t, 100, 200, frame_flag::Start);
    push(j, t, 101, 200);
    uint32_t next = 102;
    for (int k = 0; k < 5; ++k) {   // ticks 0..4 play 100..104 to nobody
      const auto p = j.pop(t);
      CHECK(p.out == JitterBuffer::Out::Frame && seq_of_bytes(p.opus) == 100u + uint32_t(k));
      j.note_unheard();
      t += 20000;
      push(j, t - 1000, next, 200);
      ++next;
    }
    auto p = j.pop(t);   // tick 5: 105 ... and now it gets a place
    CHECK(seq_of_bytes(p.opus) == 105u);
    j.note_unheard();
    int added = -1;
    CHECK(j.rewind(&added) == 6 && added == 5);
    p = j.pop(t);
    CHECK(p.out == JitterBuffer::Out::Frame && seq_of_bytes(p.opus) == 100u && p.reset_decoder);
    j.note_heard();
    CHECK(j.rewinds == 1 && j.rewound == 5 && j.catchup() == 5);
    // loud frames are never skipped by the catch-up; the quiet ones that follow are, one per tick
    std::vector<uint32_t> heard{100};
    for (int k = 0; k < 40; ++k) {
      t += 20000;
      push(j, t - 1000, next, next >= 112 && next < 130 ? 10 : 200);   // a pause of 18 frames
      ++next;
      p = j.pop(t);
      CHECK(p.out == JitterBuffer::Out::Frame);
      if (p.skipped) CHECK(seq_of_bytes(p.skipped) >= 112u && seq_of_bytes(p.skipped) < 130u);
      heard.push_back(seq_of_bytes(p.opus));
      j.note_heard();
    }
    CHECK(j.catchups == 5 && j.catchup() == 0);
    CHECK(j.slips == 0 && j.concealed == 0 && j.late_drops == 0);
    CHECK(j.depth() >= 1);
    for (size_t i = 1; i < heard.size(); ++i) CHECK(heard[i] > heard[i - 1]);   // in order, nothing played twice
  }
  {   // a talker heard, then skipped for 40 ticks: the pre-roll keeps the last kPreroll frames only (500 ms), the rewind
      // starts mid-spurt (no reset_decoder: the engine resets and fades in)
    JitterBuffer j;
    push(j, t, 1, 200, frame_flag::Start);
    push(j, t, 2, 200);
    uint32_t next = 3;
    for (int k = 0; k < 50; ++k) {
      j.pop(t);
      if (k < 10) j.note_heard();
      else j.note_unheard();
      t += 20000;
      push(j, t - 1000, next, 200);
      ++next;
    }
    j.pop(t);   // seq 51
    j.note_unheard();
    int added = 0;
    CHECK(j.rewind(&added) == JitterBuffer::kPreroll);
    CHECK(added == JitterBuffer::kPreroll - 1);
    const auto p = j.pop(t);
    CHECK(p.out == JitterBuffer::Out::Frame && !p.reset_decoder && seq_of_bytes(p.opus) == 51u - JitterBuffer::kPreroll + 1);
  }
  {   // heard frames are not kept; nothing kept = nothing rewound (no second pop)
    JitterBuffer j;
    push(j, t, 1, 200, frame_flag::Start);
    push(j, t, 2, 200);
    j.pop(t);
    j.note_heard();
    int added = 7;
    CHECK(j.rewind(&added) == 0 && added == 0 && j.rewinds == 0);
  }
  {   // a lost frame inside the kept run stays lost (concealed again), the order is kept
    JitterBuffer j;
    push(j, t, 10, 200, frame_flag::Start);
    push(j, t, 11, 200);
    push(j, t, 13, 200);   // 12 lost
    push(j, t, 14, 200);
    push(j, t, 15, 200);
    std::vector<int> out;
    for (int k = 0; k < 4; ++k) {   // 10, 11, conceal(12), 13
      const auto p = j.pop(t + uint64_t(k) * 20000);
      out.push_back(p.out == JitterBuffer::Out::Frame ? int(seq_of_bytes(p.opus)) : -1);
      j.note_unheard();
    }
    CHECK((out == std::vector<int>{10, 11, -1, 13}));
    int added = 0;
    CHECK(j.rewind(&added) == 3 && added == 3);
    out.clear();
    for (int k = 0; k < 5; ++k) {
      const auto p = j.pop(t + uint64_t(k + 4) * 20000);
      out.push_back(p.out == JitterBuffer::Out::Frame ? int(seq_of_bytes(p.opus)) : -1);
      j.note_heard();
    }
    CHECK((out == std::vector<int>{10, 11, -1, 13, 14}));
  }
  {   // add_catchup (the device stopped pulling: the clock held 4 ticks) takes back quiet frames, exactly the ticks held
    JitterBuffer j;
    uint64_t tt = t;
    for (uint32_t s = 1; s <= 2; ++s) push(j, tt, s, 10, s == 1 ? frame_flag::Start : 0);
    j.pop(tt);   // playing
    for (uint32_t s = 3; s <= 6; ++s) push(j, tt, s, 10);   // 4 ticks held: 4 more buffered
    j.add_catchup(4);
    CHECK(j.catchup() == 4);
    uint32_t next = 7;
    for (int k = 0; k < 20; ++k) {
      j.pop(tt);
      tt += 20000;
      push(j, tt - 1000, next, 10);
      ++next;
    }
    CHECK(j.catchups == 4 && j.catchup() == 0 && j.depth() >= 1 && j.slips == 0);
    JitterBuffer idle;
    idle.add_catchup(3);
    CHECK(idle.catchup() == 0);   // nothing playing: nothing to take back
  }
}

void test_picker_cut() {
  // cap 1: A heard; B ~7.5 dB louder for 500 ms takes the place; at that tick A is cut (to fade out) and B needs a reset
  StreamPicker p(1);
  std::array<uint8_t, 8> lv{};
  lv[0] = 120;
  lv[1] = 200;
  const uint8_t both = 0x03;
  CHECK(p.pick(0x01, 0x01, lv) == 0x01);
  CHECK(p.cut() == 0);
  int swap_at = -1;
  for (int k = 0; k < 60 && swap_at < 0; ++k) {
    const uint8_t d = p.pick(both, both, lv);
    if (d == 0x02) {
      swap_at = k;
      CHECK(p.cut() == 0x01 && p.need_reset(1));
    } else {
      CHECK(d == 0x01 && p.cut() == 0);
    }
  }
  CHECK(swap_at >= 0);
  CHECK(p.pick(both, both, lv) == 0x02 && p.cut() == 0);   // only at the tick of the swap
  CHECK(p.pick(0x02, 0x02, lv) == 0x02 && p.cut() == 0);   // A stopped: nothing to cut
}

// a decoder that plays a frame as a constant (its seq / 1000 + 0.25) and conceals with half the last value
struct FakeDec {
  float last = 0;
  int resets = 0, decodes = 0;
  void reset() {
    ++resets;
    last = 0;
  }
  int decode(const uint8_t* d, int n, float* out) {
    ++decodes;
    float v = last * 0.5f;
    if (d && n == 4) v = float(uint32_t(d[0]) | uint32_t(d[1]) << 8) / 1000.0f + 0.25f;
    for (int i = 0; i < kFrameSamples; ++i) out[i] = v;
    last = v;
    return kFrameSamples;
  }
};
float fake_value(uint32_t s) { return float(s & 0xFFFF) / 1000.0f + 0.25f; }

void test_mix_step() {
  auto push = [](JitterBuffer& j, uint64_t at, uint32_t s, uint8_t level, uint8_t flags = 0) {
    const auto b = seq_bytes(s);
    j.push(at, s, flags, level, b.data(), b.size());
  };
  auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };   // (`close_to`, not `near`: windows.h defines `near` as nothing)
  {   // under the cap: every stream mixed as decoded, no fade, no rewind (the engine of 3.5)
    std::array<JitterBuffer, 8> jb;
    StreamPicker pk(7);
    MixStep ms;
    std::array<FakeDec, 8> dec;
    auto get = [&](int s) { return &dec[size_t(s)]; };
    uint64_t t = 1'000'000;
    for (int s : {2, 5}) {
      push(jb[size_t(s)], t, uint32_t(100 * s), 200, frame_flag::Start);
      push(jb[size_t(s)], t, uint32_t(100 * s + 1), 200);
    }
    std::array<float, kFrameSamples> mix{};
    for (int k = 0; k < 2; ++k) {
      mix.fill(0);
      const auto r = ms.run(t, jb, pk, get, 1.0f, mix.data());
      CHECK(r.any && r.mixed == 2 && r.decoded == 0x24 && r.rewinds == 0 && r.resets == 0 && r.fade_outs == 0);
      const float want = fake_value(200 + uint32_t(k)) + fake_value(500 + uint32_t(k));
      CHECK(close_to(mix[0], want) && close_to(mix[480], want) && close_to(mix[959], want));
      CHECK(ms.unheard() == 0);
      t += 20000;
    }
  }
  {   // cap 1, two talkers: B (quiet) talks first and is heard; A starts louder, is skipped and not marked; after the
      // swap A is rewound to its first frame (from a fresh decoder: no fade) and B fades out over one frame
    std::array<JitterBuffer, 8> jb;
    StreamPicker pk(1);
    MixStep ms;
    std::array<FakeDec, 8> dec;
    auto get = [&](int s) { return &dec[size_t(s)]; };
    uint64_t t = 1'000'000;
    const int A = 3, B = 6;
    uint32_t na = 1000, nb = 2000;
    push(jb[B], t, nb++, 100, frame_flag::Start);
    push(jb[B], t, nb++, 100);
    std::array<float, kFrameSamples> mix{};
    bool a_started = false;
    int swap_tick = -1;
    for (int k = 0; k < 80 && swap_tick < 0; ++k) {
      if (k == 10) {
        a_started = true;
        push(jb[A], t, na++, 250, frame_flag::Start);
        push(jb[A], t, na++, 250);
      }
      mix.fill(0);
      const auto r = ms.run(t, jb, pk, get, 1.0f, mix.data());
      CHECK(r.any);
      if (r.decoded & (1u << A)) {
        swap_tick = k;
        CHECK(r.rewinds == 1 && r.rewound >= 20 && r.fade_outs == 1 && r.resets == 0);
        CHECK(close_to(mix[959], fake_value(1000)));   // A from its very first frame
        // B's last frame fades out over this tick: mix[0] = A + B * 959/960
        CHECK(mix[0] > fake_value(1000) + 0.5f * fake_value(2000));
        CHECK(!(ms.unheard() & (1u << A)) && (ms.unheard() & (1u << B)));
      } else {
        CHECK(r.decoded == (1u << B));
        if (a_started && k > 11) CHECK((ms.unheard() >> A) & 1u);   // talking but not heard: no mark
      }
      t += 20000;
      push(jb[B], t - 1000, nb++, 100);
      if (a_started) push(jb[A], t - 1000, na++, 250);
    }
    CHECK(swap_tick >= StreamPicker::kSwapTicks);
    // A plays on in order from its first frame; B (still talking) is not heard and not decoded
    for (int k = 0; k < 10; ++k) {
      mix.fill(0);
      const auto r = ms.run(t, jb, pk, get, 1.0f, mix.data());
      CHECK(r.decoded == (1u << A) && r.fade_outs == 0);
      CHECK(close_to(mix[959], fake_value(1001 + uint32_t(k))));
      t += 20000;
      push(jb[B], t - 1000, nb++, 100);
      push(jb[A], t - 1000, na++, 250);
    }
  }
  {   // a stream that comes back after more than the pre-roll starts mid-spurt: decoder reset, fade in over the frame
    std::array<JitterBuffer, 8> jb;
    StreamPicker pk(1);
    MixStep ms;
    std::array<FakeDec, 8> dec;
    auto get = [&](int s) { return &dec[size_t(s)]; };
    uint64_t t = 1'000'000;
    uint32_t na = 1, nb = 500;
    push(jb[1], t, na++, 250, frame_flag::Start);   // slot 1 loud: heard
    push(jb[1], t, na++, 250);
    push(jb[2], t, nb++, 120, frame_flag::Start);   // slot 2 quieter: waits
    push(jb[2], t, nb++, 120);
    std::array<float, kFrameSamples> mix{};
    for (int k = 0; k < 60; ++k) {   // 1.2 s: slot 2 keeps only its last 500 ms
      mix.fill(0);
      CHECK(ms.run(t, jb, pk, get, 1.0f, mix.data()).decoded == 0x02);
      t += 20000;
      push(jb[1], t - 1000, na++, 250);
      push(jb[2], t - 1000, nb++, 120);
    }
    jb[1] = JitterBuffer();   // slot 1 stops (its buffer idle): slot 2 takes the free place
    mix.fill(0);
    const int resets0 = dec[2].resets;
    const auto r = ms.run(t, jb, pk, get, 1.0f, mix.data());
    CHECK(r.decoded == 0x04 && r.rewinds == 1 && r.resets == 1 && dec[2].resets == resets0 + 1);
    const float v = mix[959];
    CHECK(mix[0] < 0.01f && mix[0] > 0.0f);   // fades in from (almost) nothing
    CHECK(mix[480] > 0.4f * v && mix[480] < 0.6f * v);
    CHECK(std::fabs(mix[959] - fake_value(500 + 60 - JitterBuffer::kPreroll + 1)) < 1e-4f);   // 500 ms back, not further
  }
  {   // a skip (the catch-up after a rewind, as a shrink) blends from the skipped frame into the next over 2.5 ms
    std::array<JitterBuffer, 8> jb;
    StreamPicker pk(1);
    MixStep ms;
    std::array<FakeDec, 8> dec;
    auto get = [&](int s) { return &dec[size_t(s)]; };
    uint64_t t = 1'000'000;
    // slot 0 heard (loud); slot 4 louder still, waits 500 ms, then takes the place; its frames 4010..4014 are quiet
    uint32_t n0 = 1, n4 = 4000;
    push(jb[0], t, n0++, 150, frame_flag::Start);
    push(jb[0], t, n0++, 150);
    std::array<float, kFrameSamples> mix{};
    bool skip_seen = false;
    for (int k = 0; k < 90; ++k) {
      if (k == 2) {
        push(jb[4], t, n4++, 255, frame_flag::Start);
        push(jb[4], t, n4++, 255);
      }
      mix.fill(0);
      const auto r = ms.run(t, jb, pk, get, 1.0f, mix.data());
      const bool four = (r.decoded >> 4) & 1u;
      if (four && !skip_seen && jb[4].catchups > 0) {
        skip_seen = true;
        // this tick: frame k+1 after skipping k (both slot 4's): sample 0 ~ the skipped one, from sample kXfade on the played
        const float played = mix[959];
        const float skipped = played - 0.001f;   // consecutive seqs differ by 1/1000 in the fake decoder
        CHECK(std::fabs(mix[0] - skipped) < 0.0002f);
        CHECK(std::fabs(mix[MixStep::kXfade] - played) < 1e-5f);
      }
      t += 20000;
      push(jb[0], t - 1000, n0++, 150);
      if (k >= 2) {
        push(jb[4], t - 1000, n4, (n4 >= 4010 && n4 < 4015) ? 10 : 255);
        ++n4;
      }
    }
    CHECK(skip_seen);
  }
}

// ───────────────────────────────────────────── e2e ─────────────────────────────────────────────

#if !defined(_WIN32)
struct ServerProcess {
  pid_t pid = 0;
  ServerProcess(const std::vector<std::string>& args, const std::string& log) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    if (posix_spawn(&pid, args[0].c_str(), &fa, nullptr, argv.data(), environ) != 0) pid = 0;
    posix_spawn_file_actions_destroy(&fa);
  }
  ~ServerProcess() {
    if (pid > 0) {
      kill(pid, SIGTERM);
      int st = 0;
      waitpid(pid, &st, 0);
    }
  }
};
#else
// [v3 win] the same on Windows (docs/V3_T2.md section 17): CreateProcessW with stdout and stderr in the log (stdin NUL),
// ended with TerminateProcess (a test server; blt2-server keeps nothing on disk that a hard stop could cut short)
struct ServerProcess {
  PROCESS_INFORMATION pi{};
  bool ok = false;
  static std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? size_t(n) : 1u, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    w.resize(std::wcslen(w.c_str()));
    return w;
  }
  ServerProcess(const std::vector<std::string>& args, const std::string& log) {
    std::wstring cmd;
    for (const auto& a : args) cmd += (cmd.empty() ? L"\"" : L" \"") + wide(a) + L"\"";
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE lf = CreateFileW(wide(log).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = lf;
    si.hStdError = lf;
    ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != 0;
    if (lf != INVALID_HANDLE_VALUE) CloseHandle(lf);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) std::fprintf(stderr, "  ServerProcess: CreateProcessW failed (%lu)\n", static_cast<unsigned long>(GetLastError()));
  }
  ~ServerProcess() {
    if (!ok) return;
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
};
#endif

struct Seat {
  int slot = 0;
  std::string token;
};

bool lobby_room(int port, int n, std::string* room, std::vector<Seat>* seats) {
  auto c = app::make_tcp_lobby_client();
  const std::string addr = "127.0.0.1:" + std::to_string(port);
  app::ClientRequest req;
  req.kind = app::ClientRequest::Kind::CreateRoom;
  req.room_name = "voice";
  req.player_name = "Host";
  auto r = c->request(addr, port, req, 3);
  if (!r.ok || r.response.kind != app::ServerResponse::Kind::JoinedRoom || !r.response.player_token) return false;
  *room = r.response.room.room_id;
  if (!r.response.room.voice_key) return false;   // SEC-3: the voice key, never the token, keys B2V/2
  seats->push_back(Seat{r.response.assigned_slot, *r.response.room.voice_key});
  for (int i = 1; i < n; ++i) {
    app::ClientRequest j;
    j.kind = app::ClientRequest::Kind::JoinRoom;
    j.room_id = *room;
    j.player_name = "P" + std::to_string(i);
    auto jr = c->request(addr, port, j, 3);
    if (!jr.ok || jr.response.kind != app::ServerResponse::Kind::JoinedRoom || !jr.response.player_token) return false;
    if (!jr.response.room.voice_key) return false;
    seats->push_back(Seat{jr.response.assigned_slot, *jr.response.room.voice_key});
  }
  return true;
}

// A paced "audio device": mix_into every 10 ms (480 frames at 48 kHz), output discarded.
struct FakeDevice {
  Engine* e;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> voiced{0};
  std::thread t;
  explicit FakeDevice(Engine* eng) : e(eng) {
    t = std::thread([this] {
      std::vector<int16_t> buf(480 * 2);
      auto next = std::chrono::steady_clock::now();
      while (!stop.load()) {
        next += std::chrono::milliseconds(10);
        std::this_thread::sleep_until(next);
        std::fill(buf.begin(), buf.end(), int16_t(0));
        if (e->mix_into(buf.data(), 480, 48000, true)) voiced.fetch_add(1);
      }
    });
  }
  ~FakeDevice() {
    stop.store(true);
    t.join();
  }
};

// [v3-voice2] the heartbeat gate's stand-in for a host's UI (voice/ui_heartbeat.h): a thread that reports a finished
// frame every `period_ms` (with the "Mikrofon açık" mark or without), as the desktop / Switch loop does after each
// present. An engine nobody reports frames to sends nothing: every test that drives a sending engine without a UI
// supplies its heartbeat explicitly with one of these. max_gap_us: the longest time between two of its reports (a
// scheduler that held it back beyond the window explains a dropped frame; the tests check for that).
struct UiPump {
  Engine* e;
  std::atomic<bool> stop{false}, mark{false};
  std::atomic<int> period_ms{16};
  std::atomic<uint64_t> max_gap_us{0};
  std::thread t;
  UiPump(Engine* eng, bool with_mark, int period = 16) : e(eng) {
    mark.store(with_mark);
    period_ms.store(period);
    t = std::thread([this] {
      uint64_t last = 0;
      while (!stop.load()) {
        const uint64_t now = Engine::now_us();
        if (last != 0 && now - last > max_gap_us.load()) max_gap_us.store(now - last);
        last = now;
        e->ui_frame_drawn(mark.load(), now);
        std::this_thread::sleep_for(std::chrono::milliseconds(period_ms.load()));
      }
    });
  }
  ~UiPump() {
    stop.store(true);
    t.join();
  }
};

// [v3-voice2] a device next to loud speakers: every 10 ms it plays a block of `far_mix` (looped, the game's sound) with the
// received voices mixed in, hands the buffer to the echo canceller (tap_reference) and feeds the microphone with the
// room's echo of what played (`h`, 48 kHz) plus faint noise. The engine has no test source: this is its microphone.
struct EchoDevice {
  Engine* e;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> late{0};   // [v3.1 VOICE-E2E-LOAD] blocks that started > 5 ms after their deadline (a loaded machine)
  std::thread t;
  // (`far_mix`, not `far`: windows.h defines `far` as nothing)
  EchoDevice(Engine* eng, std::vector<float> far_mix, std::vector<float> h) : e(eng) {
    t = std::thread([this, far_mix = std::move(far_mix), h = std::move(h)] {
      const size_t H = h.size();
      std::vector<float> hist(H + 480, 0.0f);
      std::vector<int16_t> st(960), cap(480);
      std::mt19937 rng(3);
      std::normal_distribution<float> nz(0.0f, 30.0f);   // about -60 dBFS
      size_t pos = 0;
      auto next = std::chrono::steady_clock::now();
      while (!stop.load()) {
        next += std::chrono::milliseconds(10);
        std::this_thread::sleep_until(next);
        if (std::chrono::steady_clock::now() - next > std::chrono::milliseconds(5)) late.fetch_add(1);
        for (size_t i = 0; i < 480; ++i) {
          const int16_t v = int16_t(std::lround(std::clamp(far_mix[(pos + i) % far_mix.size()], -1.0f, 1.0f) * 32767.0f));
          st[2 * i] = st[2 * i + 1] = v;
        }
        e->mix_into(st.data(), 480, 48000, true);
        e->tap_reference(st.data(), 480, 48000, 1);
        std::memmove(hist.data(), hist.data() + 480, H * sizeof(float));
        for (size_t i = 0; i < 480; ++i) hist[H + i] = float(st[2 * i]);
        for (size_t i = 0; i < 480; ++i) {
          float acc = 0;
          for (size_t j = 0; j < H; ++j) {
            if (h[j] != 0.0f) acc += h[j] * hist[H + i - j];
          }
          cap[i] = int16_t(std::lround(std::clamp(acc + nz(rng), -32768.0f, 32767.0f)));
        }
        e->push_capture(cap.data(), cap.size());
        pos += 480;
      }
    });
  }
  ~EchoDevice() {
    stop.store(true);
    t.join();
  }
};

// a number field of a flat JSON object text
long long jnum(const std::string& j, const std::string& key) {
  const size_t p = j.find("\"" + key + "\":");
  if (p == std::string::npos) return -1;
  return std::atoll(j.c_str() + p + key.size() + 3);
}
std::vector<uint64_t> jarr(const std::string& j, const std::string& key) {
  std::vector<uint64_t> v;
  size_t p = j.find("\"" + key + "\":[");
  if (p == std::string::npos) return v;
  p += key.size() + 4;
  while (p < j.size() && j[p] != ']') {
    v.push_back(std::strtoull(j.c_str() + p, nullptr, 10));
    p = j.find_first_of(",]", p);
    if (p != std::string::npos && j[p] == ',') ++p;
  }
  return v;
}

// latency of each sender burst to the first receiver onset within 600 ms after it
std::vector<double> latencies(const std::vector<uint64_t>& bursts, const std::vector<uint64_t>& onsets) {
  std::vector<double> ms;
  for (uint64_t b : bursts) {
    for (uint64_t o : onsets) {
      if (o >= b && o - b < 600000) {
        ms.push_back(double(o - b) / 1000.0);
        break;
      }
    }
  }
  return ms;
}

double pct(std::vector<double> v, double q) {
  if (v.empty()) return -1;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, size_t(q * double(v.size() - 1) + 0.5))];
}

bool wait_until(const std::function<bool()>& f, int ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < end) {
    if (f()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return f();
}

// [v3-voice2] the heartbeat gate in a real engine (no server: the loopback "sends" to itself and counts it; an injected
// 440 Hz tone, the plain speech gate). Real time, but no timing claim: the checks are counts around waits several times
// the window, and the "no frame lost" check holds only when the pump itself was never held back near the window.
void test_engine_heartbeat() {
  using namespace std::chrono_literals;
  EngineOptions o;
  o.test_source = "tone:440";
  o.loopback = true;
  Engine e(o);
  EngineConfig c;
  c.always_on = true;
  c.aec = c.ns = c.agc = false;   // the plain gate (-45 dBFS): the tone passes every frame
  e.set_config(c);
  auto num = [&](const char* k) { return jnum(e.debug_json(), k); };
  // 1. no UI drew a frame: "Hep açık" hears the tone on every frame, nothing goes out
  std::this_thread::sleep_for(700ms);
  CHECK(num("frames_sent") == 0);
  CHECK(num("gate_dropped") >= 15);
  // 2. frames without the "Mikrofon açık" mark: still nothing in "Hep açık"
  {
    UiPump p(&e, false);
    std::this_thread::sleep_for(500ms);
  }
  CHECK(num("frames_sent") == 0);
  // 3. frames with the mark: it sends
  long long s0;
  {
    UiPump p(&e, true);
    std::this_thread::sleep_for(700ms);
    s0 = num("frames_sent");
    CHECK(s0 >= 15);
  }
  // 4. the frames stop (a blocked loop): the sending stops within the window and stays stopped
  std::this_thread::sleep_for(600ms);
  const long long s1 = num("frames_sent");
  std::this_thread::sleep_for(800ms);
  const long long s2 = num("frames_sent");
  CHECK(s2 == s1);
  CHECK(s1 - s0 <= 20);   // at most the window's worth (~13 frames) after the last report, plus the read's slack
  // 5. a heartbeat stamped 10 s ahead buys no time: stale again after the window
  e.ui_frame_drawn(true, Engine::now_us() + 10'000'000);
  std::this_thread::sleep_for(600ms);
  const long long s3 = num("frames_sent");
  std::this_thread::sleep_for(800ms);
  CHECK(num("frames_sent") == s3);
  CHECK(s3 - s2 <= 20);
  // 6. push-to-talk: any drawn frame is enough, none (stale) sends nothing
  c.always_on = false;
  e.set_config(c);
  e.set_ptt(true);
  std::this_thread::sleep_for(400ms);
  const long long s4 = num("frames_sent");
  CHECK(s4 == s3);
  {
    UiPump p(&e, false);
    std::this_thread::sleep_for(600ms);
    CHECK(num("frames_sent") >= s4 + 15);
  }
  std::this_thread::sleep_for(600ms);
  const long long s5 = num("frames_sent");
  std::this_thread::sleep_for(600ms);
  CHECK(num("frames_sent") == s5);
  e.set_ptt(false);
  // 7. normal play: frames drawn at 60 Hz and at 20 Hz, "Hep açık" with the mark: every captured frame goes out
  c.always_on = true;
  e.set_config(c);
  for (int period : {16, 50}) {
    UiPump p(&e, true, period);
    std::this_thread::sleep_for(300ms);
    p.max_gap_us.store(0);
    const long long d0 = num("gate_dropped"), f0 = num("frames_sent"), c0 = num("capture_frames");
    std::this_thread::sleep_for(1500ms);
    const long long d1 = num("gate_dropped"), f1 = num("frames_sent"), c1 = num("capture_frames");
    const uint64_t gap = p.max_gap_us.load();
    std::fprintf(stderr, "  engine heartbeat %d ms frames: sent %lld of %lld captured, gate dropped %lld (pump's longest gap %.0f ms)\n",
                 period, f1 - f0, c1 - c0, d1 - d0, double(gap) / 1000.0);
    CHECK(c1 - c0 >= 40);
    if (gap < 200'000) {
      CHECK(d1 - d0 == 0);
      CHECK(f1 - f0 >= c1 - c0 - 2);
    } else {
      std::fprintf(stderr, "  (the pump was held back %.0f ms by the scheduler: the no-loss check is skipped)\n", double(gap) / 1000.0);
    }
  }
}

int run_seven(const std::string& server_bin, const std::string& out_dir);   // [v3.1 VOICE8] below

int run_e2e(const std::string& server_bin, const std::string& out_dir) {
  if (!std::filesystem::exists(server_bin)) {
    std::fprintf(stderr, "e2e: blt2-server not found at %s (BLT2_SERVER_BIN): SKIP\n", server_bin.c_str());
    return 77;
  }
  // [v3-voice2] BLT2_VOICE_E2E_PORT moves the room off 26797 (a run beside other jobs on the same machine)
  const char* port_env = std::getenv("BLT2_VOICE_E2E_PORT");
  const int port = port_env && std::atoi(port_env) > 0 && std::atoi(port_env) < 65536 ? std::atoi(port_env) : 26797;
  ServerProcess server({server_bin, "--mode", "lan", "--bind", "127.0.0.1", "--port", std::to_string(port), "--voice-stats-json",
                        out_dir + "/voice_e2e_server_stats.json", "--stats-interval", "1"},
                       out_dir + "/voice_e2e_server.log");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  std::string room;
  std::vector<Seat> seats;
  CHECK(lobby_room(port, 5, &room, &seats));   // [v3-voice2] the fifth seat: the "Hep açık" echo check (step 3b)
  if (seats.size() != 5) return 1;
  const std::string srv_addr = "127.0.0.1:" + std::to_string(port);
  auto make = [&](const char* src) {
    EngineOptions o;
    o.test_source = src;
    return std::make_unique<Engine>(o);
  };
  // A talks (tone bursts), B, C, D listen; D has voice off
  std::vector<std::unique_ptr<Engine>> e;
  e.push_back(make("bursts:880:200:1000"));
  e.push_back(make("silence"));
  e.push_back(make("silence"));
  e.push_back(make("silence"));
  std::vector<std::unique_ptr<FakeDevice>> dev;
  for (int i = 0; i < 4; ++i) {
    EngineConfig c;
    c.enabled = i != 3;
    e[size_t(i)]->set_config(c);
    e[size_t(i)]->set_room(RoomLink{srv_addr, room, seats[size_t(i)].slot, seats[size_t(i)].token});
    dev.push_back(std::make_unique<FakeDevice>(e[size_t(i)].get()));
  }
  CHECK(wait_until([&] { return e[0]->status().state == LinkState::Live && e[1]->status().state == LinkState::Live &&
                                e[2]->status().state == LinkState::Live; },
                   5000));
  CHECK(e[3]->status().state == LinkState::Off);
  // [v3-voice2] the heartbeat gate: A's UI draws frames (push-to-talk needs a drawn frame, not the mark)
  auto ui_a = std::make_unique<UiPump>(e[0].get(), false);
  // 1. push-to-talk released: nothing is sent
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  CHECK(jnum(e[0]->debug_json(), "frames_sent") == 0);
  // 2. push-to-talk held for 8 s: B and C hear every burst
  e[0]->set_ptt(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(8200));
  e[0]->set_ptt(false);
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  const std::string ja = e[0]->debug_json(), jb = e[1]->debug_json(), jc = e[2]->debug_json(), jd = e[3]->debug_json();
  const long long sent = jnum(ja, "frames_sent");
  CHECK(sent > 350 && sent < 450);
  CHECK(jnum(jb, "frames_played") > 300);
  CHECK(jnum(jc, "frames_played") > 300);
  CHECK(jnum(jd, "bytes_sent") == 0 && jnum(jd, "bytes_recv") == 0);   // voice off: zero voice traffic
  {
    auto brief = [](const std::string& j) { return j.substr(0, j.find(",\"net_latency\"")); };
    std::fprintf(stderr, "  A: %s\n  B: %s\n", brief(ja).c_str(), brief(jb).c_str());
  }
  std::vector<uint64_t> bursts = jarr(ja, "bursts");
  std::vector<uint64_t> onsets_b = jarr(jb, "onsets");
  const auto lat = latencies(bursts, onsets_b);
  std::fprintf(stderr, "  e2e: A sent %lld frames; B played %lld, C %lld; bursts %zu, B onsets %zu matched %zu: latency p50 %.1f ms p95 %.1f ms\n",
               sent, jnum(jb, "frames_played"), jnum(jc, "frames_played"), bursts.size(), onsets_b.size(), lat.size(),
               pct(lat, 0.5), pct(lat, 0.95));
  CHECK(lat.size() >= 6);
  // under ctest the run is a correctness job (taskpolicy utility + nice: efficiency cores, coalesced timers), so the
  // latency is only bounded loosely; BLT2_VOICE_E2E_STRICT=1 (the timing run under cpu.lock) asks for p95 < 250 ms
  const char* strict = std::getenv("BLT2_VOICE_E2E_STRICT");
  CHECK(pct(lat, 0.95) > 0 && pct(lat, 0.95) < (strict && *strict == '1' ? 250.0 : 600.0));
  // 3. C mutes A: C plays nothing more, B still does
  {
    EngineConfig c;
    c.muted = uint8_t(1u << seats[0].slot);
    e[2]->set_config(c);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const long long b0 = jnum(e[1]->debug_json(), "frames_played"), c0 = jnum(e[2]->debug_json(), "frames_played");
  e[0]->set_ptt(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(2000));
  e[0]->set_ptt(false);
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  const long long b1 = jnum(e[1]->debug_json(), "frames_played"), c1 = jnum(e[2]->debug_json(), "frames_played");
  std::fprintf(stderr, "  e2e mute: B played +%lld, C (muted A) +%lld\n", b1 - b0, c1 - c0);
  CHECK(b1 - b0 > 80);
  CHECK(c1 - c0 == 0);
  // 3b. [v3-voice2] ruling 72: "Hep açık" next to loud speakers. The game's sound (a talker at -18 dBFS) comes back into
  //     the microphone 40 ms later, 6 dB down, with a 25 ms tail. With the echo canceller (default settings: AEC, noise
  //     suppression, AGC on) the echo must not open the speech gate; with it off it does.
  {
    EngineOptions o;
    auto ea = std::make_unique<Engine>(o);
    EngineConfig ca;
    ca.always_on = true;
    ea->set_config(ca);
    ea->set_room(RoomLink{srv_addr, room, seats[4].slot, seats[4].token});
    CHECK(wait_until([&] { return ea->status().state == LinkState::Live; }, 5000));
    std::vector<float> h(1920 + 1200, 0.0f);
    {
      std::mt19937 rng(11);
      std::normal_distribution<float> g(0.0f, 1.0f);
      double e2 = 0;
      for (size_t k = 0; k < 1200; ++k) {
        h[1920 + k] = (k == 0 ? 3.0f : g(rng)) * float(std::exp(-double(k) / 180.0));
        e2 += double(h[1920 + k]) * h[1920 + k];
      }
      for (float& v : h) v = float(v * 0.5 / std::sqrt(e2));   // -6 dB
    }
    UiPump ui_e(ea.get(), true);   // [v3-voice2] the heartbeat gate: its UI shows the "Mikrofon açık" mark
    EchoDevice dv(ea.get(), testsynth::talker(10.0, 125, 7, -18.0), h);
    std::this_thread::sleep_for(std::chrono::milliseconds(4000));   // the canceller converges
    // [v3.1 VOICE-E2E-LOAD] the AEC-on window (6 s = 300 frames): with a quiet machine at most 45 frames go out (a few
    // residual peaks, each + 300 ms hang-over); the old gate (the AGC's gain over the gate) sent 274. On a loaded machine
    // the 10 ms device blocks come late or the echo reference realigns (a drop / back / restart moves the echo path, the
    // canceller converges again), and the count rose to 47-86 in loaded runs. So: a window over 45 that was disturbed
    // (late device blocks or realignments in it) is measured again, up to 3 windows; a quiet window over 45 fails at once,
    // as does BLT2_VOICE_E2E_STRICT=1 (the timing run under cpu.lock); 3 disturbed windows need the best one <= 135 (45 % of
    // the window: still far below the old bug's 91 %).
    auto realigns = [](const std::string& j) {
      return jnum(j, "ref_drops") + jnum(j, "ref_backs") + jnum(j, "ref_restarts") + jnum(j, "ref_stalls") +
             jnum(j, "ref_busy") + jnum(j, "ref_overflow");
    };
    const bool strict_echo = strict && *strict == '1';
    long long s0 = 0, s1 = 0, best = -1;
    std::string j1;
    bool decided = false;
    for (int w = 1; w <= 3 && !decided; ++w) {
      const std::string j0 = ea->debug_json();
      s0 = jnum(j0, "frames_sent");
      const uint64_t late0 = dv.late.load();
      std::this_thread::sleep_for(std::chrono::milliseconds(6000));
      j1 = ea->debug_json();
      s1 = jnum(j1, "frames_sent");
      const uint64_t late = dv.late.load() - late0;
      const long long moved = realigns(j1) - realigns(j0);
      const bool quiet = late == 0 && moved == 0;
      best = best < 0 ? s1 - s0 : std::min(best, s1 - s0);
      std::fprintf(stderr, "  e2e echo window %d: AEC on %lld of 300 frames sent; %llu late device blocks, %lld realignments (%s)\n",
                   w, s1 - s0, (unsigned long long)late, moved, quiet ? "quiet" : "loaded");
      if (s1 - s0 <= 45 || quiet || strict_echo) {
        CHECK(s1 - s0 <= 45);   // a quiet (or strict) window decides; before the gate fix 274
        decided = true;
      }
    }
    if (!decided) {
      std::fprintf(stderr, "  e2e echo: 3 loaded windows over 45; the best one (%lld) against the load bound 135\n", best);
      CHECK(best <= 135);
    }
    const size_t ep = j1.find("\"erle_db\":");
    const double erle = ep == std::string::npos ? -1 : std::atof(j1.c_str() + ep + 10);
    ca.aec = false;
    ea->set_config(ca);
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    const long long s2 = jnum(ea->debug_json(), "frames_sent");
    std::this_thread::sleep_for(std::chrono::milliseconds(4000));
    const long long s3 = jnum(ea->debug_json(), "frames_sent");
    std::fprintf(stderr, "  e2e echo (Hep açık, speakers): AEC on %lld of 300 frames sent (ERLE %.1f dB), AEC off %lld of 200\n", s1 - s0,
                 erle, s3 - s2);
    const size_t dp = j1.find("\"dsp\":");
    std::fprintf(stderr, "  e2e echo dsp: %s\n", dp == std::string::npos ? "?" : j1.substr(dp, j1.find('}', dp) - dp + 1).c_str());
    CHECK(s3 - s2 >= 100);
    ea->set_room(std::nullopt);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  // 4. leaving: the engines say BYE
  for (auto& x : e) x->set_room(std::nullopt);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  ui_a.reset();   // before its engine goes
  dev.clear();
  e.clear();
  // the server's own view
  std::ifstream sf(out_dir + "/voice_e2e_server_stats.json");
  std::stringstream ss;
  ss << sf.rdbuf();
  std::fprintf(stderr, "  server voice stats: frames_in %lld frames_fwd %lld sessions_created %lld\n", jnum(ss.str(), "frames_in"),
               jnum(ss.str(), "frames_fwd"), jnum(ss.str(), "sessions_created"));
  // 5. [v3.1 VOICE8] seven talkers in a room of 8 (decode caps 7 and 4), on servers of their own
  if (!std::getenv("BLT2_VOICE_E2E_NO_SEVEN")) run_seven(server_bin, out_dir);
  return g_fail ? 1 : 0;
}

// ───────────────────────────────────────────── [v3-switch-voice] switch_e2e ─────────────────────────────────────────────
namespace sw = blt2::switch_host;

// audin:u in real time: while started, one 20 ms buffer (48 kHz stereo int16, a looped synthetic talker) into the oldest
// appended slot every 20 ms; the owner's wait() sleeps until then (or a wish)
struct RtAudin final : sw::voice_cap::AudinApi {
  std::mutex mu;
  std::condition_variable cv;
  bool woken = false;
  std::vector<std::string> names{"BuiltInHeadset"};
  bool mgr = false, dev = false, started = false;
  std::deque<int> appended, rel;
  std::array<size_t, sw::voice_cap::kSlots> bytes{};
  std::array<std::array<uint8_t, sw::voice_cap::kSlotBytes>, sw::voice_cap::kSlots> mem{};
  std::vector<float> talk = voice::testsynth::talker(8.0, 120.0, 7, -26.0);
  size_t pos = 0;
  uint64_t next_us = 0;
  std::atomic<uint64_t> produced{0}, opens{0};
  uint32_t mgr_open() override {
    mgr = true;
    return 0;
  }
  void mgr_close() override { mgr = false; }
  uint32_t list(bool filtered, std::vector<std::string>* out) override {
    std::lock_guard<std::mutex> g(mu);
    *out = filtered ? std::vector<std::string>{} : names;
    return 0;
  }
  uint32_t open(const std::string& name, uint32_t, uint32_t, sw::voice_cap::DevInfo* out) override {
    std::lock_guard<std::mutex> g(mu);
    if (std::find(names.begin(), names.end(), name) == names.end()) return 0x2A0;
    dev = true;
    ++opens;
    out->name = "DeviceIn";
    out->rate = 48000;
    out->channels = 2;
    out->pcm_format = 2;
    return 0;
  }
  uint32_t start() override {
    std::lock_guard<std::mutex> g(mu);
    started = dev;
    next_us = Engine::now_us() + 20000;
    return 0;
  }
  uint32_t stop() override {
    std::lock_guard<std::mutex> g(mu);
    started = false;
    return 0;
  }
  uint32_t append(int s, size_t b) override {
    std::lock_guard<std::mutex> g(mu);
    if (!dev) return 2;
    bytes[size_t(s)] = b;
    appended.push_back(s);
    return 0;
  }
  uint32_t released(int* slots, size_t* by, int max, int* n) override {
    std::lock_guard<std::mutex> g(mu);
    *n = 0;
    while (!rel.empty() && *n < max) {
      slots[*n] = rel.front();
      by[*n] = bytes[size_t(rel.front())];
      rel.pop_front();
      ++*n;
    }
    return 0;
  }
  void close() override {
    std::lock_guard<std::mutex> g(mu);
    dev = started = false;
    appended.clear();
    rel.clear();
  }
  const uint8_t* slot_data(int s) const override { return mem[size_t(s)].data(); }
  void wait(uint64_t timeout_us) override {
    std::unique_lock<std::mutex> lk(mu);
    const uint64_t now = Engine::now_us();
    uint64_t until = now + timeout_us;
    if (started) until = std::min(until, next_us);
    if (until > now) cv.wait_for(lk, std::chrono::microseconds(until - now), [&] { return woken; });
    woken = false;
    const uint64_t t = Engine::now_us();
    while (started && t >= next_us) {   // the service writes the next 20 ms into the oldest slot it holds
      next_us += 20000;
      if (appended.empty()) continue;   // nowhere to write: lost (an overrun)
      const int s = appended.front();
      appended.pop_front();
      auto* p = reinterpret_cast<int16_t*>(mem[size_t(s)].data());
      for (size_t i = 0; i < bytes[size_t(s)] / 4; ++i) {
        const int16_t v = int16_t(std::lround(std::clamp(talk[pos], -1.0f, 1.0f) * 32767.0f));
        pos = (pos + 1) % talk.size();
        p[2 * i] = p[2 * i + 1] = v;
      }
      rel.push_back(s);
      ++produced;
    }
  }
  void wake() override {
    std::lock_guard<std::mutex> g(mu);
    woken = true;
    cv.notify_all();
  }
  uint64_t now_us() const override { return Engine::now_us(); }
};

// audout in real time: every 20 ms the oldest appended buffer has played and is released; what it held is measured
struct RtAudout final : sw::voice_out::AudoutApi {
  std::mutex mu;
  std::condition_variable cv;
  bool woken = false, inited = false;
  std::deque<int> queued;
  std::array<std::array<int16_t, sw::voice_out::kSlotBytes / 2>, sw::voice_out::kSlots> mem{};
  uint64_t next_us = 0;
  std::atomic<uint64_t> played{0}, voiced{0}, opens{0};
  uint32_t init(uint32_t* r, uint32_t* c) override {
    inited = true;
    ++opens;
    *r = 48000;
    *c = 2;
    return 0;
  }
  uint32_t start() override {
    next_us = Engine::now_us() + 20000;
    return 0;
  }
  uint32_t append(int s, size_t) override {
    std::lock_guard<std::mutex> g(mu);
    queued.push_back(s);
    return 0;
  }
  uint32_t wait_released(int* slots, int max, int* n, uint64_t timeout_us) override {
    *n = 0;
    const uint64_t now = Engine::now_us();
    const uint64_t until = std::min(now + timeout_us, next_us);
    if (until > now) std::this_thread::sleep_for(std::chrono::microseconds(until - now));
    std::lock_guard<std::mutex> g(mu);
    while (Engine::now_us() >= next_us && !queued.empty() && *n < max) {
      next_us += 20000;
      const int s = queued.front();
      queued.pop_front();
      int peak = 0;
      for (int16_t v : mem[size_t(s)]) peak = std::max(peak, std::abs(int(v)));
      ++played;
      if (peak > 300) ++voiced;
      slots[(*n)++] = s;
    }
    return 0;
  }
  uint32_t stop() override { return 0; }
  void exit() override {
    std::lock_guard<std::mutex> g(mu);
    inited = false;
    queued.clear();
  }
  int16_t* slot_mem(int s) override { return mem[size_t(s)].data(); }
  void wait_wish(uint64_t timeout_us) override {
    std::unique_lock<std::mutex> lk(mu);
    cv.wait_for(lk, std::chrono::microseconds(timeout_us), [&] { return woken; });
    woken = false;
  }
  void wake() override {
    std::lock_guard<std::mutex> g(mu);
    woken = true;
    cv.notify_all();
  }
  uint64_t now_us() const override { return Engine::now_us(); }
};


// ───────────────────────────────────────────── [v3.1 VOICE8] seven talkers ─────────────────────────────────────────────

// the {"n":..} of by_n["k"] in an engine's debug_json ("decode":{..."by_n":{"1":{"n":..},...}}); 0 when absent
long long by_n(const std::string& j, int k) {
  const size_t a = j.find("\"by_n\":{");
  if (a == std::string::npos) return 0;
  const size_t b = j.find("},\"played_by_slot\"", a);
  const std::string o = j.substr(a, b == std::string::npos ? std::string::npos : b - a);
  const std::string key = "\"" + std::to_string(k) + "\":{\"n\":";
  const size_t p = o.find(key);
  return p == std::string::npos ? 0 : std::atoll(o.c_str() + p + key.size());
}

// [v3.1 RV-VOICE8-C] a port this machine can bind right now for TCP and UDP (the server's lobby and relay), picked at
// random in 43000-47999 (clear of the fixed test ports 2679x and of the gate ports u3_gates.py picks in 30000-41999);
// 0 if none was found
int free_port() {
  app::net::init();
  std::mt19937 rng(std::random_device{}() ^ uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()));
  for (int k = 0; k < 200; ++k) {
    const uint16_t p = uint16_t(43000 + rng() % 5000);
    std::string err;
    if (app::net::tcp_port_free(p, &err) && app::net::udp_port_free(p, &err)) return p;
  }
  return 0;
}

// One room of 8 on a server with --voice-talkers 7: the host seat is a real engine that listens (decode cap `cap`), the
// other 7 are bots (bots.h, the `voice_tests bots` code path: they find the room in the lobby and join it). Returns the
// listener's cost line. [v3.1 VOICE8-6 / RV-VOICE8-A] The checks that a loaded machine can miss (the room and the bots
// coming up in time, how much of each talker was heard, how often the cap was full, the swaps) are SOFT: they count into
// *soft and only into g_fail on the `last` attempt (run_seven retries on a fresh server); the invariants (never more than
// the cap decoded, nobody hears himself, no stream skipped under cap 7, 8 seats reported) always count.
std::string seven_room(const std::string& server_bin, const std::string& out_dir, int port, int cap, int attempt, bool last,
                       int* soft) {
  auto soft_check = [&](bool ok, const char* what, int line) {
    if (ok) return;
    ++*soft;
    std::fprintf(stderr, "%s:%d: seven cap %d attempt %d: load-sensitive check (%s) missed%s\n", __FILE__, line, cap, attempt, what,
                 last ? "" : " (retried)");
    if (last) ++g_fail;
  };
#define SOFT(c) soft_check((c), #c, __LINE__)
  const std::string tag = "voice_seven_cap" + std::to_string(cap) + (attempt > 1 ? "_try" + std::to_string(attempt) : "");
  ServerProcess server({server_bin, "--mode", "lan", "--bind", "127.0.0.1", "--port", std::to_string(port), "--voice-talkers", "7",
                        "--voice-stats-json", out_dir + "/" + tag + "_stats.json", "--stats-interval", "1"},
                       out_dir + "/" + tag + "_server.log");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  std::string room;
  std::vector<Seat> seats;
  SOFT(lobby_room(port, 1, &room, &seats));
  if (seats.size() != 1) return "";
  const std::string srv = "127.0.0.1:" + std::to_string(port);
  EngineOptions o;
  o.test_source = "silence";   // never the real microphone; the listener never transmits (push-to-talk up)
  o.max_decode = cap;
  auto listener = std::make_unique<Engine>(o);
  listener->set_config(EngineConfig{});
  listener->set_room(RoomLink{srv, room, seats[0].slot, seats[0].token});
  auto dev = std::make_unique<FakeDevice>(listener.get());
  SOFT(wait_until([&] { return listener->status().state == LinkState::Live; }, 5000));
  bots::BotsConfig bc;
  bc.server = srv;
  bc.room = room;
  bc.n = 7;
  bc.wait_s = 5;
  bc.log = false;
  const double loud_start = 1.5;
  if (cap >= 7) {
    bc.level_db = {-20, -21, -22, -23, -24, -25, -26};
  } else {   // 3 quiet bots talk first; 1.5 s later 4 bots 22 dB louder start: they must take the places
    bc.level_db = {-18, -18, -18, -18, -40, -40, -40};
    bc.start_s = {loud_start, loud_start, loud_start, loud_start, 0, 0, 0};
  }
  bots::Bots b(bc);
  std::string err;
  const bool joined = b.join(&err);
  SOFT(joined);
  if (!joined) {
    std::fprintf(stderr, "  seven cap %d: bots: %s\n", cap, err.c_str());
    return "";
  }
  SOFT(b.count() == 7);
  SOFT(b.start(&err));
  SOFT(wait_until([&] { return b.live() == 7; }, 5000));
  const int secs = 14;
  // [3.6 J-SESLI] (VOICE8-3) the speaking marks show who is heard: sampled every 250 ms once the places settled (4 s)
  int marks_max = 0, marks_samples = 0;
  for (int k = 0; k < secs * 4; ++k) {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (k < 16) continue;
    const uint8_t sp = listener->status().speaking;
    int c = 0;
    for (int b2 = 0; b2 < 8; ++b2) c += (sp >> b2) & 1;
    marks_max = std::max(marks_max, c);
    ++marks_samples;
  }
  const std::string j = listener->debug_json();
  const std::string cost = listener->cost_line();
  const std::vector<uint64_t> played = jarr(j, "played_by_slot");
  std::vector<uint64_t> sent(b.count());
  for (size_t i = 0; i < b.count(); ++i) sent[i] = b.sent(i);
  b.stop();
  listener->set_room(std::nullopt);
  dev.reset();
  CHECK(played.size() == 8);
  if (played.size() != 8) return cost;
  std::string per;
  for (size_t i = 0; i < b.count(); ++i) {
    const int s = b.slot(i);
    const double frac = sent[i] ? double(played[size_t(s)]) / double(sent[i]) : 0.0;
    char t[64];
    std::snprintf(t, sizeof t, " %d:%llu/%llu", s, (unsigned long long)played[size_t(s)], (unsigned long long)sent[i]);
    per += t;
    if (cap >= 7) {
      SOFT(frac >= 0.85);   // every one of the 7 talkers is heard
    } else if (i < 4) {
      SOFT(frac >= 0.70);   // the loud ones took the places (500 ms each after their level rose)
    } else {
      SOFT(frac <= 0.45);   // the quiet ones were heard before that, then waited
    }
  }
  CHECK(played[size_t(seats[0].slot)] == 0);   // nobody hears himself
  for (int k = cap + 1; k <= 8; ++k) CHECK(by_n(j, k) == 0);   // never more than the cap decoded in one frame
  SOFT(by_n(j, cap) > (cap >= 7 ? 400 : 300));                     // ... and the cap reached most of the time
  if (cap < 7) SOFT(jnum(j, "skipped") > 0 && jnum(j, "swaps") >= 3);
  else CHECK(jnum(j, "skipped") == 0);
  // [3.6 J-SESLI] never more marks than streams heard; under cap 7 all 7 talkers are marked. Every swap rewinds the new
  // talker to its kept frames (VOICE8-4: from its first word when it waited <= 500 ms) and fades the old one out; under
  // cap 7 nothing is rewound or faded
  CHECK(marks_samples > 0 && marks_max <= cap);
  if (cap >= 7) {
    SOFT(marks_max == 7);
    CHECK(jnum(j, "rewinds") == 0 && jnum(j, "fade_outs") == 0);
  } else {
    SOFT(jnum(j, "rewinds") >= 3 && jnum(j, "rewound") >= 3 * 20);
    SOFT(jnum(j, "fade_outs") >= 3);
  }
  std::fprintf(stderr, "  seven cap %d (port %d, attempt %d): played/sent per seat%s; marks max %d; rewinds %lld (%lld ticks), "
               "fade-outs %lld, catch-up %lld; %s\n", cap, port, attempt, per.c_str(), marks_max, jnum(j, "rewinds"),
               jnum(j, "rewound"), jnum(j, "fade_outs"), jnum(j, "catchups"), cost.c_str());
  return cost;
#undef SOFT
}

int run_seven(const std::string& server_bin, const std::string& out_dir) {
  if (!std::filesystem::exists(server_bin)) {
    std::fprintf(stderr, "seven: blt2-server not found at %s (BLT2_SERVER_BIN): SKIP\n", server_bin.c_str());
    return 77;
  }
  const int f0 = g_fail;
  // [v3.1 RV-VOICE8-C] a free port per room (it was 26798, which voice_tests switch_e2e also uses);
  // BLT2_VOICE_SEVEN_PORT still fixes it (every attempt then uses that port)
  const char* port_env = std::getenv("BLT2_VOICE_SEVEN_PORT");
  const int fixed = port_env && std::atoi(port_env) > 0 && std::atoi(port_env) < 65536 ? std::atoi(port_env) : 0;
  for (int cap : {7, 4}) {   // the desktop: every other seat decoded; the Switch's voice4: the 4 loudest
    for (int attempt = 1; attempt <= 3; ++attempt) {
      const int port = fixed ? fixed : free_port();
      if (port == 0) {
        std::fprintf(stderr, "seven: no free port found in 43000-47999\n");
        ++g_fail;
        break;
      }
      int soft = 0;
      seven_room(server_bin, out_dir, port, cap, attempt, attempt == 3, &soft);
      if (soft == 0) break;
      if (attempt < 3)
        std::fprintf(stderr, "  seven cap %d: attempt %d missed %d load-sensitive check(s); again on a fresh server\n", cap, attempt,
                     soft);
    }
  }
  return g_fail > f0 ? 1 : 0;
}

int run_switch_e2e(const std::string& server_bin, const std::string& out_dir) {
  if (!std::filesystem::exists(server_bin)) {
    std::fprintf(stderr, "switch_e2e: blt2-server not found at %s (BLT2_SERVER_BIN): SKIP\n", server_bin.c_str());
    return 77;
  }
  const char* port_env = std::getenv("BLT2_VOICE_E2E_PORT");
  const int port = (port_env && std::atoi(port_env) > 0 && std::atoi(port_env) < 65535 ? std::atoi(port_env) : 26797) + 1;
  ServerProcess server({server_bin, "--mode", "lan", "--bind", "127.0.0.1", "--port", std::to_string(port)},
                       out_dir + "/voice_switch_e2e_server.log");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  std::string room;
  std::vector<Seat> seats;
  CHECK(lobby_room(port, 3, &room, &seats));
  if (seats.size() != 3) return 1;
  const std::string srv = "127.0.0.1:" + std::to_string(port);

  // the Switch station: the engine (no test source: its microphone is the capture owner), the two owners on their threads
  Engine es{EngineOptions{}};
  RtAudin audin;
  RtAudout audout;
  std::atomic<bool> mixing{false};
  sw::voice_cap::CaptureOwner cap(audin, [&](const int16_t* s, size_t n) { es.push_capture(s, n); });
  sw::voice_out::OutputOwner out(audout, [&](int16_t* st, uint32_t frames, int rate) {
    if (mixing.exchange(true)) return;
    es.mix_into(st, frames, rate, true);
    es.tap_reference(st, frames, rate, 1);   // the room output is the echo canceller's reference (source 1)
    mixing.store(false);
  });
  std::thread cap_t([&] { cap.run(); });
  std::thread out_t([&] { out.run(); });
  // B talks with tone bursts when told, C listens
  EngineOptions ob;
  ob.test_source = "bursts:660:200:400";
  Engine eb(ob), ec{EngineOptions{}};
  UiPump ui_b(&eb, false);   // [v3-voice2] the heartbeat gate: B's UI (B talks with push-to-talk)
  FakeDevice db(&eb), dc(&ec);
  eb.set_room(RoomLink{srv, room, seats[1].slot, seats[1].token});
  ec.set_room(RoomLink{srv, room, seats[2].slot, seats[2].token});

  sw::voice_core::Core core;
  sw::voice_core::MicMarks marks;   // [v3-voice2] what the Switch's UI is told (can_talk, mic_live)
  bool always_on = false;
  bool zl = false, zr = false;
  EngineStatus st;
  const RoomLink link{srv, room, seats[0].slot, seats[0].token};
  const auto t0 = std::chrono::steady_clock::now();
  auto now_s = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
  int toggles_on = 0, toggles_off = 0;
  // the Switch host's frame (voice_host_switch.cpp update) at 60 Hz for `secs`
  auto frames = [&](double secs) {
    const double end = now_s() + secs;
    while (now_s() < end) {
      sw::voice_core::In in;
      in.now_s = now_s();
      in.voice_on = true;
      in.always_on = always_on;
      sw::voice_core::PadIn p;
      p.id = 1;
      p.zl = zl;
      p.zr = zr;
      p.ptt = zl;
      p.ptt_is_trigger = true;
      in.pads.push_back(p);
      in.linked = true;
      in.engine_capture_wanted = st.capture_wanted;
      in.engine_no_voice_server = st.state == LinkState::NoVoiceServer;
      in.engine_off = st.state == LinkState::Off;
      in.listed = cap.state().listed;
      const sw::voice_core::Out o = core.update(in);
      if (o.unlink) es.set_room(std::nullopt);
      else es.set_room(link);
      EngineConfig c;
      c.always_on = always_on;
      es.set_config(c);
      es.set_ptt(o.ptt);
      if (o.cancel_tail) es.cancel_ptt_tail();
      if (o.toggle == 1) ++toggles_on;
      if (o.toggle == 0) ++toggles_off;
      if (o.toggle >= 0) always_on = o.toggle == 1;
      if (o.stop_capture) cap.request_stop_at_resume();
      if (o.probe) cap.request_probe();
      cap.set_want_open(o.want_capture);
      out.set_want_open(o.want_output);
      st = es.status();
      // [v3-voice2] the heartbeat gate: the frame is drawn and swapped (main_switch.cpp tick_frame): reported with the
      // "Mikrofon açık" mark when the Switch's UI shows it (ui/widgets.cpp open_mic_shown over SwitchVoiceHost::fill:
      // voice on, in a room, can_talk || mic_live, "Hep açık" in effect or its hold under way)
      const sw::voice_core::MicMarks::View mv = marks.update(cap.state(), false, o.want_capture);
      const bool mark = !o.unlink && (mv.can_talk || mv.mic_live) && (always_on || o.gesture > 0.0f);
      es.ui_frame_drawn(mark);
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
  };
  auto recv_b = [&] { return jnum(eb.debug_json(), "frames_recv"); };
  frames(0.2);
  CHECK(wait_until([&] {
    frames(0.05);
    return st.state == LinkState::Live && eb.status().state == LinkState::Live && ec.status().state == LinkState::Live;
  }, 6000));
  CHECK(cap.state().listed == sw::voice_cap::MicKind::Headset);   // probed at start: the jack, nothing opened yet
  CHECK(audin.opens.load() == 0);
  CHECK(audout.opens.load() >= 1);   // the room output runs while a voice link exists and no match

  // 1. ZL held 2 s: the capture owner opens the jack, the engine sends, B and C hear it
  const long long b0 = recv_b();
  zl = true;
  frames(2.0);
  const long long b1 = recv_b();
  const long long sent1 = jnum(es.debug_json(), "frames_sent");
  CHECK(cap.state().open && cap.state().got_signal);
  CHECK(sent1 >= 60);
  CHECK(b1 - b0 >= 50);
  // released: nothing more after the 150 ms tail
  zl = false;
  frames(0.5);
  const long long b2 = recv_b();
  frames(1.0);
  CHECK(recv_b() - b2 <= 1);
  std::fprintf(stderr, "  switch_e2e ZL: sent %lld, B received %lld (+%lld after the release window)\n", sent1, b1 - b0, recv_b() - b2);

  // 2. B talks: the Switch hears it through the room output (audout), and taps it as the echo reference
  const uint64_t v0 = audout.voiced.load();
  eb.set_ptt(true);
  frames(2.0);
  eb.set_ptt(false);
  frames(0.3);
  const uint64_t heard = audout.voiced.load() - v0;
  CHECK(heard >= 20);
  std::fprintf(stderr, "  switch_e2e room output: %llu voiced 20 ms buffers of %llu played; ref_taps %lld\n",
               (unsigned long long)heard, (unsigned long long)audout.played.load(), jnum(es.debug_json(), "ref_taps"));

  // 3. ZL talks, ZR joins: the press is the gesture's from then on (the sending stops with no 150 ms tail); held 0.5 s,
  // "Hep açık" is on
  zl = true;
  frames(0.5);
  const long long s3 = jnum(es.debug_json(), "frames_sent");
  zr = true;
  frames(0.4);   // < 0.5 s: not toggled yet, nothing sent since ZR joined (one frame in flight at most)
  CHECK(toggles_on == 0 && !always_on);
  CHECK(jnum(es.debug_json(), "frames_sent") - s3 <= 2);
  frames(0.3);
  zl = zr = false;
  frames(0.2);
  CHECK(toggles_on == 1 && always_on);
  // now it sends on speech without a press (the capture opens for "Hep açık")
  const long long b3 = recv_b();
  frames(3.0);
  const long long b4 = recv_b();
  CHECK(b4 - b3 >= 30);
  std::fprintf(stderr, "  switch_e2e Hep açık: B received %lld frames in 3 s without a press\n", b4 - b3);

  // 3c. [v3-voice2] the heartbeat gate, "Hep açık" on and the player talking: a frame gap (the full-screen keyboard:
  //     swkbdShow blocks the loop; then a short HOME round trip, V3R-4, under the 1 s that calls on_resume). The harness
  //     leaves out the host's specific code for both (before_system_keyboard closes the capture; on_resume), so only the
  //     gate is left: nothing goes out after the window while the capture owner goes on delivering the talker, and the
  //     loop's next frames (the mark up: "Hep açık" stays on) start it again.
  auto sent_s = [&] { return jnum(es.debug_json(), "frames_sent"); };
  for (const int gap_ms : {1500, 700}) {
    const long long g0 = sent_s();
    const uint64_t c0 = audin.produced.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const long long g1 = sent_s();
    std::this_thread::sleep_for(std::chrono::milliseconds(gap_ms - 400));
    const long long g2 = sent_s();
    const uint64_t c2 = audin.produced.load();
    frames(0.6);
    const long long g3 = sent_s();
    std::fprintf(stderr, "  switch_e2e gap %d ms (Hep açık, no specific code): sent %lld in the first 400 ms, %lld after, %lld in the "
                 "0.6 s of frames after it; the microphone delivered %llu buffers meanwhile\n", gap_ms, g1 - g0, g2 - g1, g3 - g2,
                 (unsigned long long)(c2 - c0));
    CHECK(c2 - c0 >= uint64_t(gap_ms / 20 / 2));   // the microphone delivered all along
    CHECK(g2 == g1);
    CHECK(g1 - g0 <= 20);
    CHECK(g3 - g2 >= 10);
  }

  // 4. a resume after 3 s (HOME): capture stopped, "Hep açık" off, the voice link made again
  const uint64_t opens_before = audin.opens.load();
  core.on_resume(3.0, now_s());
  frames(0.1);
  CHECK(toggles_off == 1 && !always_on);
  CHECK(core.relinks() == 1);
  CHECK(wait_until([&] {
    frames(0.05);
    return st.state == LinkState::Live;
  }, 6000));
  zl = true;
  frames(1.0);
  zl = false;
  CHECK(audin.opens.load() > opens_before);   // reopened on the next press
  frames(0.3);

  // 4b. [v3-voice2] RV2-P7 and the heartbeat gate: ZL held into a session construct (it runs on the loop: the Switch logs
  //     5.5 s), the engine's push-to-talk held all along (set_ptt is level-triggered): nothing goes out after the window;
  //     the loop's next frames with ZL still held talk again
  {
    zl = true;
    frames(0.6);
    const long long p0 = sent_s();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const long long p1 = sent_s();
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    const long long p2 = sent_s();
    frames(0.5);
    const long long p3 = sent_s();
    zl = false;
    frames(0.3);
    std::fprintf(stderr, "  switch_e2e ZL into a 1.5 s construct: sent %lld in the first 400 ms, %lld after, %lld in 0.5 s of frames\n",
                 p1 - p0, p2 - p1, p3 - p2);
    CHECK(p2 == p1);
    CHECK(p1 - p0 <= 20);
    CHECK(p3 - p2 >= 10);
  }

  // 5. nothing listed (no headset): ZL sends nothing, the Switch still hears B
  {
    std::lock_guard<std::mutex> g(audin.mu);
    audin.names.clear();
  }
  frames(10.5);   // the engine's 10 s idle: the capture owner closes the jack
  CHECK(!cap.state().open);
  cap.request_probe();
  frames(0.3);
  CHECK(cap.state().listed == sw::voice_cap::MicKind::None);
  const long long s5 = jnum(es.debug_json(), "frames_sent");
  zl = true;
  frames(1.5);
  zl = false;
  frames(0.3);
  CHECK(jnum(es.debug_json(), "frames_sent") == s5);
  CHECK(!cap.state().open);
  const uint64_t v5 = audout.voiced.load();
  eb.set_ptt(true);
  frames(1.5);
  eb.set_ptt(false);
  CHECK(audout.voiced.load() - v5 >= 15);
  std::fprintf(stderr, "  switch_e2e listen only: sent %lld frames with ZL, heard %llu voiced buffers\n",
               jnum(es.debug_json(), "frames_sent") - s5, (unsigned long long)(audout.voiced.load() - v5));

  // leave
  es.set_room(std::nullopt);
  eb.set_room(std::nullopt);
  ec.set_room(std::nullopt);
  cap.request_shutdown();
  out.request_shutdown();
  cap_t.join();
  out_t.join();
  CHECK(cap.shut_down() && out.shut_down());
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  return g_fail ? 1 : 0;
}


// ───────────────────────── [v3/voice-fix] AIR30-V1 with the real engine (playout_e2e) ─────────────────────────
// `voice_tests playout_e2e DIR [NET] [SECONDS]` (needs BLT2_SERVER_BIN; BLT2_VOICE_E2E_PORT moves the room): A talks
// (a tone, push-to-talk held) in a 127.0.0.1 room; B listens through a paced "device" at the room's cadence (the voice's
// own device: 480 frames at 48 kHz every 10 ms) and then at the match's (the game's callback: 1024 frames at 32728 Hz
// every 31.29 ms), each with a fresh engine. NET = lan (direct) or a playout_sim.h network name: B's link then goes
// through a UDP proxy that delays every server -> B datagram by that model (in order, Wi-Fi stalls included).

// a paced audio device: mix_into + tap_reference every frames/rate seconds, output discarded
struct PacedDevice {
  Engine* e;
  std::atomic<bool> stop{false};
  std::thread t;
  PacedDevice(Engine* eng, uint32_t frames, int rate, int source) : e(eng) {
    t = std::thread([this, frames, rate, source] {
      std::vector<int16_t> buf(size_t(frames) * 2);
      const auto start = std::chrono::steady_clock::now();
      const double period_us = double(frames) * 1e6 / double(rate);
      for (uint64_t k = 1; !stop.load(); ++k) {
        std::this_thread::sleep_until(start + std::chrono::microseconds(uint64_t(double(k) * period_us)));
        std::fill(buf.begin(), buf.end(), int16_t(0));
        e->mix_into(buf.data(), frames, rate, true);
        e->tap_reference(buf.data(), frames, rate, source);
      }
    });
  }
  ~PacedDevice() {
    stop.store(true);
    t.join();
  }
};

// server -> client datagrams delayed by a psim::Net model (client -> server forwarded at once)
struct DelayProxy {
  app::net::sock_t sc = app::net::kBadSock, su = app::net::kBadSock;
  app::net::V4 server;
  std::atomic<uint64_t> client{0};   // ip << 16 | port of the latest client datagram (0 none yet)
  std::atomic<bool> stop{false};
  std::mutex mu;
  std::condition_variable cv;
  std::deque<std::pair<uint64_t, std::string>> q;   // (due, datagram), in order
  psim::Net net;
  std::mt19937_64 rng{7};
  uint64_t last_due = 0, stall_from = 0, stall_to = 0, next_stall = 0;
  std::thread up, down, out;
  bool ok = false;
  DelayProxy(uint16_t listen_port, uint16_t server_port, const psim::Net& n) : net(n) {
    app::net::IoErr e;
    sc = app::net::udp_socket(false, &e, listen_port);
    su = app::net::udp_socket(false, &e);
    ok = sc != app::net::kBadSock && su != app::net::kBadSock;
    if (!ok) return;
    app::net::parse_ipv4("127.0.0.1", server.ip);
    server.port = server_port;
    up = std::thread([this] {
      char b[2048];
      while (!stop.load()) {
        app::net::V4 from;
        app::net::IoErr e2;
        const int k = app::net::udp_recv(sc, b, sizeof b, &from, 5, &e2);
        if (k < 0) continue;
        client.store(uint64_t(from.ip) << 16 | from.port);   // a new listener engine: a new socket
        app::net::udp_send(su, server, std::string(b, size_t(k)), &e2);
      }
    });
    down = std::thread([this] {
      char b[2048];
      std::uniform_real_distribution<double> u01(0.0, 1.0);
      std::normal_distribution<double> g(0.0, 1.0);
      const double lmu = std::log(std::max(net.med_ms, 1e-3));
      const double sigma = net.p95_ms > net.med_ms ? std::log(net.p95_ms / net.med_ms) / 1.6448536 : 0.0;
      std::exponential_distribution<double> gap(net.stall_per_s > 0 ? net.stall_per_s / 1e6 : 1.0);
      next_stall = Engine::now_us() + (net.stall_per_s > 0 ? uint64_t(gap(rng)) : UINT64_MAX / 2);
      while (!stop.load()) {
        app::net::V4 from;
        app::net::IoErr e2;
        const int k = app::net::udp_recv(su, b, sizeof b, &from, 5, &e2);
        if (k < 0) continue;
        const uint64_t now = Engine::now_us();
        while (now >= next_stall) {   // the next Wi-Fi stall: [next_stall, + 80..256 ms)
          stall_from = next_stall;
          stall_to = next_stall + uint64_t((net.stall_min_ms + (net.stall_max_ms - net.stall_min_ms) * u01(rng)) * 1000.0);
          next_stall = stall_to + uint64_t(gap(rng));
        }
        const double extra = net.med_ms > 0 ? std::exp(lmu + sigma * g(rng)) : 0.0;
        uint64_t due = now + uint64_t((net.base_ms + extra) * 1000.0);
        if (due >= stall_from && due < stall_to) due = stall_to;
        due = std::max(due, last_due + 50);
        last_due = due;
        {
          std::lock_guard<std::mutex> l(mu);
          q.emplace_back(due, std::string(b, size_t(k)));
        }
        cv.notify_one();
      }
    });
    out = std::thread([this] {
      std::unique_lock<std::mutex> l(mu);
      while (!stop.load()) {
        if (q.empty()) {
          cv.wait_for(l, std::chrono::milliseconds(5));
          continue;
        }
        const uint64_t now = Engine::now_us();
        if (q.front().first > now) {
          const uint64_t d = q.front().first - now;
          cv.wait_for(l, std::chrono::microseconds(d));
          continue;
        }
        std::string d = std::move(q.front().second);
        q.pop_front();
        l.unlock();
        app::net::IoErr e2;
        if (const uint64_t c = client.load()) {
          app::net::V4 to;
          to.ip = uint32_t(c >> 16);
          to.port = uint16_t(c & 0xFFFF);
          app::net::udp_send(sc, to, d, &e2);
        }
        l.lock();
      }
    });
  }
  ~DelayProxy() {
    stop.store(true);
    cv.notify_all();
    if (up.joinable()) up.join();
    if (down.joinable()) down.join();
    if (out.joinable()) out.join();
    if (sc != app::net::kBadSock) app::net::close_sock(sc);
    if (su != app::net::kBadSock) app::net::close_sock(su);
  }
};

int run_playout_e2e(const std::string& server_bin, const std::string& out_dir, const std::string& net_name, int secs) {
  if (!std::filesystem::exists(server_bin)) {
    std::fprintf(stderr, "playout_e2e: blt2-server not found at %s (BLT2_SERVER_BIN): SKIP\n", server_bin.c_str());
    return 77;
  }
  const psim::Net nets[] = {
      {"relay-calm", 20.0, 2.0, 5.0, 0.0, 0, 0},
      {"relay", 16.0, 6.0, 14.0, 0.0, 0, 0},
      {"relay+wifi", 16.0, 6.0, 14.0, 0.1, 80, 256},
  };
  const psim::Net* net = nullptr;
  for (const auto& n : nets) {
    if (net_name == n.name) net = &n;
  }
  if (net_name != "lan" && !net) {
    std::fprintf(stderr, "playout_e2e: unknown network %s\n", net_name.c_str());
    return 2;
  }
  const char* port_env = std::getenv("BLT2_VOICE_E2E_PORT");
  const int port = port_env && std::atoi(port_env) > 0 && std::atoi(port_env) < 65000 ? std::atoi(port_env) : 28851;
  ServerProcess server({server_bin, "--mode", "lan", "--bind", "127.0.0.1", "--port", std::to_string(port)},
                       out_dir + "/playout_e2e_server.log");
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  std::string room;
  std::vector<Seat> seats;
  CHECK(lobby_room(port, 2, &room, &seats));
  if (seats.size() != 2) return 1;
  const std::string srv = "127.0.0.1:" + std::to_string(port);
  std::unique_ptr<DelayProxy> proxy;
  std::string b_srv = srv;
  if (net) {
    proxy = std::make_unique<DelayProxy>(uint16_t(port + 1), uint16_t(port), *net);
    CHECK(proxy->ok);
    b_srv = "127.0.0.1:" + std::to_string(port + 1);
  }
  EngineOptions oa;
  oa.test_source = "tone:440";
  Engine a(oa);
  EngineConfig ca;
  ca.aec = ca.ns = ca.agc = false;   // the talker's capture chain does not matter here
  a.set_config(ca);
  a.set_room(RoomLink{srv, room, seats[0].slot, seats[0].token});
  UiPump ui_a(&a, false);
  struct Cad {
    const char* name;
    uint32_t frames;
    int rate;
    int source;
  };
  const Cad cads[] = {{"room (480 @ 48000 Hz, 10 ms)", 480, 48000, 1}, {"match (1024 @ 32728 Hz, 31.29 ms)", 1024, 33513982 / 1024, 0}};
  std::vector<double> ratio;
  for (const Cad& c : cads) {
    EngineOptions ob;
    ob.test_source = "silence";   // never the real microphone; B does not talk
    auto b = std::make_unique<Engine>(ob);
    b->set_room(RoomLink{b_srv, room, seats[1].slot, seats[1].token});
    PacedDevice dev(b.get(), c.frames, c.rate, c.source);
    CHECK(wait_until([&] { return a.status().state == LinkState::Live && b->status().state == LinkState::Live; }, 5000));
    a.set_ptt(true);
    std::this_thread::sleep_for(std::chrono::seconds(secs));
    a.set_ptt(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    const std::string jb = b->debug_json();
    const long long recv = jnum(jb, "frames_recv"), played = jnum(jb, "frames_played"), conc = jnum(jb, "concealed"),
                    late = jnum(jb, "late_drops"), over = jnum(jb, "overflow_drops"), empty = jnum(jb, "ring_empty"),
                    wf = jnum(jb, "want_fill"), slips = jnum(jb, "slips"), shrinks = jnum(jb, "shrinks");
    const std::vector<uint64_t> on = jarr(jb, "onsets");
    std::fprintf(stderr,
                 "  playout_e2e %-10s %-34s recv %5lld played %5lld concealed %5lld (%5.1f %%) late %5lld slips %lld shrinks %lld "
                 "overflow %lld ring_empty %lld lead %lld\n",
                 net_name.c_str(), c.name, recv, played, conc, recv > 0 ? 100.0 * double(conc) / double(recv) : 0.0, late, slips, shrinks,
                 over, empty, wf);
    std::fprintf(stderr, "    %s\n", jb.substr(jb.find("\"slips\""), jb.find("\"dsp\"") - jb.find("\"slips\"")).c_str());
    CHECK(recv > secs * 40);
    ratio.push_back(recv > 0 ? double(conc) / double(recv) : 0.0);
    b->set_room(std::nullopt);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  std::fprintf(stderr, "playout_e2e %s: room %.1f %% concealed, match %.1f %% concealed\n", net_name.c_str(), 100 * ratio[0],
               100 * ratio[1]);
  return g_fail ? 1 : 0;
}
}  // namespace

namespace blt2::voice {
int dsp_tests();   // dsp_tests.cpp ([v3-voice2])
int mic_test_tests();   // mic_test_tests.cpp ([3.6 MIK-TEST])
}

// [v3/voice-fix] the playout gate (docs/V3_VOICEFIX.md 4): the product's playout (voice/jitter.*, voice/playout.*) in
// virtual time (playout_sim.h) on AIR30-like links, at the room's and the match's device cadences, on the Switch room
// output and with the 2015 Air's slower net thread. `voice_tests unit` runs it (full = false: the bounds and one line per
// group); `voice_tests playout_sim [spurts] [frames]` prints every row, the code before the fix next to it, and runs the
// same bounds. Bounds (each failure is a CHECK):
//   G0 the model still shows AIR30-V1 with the code before the fix (match >= 30 % concealed, room <= 10 %): the sim is
//      the reproduction, not a model that cannot fail
//   G1 lost = concealed + dropped late <= 5 % of the received frames in every row, room and match (AIR30: 39-56 %);
//      with the Wi-Fi stalls (80-256 ms every 10 s) too: a stall may cost a few frames
//   G2 on the links without stalls: PLC (lost + slips) <= 5 % and no gap inside a talk spurt (the ring never runs dry
//      while a speaker plays)
//   G3 latency (spoken -> handed to the device), on the links without stalls: p95 <= 150 ms (the strict e2e bound is
//      250 ms); p50 at most 25 ms above the code before the fix (one frame of real jitter buffering instead of
//      dropping the late frames, + the 5 ms device margin); on the AIR30-like path (relay-calm) mouth-to-ear p50
//      (+ the device's own buffer + 10 ms capture) <= 150 ms (ITU-T G.114) in the room and in a match. A spurt's
//      delay settles in a 20 ms band (frame steps) that its start decides: 8 spurts per row keep p50 from hanging on
//      one or two of them
//   G4 bounded: jitter buffer depth <= 16 frames and the ring <= 2 pulls + 4 frames in every row; with the sender's and
//      the device's clocks 300 ppm apart for 60 s, the latency of the last 10 s is within 20 ms of the first
//   G5 one 256 ms stall: the delay it adds is taken back (p50 latency 6-12 s after it <= p50 before it + 10 ms, back
//      within 10 ms of it in <= 8 s)
namespace {
struct GateRow {
  const psim::Net* net;
  const psim::Dev* dev;
  const psim::Host* host;
};

int run_playout_gate(bool full, int spurts, int frames) {
  using namespace psim;
  const int fails0 = g_fail;
  const Net lan{"lan", 1.0, 0.5, 2.0, 0.0, 0, 0};
  const Net calm{"relay-calm", 20.0, 2.0, 5.0, 0.0, 0, 0};    // one-way p50 22 / p95 25 ms (AIR30 relay RTT p50 21.7, p99.5 28.9)
  const Net relay{"relay", 16.0, 6.0, 14.0, 0.0, 0, 0};       // one-way p50 22 / p95 30 ms
  const Net wifi{"relay+wifi", 16.0, 6.0, 14.0, 0.1, 80, 256};   // + a Wi-Fi stall (80-256 ms) every 10 s on average
  const Dev room{"room", 480, 48000, 0.5};                      // the desktop voice host's own SDL device (10 ms)
  const Dev match{"match", 1024, 33513982 / 1024, 1.0};          // the game's SDL callback (31.29 ms), desktop and Switch
  // the same callback when SDL resamples to a 48 kHz device that asks for 512 frames: pulls only on its 10.67 ms boundaries
  const Dev match_hw{"match-hw", 1024, 33513982 / 1024, 0.5, 0.0, 512.0 * 1e6 / 48000.0};
  const Dev sw_room{"sw-room", 960, 48000, 1.0};                 // the Switch room output (audout, 20 ms slots)
  const Host m1{"m1", 0.05, 0.2};
  const Host air{"air", 0.4, 1.5};   // AIR30 cost: dsp p50 0.85 ms, enc 0.45, dec 0.1-0.15 per frame
  auto buf_ms = [](const Dev& d) { return double(d.frames) * 1000.0 / double(d.rate); };
  Talk talk;
  talk.frames = frames;
  if (full) std::fprintf(stderr, "playout_sim: %d spurts x %d frames per row (the same arrivals in every row of one network)\n", spurts, frames);

  // G0 the reproduction (the code before the fix)
  {
    const Result rr = run_many(Policy::Legacy, calm, room, m1, spurts, talk, 42);
    const Result rm = run_many(Policy::Legacy, calm, match, m1, spurts, talk, 42);
    std::fprintf(stderr, "  playout G0 before the fix, relay-calm: room %.1f %% concealed, match %.1f %% concealed (AIR30 1-16 / 39-56 %%)\n",
                 100 * rr.share(rr.concealed), 100 * rm.share(rm.concealed));
    CHECK(rm.share(rm.concealed) >= 0.30 && rr.share(rr.concealed) <= 0.10);
  }
  // G1-G3 every row
  std::vector<GateRow> rows;
  for (const Net* n : {&lan, &calm, &relay, &wifi}) {
    for (const Dev* d : {&room, &match, &match_hw, &sw_room}) {
      for (const Host* h : {&m1, &air}) rows.push_back(GateRow{n, d, h});
    }
  }
  double worst_lost = 0, worst_plc = 0, worst_p95 = 0, worst_d50 = -1e9, worst_m2e_calm = 0;
  uint64_t gaps = 0;
  int worst_depth = 0;
  for (const GateRow& g : rows) {
    const Result r = run_many(Policy::Product, *g.net, *g.dev, *g.host, spurts, talk, 42);
    const Result b = run_many(Policy::Legacy, *g.net, *g.dev, *g.host, spurts, talk, 42);
    const bool stalls = g.net->stall_per_s > 0;
    const double lost = r.share(r.concealed + r.late), plc = r.share(r.concealed + r.slips);
    const double p50 = pctl(r.lat_ms, 0.5), p95 = pctl(r.lat_ms, 0.95), d50 = p50 - pctl(b.lat_ms, 0.5);
    if (full) {
      print_row(*g.net, *g.dev, *g.host, Policy::Legacy, b);
      print_row(*g.net, *g.dev, *g.host, Policy::Product, r);
    }
    CHECK(r.recv == r.sent);   // the model network delivers everything (as AIR30 did)
    CHECK(lost <= 0.05);
    if (!stalls) {
      CHECK(plc <= 0.05);
      CHECK(r.gaps == 0);
      CHECK(p95 > 0 && p95 <= 150.0);
      CHECK(d50 <= 25.0);
      if (g.net == &calm) {
        CHECK(p50 + buf_ms(*g.dev) + 10.0 <= 150.0);
        worst_m2e_calm = std::max(worst_m2e_calm, p50 + buf_ms(*g.dev) + 10.0);
      }
      worst_plc = std::max(worst_plc, plc);
      worst_p95 = std::max(worst_p95, p95);
      worst_d50 = std::max(worst_d50, d50);
      gaps += r.gaps;
    }
    CHECK(r.max_depth <= 16);
    const int64_t need = int64_t(pull_need(1.0, g.dev->frames, g.dev->rate));
    CHECK(r.max_ring <= 2 * need + 4 * kFs);
    worst_lost = std::max(worst_lost, lost);
    worst_depth = std::max(worst_depth, r.max_depth);
  }
  std::fprintf(stderr,
               "  playout G1-G3 %zu rows: lost <= %.2f %%; without stalls: PLC <= %.2f %%, mid-spurt gaps %llu, latency p95 <= %.1f ms, "
               "p50 <= before %+.1f ms, relay-calm mouth-to-ear p50 <= %.1f ms; depth <= %d\n",
               rows.size(), 100 * worst_lost, 100 * worst_plc, (unsigned long long)gaps, worst_p95, worst_d50, worst_m2e_calm, worst_depth);
  // G4 clocks apart: the sender 150 ppm slow, the device 150 ppm fast (and the other way), 60 s
  for (double ppm : {300.0, -300.0}) {
    Talk tk;
    tk.frames = 3000;
    tk.sender_ppm = ppm / 2;
    for (const Dev* d0 : {&room, &match}) {
      Dev d = *d0;
      d.ppm = -ppm / 2;
      const Result r = run_many(Policy::Product, calm, d, m1, 1, tk, 7);
      const double a = lat_p50_range(r, 100, 600), z = lat_p50_range(r, 2500, 3000);
      std::fprintf(stderr, "  playout G4 %-5s clocks %+4.0f ppm apart, 60 s: latency p50 %.1f -> %.1f ms, depth <= %d, ring <= %lld, shrinks %llu slips %llu holds %llu\n",
                   d.name, ppm, a, z, r.max_depth, (long long)r.max_ring, (unsigned long long)r.shrinks, (unsigned long long)r.slips,
                   (unsigned long long)r.holds);
      CHECK(a > 0 && z > 0 && std::fabs(z - a) <= 20.0);
      CHECK(r.share(r.concealed + r.late) <= 0.05 && r.max_depth <= 16);
    }
  }
  // G5 one 256 ms stall 6 s into a 30 s spurt
  for (const Dev* d : {&room, &match}) {
    Talk tk;
    tk.frames = 1500;
    tk.stall_at_ms = 6000;
    tk.stall_ms = 256;
    const Result r = run_many(Policy::Product, calm, *d, m1, 1, tk, 11);
    const double before = lat_p50_range(r, 100, 290), after = lat_p50_range(r, 600, 900);
    // when it came back: the first second (50 frames) after the stall whose p50 is within 10 ms of before
    int back = -1;
    for (int k = 300; k + 50 <= 1500 && back < 0; k += 10) {
      if (lat_p50_range(r, k, k + 50) <= before + 10.0) back = k;
    }
    std::fprintf(stderr, "  playout G5 %-5s 256 ms stall at 6 s: latency p50 %.1f before, peak p50 %.1f, %.1f 6-12 s after; back within 10 ms %.1f s after it; lost %llu slips %llu shrinks %llu\n",
                 d->name, before, lat_p50_range(r, 300, 330), after, back < 0 ? -1.0 : double(back - 300) * 0.02,
                 (unsigned long long)(r.concealed + r.late), (unsigned long long)r.slips, (unsigned long long)r.shrinks);
    CHECK(before > 0 && after > 0 && after <= before + 10.0);
    CHECK(back >= 0 && double(back - 300) * 0.02 <= 8.0);
  }
  // a late net thread (wake-up delay mean 1.5 / 3 ms: a loaded 2015 Air) and a jittery game callback: nothing lost; a gap
  // now and then is the price (recorded in docs/V3_VOICEFIX.md, finding VF-3)
  {
    const Host busy{"busy", 1.5, 2.0}, busier{"bus3", 3.0, 2.0};
    const Dev match_j{"match-j", 1024, 33513982 / 1024, 5.0};
    for (const Host* h : {&busy, &busier}) {
      const Result r = run_many(Policy::Product, calm, match_j, *h, spurts, talk, 42);
      if (full) print_row(calm, match_j, *h, Policy::Product, r);
      std::fprintf(stderr, "  playout stress %-4s: lost %.2f %%, slips %.2f %%, gaps %llu in %.0f s, latency p50 %.1f p95 %.1f ms\n", h->name,
                   100 * r.share(r.concealed + r.late), 100 * r.share(r.slips), (unsigned long long)r.gaps, double(r.recv) * 0.02,
                   pctl(r.lat_ms, 0.5), pctl(r.lat_ms, 0.95));
      CHECK(r.share(r.concealed + r.late) <= 0.05);
    }
  }
  std::fprintf(stderr, "  playout gate: %s\n", g_fail == fails0 ? "OK" : "FAILED");
  return g_fail - fails0;
}

// `voice_tests playout_sim [spurts] [frames]`: the full tables, then the same gate. The same spurts (same seeds: the
// same arrivals) through every device cadence, before the fix and after.
int run_playout_sim(int spurts, int frames) {
  using namespace psim;
  const Net lan{"lan", 1.0, 0.5, 2.0, 0.0, 0, 0};
  const Net calm{"relay-calm", 20.0, 2.0, 5.0, 0.0, 0, 0};
  Talk talk;
  talk.frames = frames;
  std::fprintf(stderr, "\n[pull size] before the fix, the share concealed grows with the device's pull; after it, it does not\n");
  const Dev pulls[] = {{"240@48k", 240, 48000, 0.5},  {"480@48k", 480, 48000, 0.5},   {"720@48k", 720, 48000, 0.5},
                       {"960@48k", 960, 48000, 0.5},  {"1024@48k", 1024, 48000, 0.5}, {"1024@32k7", 1024, 33513982 / 1024, 1.0},
                       {"2048@48k", 2048, 48000, 1.0}};
  const Host m1{"m1", 0.05, 0.2};
  for (const Net* n : {&lan, &calm}) {
    for (const Dev& d : pulls) {
      const Result b = run_many(Policy::Legacy, *n, d, m1, spurts, talk, 42);
      const Result a = run_many(Policy::Product, *n, d, m1, spurts, talk, 42);
      std::fprintf(stderr, "  %-10s pull %-9s (%5.1f ms): concealed %5.1f %% -> %4.2f %% (slips %4.2f %%), lat p50 %6.1f -> %6.1f ms\n",
                   n->name, d.name, double(d.frames) * 1000.0 / double(d.rate), 100 * b.share(b.concealed), 100 * a.share(a.concealed),
                   100 * a.share(a.slips), pctl(b.lat_ms, 0.5), pctl(a.lat_ms, 0.5));
    }
  }
  std::fprintf(stderr, "\n[late by] before the fix: how late the dropped frames were (arrival - when their slot was concealed)\n");
  const Dev room{"room", 480, 48000, 0.5};
  const Dev match{"match", 1024, 33513982 / 1024, 1.0};
  for (const Net* n : {&lan, &calm}) {
    for (const Dev* d : {&room, &match}) {
      const Result r = run_many(Policy::Legacy, *n, *d, m1, spurts, talk, 42);
      std::fprintf(stderr, "  %-10s %-6s late-dropped %5zu: late by p10 %5.1f p50 %5.1f p90 %5.1f max %6.1f ms\n", n->name, d->name,
                   r.late_by.size(), pctl(r.late_by, 0.1), pctl(r.late_by, 0.5), pctl(r.late_by, 0.9), pctl(r.late_by, 1.0));
    }
  }
  std::fprintf(stderr, "\n[stress] a late net thread (wake-up delay mean 1.5 / 3 ms) and a jittery game callback (0-5 ms)\n");
  {
    const Host busy{"busy", 1.5, 2.0}, busier{"bus3", 3.0, 2.0};
    const Dev match_j{"match-j", 1024, 33513982 / 1024, 5.0};
    for (const Host* h : {&busy, &busier}) {
      for (Policy p : {Policy::Legacy, Policy::Product}) print_row(calm, match_j, *h, p, run_many(p, calm, match_j, *h, spurts, talk, 42));
    }
  }
  std::fprintf(stderr, "\n[gate]\n");
  const int f = run_playout_gate(true, spurts, frames);
  std::fprintf(stderr, "voice_tests playout_sim: %s\n", f ? "FAILED" : "OK");
  return f ? 1 : 0;
}
}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "unit";
  if (mode == "dsp") return blt2::voice::dsp_tests() ? 1 : 0;   // [v3-voice2] the capture chain (voice/dsp.*)
  if (mode == "mictest") return blt2::voice::mic_test_tests() ? 1 : 0;   // [3.6 MIK-TEST] Ayarlar > Sesli sohbet's microphone test
  if (mode == "playout_e2e") {   // [v3/voice-fix] AIR30-V1 with the real engine, real time
    const char* sb = std::getenv("BLT2_SERVER_BIN");
    const std::string out = argc > 2 ? argv[2] : std::filesystem::temp_directory_path().u8string();
    const int rc = run_playout_e2e(sb ? sb : "", out, argc > 3 ? argv[3] : "lan", argc > 4 ? std::atoi(argv[4]) : 10);
    std::fprintf(stderr, "voice_tests playout_e2e: %s\n", rc == 0 ? "OK" : (rc == 77 ? "SKIP" : "FAILED"));
    return rc;
  }
  if (mode == "playout_sim") {   // [v3/voice-fix] AIR30-V1 in virtual time
    return run_playout_sim(argc > 2 ? std::atoi(argv[2]) : 10, argc > 3 ? std::atoi(argv[3]) : 1150);
  }
  if (mode == "e2e") {
    const char* sb = std::getenv("BLT2_SERVER_BIN");
    const std::string out = argc > 2 ? argv[2] : std::filesystem::temp_directory_path().u8string();
    const int rc = run_e2e(sb ? sb : "", out);
    std::fprintf(stderr, "voice_tests e2e: %s\n", rc == 0 ? "OK" : (rc == 77 ? "SKIP" : "FAILED"));
    return rc;
  }
  if (mode == "seven") {   // [v3.1 VOICE8] 7 bots + a listening engine (decode caps 7 and 4)
    const char* sb = std::getenv("BLT2_SERVER_BIN");
    const std::string out = argc > 2 ? argv[2] : std::filesystem::temp_directory_path().u8string();
    const int rc = run_seven(sb ? sb : "", out);
    std::fprintf(stderr, "voice_tests seven: %s (%d failures)\n", rc == 0 ? "OK" : (rc == 77 ? "SKIP" : "FAILED"), g_fail);
    return rc;
  }
  if (mode == "bots") return blt2::voice::bots::run_bots_cli(argc, argv);   // [v3.1 VOICE8] the owner's console check
  if (mode == "switch_e2e") {   // [v3-switch-voice] the Switch voice host's logic against a real server (G-M4)
    const char* sb = std::getenv("BLT2_SERVER_BIN");
    const std::string out = argc > 2 ? argv[2] : std::filesystem::temp_directory_path().u8string();
    const int rc = run_switch_e2e(sb ? sb : "", out);
    std::fprintf(stderr, "voice_tests switch_e2e: %s\n", rc == 0 ? "OK" : (rc == 77 ? "SKIP" : "FAILED"));
    return rc;
  }
  const std::string golden = argc > 2 ? argv[2] : (argc > 1 && mode != "unit" ? argv[1] : "");
  test_crypto();
  test_golden(golden);
  test_jitter();
  test_playout_clock();                  // [v3/voice-fix]
  test_stream_picker();                  // [v3.1 VOICE8]
  test_preroll();                        // [3.6 J-SESLI] the decode cap's pre-roll, the catch-up
  test_picker_cut();                     // [3.6 J-SESLI]
  test_mix_step();                       // [3.6 J-SESLI] the engine's tick: rewinds, fades, the blend, who is not heard
  run_playout_gate(false, 8, 1000);      // [v3/voice-fix] AIR30-V1 in virtual time: the bounds of docs/V3_VOICEFIX.md 4
  test_opus();
  test_open_mic();   // [v3-voice2]
  test_open_mic_focus_round_trip();   // [v3-r-app] ruling 84 (2), ruling 82
  test_ui_heartbeat();       // [v3-voice2] the heartbeat gate on a fake clock
  test_engine_heartbeat();   // [v3-voice2] ... and in a real engine (loopback, ~9 s)
  std::fprintf(stderr, "voice_tests: %s (%d failures)\n", g_fail ? "FAILED" : "OK", g_fail);
  return g_fail ? 1 : 0;
}
