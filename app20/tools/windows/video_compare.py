#!/usr/bin/env python3
"""video_compare.py -- 3.7 Y-WINDOWS: the videos of app20/tools/windows/video_run.py made on Windows against the Mac's of the same moments.

  python3 -I video_compare.py WIN_OUT MAC_OUT --out REPORT_DIR      (on the Mac; needs ffmpeg and ffprobe)

Per file: streams, codec, size, picture count, length, colour tags; the picture at 40 matched places (PSNR, both decoded to the same RGB with the
colour matrix the file NAMES, or the one a player assumes when it names none: BT.709 from 720 lines up, else BT.601), the mean of R, G and B, black
pictures; the sound (level, and how much later than the picture it is on Windows). And ruling 133: the digests of every session of both runs. Pictures
of single frames go to REPORT_DIR (ROM-derived: outside git).
"""
import argparse
import array
import glob
import json
import operator
import os
import re
import subprocess
import sys

DS_HZ = 59.8261
FIELDS = ("rng", "scene", "recs", "objs")


def ffprobe(path):
    r = subprocess.run(["ffprobe", "-v", "error", "-count_frames", "-show_streams", "-show_format", "-of", "json", path], capture_output=True, text=True)
    if r.returncode:
        return {"error": r.stderr.strip()[:300]}
    j = json.loads(r.stdout)
    v = next((s for s in j["streams"] if s["codec_type"] == "video"), {})
    a = next((s for s in j["streams"] if s["codec_type"] == "audio"), {})
    return {"codec": v.get("codec_name"), "profile": v.get("profile"), "level": v.get("level"), "size": "%sx%s" % (v.get("width"), v.get("height")), "pix_fmt": v.get("pix_fmt"),
            "frames": int(v.get("nb_read_frames") or 0), "video_s": round(float(v.get("duration") or 0), 3), "start_v": float(v.get("start_time") or 0),
            "start_a": float(a.get("start_time") or 0), "rate": v.get("avg_frame_rate"),
            "colour": "/".join(str(v.get(k)) for k in ("color_range", "color_space", "color_transfer", "color_primaries")),
            "matrix": v.get("color_space"), "h": v.get("height"), "audio": a.get("codec_name"), "hz": a.get("sample_rate"), "channels": a.get("channels"),
            "audio_s": round(float(a.get("duration") or 0), 3), "mb": round(int(j["format"]["size"]) / 1e6, 1),
            "mbit": round(int(j["format"]["bit_rate"]) / 1e6, 1), "faststart": moov_first(path)}


def moov_first(path):
    with open(path, "rb") as f:
        pos, end = 0, os.path.getsize(path)
        while pos + 8 <= end:
            f.seek(pos)
            b = f.read(16)
            n, k = int.from_bytes(b[:4], "big"), b[4:8]
            if k in (b"moov", b"mdat"):
                return k == b"moov"
            pos += int.from_bytes(b[8:16], "big") if n == 1 else max(n, 8)
    return None


def matrix(p):
    m = p.get("matrix")
    if m in ("bt709",):
        return "bt709"
    if m in ("smpte170m", "bt470bg"):
        return "bt601"
    return "bt709" if int(p.get("h") or 0) >= 720 else "bt601"


def to_rgb(p):
    return "scale=in_color_matrix=%s:in_range=tv:out_range=pc:flags=neighbor+accurate_rnd+full_chroma_int,format=gbrp" % matrix(p)


def match(a, b):
    """[(i, j, distance)]: picture i of `a` is picture j of `b`, both going forward. The pictures of one video are not the other's one by one: an
    iteration of the game that is late lasts a different number of pictures on the x86-64 and the arm64 JIT (docs/v37/Y-X64TEKRAR.md), and two
    clips are paused at slightly different sets."""
    ga, gb = ([[p[k] for k in range(5, len(p), 47)] for p in v] for v in (a, b))
    n, near, late = len(ga[0]), 8.0, 1.0      # a pair nearer than `near` earns, a picture only one of the two has costs `late`
    band = abs(len(ga) - len(gb)) + 150 if min(len(ga), len(gb)) > 1000 else max(len(ga), len(gb))   # the clips may be far apart, the others are not
    score, back, best = [0.0] * (len(gb) + 1), [], (0.0, 0, 0)
    for i, x in enumerate(ga):   # the best local alignment
        row, way = [0.0] * (len(gb) + 1), bytearray(len(gb) + 1)
        for j in range(max(0, i - band), min(len(gb), i + band)):
            v = score[j] + near - sum(map(abs, map(operator.sub, x, gb[j]))) / n
            w = 1
            if score[j + 1] - late > v:
                v, w = score[j + 1] - late, 2
            if row[j] - late > v:
                v, w = row[j] - late, 3
            if v > 0:
                row[j + 1], way[j + 1] = v, w
                if v > best[0]:
                    best = (v, i, j)
        score = row
        back.append(way)
    out, i, j = [], best[1], best[2]
    while i >= 0 and j >= 0 and back[i][j + 1]:
        w = back[i][j + 1]
        if w == 1:
            out.append((i, j, sum(map(abs, map(operator.sub, a[i], b[j]))) / len(a[i])))
        i, j = i - (w != 3), j - (w != 2)
    return out[::-1]


def pick(pairs, n=40):
    """n pairs over the whole length, of pictures that move (one that differs from its neighbours cannot be matched wrongly), the closest ones"""
    size = max(1, len(pairs) // n)
    return [min(pairs[k:k + size], key=lambda p: p[2]) for k in range(0, len(pairs) - size + 1, size)]


def psnr(win, mac, pw, pm, pairs, out):
    log = os.path.join(out, "psnr.txt")
    if os.path.exists(log):
        os.remove(log)
    sel = [[], []]
    for i, j, _ in pairs:
        if not sel[1] or j > sel[1][-1]:   # one picture each
            sel[0].append(i)
            sel[1].append(j)
    cut = ["select='%s',settb=1/60,setpts=N" % "+".join("eq(n\\,%d)" % k for k in v) for v in sel]
    subprocess.run(["ffmpeg", "-v", "error", "-threads", "4", "-i", win, "-i", mac, "-lavfi", "[0:v]%s,%s[a];[1:v]%s,%s[b];[a][b]psnr=stats_file=psnr.txt" %
                    (cut[0], to_rgb(pw), cut[1], to_rgb(pm)), "-f", "null", "-"], cwd=out, check=True)
    v = []
    for ln in open(log):
        m = re.search(r"psnr_avg:(\S+)", ln)
        v.append(99.0 if m[1] == "inf" else float(m[1]))
    t = sorted(v)
    return {"pictures": len(v), "median": round(t[len(t) // 2], 1), "mean": round(sum(v) / max(1, len(v)), 1), "worst": round(t[0], 1)} if v else {"pictures": 0, "median": 0}


def tiny(path, p):
    """every picture as 32x32 RGB means"""
    r = subprocess.run(["ffmpeg", "-v", "error", "-threads", "4", "-i", path, "-vf", to_rgb(p) + ",scale=32:32:flags=area,format=rgb24", "-fps_mode", "passthrough", "-f", "rawvideo", "-"],
                       stdout=subprocess.PIPE, check=True).stdout
    n = 32 * 32 * 3
    return [r[i:i + n] for i in range(0, len(r) - n + 1, n)]


def means(pics):
    t = [0, 0, 0]
    for b in pics:
        for c in range(3):
            t[c] += sum(b[c::3])
    return [round(x / max(1, len(pics) * 1024), 1) for x in t]


def pcm(path):
    b = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-vn", "-ac", "1", "-ar", "8000", "-f", "s16le", "-"], stdout=subprocess.PIPE, check=True).stdout
    v = array.array("h")
    v.frombytes(b[:len(b) // 2 * 2])
    return v


def fit(a, b, pairs):
    """the sound against the PICTURE: around matched pictures, how much later (ms) the Windows sound is than the Mac's; (median lag, median
    correlation, places, places within 25 ms) on 8 kHz samples, one second each, +-300 ms (by chance one place in twelve is within 25 ms)"""
    lags, corrs = [], []
    for i, j, _ in pairs[1:-1:3]:
        s, t = round(i * 8000 / DS_HZ) - 4000, round(j * 8000 / DS_HZ) - 4000
        if s < 0 or t < 2400 or s + 8000 > len(a) or t + 10400 > len(b):
            continue
        x = a[s:s + 8000:2]
        ex = sum(q * q for q in x) ** .5

        def corr(k):
            y = b[t + k:t + k + 8000:2]
            return sum(p * q for p, q in zip(x, y)) / max(1.0, ex * sum(q * q for q in y) ** .5)
        c, k = max((corr(k), k) for k in range(-2400, 2401, 2))
        lags.append(-k / 8)
        corrs.append(c)
    if not lags:
        return None, None, 0, 0
    return round(sorted(lags)[len(lags) // 2], 1), round(sorted(corrs)[len(corrs) // 2], 3), len(lags), sum(abs(v) < 25 for v in lags)


def rms(v):
    return round((sum(x * x for x in v) / max(1, len(v))) ** .5)


def digests(d):
    out = {}
    for p in sorted(glob.glob(os.path.join(d, "dig_*"))):
        rows = {}
        for ln in open(p).read().split("\n")[:-1]:
            q = ln.split()
            if len(q) >= 5 and q[0] == "D":
                rows[(int(q[2]), int(q[3]))] = dict(x.split("=", 1) for x in q[4:] if "=" in x)
        out[os.path.basename(p)] = rows
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("win")
    ap.add_argument("mac")
    ap.add_argument("--out", required=True)
    ap.add_argument("--only", default="")
    ap.add_argument("--no-video", action="store_true")
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    os.makedirs(a.out, exist_ok=True)
    res, bad = {}, 0
    names = [] if a.no_video else sorted(os.path.basename(p) for p in glob.glob(os.path.join(a.win, "videos", "*.mp4")) if a.only in p)
    for n in names:
        w, m = os.path.abspath(os.path.join(a.win, "videos", n)), os.path.abspath(os.path.join(a.mac, "videos", n))
        pw = ffprobe(w)
        r = res[n] = {"win": pw}
        if "error" in pw or not os.path.exists(m):
            r["note"] = "cannot be read" if "error" in pw else "no Mac video"
            bad += 1
            print(n, r)
            continue
        pm = r["mac"] = ffprobe(m)
        tw, tm = tiny(w, pw), tiny(m, pm)
        r["black_win"], r["black_mac"] = (sum(max(b) < 8 for b in t) for t in (tw, tm))
        pairs = match(tw, tm)
        r["matched"], r["distance"] = len(pairs), round(sorted(p[2] for p in pairs)[len(pairs) // 2], 2)
        pairs = pick(pairs)
        tw, tm = [tw[p[0]] for p in pairs], [tm[p[1]] for p in pairs]
        r["rgb_win"], r["rgb_mac"] = means(tw), means(tm)
        r["psnr"] = psnr(w, m, pw, pm, pairs, a.out)
        sw, sm = pcm(w), pcm(m)
        r["rms_win"], r["rms_mac"] = rms(sw), rms(sm)
        r["lag_ms"], r["corr"], r["sound_places"], r["in_step"] = fit(sw, sm, pairs)
        for tag, path, p in (("win", w, pw), ("mac", m, pm)):
            for k, at in enumerate(pairs[len(pairs) * q // 4][tag == "mac"] for q in (1, 3)):
                subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", path, "-vf", "select=eq(n\\,%d),%s,scale=-2:'min(1080,ih)'" % (at, to_rgb(p)), "-frames:v", "1", "-fps_mode", "passthrough",
                                os.path.join(a.out, "%s_%s_%d.png" % (n[:-4], tag, k))], check=True)
        # the music runs on by the pictures, so late iterations put it at another place: only a video without music (_effects) is held to the lag
        # the picture count differs by the late iterations only; the length must be the count's, the sound as long as the picture
        ok = (pw["codec"], pw["size"], pw["audio"], pw["colour"]) == ("h264", pm["size"], "aac", pm["colour"]) and abs(pw["frames"] / pm["frames"] - 1) < .12 and \
            abs(pw["video_s"] - pw["frames"] / DS_HZ) < .05 and abs(pw["audio_s"] - pw["video_s"]) < .06 and abs(pw["start_v"] - pw["start_a"]) < .001 and r["matched"] > 200 and r["psnr"]["median"] > 30 and \
            all(abs(x - y) < 2 for x, y in zip(r["rgb_win"], r["rgb_mac"])) and abs(r["black_win"] - r["black_mac"]) < 10 and \
            (abs(r["rms_win"] / max(1, r["rms_mac"]) - 1) < .15) and ("_effects" not in n or (r["sound_places"] >= 8 and r["in_step"] * 2 > r["sound_places"] and abs(r["lag_ms"]) < 25))
        r["ok"] = ok
        bad += not ok
        print("%s %s\n   win %s\n   mac %s\n   %s" % ("ok  " if ok else "FAIL", n, json.dumps(pw), json.dumps(pm), json.dumps({k: v for k, v in r.items() if k not in ("win", "mac")})), flush=True)
    dw, dm = digests(a.win), digests(a.mac)
    ref = {}
    for d in dm.values():
        ref = d if len(d) > len(ref) else ref
    sets = differ = alien = 0
    for name, d in list(dw.items()) + list(dm.items()):
        for k, f in d.items():
            sets += 1
            if k not in ref:
                alien += 1
            elif any(f.get(x) != ref[k].get(x) for x in FIELDS):
                differ += 1
    longest = max((len(d) for d in dw.values()), default=0)
    res["digests"] = {"sessions_win": len(dw), "sessions_mac": len(dm), "whole_win": longest, "whole_mac": len(ref), "sets": sets, "differ": differ, "not_in_reference": alien}
    ok = sets > 0 and differ == 0 and alien == 0 and longest == len(ref)
    bad += not ok
    print("%s ruling 133: %s" % ("ok  " if ok else "FAIL", json.dumps(res["digests"])))
    with open(os.path.join(a.out, "compare.json"), "w") as f:
        json.dump(res, f, indent=1)
    print("VIDEO_COMPARE %s (%d files, %d bad)" % ("FAIL" if bad else "PASS", len(names), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
