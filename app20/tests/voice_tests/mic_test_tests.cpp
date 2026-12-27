// app20/tests/voice_tests/mic_test_tests.cpp -- [3.6 MIK-TEST] `voice_tests mictest`: the microphone test of Ayarlar > Sesli sohbet
// (voice/mic_test.h), with synthetic microphones only (no device is opened):
//   * the start / stop rule (mic_test_state): every reason in its order (not asked / board left, voice off, a match, a room, no
//     capture, away, running);
//   * the bar's scale (the engine's (dBFS + 60) / 60) and the speech gate's mark; the meter's ballistics (up at once, down 1/30 per
//     frame, the peak held 1 s);
//   * the level path: a 440 Hz tone at the test source's amplitude reads its RMS on the bar and opens the gate; silence reads 0 and
//     keeps it shut; bursts open and close it; "Senin sesin" moves the level (the capture chain as the engine runs it);
//   * start / stop: nothing is measured while off; a new start begins fresh (frames, meter, the delay line);
//   * "Kendimi duyayım": nothing plays before kListenDelayMs of sound is queued, then the samples come back (the voices' volume
//     applied, any output rate), write = false leaves the buffer untouched, the box off or a stop drops what was queued.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "voice/mic_test.h"
#include "voice/wire.h"

namespace blt2::voice {

namespace {
int g_mt_fail = 0;
#define MCHECK(c)                                                                  \
  do {                                                                             \
    if (!(c)) {                                                                    \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c);  \
      ++g_mt_fail;                                                                 \
    }                                                                              \
  } while (0)

DspConfig plain() {   // the chain off: the bar reads the input's own RMS (the engine's rule)
  DspConfig c;
  c.aec = false;
  c.ns = false;
  c.agc = false;
  c.mic_gain = 100;
  return c;
}

void feed(MicTest& t, const char* spec, int ms, uint64_t* clock_us) {   // the main-thread pump on a fake clock, 10 ms steps
  for (int i = 0; i < ms / 10; ++i) {
    *clock_us += 10000;
    t.pump_test_source(spec, *clock_us);
  }
}

void test_rule() {
  MicTestIn in;
  in.asked = true;
  in.board_open = true;
  in.voice_on = true;
  MCHECK(mic_test_state(in) == MicTestState::Running);
  MicTestIn a = in;
  a.asked = false;
  MCHECK(mic_test_state(a) == MicTestState::Off);
  a = in;
  a.board_open = false;   // Ayarlar > Sesli sohbet left
  MCHECK(mic_test_state(a) == MicTestState::Off);
  a = in;
  a.voice_on = false;
  a.session_active = true;
  a.linked = true;
  MCHECK(mic_test_state(a) == MicTestState::VoiceOff);   // voice off first
  a.voice_on = true;
  MCHECK(mic_test_state(a) == MicTestState::Match);      // a match (a room match has a link too)
  a.session_active = false;
  MCHECK(mic_test_state(a) == MicTestState::Room);       // a room opened
  a.linked = false;
  a.can_capture = false;
  a.focused = false;
  MCHECK(mic_test_state(a) == MicTestState::NoMic);
  a.can_capture = true;
  MCHECK(mic_test_state(a) == MicTestState::Away);
  a.focused = true;
  a.seen = false;
  MCHECK(mic_test_state(a) == MicTestState::Away);
  a.seen = true;
  MCHECK(mic_test_state(a) == MicTestState::Running);
  MCHECK(std::string(to_string(MicTestState::Running)) == "running");
  MCHECK(std::string(to_string(MicTestState::VoiceOff)) == "voice_off");
  // the numbers are UiVoice::mic_test_state's
  MCHECK(int(MicTestState::Off) == 0 && int(MicTestState::Running) == 1 && int(MicTestState::Away) == 2 &&
         int(MicTestState::NoMic) == 3 && int(MicTestState::Room) == 4 && int(MicTestState::Match) == 5 &&
         int(MicTestState::VoiceOff) == 6);
}

void test_scale_and_meter() {
  MCHECK(mic_level_of_db(-180) == 0.0f);
  MCHECK(mic_level_of_db(-60) == 0.0f);
  MCHECK(std::fabs(mic_level_of_db(-30) - 0.5f) < 1e-6f);
  MCHECK(mic_level_of_db(0) == 1.0f);
  MCHECK(mic_level_of_db(6) == 1.0f);
  MCHECK(std::fabs(mic_gate_mark() - 0.25f) < 1e-6f);   // -45 dBFS
  MicMeter m;
  m.frame(0.8f);
  MCHECK(m.level == 0.8f && m.peak == 0.8f);   // up at once
  m.frame(0.0f);
  MCHECK(std::fabs(m.level - (0.8f - MicMeter::kFallPerFrame)) < 1e-6f);   // down 1/30 per frame
  for (int i = 0; i < 40; ++i) m.frame(0.0f);
  MCHECK(m.level == 0.0f);                       // 0.8 falls in 24 frames
  MCHECK(m.peak == 0.8f);                        // the peak still holds (41 frames < 50)
  for (int i = 0; i < 20; ++i) m.frame(0.0f);
  MCHECK(m.peak < 0.8f);                         // then it falls too
  m.frame(0.5f);
  MCHECK(m.level == 0.5f && m.peak >= 0.5f);
  m.reset();
  MCHECK(m.level == 0 && m.peak == 0);
}

void test_level_path() {
  MicTest t;
  uint64_t clk = 1'000'000;
  // off: nothing is measured
  feed(t, "tone:440", 200, &clk);
  MCHECK(t.view().frames == 0);
  t.push(std::vector<int16_t>(960, 1000).data(), 960);
  MCHECK(t.view().frames == 0 && !t.active());
  // a 440 Hz tone at 0.3 (the engine's test source): RMS 0.212 = -13.5 dBFS -> 0.775 on the bar, the gate open
  t.start(plain());
  MCHECK(t.active());
  feed(t, "tone:440", 1000, &clk);
  MicTest::View v = t.view();
  MCHECK(v.frames >= 48 && v.frames <= 50);   // 1 s = 50 frames (the first pump only starts the clock)
  const float want = mic_level_of_db(20.0 * std::log10(0.3 / std::sqrt(2.0)));
  MCHECK(std::fabs(v.level - want) < 0.01f);
  MCHECK(v.speech && v.heard);
  // silence: the bar falls to 0 within 0.6 s and the gate shuts (after its 300 ms hold)
  feed(t, "silence", 800, &clk);
  v = t.view();
  MCHECK(v.level == 0.0f);
  MCHECK(!v.speech);
  MCHECK(v.peak <= want + 0.01f);   // (a 20 ms frame holds 8.8 periods of 440 Hz: its RMS varies a little)
  // a new start begins fresh
  t.stop();
  MCHECK(!t.active() && t.view().frames == 0 && t.view().level == 0.0f);
  t.start(plain());
  feed(t, "silence", 500, &clk);
  v = t.view();
  MCHECK(v.frames >= 23 && v.frames <= 25 && v.level == 0.0f && !v.speech && !v.heard);
  // bursts (880 Hz, 200 ms every second): the gate opens on a burst and shuts between them
  t.stop();
  t.start(plain());
  int open = 0, shut = 0;
  for (int i = 0; i < 300; ++i) {
    clk += 10000;
    t.pump_test_source("bursts", clk);
    (t.view().speech ? open : shut)++;
  }
  MCHECK(open > 40 && shut > 100);
  // "Senin sesin": 50 % = x0.25 (-12 dB) through the capture chain (noise suppression and AGC off)
  t.stop();
  DspConfig half = plain();
  half.mic_gain = 50;
  t.start(half);
  feed(t, "tone:440", 600, &clk);
  const float lv50 = t.view().level;
  MCHECK(std::fabs(lv50 - mic_level_of_db(20.0 * std::log10(0.3 / std::sqrt(2.0) * 0.25))) < 0.02f);
  MCHECK(lv50 < want);
  // the chain on (the defaults: noise suppression, AGC): a tone still reads well above the gate
  t.stop();
  DspConfig def;
  def.aec = true;   // ignored by the test (no reference)
  t.start(def);
  feed(t, "tone:440", 1500, &clk);
  MCHECK(t.view().level > mic_gate_mark());
  t.stop();
  // the synthetic microphone's kinds
  TestSignal n("noise");
  std::vector<int16_t> buf(48000);
  n.fill(buf.data(), buf.size());
  const double ndb = rms_dbfs(buf.data(), buf.size());
  MCHECK(ndb > -24.0 && ndb < -18.0);   // ~ -20.8 dBFS (sigma 3000)
  TestSignal w("wav:/no/such.wav");
  MCHECK(!w.known());
  w.fill(buf.data(), 4800);
  MCHECK(rms_dbfs(buf.data(), 4800) > -20.0);   // a tone instead
  TestSignal s("silence");
  s.fill(buf.data(), 960);
  MCHECK(rms_dbfs(buf.data(), 960) < -170.0);
}

void test_listen() {
  MicTest t;
  std::vector<int16_t> out(2 * 480, 0);
  // no test: nothing
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  t.start(plain());
  std::vector<int16_t> tone(960);
  TestSignal sig("tone:440");
  auto push_ms = [&](int ms) {
    for (int i = 0; i < ms / 20; ++i) {
      sig.fill(tone.data(), tone.size());
      t.push(tone.data(), tone.size());
    }
  };
  // the box off: frames are measured, nothing is queued or played
  push_ms(400);
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  MCHECK(std::all_of(out.begin(), out.end(), [](int16_t x) { return x == 0; }));
  t.set_listen(true, 100);
  MCHECK(t.listening());
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));   // the output's first pull after the box went on
  // less than the delay queued: silence
  push_ms(280);
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  MCHECK(std::all_of(out.begin(), out.end(), [](int16_t x) { return x == 0; }));
  push_ms(40);   // 320 ms queued: it plays
  std::fill(out.begin(), out.end(), int16_t(0));
  MCHECK(t.mix_into(out.data(), 480, 48000, true));
  double e = 0;
  for (int16_t x : out) e += double(x) * double(x);
  const double rms = std::sqrt(e / double(out.size())) / 32768.0;
  MCHECK(rms > 0.15 && rms < 0.26);   // the tone's 0.212 at 100 %
  MCHECK(t.listen_samples() >= 480);
  // write = false: computed, the buffer untouched
  std::fill(out.begin(), out.end(), int16_t(7));
  MCHECK(t.mix_into(out.data(), 480, 48000, false));
  MCHECK(std::all_of(out.begin(), out.end(), [](int16_t x) { return x == 7; }));
  // another rate: 44.1 kHz takes 48/44.1 input samples per output frame
  const uint64_t before = t.listen_samples();
  std::fill(out.begin(), out.end(), int16_t(0));
  MCHECK(t.mix_into(out.data(), 441, 44100, true));
  const uint64_t took = t.listen_samples() - before;
  MCHECK(took >= 479 && took <= 482);
  // the voices' volume: 50 % = x0.25
  t.set_listen(true, 50);
  std::fill(out.begin(), out.end(), int16_t(0));
  MCHECK(t.mix_into(out.data(), 480, 48000, true));
  e = 0;
  for (int16_t x : out) e += double(x) * double(x);
  MCHECK(std::sqrt(e / double(out.size())) / 32768.0 < 0.08);
  // the box off drops what was queued; on again waits for the delay again
  t.set_listen(false, 100);
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  t.set_listen(true, 100);
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  push_ms(100);
  std::fill(out.begin(), out.end(), int16_t(0));
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  // a stop: the box goes off with it, nothing plays, and set_listen does nothing without a test
  push_ms(400);
  t.stop();
  MCHECK(!t.listening());
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  t.set_listen(true, 100);
  MCHECK(!t.listening());
  // running dry after playing counts an underrun and waits for the delay again
  t.start(plain());
  t.set_listen(true, 100);
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
  push_ms(320);
  int plays = 0;
  for (int i = 0; i < 40; ++i) plays += t.mix_into(out.data(), 480, 48000, true) ? 1 : 0;
  MCHECK(plays >= 30 && plays <= 34);   // 320 ms at 10 ms pulls, then dry
  MCHECK(t.listen_underruns() >= 1);
  MCHECK(!t.mix_into(out.data(), 480, 48000, true));
}

}  // namespace

int mic_test_tests() {
  test_rule();
  test_scale_and_meter();
  test_level_path();
  test_listen();
  std::fprintf(stderr, "voice_tests mictest: %s (%d failed checks)\n", g_mt_fail == 0 ? "OK" : "FAILED", g_mt_fail);
  return g_mt_fail;
}

}  // namespace blt2::voice
