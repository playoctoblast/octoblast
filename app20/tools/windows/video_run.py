#!/usr/bin/env python3
"""video_run.py -- 3.7 Y-WINDOWS: every video type of the replay player on the REAL app, the same run on Windows (in the VM) and on the Mac.

One app, headless, silent, its own data folder, driven only through its own command and status files (BLT2_AUTO_CMD, BLT2_AUTO_STATUS: no port, no keys, no clicks, no server). Standard
library only and no import of the other gates, because the VM has only this file (python3 of MSYS2 MINGW64). tools/anlar_video_gate.py and
tools/ozet_gate.py stay the Mac's gates; this one makes the FILES that app20/tools/windows/video_compare.py compares between the two machines.

  python3 -I video_run.py --bin blt2 --rom ROM.nds --out OUT (--device F.blt2rep | --server-file ID.b5r) [--cases a,b] [--n 3]

  analysis   «Analiz»: the whole replay, headless (its digest is the whole playback's, ruling 133; its time is reported, not judged)
  clip       «Paylaş» at the first marked moment: framed and bare, Standart and Yüksek
  moments    «Video oluştur» of --n marked moments: framed with captions, bare with captions, bare plain; Standart and Yüksek
  summary    «Maç özeti»: framed and bare, Standart and Yüksek (framed)
  cancel     a job cancelled after some seconds leaves no file
  badpath    the video folder cannot be written (--bad-dir): the job ends `failed`, no file, and the card's picture is kept
OUT/result.json; the .mp4 files in OUT/videos; the digests OUT/dig_*. All of it is ROM-derived: keep it outside git, no names are printed.
"""
import argparse
import ctypes
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time

os.environ.setdefault("BLT2_TEST_NO_PADS", "1")   # [3.7 X-ARAC, A-005] test apps open no game controller

WIN = os.name == "nt"


def peak_mb(pid):
    """(peak resident, peak private) of a process, MB."""
    if not WIN:
        try:
            r = subprocess.run(["ps", "-o", "rss=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()
        except OSError:   # sandbox-exec refuses ps: no number
            return 0, None
        return round(float(r or 0) / 1024), None

    class Pmc(ctypes.Structure):
        _fields_ = [("cb", ctypes.c_uint32), ("faults", ctypes.c_uint32)] + [(n, ctypes.c_size_t) for n in (
            "peak_ws", "ws", "qpp", "qp", "qpnp", "qnp", "pagefile", "peak_pagefile")]
    k = ctypes.windll.kernel32
    k.OpenProcess.restype = ctypes.c_void_p
    h = k.OpenProcess(0x1000 | 0x10, 0, pid)
    c = Pmc()
    c.cb = ctypes.sizeof(c)
    ok = h and ctypes.windll.psapi.GetProcessMemoryInfo(ctypes.c_void_p(h), ctypes.byref(c), c.cb)
    if h:
        k.CloseHandle(ctypes.c_void_p(h))
    return (round(c.ws / 1048576), round(c.pagefile / 1048576)) if ok else (0, 0)


class Memory:
    def __init__(self, pid):
        self.pid, self.rss, self.private, self.stop = pid, 0, 0, threading.Event()
        self.t = threading.Thread(target=self.run, daemon=True)
        self.t.start()

    def run(self):
        while not self.stop.wait(0.5):
            a, b = peak_mb(self.pid)
            self.rss, self.private = max(self.rss, a), max(self.private, b or 0)

    def end(self):
        self.stop.set()
        self.t.join()
        return {"rss_mb": self.rss, "private_mb": self.private or None}


class App:
    def __init__(self, a, name, extra):
        self.a, self.dir = a, os.path.join(a.out, name)
        os.makedirs(self.dir, exist_ok=True)
        sj = os.path.join(self.dir, "launcher_settings.json")
        if not os.path.exists(sj):
            with open(sj, "w", encoding="utf-8") as f:
                json.dump({"sound": False, "rom_path": os.path.abspath(a.rom)}, f)
        self.status, self.cmds = os.path.join(self.dir, "status.jsonl"), os.path.join(self.dir, "cmd.txt")
        env = dict(os.environ, BLT2_CONFIG_DIR=self.dir, BLT2_AUTO_CMD=self.cmds, BLT2_AUTO_STATUS=self.status, BLT2_NO_EXTERNAL_OPEN="1",
                   BLT2_ROM=os.path.abspath(a.rom), BLT2_ASSETS_DIR=os.path.abspath(a.assets), BLT2_UI_SHOT_DIR=os.path.join(a.out, "shots"),
                   BLT2_INTERNET_SERVER="127.0.0.1:9", SDL_AUDIODRIVER="dummy",
                   SDL_VIDEODRIVER="dummy", BLT2_AUTO_ANALYSIS="off", SDL_MAC_BACKGROUND_APP="1",
                   BLT2_RUNNER_ENV=",".join(["BLT2_AUDIO_MUTE=1", "BLT2_TEST_NOFOCUS=1",
                                             "BLT2_REPLAY_DIGEST=" + os.path.join(a.out, "dig_%s_{kind}_{seq}.txt" % name)]))
        env.update(extra)
        self.log = open(os.path.join(a.out, name + ".log"), "ab")
        self.proc = subprocess.Popen([os.path.abspath(a.bin), "--size", "1280x720", "--quiet", "--headless"], env=env, stdout=self.log,
                                     stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        time.sleep(3.0)
        if self.proc.poll() is not None:
            raise RuntimeError("the app did not start (exit %s)" % self.proc.poll())

    def cmd(self, line):
        """hand `line` to the app; returns when it has taken the file"""
        tmp = self.cmds + ".new"
        with open(tmp, "w", encoding="utf-8") as f:
            f.write(line + "\n")
        os.replace(tmp, self.cmds)
        for _ in range(600):
            if not os.path.exists(self.cmds):
                return
            if self.proc.poll() is not None:
                raise RuntimeError("the app ended (exit %s)" % self.proc.poll())
            time.sleep(0.1)
        raise RuntimeError("the app does not take commands")

    def events(self, name):
        out = []
        try:
            with open(self.status, encoding="utf-8", errors="replace") as f:
                for ln in f:
                    if not ln.endswith("\n") or name not in ln:
                        continue
                    try:
                        o = json.loads(ln)
                    except ValueError:
                        continue
                    if o.get("event") == name:
                        d = o.get("detail")
                        out.append(json.loads(d) if isinstance(d, str) and d[:1] in "{[" else (d or {}))
        except OSError:
            pass
        return out

    def do(self, line, names, timeout):
        """send `line`; the first new event of `names` as (name, detail)"""
        n0 = {n: len(self.events(n)) for n in names}
        self.cmd(line)
        return self.after(n0, timeout)

    def after(self, n0, timeout):
        t0 = time.time()
        while time.time() - t0 < timeout:
            for n, k in n0.items():
                ev = self.events(n)
                if len(ev) > k:
                    return n, ev[k]
            if self.proc.poll() is not None:
                return "exit", {"rc": self.proc.returncode}
            time.sleep(0.2)
        return None, {}

    def at_set(self):
        """the last set in the newest replay digest"""
        fs = glob.glob(os.path.join(self.a.out, "dig_x_*"))
        if not fs:
            return 0
        with open(max(fs, key=os.path.getmtime), "rb") as f:
            f.seek(max(0, os.path.getsize(f.name) - 2000))
            q = [ln.split() for ln in f.read().decode("ascii", "replace").split("\n")[1:-1]]
        return max((int(p[3]) for p in q if len(p) > 4 and p[0] == "D"), default=0)

    def quit(self):
        try:
            self.cmd("quit")
        except (OSError, RuntimeError):
            pass
        try:
            return self.proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            return "killed"


RES = {"os": sys.platform, "jobs": [], "checks": []}


def check(name, ok, value=None):
    RES["checks"].append({"check": name, "ok": bool(ok), "value": value})
    print(("  ok    " if ok else "  FAIL  ") + name + ("" if ok or value is None else "  -> " + json.dumps(value)[:600]), flush=True)
    return ok


def job(x, how, line, start, refuse, cancel_after=0, timeout=3600):
    n1 = {"replay_clip_end": len(x.events("replay_clip_end"))}
    mem, t0 = Memory(x.proc.pid), time.time()
    for _ in range(120):   # a server recording boots the game first: on a slow machine the view is up long before the replay runs
        n, ev = x.do(line, [start, refuse], 60)
        if n != refuse or ev.get("error") != "the replay has not started":
            break
        time.sleep(5.0)
    if n != start:
        r = {"how": how, "refused": ev, "memory": mem.end()}
        RES["jobs"].append(r)
        return r
    if cancel_after:
        time.sleep(cancel_after)
        x.cmd("replay_export_cancel")
    _, end = x.after(n1, timeout)
    out = ev.get("out") or ""
    window = None   # the clip's first and last set: the two machines pause at different sets, video_compare.py lines the clips up with it
    if start == "replay_clip":
        with open(os.path.join(x.a.out, "x.log"), encoding="utf-8", errors="replace") as f:
            w = re.findall(r"\[clip\] window \[(\d+),(\d+)\]\.\.\[(\d+),(\d+)\]", f.read())
        window = [int(v) for v in w[-1]] if w else None
    r = {"how": how, "end": end.get("state"), "error": end.get("error"), "lowered": end.get("lowered"), "seconds": round(time.time() - t0, 1),
         "job_s": end.get("elapsed_s"), "frames": end.get("frames"), "file": os.path.basename(out), "bytes": os.path.getsize(out) if os.path.exists(out) else 0,
         "window": window, "parts": ev.get("parts"), "pieces": ev.get("pieces"), "moments": ev.get("moments"), "memory": mem.end()}
    if r["bytes"]:
        named = os.path.join(os.path.dirname(out), how + ".mp4")
        os.replace(out, named)
        r["file"] = how + ".mp4"
    r["left"] = os.path.exists(out)
    RES["jobs"].append(r)
    return r


def made(x, how, line, start, refuse):
    r = job(x, how, line, start, refuse)
    check("%s: done, %s bytes, %s s, %s MB" % (how, r.get("bytes"), r.get("seconds"), r["memory"]["rss_mb"]), r.get("end") == "done" and r["bytes"] > 0 and not r["lowered"], r)
    return r


def main():
    ap = argparse.ArgumentParser()
    for n in ("bin", "rom", "out", "assets"):
        ap.add_argument("--" + n, required=True)
    ap.add_argument("--device")
    ap.add_argument("--server-file", dest="server_file")
    ap.add_argument("--cases", default="clip,moments,summary,cancel")
    ap.add_argument("--n", type=int, default=3)
    ap.add_argument("--filter", default="xbrz")
    ap.add_argument("--clip-dir", dest="clip_dir", default=None)
    ap.add_argument("--bad-dir", dest="bad_dir", default=None)
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    vids = os.path.abspath(a.clip_dir) if a.clip_dir else os.path.join(a.out, "videos")
    for d in (a.out, vids, os.path.join(a.out, "shots")):
        os.makedirs(d, exist_ok=True)
    cases = a.cases.split(",")
    x = None
    try:
        x = App(a, "x", {"BLT2_CLIP_DIR": vids, "BLT2_VIDEO_DIR": vids, "BLT2_SUMMARY_AUDIT": os.path.join(a.out, "summary_audit.csv")})
        x.cmd("replays")
        time.sleep(1.5)
        src = a.device or a.server_file
        d = os.path.join(x.dir, "replays" if a.device else "server_replays")
        os.makedirs(d, exist_ok=True)
        f = os.path.join(d, "test.blt2rep" if a.device else os.path.basename(src))
        shutil.copyfile(src, f)
        if a.server_file and os.path.exists(src[:-4] + ".b5t"):
            shutil.copyfile(src[:-4] + ".b5t", f[:-4] + ".b5t")
        x.cmd("replays")
        time.sleep(1.5)
        t0 = time.time()
        n0 = {"replay_analysis_end": len(x.events("replay_analysis_end")), "replay_analysis_failed": len(x.events("replay_analysis_failed"))}
        x.cmd(("replay_analyse " if a.device else "replay_analyse_file ") + f)
        n, e = x.after(n0, 3600)
        x.cmd("replay_analyse_close")
        RES["analysis"] = {"state": e.get("state"), "error": e.get("error"), "seconds": round(time.time() - t0, 1), "facts": e.get("facts")}
        check("analysis done in %.1f s" % RES["analysis"]["seconds"], n == "replay_analysis_end" and e.get("state") == "done", e)
        time.sleep(1.0)

        def play():
            x.cmd(("replay_play " if a.device else "spectate_file ") + f)
            t1 = time.time()
            while time.time() - t1 < 300:
                if x.do("replay_highlights", ["replay_highlights"], 10)[1].get("rows"):
                    time.sleep(3.0)
                    return True
                time.sleep(0.5)
            return False

        def back(run=0.0):
            """«Tekrara dön»; `run`: the seconds the view needed to run to the moment the first time (the next clip is cut around it; the digest is
            written in big pieces, so a paused view cannot be asked where it stands)"""
            n1 = {"replay_clip_resumed": len(x.events("replay_clip_resumed"))}
            x.do("replay_clip_resume", ["replay_clip_resume"], 30)
            if run:   # the event says that the jump began; the view then runs forward to the moment and waits there
                check("«Tekrara dön»: the view runs to the moment", x.after(n1, 900)[0] == "replay_clip_resumed")
                time.sleep(1.3 * run)
            time.sleep(4.0)

        if {"clip", "moments", "cancel", "badpath"} & set(cases):
            check("the replay plays", play())
            rows = x.do("replay_highlights", ["replay_highlights"], 10)[1].get("rows") or []
            RES["rows"] = [{k: r.get(k) for k in ("round", "start", "star")} for r in rows]
            rounds = sorted({r["round"] for r in rows})
            pick = [next(i for i, r in enumerate(rows) if r["round"] == q) for q in rounds[:a.n]]
            RES["marked"] = pick
        if "clip" in cases:
            # nearly the same moment on both machines: a jump to the marked row, paused some seconds later
            x.cmd("replay_highlight %d" % pick[-1])
            # paused some sets behind the moment on both machines (a slow one needs minutes to get there): the sets are read from the digest
            goal, t2 = rows[pick[-1]]["start"][1] + 300, time.time()
            while x.at_set() < goal and time.time() - t2 < 900:
                time.sleep(0.3)
            x.cmd("replay_pause")
            ran = time.time() - t2
            time.sleep(1.0)
            for q in ("", "high "):
                for fr in ("framed", "bare"):
                    made(x, "clip_%s_%s" % (fr, "yuksek" if q else "standart"), "replay_clip %s%s %s" % (q, a.filter, fr), "replay_clip", "replay_clip_failed")
                    back(run=ran)
        if "moments" in cases:
            x.cmd("replay_mark clear")
            for i in pick:
                x.do("replay_mark %d" % i, ["replay_mark"], 10)
            for q in ("", "high "):
                for fr, cap, fil in (("framed", "captions", a.filter), ("bare", "captions", a.filter), ("bare", "plain", "standard")):
                    made(x, "moments_%s_%s_%s" % (fr, cap, "yuksek" if q else "standart"), "replay_mark_video %s%s %s %s" % (q, fil, fr, cap), "replay_moments", "replay_moments_failed")
                    back()
            # the game's effects alone: they belong to what is seen, the music only runs on (video_compare.py: is the sound in step with the picture)
            made(x, "moments_bare_effects", "replay_mark_video standard bare plain 0 100", "replay_moments", "replay_moments_failed")
            back()
        if "cancel" in cases:
            x.cmd("replay_mark clear")
            for i in pick:
                x.do("replay_mark %d" % i, ["replay_mark"], 10)
            back0 = {"replay_clip_resume": len(x.events("replay_clip_resume"))}
            r = job(x, "cancel", "replay_mark_video %s framed captions" % a.filter, "replay_moments", "replay_moments_failed", cancel_after=6)
            check("cancelled: no file stays", r.get("end") == "cancelled" and not r["left"] and not r["bytes"], r)
            check("cancelled: the replay is back", x.after(back0, 30)[1].get("playing") is True)
            time.sleep(8.0)
        if cases != ["summary"]:
            x.cmd("replay_exit")
            time.sleep(4.0)
        if "summary" in cases:
            target = f if a.device else "server:" + os.path.basename(f)[:-4]
            for q, fr in (("", "framed"), ("", "bare"), ("high ", "framed")):
                how = "summary_%s_%s" % (fr, "yuksek" if q else "standart")
                made(x, how, "replay_summary %s %s%s %s captions" % (target, q, a.filter, fr), "replay_summary", "replay_summary_failed")
                if os.path.exists(os.path.join(a.out, "summary_audit.csv")):
                    shutil.copyfile(os.path.join(a.out, "summary_audit.csv"), os.path.join(a.out, how + ".csv"))
                x.cmd("replay_export_close")
                time.sleep(1.0)
        check("the app ended by itself", x.quit() == 0)
        x = None
        if a.bad_dir:
            x = App(a, "x", {"BLT2_CLIP_DIR": a.bad_dir, "BLT2_VIDEO_DIR": a.bad_dir})
            x.cmd("replays")
            time.sleep(1.5)
            for q in ("", "high "):
                how = "badpath_" + ("yuksek" if q else "standart")
                r = job(x, how, "replay_summary %s %s%s framed captions" % (f if a.device else "server:" + os.path.basename(f)[:-4], q, a.filter), "replay_summary", "replay_summary_failed")
                check("%s: failed with a message, no file" % how, r.get("end") == "failed" and r.get("error") and not r["left"] and not r["bytes"], r)
                print("        " + str(r.get("error")), flush=True)
                x.cmd("shot " + how)
                x.cmd("replay_export_close")
                time.sleep(1.0)
            RES["bad_dir_left"] = os.listdir(a.bad_dir) if os.path.isdir(a.bad_dir) else None
            check("the app ended by itself (2)", x.quit() == 0)
            x = None
    except Exception as e:   # noqa: BLE001
        import traceback
        traceback.print_exc()
        check("no exception", False, repr(e))
    finally:
        if x is not None:
            x.quit()
    RES["digests"] = sorted(os.path.basename(p) for p in glob.glob(os.path.join(a.out, "dig_*")))
    with open(os.path.join(a.out, "result.json"), "w", encoding="utf-8") as f:
        json.dump(RES, f, indent=1)
    bad = sum(1 for c in RES["checks"] if not c["ok"])
    print("VIDEO_RUN %s (%d checks, %d failed)" % ("FAIL" if bad else "PASS", len(RES["checks"]), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
