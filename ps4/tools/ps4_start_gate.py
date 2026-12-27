#!/usr/bin/env python3
"""ps4_start_gate.py -- [3.7 X-KONSOL H-128] the PS4 program's Mac desk twin while a game's session is built (no console, 127.0.0.1 only).

The twin (ps4/src/main_ps4.cpp built for this Mac, ps4/tools/ps4_desk_station.sh) answers its automation port once per drawn frame, so the
longest time between two answers is how long the picture stood still. BLT2_PS4_HOST_BUILD_MS makes the build of a session take 5 s more, on
the thread that builds it (a console's slow build; an older twin ignores it).

  still   a one-player game with the Mac's own build time: the longest stop of the picture; also run against an older twin (--old)
  slow    the same with 5 s: frames keep coming, then the game runs
  leave   one press each of the d-pad and circle on "Vazgec" of the opening screen while it is built: Ana ekran at once; started again right
          away, the second game comes and the first never does
  fail    the game image goes away while the session is built: the app says so and starts the next game when it is back
  quit    the app is closed while the session is built: a clean end (exit 0, no session marker left)

python3 -I ps4/tools/ps4_start_gate.py --ps4-bin <host build>/blt2_app20_ps4.elf --rom ROM --bios-dir DIR --out OUT --port P [--old]
(P, P + 1 lobby, P + 2 the session's debug port: the job's port block). --old: only `still`, for a twin of before this job. Exit 1 on FAIL.
"""
import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import ps4_menu_sfx_desk as D   # noqa: E402  (check, cmd, wait)

check, cmd = D.check, D.cmd


class Twin:
    def __init__(self, args, label, build_ms):
        self.port, self.dir = args.port, os.path.join(args.out, label)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.rom = os.path.join(self.dir, "game.nds")   # its own link, so that `fail` can take it away
        os.symlink(os.path.abspath(args.rom), self.rom)
        env = dict(os.environ)
        env.update({"BLT2_CONFIG_DIR": self.dir, "PS4_DESK_BIN": os.path.abspath(args.ps4_bin), "PS4_DESK_ROM": self.rom,
                    "PS4_DESK_BIOS": os.path.abspath(args.bios_dir), "PS4_DESK_ASSETS": os.path.join(ROOT, "app20", "assets"),
                    "BLT2_APP_DEBUG_PORT": str(self.port), "BLT2_PS4_HOST_VPADS": "1", "BLT2_LOBBY_PORT": str(self.port + 1),
                    "BLT2_RUNNER_DEBUG_PORT": str(self.port + 2), "BLT2_NO_EXTERNAL_OPEN": "1",
                    "BLT2_RUNNER_ENV": "BLT2_AUDIO_MUTE=1,BLT2_TEST_NOFOCUS=1", "BLT2_PS4_HOST_BUILD_MS": str(build_ms)})
        self.log = open(os.path.join(self.dir, "twin.log"), "w")
        self.p = subprocess.Popen(["/bin/bash", D.STATION], env=env, stdout=self.log, stderr=subprocess.STDOUT)
        D.wait(lambda: cmd(self.port, "ping"), 60)
        D.wait(lambda: self.state().get("state") == "home", 30)
        time.sleep(2)

    def state(self):
        return cmd(self.port, "state") or {}

    def events(self, name):
        return [e for e in (cmd(self.port, "events") or {}).get("events", []) if e["event"] == name]

    def watch(self, until, limit):
        """asks for the state all the time: (the state `until` accepted, the longest time to an answer, frames drawn, the screens seen)"""
        t0, longest, first, screens, st = time.time(), 0.0, None, [], {}
        while time.time() - t0 < limit:
            t = time.time()
            st = cmd(self.port, "state", timeout=30) or {}
            longest = max(longest, time.time() - t)
            first = st.get("frame") if first is None else first
            if st.get("state") not in screens[-1:]:
                screens.append(st.get("state"))
            if until(st):
                break
            time.sleep(0.01)
        return st, longest, (st.get("frame") or 0) - (first or 0), screens

    def quit(self, limit=20):
        cmd(self.port, "quit")
        try:
            return self.p.wait(limit)
        except subprocess.TimeoutExpired:
            self.p.send_signal(signal.SIGKILL)
            return None
        finally:
            self.log.close()

    def hostlog(self):
        with open(os.path.join(self.dir, "ps4_host.log"), errors="replace") as f:
            return f.read()


def still(args, label, build_ms):
    t = Twin(args, label, build_ms)
    try:
        cmd(t.port, "action start_single")
        st, longest, frames, screens = t.watch(lambda s: s.get("session"), 60)
        ev = t.events("session_created")
        d = {"longest_ms": round(longest * 1000), "frames": frames, "screens": screens, "event": ev[-1]["detail"] if ev else None,
             "log": [l[-260:] for l in t.hostlog().splitlines() if "session start" in l]}
        D.RES[label] = d
        print("  %s: longest stop %.0f ms, %d frames, %s" % (label, longest * 1000, frames, json.dumps(d["event"])), flush=True)
        check("%s: the game's session runs" % label, bool(st.get("session")), d)
        check("%s: the picture never stood still for 0.4 s" % label, longest < 0.4, d)
        if build_ms:
            check("%s: %d s of frames while it was built" % (label, build_ms // 1000), frames > build_ms / 1000 * 25, d)
            check("%s: the opening screen was up" % label, "booting" in screens, d)
        st, _, _, _ = t.watch(lambda s: s.get("state") == "match", 60)   # the fast-forward to the game's menu
        time.sleep(0.2)
        at = {e["detail"].get("screen"): e["t"] for e in t.events("ui_screen")}   # the app's own clock
        d["ready_ms"] = round((at.get("match", 0) - at.get("booting", 0)) * 1000)
        print("  %s: the game is up %d ms after the press" % (label, d["ready_ms"]), flush=True)
        check("%s: the game comes up" % label, st.get("state") == "match", {"state": st.get("state")})
    finally:
        rc = t.quit()
    check("%s: a clean end" % label, rc == 0, rc)


def leave(args):
    t = Twin(args, "leave", 5000)
    try:
        cmd(t.port, "action start_single")
        t.watch(lambda s: s.get("state") == "booting", 10)
        time.sleep(1)
        cmd(t.port, "vpad 1 cross 4")   # cross (back): points at "Vazgec", as "Odadan cik" in a room
        time.sleep(0.5)
        foc = t.state().get("ui_focus")
        cmd(t.port, "vpad 1 circle 4")   # circle: confirm
        st, longest, _, _ = t.watch(lambda s: s.get("state") == "home", 5)
        check("leave: the pad leaves the opening game", st.get("state") == "home", {"state": st.get("state"), "focus": foc})
        check("leave: at once (no session yet, no stop)", not t.events("session_created") and longest < 0.4, {"longest": longest})
        cmd(t.port, "action start_single")   # the first build still runs
        st, longest, frames, _ = t.watch(lambda s: s.get("session"), 40)
        ev = [e["event"] for e in (cmd(t.port, "events") or {}).get("events", []) if e["event"].startswith("session_")]
        d = {"events": ev, "longest_ms": round(longest * 1000), "frames": frames}
        D.RES["leave"] = d
        check("leave: the second start brings one game", ev.count("session_created") == 1 and ev.count("session_build") == 2, d)
        check("leave: the picture never stood still", longest < 0.4 and frames > 100, d)
        cmd(t.port, "action start_single")
        cmd(t.port, "action leave_room")
        D.wait(lambda: t.state().get("state") == "home", 5)
        cmd(t.port, "action start_single")   # ... and left once more without a new start: it goes by itself
        time.sleep(0.5)
        cmd(t.port, "action leave_room")
        ok = D.wait(lambda: t.events("session_build_dropped"), 20)
        check("leave: an unwanted build goes away by itself", bool(ok) and not t.state().get("session"), t.state().get("session"))
    finally:
        rc = t.quit()
    check("leave: a clean end", rc == 0, rc)


def fail(args):
    t = Twin(args, "fail", 3000)
    try:
        cmd(t.port, "action start_single")
        t.watch(lambda s: s.get("state") == "booting", 10)
        os.rename(t.rom, t.rom + ".away")
        st, longest, _, _ = t.watch(lambda s: s.get("state") != "booting", 20)
        st = D.wait(lambda: t.state() if t.state().get("problem") else None, 5) or st   # the card is of the last drawn frame: one later
        d = {"state": st.get("state"), "problem": st.get("problem"), "longest_ms": round(longest * 1000), "ev": t.events("session_failed")}
        D.RES["fail"] = d
        check("fail: a build that fails ends in a message, not in a stop", bool(d["ev"]) and bool(st.get("problem")) and longest < 0.4, d)
        os.rename(t.rom + ".away", t.rom)
        cmd(t.port, "action problem_dismiss")
        time.sleep(0.5)
        cmd(t.port, "action start_single")
        st, _, _, _ = t.watch(lambda s: s.get("session"), 30)
        check("fail: the next start works", bool(st.get("session")), st.get("state"))
    finally:
        rc = t.quit()
    check("fail: a clean end", rc == 0, rc)


def quit_(args):
    t = Twin(args, "quit", 5000)
    cmd(t.port, "action start_single")
    t.watch(lambda s: s.get("state") == "booting", 10)
    time.sleep(1)
    t0 = time.time()
    rc = t.quit(15)
    left = [f for f in os.listdir(t.dir) if "marker" in f]
    check("quit: a clean end while the session is built", rc == 0 and not left, {"rc": rc, "s": round(time.time() - t0, 1), "left": left})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ps4-bin", required=True)
    ap.add_argument("--rom", required=True)
    ap.add_argument("--bios-dir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--old", action="store_true")
    args = ap.parse_args()
    if args.port in (26700, 26790):
        raise SystemExit("never the live or TEST port")
    os.makedirs(args.out, exist_ok=True)
    still(args, "still", 0)
    if not args.old:
        still(args, "slow", 5000)
        leave(args)
        fail(args)
        quit_(args)
    fails = [c for c in D.RES["checks"] if not c["ok"]]
    D.RES["result"] = "PASS" if not fails else "FAIL"
    with open(os.path.join(args.out, "start_gate.json"), "w") as f:
        json.dump(D.RES, f, indent=1)
    print("ps4_start_gate: %s (%d checks, %d failed)" % (D.RES["result"], len(D.RES["checks"]), len(fails)))
    sys.exit(0 if not fails else 1)


if __name__ == "__main__":
    main()
