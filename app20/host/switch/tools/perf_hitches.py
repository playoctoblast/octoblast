#!/usr/bin/env python3
# app20/host/switch/tools/perf_hitches.py -- [v3.1 XBRZDEF] (docs/v31/w1_XBRZDEF.md section 5): what the long frames of a
# Switch perf CSV (sw2d_perf.h: one line per host frame, microseconds) are made of. Reads only the CSVs; run it on this Mac
# (never on the Air / a console):
#
#   python3 -I app20/host/switch/tools/perf_hitches.py <dir>/logs/sw2d_perf_*.csv
#
# Per CSV, over the match frames after the first 60 (the boot frames and first draws):
#   - the share of frames whose loop (tick start .. end of the swap, without the pacer's wait) is over 16.7 / 20 ms;
#   - the frames over 20 ms by cause:
#       wrap     the beat of the audio-paced emulation (DS 59.826 Hz x the audio device's 32728 / 32728.5 Hz = 59.825 Hz)
#                against the 60 Hz display: the loop switches between a pacer-locked phase (short loops, the session's
#                audio pacer waits after the swap) and a display-locked phase (loops ~16.6 ms: the frame's first draw into
#                framebuffer 0 waits for a back buffer). At the switch back to display-locked one frame's clear waits up
#                to a whole display period, and one display refresh shows the previous picture again. Expected once per
#                1 / (60 - 59.825) = 5.7 s = 343 frames (not every wrap makes a loop over 20 ms);
#       prof1hz  a swap of 2-20 ms in a once-a-second series (a neighbour 56-65 frames away): the pass profiler's log line
#                and fflush to the SD card inside the swap's timing (xbrzprof NROs before XBRZDEF);
#       swapbig  a swap of 20 ms or more (on 9 Nov all of them sat on the profiler's series: a slow SD card write);
#       emu      the emulation step more than 6 ms over its median;
#       other    the rest;
#   - every phase wrap (the 15-frame median loop jumps by more than 2.5 ms) and their spacing.
import csv
import statistics as st
import sys


def rows(path):
    with open(path, newline="") as f:
        return [{k: int(v) for k, v in r.items()} for r in csv.DictReader(f)]


def analyse(path):
    allr = [r for r in rows(path) if r.get("match", 1) == 1]
    R = allr[60:]
    n = len(R)
    if n < 400:
        print(f"{path}: {n} match frames after the first 60: too few")
        return
    K = 15
    loop = [r["loop_us"] for r in R]
    draw = [r["draw_us"] for r in R]
    med_emu = st.median(r["emu_us"] for r in R)
    spikes = [i for i, r in enumerate(R) if 2000 < r["swap_us"] < 20000]
    sset = set(spikes)
    prof = {i for i in spikes if any((i + d) in sset or (i - d) in sset for d in range(56, 66))}
    cls = {"wrap": 0, "prof1hz": 0, "swapbig": 0, "emu": 0, "other": 0}
    for i, r in enumerate(R):
        if r["loop_us"] <= 20000:
            continue
        before = st.median(draw[max(0, i - K):i]) if i else draw[0]
        after = st.median(draw[i + 1:i + 1 + K]) if i + 1 < n else draw[-1]
        if r["swap_us"] >= 20000:
            c = "swapbig"
        elif i in prof:
            c = "prof1hz"
        elif r["emu_us"] > med_emu + 6000:
            c = "emu"
        elif r["swap_us"] < 2000 and after > before + 2000:
            c = "wrap"
        else:
            c = "other"
        cls[c] += 1
    o167 = sum(1 for x in loop if x > 16700)
    o20 = sum(cls.values())
    wraps, i = [], K
    while i < n - K:
        if st.median(loop[i + 1:i + 1 + K]) - st.median(loop[i - K:i]) > 2500:
            wraps.append(i)
            i += 120
        else:
            i += 1
    gaps = [b - a for a, b in zip(wraps, wraps[1:])]
    secs = n / 59.825
    print(f"{path}")
    print(f"  {n} match frames ({secs:.0f} s): loop > 16.7 ms {100 * o167 / n:.2f} %, > 20 ms {o20} ({100 * o20 / n:.2f} %): "
          + ", ".join(f"{k} {v}" for k, v in cls.items()))
    print(f"  swap 2-20 ms in a 1 Hz series: {len(prof)} ({len(prof) / secs * 60:.1f} per minute); swaps >= 20 ms: "
          f"{sum(1 for r in R if r['swap_us'] >= 20000)}")
    if gaps:
        print(f"  phase wraps: {len(wraps)}, spacing median {st.median(gaps):.0f} frames ({st.median(gaps) / 59.825:.1f} s; "
              f"the beat of 59.825 Hz on 60.000 Hz: 343 frames, 5.7 s)")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__ or "usage: perf_hitches.py CSV...")
    for p in sys.argv[1:]:
        analyse(p)
