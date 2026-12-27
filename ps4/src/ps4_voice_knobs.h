// ps4/src/ps4_voice_knobs.h -- [3.5 PS4-11] what the PS4 program decides about voice chat before it starts the engine, and the
// controller labels the voice screens show. SDL-free and header-only (ps4/tests/voice_knobs_test.cpp).
//
// The Switch reads four tokens from its NRO file name (novoice, voicetone, voiceloop, voice4/voice7); the PS4 has no such name.
// A TEST channel reads the same words from <data>/voice_knobs.txt (and, on the Mac desk twin, from BLT2_PS4_VOICE); a LIVE
// channel ignores both: every player gets voice on, 7 talkers, the real microphone (ruling 153 / 161).
//   novoice    no voice engine at all (as BLT2_VOICE=0 on the desktop; nothing is drawn)
//   voicetone  a 440 Hz test tone instead of the microphone (the engine's own source; the real microphone is never opened)
//   voiceloop  bursts + the engine's loopback (a single-player check of the whole mix path)
//   voice4     four talkers (the way back to 3.0; wins over voice7)
//   portreopen [3.5 PS4-SES-PORT] the audio ports are opened and closed per use as in 03.61 (default: each opened once and kept)
//   fakemic[:HZ[:RATE]]   desk twin and host tests only: the REAL capture path (owner thread, adapter, re-blocking, resampling)
//                         on a fake sceAudioIn that makes a tone (default 440 Hz at 16000 Hz mono); not in the console program
#pragma once

#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include "ps4_pad.h"

namespace blt2::ps4voice {

struct Knobs {
    bool novoice = false;
    bool tone = false;
    bool loop = false;
    int talkers = 7;
    bool portreopen = false;   // [3.5 PS4-SES-PORT]
    bool fakemic = false;
    double fakemic_hz = 440.0;
    unsigned fakemic_rate = 16000;
    std::string why;   // one log line: where each value came from
};

using EnvFn = std::function<const char*(const char*)>;

inline std::vector<std::string> words_of(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

inline void apply_words(Knobs* k, const std::vector<std::string>& words, const char* from) {
    for (const std::string& w : words) {
        if (w == "novoice") k->novoice = true;
        else if (w == "voicetone") k->tone = true;
        else if (w == "voiceloop") k->loop = true;
        else if (w == "voice4") k->talkers = 4;
        else if (w == "portreopen") k->portreopen = true;
        else if (w == "voice7") { if (k->talkers != 4) k->talkers = 7; }
        else if (w.rfind("fakemic", 0) == 0) {
            k->fakemic = true;
            const size_t a = w.find(':');
            if (a != std::string::npos) {
                const size_t b = w.find(':', a + 1);
                const double hz = std::atof(w.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1).c_str());
                if (hz >= 50.0 && hz <= 4000.0) k->fakemic_hz = hz;
                if (b != std::string::npos) {
                    const long r = std::atol(w.substr(b + 1).c_str());
                    if (r == 16000 || r == 48000) k->fakemic_rate = unsigned(r);
                }
            }
        } else {
            continue;   // an unknown word is ignored (a typo never stops the program)
        }
        k->why += std::string(" ") + w + " (" + from + ")";
    }
}

// test_channel false (a live build): the defaults only. file_text = the contents of <data>/voice_knobs.txt ("" = none).
inline Knobs read_knobs(bool test_channel, const std::string& file_text, const EnvFn& env) {
    Knobs k;
    k.why = "defaults: voice on, microphone, 7 talkers";
    if (!test_channel) return k;
    apply_words(&k, words_of(file_text), "voice_knobs.txt");
    if (env) {
        const char* e = env("BLT2_PS4_VOICE");
        if (e) apply_words(&k, words_of(e), "BLT2_PS4_VOICE");
    }
    return k;
}

// The label a PS4 player knows for an SDL game-controller control: L2 / R2 for the triggers, L1 / R1, cross, circle ... (the table
// of ps4_pad.h). "" -> "-" (no pad push-to-talk); an unknown name comes back as it is.
inline std::string ptt_label(const std::string& sdl_name) {
    if (sdl_name.empty()) return "-";
    for (const ps4pad::Row& r : ps4pad::kRows)
        if (sdl_name == r.sdl_name) return r.label;
    return sdl_name;
}

}  // namespace blt2::ps4voice
