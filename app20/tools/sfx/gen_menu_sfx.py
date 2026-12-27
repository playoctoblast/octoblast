#!/usr/bin/env python3
"""gen_menu_sfx.py -- the menu sounds of the app (B1), synthesised from nothing: Python stdlib only, deterministic.

Three candidate sets, three sounds each (focus = the selection moved, confirm = an item was pressed, back = B / Esc / Geri):
  1  "Yumusak tik"  a soft click: a short low-passed noise tick and a quiet sine "pop"
  2  "Chip bip"     a retro chip blip: pulse-wave beeps (one for focus, two rising for confirm, two falling for back)
  3  "Tahta tik"    a wooden tick: a damped modal strike (inharmonic partials with fast decay)
16-bit mono PCM at 22050 Hz, each clip <= 120 ms (< 10 KB as a WAV). Nothing here comes from the game or from any download.

  gen_menu_sfx.py --header app20/sfx/menu_sfx_bank.h     writes the embedded bank (the app reads only this header)
  gen_menu_sfx.py --wav DIR                              writes set<N>_<focus|confirm|back>.wav for listening
  gen_menu_sfx.py --check app20/sfx/menu_sfx_bank.h      exit 1 when the header is not what this script generates
"""
import argparse
import math
import os
import random
import struct
import sys
import wave

RATE = 22050
KINDS = ("focus", "confirm", "back")


def n_of(ms):
    return int(round(RATE * ms / 1000.0))


def env_exp(t, attack, tau):
    """attack ramp (s) then exponential decay with time constant tau (s)"""
    a = min(1.0, t / attack) if attack > 0 else 1.0
    return a * math.exp(-t / tau)


def fade_tail(buf, ms=6, head_ms=1.0):
    """a short linear fade over the last ms so no clip ends on a step, and a 1 ms fade-in so none starts on one"""
    k = min(len(buf), n_of(ms))
    for i in range(k):
        buf[len(buf) - 1 - i] *= i / float(k)
    h = min(len(buf), max(1, n_of(head_ms)))
    for i in range(h):
        buf[i] *= i / float(h)
    return buf


def lowpass(buf, a):
    """one-pole low-pass, a in (0,1]: smaller = darker"""
    y = 0.0
    out = []
    for x in buf:
        y += a * (x - y)
        out.append(y)
    return out


def sine(freq, ms, tau_ms, attack_ms=2.0, glide_to=None):
    n = n_of(ms)
    out = []
    ph = 0.0
    for i in range(n):
        t = i / RATE
        f = freq if glide_to is None else freq + (glide_to - freq) * (i / max(1, n - 1))
        ph += 2 * math.pi * f / RATE
        out.append(math.sin(ph) * env_exp(t, attack_ms / 1000.0, tau_ms / 1000.0))
    return out


def pulse(freq, ms, duty, hold_ms, tau_ms):
    """a chip beep: a pulse wave, flat for hold_ms then a short exponential release"""
    n = n_of(ms)
    out = []
    ph = 0.0
    for i in range(n):
        t = i / RATE
        ph += freq / RATE
        ph -= math.floor(ph)
        v = 2.0 * (1.0 - duty) if ph < duty else -2.0 * duty   # zero-mean pulse (a 25 % duty square has no DC offset)
        g = min(1.0, t / 0.001) * (1.0 if t < hold_ms / 1000.0 else math.exp(-(t - hold_ms / 1000.0) / (tau_ms / 1000.0)))
        out.append(v * g)
    return out


def noise_burst(ms, tau_ms, seed, lp=0.5):
    rnd = random.Random(seed)
    n = n_of(ms)
    raw = [(rnd.random() * 2 - 1) * math.exp(-(i / RATE) / (tau_ms / 1000.0)) for i in range(n)]
    return lowpass(raw, lp)


def modal(partials, ms, seed, noise_amp, noise_tau_ms):
    """a struck wooden block: partials = [(freq, amp, tau_ms)], plus a very short low-passed noise transient"""
    n = n_of(ms)
    out = [0.0] * n
    for f, a, tau in partials:
        for i in range(n):
            t = i / RATE
            out[i] += a * math.sin(2 * math.pi * f * t) * math.exp(-t / (tau / 1000.0))
    nb = noise_burst(ms, noise_tau_ms, seed, 0.35)
    for i in range(n):
        out[i] += noise_amp * nb[i]
    return out


def mix(a, b, delay_ms=0, gain_b=1.0):
    d = n_of(delay_ms)
    n = max(len(a), d + len(b))
    out = [0.0] * n
    for i, v in enumerate(a):
        out[i] += v
    for i, v in enumerate(b):
        out[d + i] += v * gain_b
    return out


def concat(a, b, gap_ms=0):
    return a + [0.0] * n_of(gap_ms) + b


def normalise(buf, peak):
    m = max(1e-9, max(abs(v) for v in buf))
    return [v * peak / m for v in buf]


def to_pcm(buf):
    return [max(-32768, min(32767, int(round(v * 32767)))) for v in buf]


def clip(buf, peak, tail_ms=6):
    return to_pcm(fade_tail(normalise(buf, peak), tail_ms))


def set1():
    # soft click: dark noise tick + a short sine "pop"
    focus = mix(noise_burst(24, 4.0, 11, 0.30), sine(1500, 24, 6.0), 0, 0.45)
    confirm = mix(noise_burst(30, 5.0, 12, 0.35), concat(sine(660, 55, 18.0), sine(990, 70, 24.0), 0), 0, 0.55)
    back = mix(noise_burst(30, 5.0, 13, 0.30), sine(700, 90, 26.0, glide_to=420), 0, 0.55)
    return {"focus": clip(focus, 0.42), "confirm": clip(confirm, 0.50), "back": clip(back, 0.50)}


def set2():
    # chip blip: pulse waves (25 % duty is the thin "NES" colour)
    focus = pulse(1568, 34, 0.25, 12, 9.0)
    confirm = concat(pulse(988, 50, 0.5, 26, 9.0), pulse(1319, 78, 0.5, 40, 14.0), 0)
    back = concat(pulse(784, 50, 0.5, 26, 9.0), pulse(523, 78, 0.5, 40, 14.0), 0)
    return {"focus": clip(focus, 0.26), "confirm": clip(confirm, 0.28), "back": clip(back, 0.28)}


def set3():
    # wooden tick: a block struck at different pitches (focus highest and shortest)
    focus = modal([(1800, 1.0, 11.0), (3100, 0.45, 6.0), (4700, 0.18, 4.0)], 40, 21, 0.35, 3.0)
    confirm = modal([(900, 1.0, 26.0), (1650, 0.55, 15.0), (2700, 0.30, 9.0)], 110, 22, 0.40, 3.5)
    back = modal([(620, 1.0, 30.0), (1180, 0.55, 17.0), (1950, 0.28, 10.0)], 120, 23, 0.40, 3.5)
    return {"focus": clip(focus, 0.46), "confirm": clip(confirm, 0.54), "back": clip(back, 0.54)}


def all_sets():
    return [set1(), set2(), set3()]


def header_text():
    sets = all_sets()
    out = []
    out.append("// app20/sfx/menu_sfx_bank.h -- GENERATED by app20/tools/sfx/gen_menu_sfx.py (B1, menu sounds). Do not edit by hand:")
    out.append("// `python3 app20/tools/sfx/gen_menu_sfx.py --header app20/sfx/menu_sfx_bank.h`; `--check` compares. Three candidate sets,")
    out.append("// three clips each (focus, confirm, back), 16-bit mono PCM at %d Hz, synthesised from nothing (no recording, no download," % RATE)
    out.append("// nothing from the game). Set 1 soft click, set 2 chip blip, set 3 wooden tick.")
    out.append("#pragma once")
    out.append("")
    out.append("#include <cstdint>")
    out.append("")
    out.append("namespace blt2::sfx {")
    out.append("")
    out.append("constexpr int kBankRate = %d;" % RATE)
    out.append("constexpr int kSetCount = 3;")
    out.append("")
    out.append("struct BankClip {")
    out.append("  const int16_t* data;")
    out.append("  uint32_t frames;")
    out.append("};")
    out.append("")
    for si, s in enumerate(sets, 1):
        for k in KINDS:
            pcm = s[k]
            out.append("inline constexpr int16_t k_set%d_%s[%d] = {" % (si, k, len(pcm)))
            for i in range(0, len(pcm), 16):
                out.append("    " + ",".join(str(v) for v in pcm[i:i + 16]) + ",")
            out.append("};")
    out.append("")
    out.append("// [set][kind]: kind 0 focus, 1 confirm, 2 back (MenuSfxKind)")
    out.append("inline constexpr BankClip kBank[kSetCount][3] = {")
    for si in range(1, 4):
        row = ", ".join("{k_set%d_%s, %d}" % (si, k, len(sets[si - 1][k])) for k in KINDS)
        out.append("    {" + row + "},")
    out.append("};")
    out.append("")
    out.append("}  // namespace blt2::sfx")
    out.append("")
    return "\n".join(out)


def write_wavs(d):
    os.makedirs(d, exist_ok=True)
    for si, s in enumerate(all_sets(), 1):
        for k in KINDS:
            p = os.path.join(d, "set%d_%s.wav" % (si, k))
            with wave.open(p, "wb") as w:
                w.setnchannels(1)
                w.setsampwidth(2)
                w.setframerate(RATE)
                w.writeframes(struct.pack("<%dh" % len(s[k]), *s[k]))
            print("%s  %d bytes" % (p, os.path.getsize(p)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--header")
    ap.add_argument("--wav")
    ap.add_argument("--check")
    a = ap.parse_args()
    if not (a.header or a.wav or a.check):
        ap.error("one of --header --wav --check")
    if a.header:
        with open(a.header, "w") as f:
            f.write(header_text())
    if a.wav:
        write_wavs(a.wav)
    if a.check:
        with open(a.check) as f:
            if f.read() != header_text():
                sys.stderr.write("gen_menu_sfx: %s is not what the generator writes\n" % a.check)
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
