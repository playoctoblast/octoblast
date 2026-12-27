// ps4/tests/voice_knobs_test.cpp -- 3.5 PS4-11: ps4/src/ps4_voice_knobs.h (the TEST-channel words, the live defaults, the labels).
#include <cstdio>
#include <map>
#include <string>

#include "ps4_voice_knobs.h"

using namespace blt2::ps4voice;

static int g_fail = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_fail;
}
static EnvFn env_of(const std::map<std::string, std::string>& m) {
    return [m](const char* k) -> const char* {
        auto it = m.find(k);
        return it == m.end() ? nullptr : it->second.c_str();
    };
}

int main() {
    Knobs d = read_knobs(true, "", env_of({}));
    check(!d.novoice && !d.tone && !d.loop && d.talkers == 7 && !d.fakemic, "TEST defaults: voice on, microphone, 7 talkers");
    Knobs l = read_knobs(false, "novoice voicetone voice4", env_of({{"BLT2_PS4_VOICE", "voiceloop"}}));
    check(!l.novoice && !l.tone && !l.loop && l.talkers == 7, "a LIVE build ignores the file and the environment");
    Knobs f = read_knobs(true, "voicetone\nvoice4", env_of({}));
    check(f.tone && f.talkers == 4 && !f.novoice, "the file's words (newline separated) are read");
    Knobs w = read_knobs(true, "voice4 voice7", env_of({}));
    check(w.talkers == 4, "voice4 wins over voice7");
    Knobs e = read_knobs(true, "", env_of({{"BLT2_PS4_VOICE", "novoice,voiceloop"}}));
    check(e.novoice && e.loop, "the environment (the desk twin) with commas");
    Knobs u = read_knobs(true, "voicetoen frobnicate", env_of({}));
    check(!u.tone && u.talkers == 7, "unknown words are ignored");
    Knobs m = read_knobs(true, "fakemic:880:48000", env_of({}));
    check(m.fakemic && m.fakemic_hz == 880.0 && m.fakemic_rate == 48000, "fakemic:HZ:RATE");
    Knobs m2 = read_knobs(true, "fakemic", env_of({}));
    check(m2.fakemic && m2.fakemic_hz == 440.0 && m2.fakemic_rate == 16000, "fakemic defaults: 440 Hz at 16000 Hz");
    Knobs m3 = read_knobs(true, "fakemic:99999:12345", env_of({}));
    check(m3.fakemic && m3.fakemic_hz == 440.0 && m3.fakemic_rate == 16000, "fakemic out-of-range values fall back");
    check(ptt_label("lefttrigger") == "L2" && ptt_label("righttrigger") == "R2", "labels: L2 / R2");
    check(ptt_label("leftshoulder") == "L1" && ptt_label("a") == "cross" && ptt_label("start") == "OPTIONS", "labels: L1, cross, OPTIONS");
    check(ptt_label("") == "-" && ptt_label("weird") == "weird", "no button = '-'; an unknown name as it is");
    std::printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
