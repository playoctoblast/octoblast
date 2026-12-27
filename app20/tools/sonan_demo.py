#!/usr/bin/env python3
"""sonan_demo.py -- [B12] the Son An prototype on the REAL app (docs/v31/w1_SONAN.md): a single-player bot battle
(1 + 7 Hard COMs; the e3 key script's boot and menus, then P1 moves at random for --play-secs and lets go), the app
started with BLT2_SONAN=1, until the round-end waiting screen. There the board must show: screenshots at --shots
seconds into it (the clips loop: the shots show different frames), then A for the round-end screen (the runner debug
port, P1's own input) and the next round's battle view must free the clips ("[sonan] battle view: round 2 ... deleted").
The app's "[sonan]" log lines (knobs, ring MiB, encode cost, colours, codec study, board cost) go into the result.

  python3 app20/tools/sonan_demo.py --bin BUILD/blt2 --out RUNDIR [--fmt rgb565|rgba|pal8] [--tile 128] [--fps 30]
          [--study] [--shots 0.5,2.5,4.5,6.5] [--rounds 2] [--max-secs 420] [--play-secs 20] [--size 1280x800]
          [--v3-setup auto|on|off]   (a V3 Kurulum build needs its ROM row seeded: auto-detected from CMakeCache.txt)

  python3 app20/tools/sonan_demo.py --stub --bin STUBBUILD/blt2 --out RUNDIR    (ROM-free: the stub session's battle,
          `stub ok on` / `stub ok off` for its round-end screen; checks the host's pixel feed, the board and the free)

Single player only (no room, no server, no network): FreeBIOS, a copy of the test save, the ROM the gates use
(u3_gates.ROM), the app muted and in the background (u3_flow's real-session setup), its own config folder in RUNDIR.
RUNDIR holds ROM-derived material (screenshots, key logs): keep it outside git. Not a timing run (nothing is measured
against the wall clock except the board's own decode cost, which the app logs).
"""
import argparse
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import sw2d_s2_gate as S   # noqa: E402  (the `single` setup: saves, the e3 script, leave_and_quit)
import u3_gates as UG      # noqa: E402

U, G = UG.U, UG.G
lg = UG.lg


def write_script(path, play_secs):
    """The e3 script's boot and menu part, then its battle input for play_secs (P1 moves and bombs), then nothing: the
    round goes on among the COMs and its round-end screen waits for P1's A (pressed here through the runner port)."""
    out, cut = [], 3800 + int(play_secs * 60)
    with open(S.E3_SCRIPT) as f:
        for line in f:
            t = line.strip()
            if not t or t.startswith("#"):
                out.append(line.rstrip("\n"))
                continue
            if int(t.split()[0]) < cut:
                out.append(line.rstrip("\n"))
    with open(path, "w") as f:
        f.write("\n".join(out) + "\n")


def sonan_lines(log_path, start=0):
    try:
        with open(log_path, "rb") as f:
            f.seek(start)
            data = f.read().decode("utf-8", "replace")
    except OSError:
        return []
    return [ln for ln in data.splitlines() if "[sonan]" in ln]


def decided_of(line):
    """(rec_frames, decided_at, since) of a round's "[sonan] round N: ..." summary line, or None. since = the recorded frames
    from the round-ending frame on ([SONAN-35]: the survivors' tail is the round-ending frame + 1 s = 31 crops)."""
    m = re.search(r"(\d+) rec frames \(decided at (\d+), (\d+) since\)", line)
    return (int(m.group(1)), int(m.group(2)), int(m.group(3))) if m else None


def survivor_frames(line):
    """The frame counts of the survivors' clips ("slot:a<frames>") of a summary line (every one must be the same, [SONAN-35])."""
    m = re.search(r"clips \d+ \[([^\]]*)\]", line)
    return [int(x.split(":a")[1]) for x in (m.group(1).split() if m else []) if ":a" in x]


def check_tail(label, d, line):
    """[SONAN-35] the decision was seen; survivors (if any) recorded exactly the round-ending frame + 1 s (31 crops) and
    share one clip length; a round without survivors only records its dying tracks' last second."""
    sv = survivor_frames(line or "")
    U.check("%s: the decision was seen (decided at > 0)" % label, d is not None and d[1] > 0, line)
    U.check("%s: recording went on %s after the decision (round-ending frame + 1 s)" % (label, "for 31 crops" if sv else "<= 31 crops"),
            d is not None and (d[2] == 31 if sv else 0 < d[2] <= 31), d)
    U.check("%s: all %d survivors' clips have the same length" % (label, len(sv)), len(set(sv)) <= 1, sv)


def summaries(lines):
    return [ln for ln in lines if re.search(r"\] round \d+: tile ", ln)]


def ok_active(st):
    return bool(((st or {}).get("ok_wait") or {}).get("active"))


def stub_main(args, label):
    """The stub build: its single-player session runs a fake battle (eight bombers, a death every 10 s); `stub ok on`
    raises the round-end screen (read_ok_wait), `stub ok off` ends it, and the stub's battle view goes on (round 2)."""
    g = UG.Gate(label, S.gate_ns(args, os.path.abspath(args.bin), None, bios=False))
    # [SONAN-35] no BLT2_SONAN here: Son An is on by default (BLT2_SONAN=0 is the test's hard off)
    env = {"BLT2_SONAN_FMT": args.fmt, "BLT2_SONAN_TILE": str(args.tile), "BLT2_SONAN_FPS": str(args.fps)}
    if args.env_off:
        env["BLT2_SONAN"] = "0"
    g.args_for_apps.real = False
    a = g.app("a", 0, extra_env=env, size=args.size, headless=True, saves=False)
    log_path = os.path.join(g.dir, "a.log")
    res = {"label": label, "bin": args.bin, "dir": g.dir}
    try:
        U.check("%s: app started" % label, a.start())
        U.check("%s: home" % label, a.wait_state("home", 30) is not None)
        a.cmd("single_ui")
        U.check("%s: match state" % label, a.wait_state("match", 60) is not None)
        if args.off:
            a.cmd("action set_son_an 0")   # [SONAN-35] the Ayarlar switch
        time.sleep(14.0)   # a little over one death cycle of the stub (10 s) and the 8 s ring
        a.cmd("stub decide on")   # [SONAN2 R1] the round is decided: survivors' clips end here
        time.sleep(3.0)           # the end sequence: ~90 recorded frames that survivors must NOT get
        a.cmd("stub ok on")
        time.sleep(2.0)
        res["shot"] = a.shot(label + "_board")
        if args.off or args.env_off:   # [SONAN-35] the switch is off: nothing recorded, no board, no log line at all
            U.check("%s: off: no board" % label, not any("board shown" in ln for ln in sonan_lines(log_path)), sonan_lines(log_path)[-3:])
            U.check("%s: off: nothing recorded" % label, not summaries(sonan_lines(log_path)), sonan_lines(log_path)[-3:])
            a.cmd("stub decide off")
            a.cmd("stub ok off")
            a.quit()
            time.sleep(1.0)
        else:
            U.check("%s: the board was shown" % label, any("board shown" in ln for ln in sonan_lines(log_path)))
            U.check("%s: screenshot" % label, bool(res["shot"]))
            sm = summaries(sonan_lines(log_path))
            d = decided_of(sm[-1]) if sm else None
            # 3 s of end sequence is ~90 DS frames; the survivors' clips hold the round-ending frame + 1 s of it (31 crops)
            check_tail(label, d, sm[-1] if sm else None)
            a.cmd("stub decide off")
            a.cmd("stub ok off")
            deadline, freed = time.time() + 20, False
            while time.time() < deadline and not freed:
                freed = any("battle view: round 2 recording (the last round's clips deleted" in ln for ln in sonan_lines(log_path))
                time.sleep(0.5)
            U.check("%s: the clips were deleted when the next battle view started" % label, freed)
            a.quit()
            time.sleep(1.0)
    except Exception as e:   # noqa: BLE001
        U.check("%s: no exception" % label, False, repr(e))
    finally:
        g.finish()
    res["sonan_log"] = sonan_lines(log_path)
    res["checks"] = U.CHECKS
    res["ok"] = all(c["ok"] for c in U.CHECKS)
    with open(os.path.join(args.out, "result_%s.json" % label), "w") as f:
        json.dump(res, f, indent=1, default=str, ensure_ascii=False)
    for ln in res["sonan_log"]:
        lg(ln)
    lg("result:", "PASS" if res["ok"] else "FAIL", "(%d checks)" % len(U.CHECKS))
    return 0 if res["ok"] else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--rom", default=UG.ROM)
    ap.add_argument("--fmt", default="rgb565", choices=["rgb565", "rgba", "pal8"])
    ap.add_argument("--tile", type=int, default=128)
    ap.add_argument("--fps", type=int, default=30, choices=[60, 30, 20, 15])
    ap.add_argument("--study", action="store_true", help="BLT2_SONAN_STUDY=1: colour count and 8x8 block reuse (CPU)")
    ap.add_argument("--shots", default="0.5,2.5,4.5,6.5")
    ap.add_argument("--rounds", type=int, default=2, help="round-end screens to see (>= 2 checks the free on round start)")
    ap.add_argument("--max-secs", type=float, default=420.0, help="per round: battle start to its round-end screen")
    ap.add_argument("--play-secs", type=float, default=20.0)
    ap.add_argument("--size", default="1280x800")
    ap.add_argument("--headless", action="store_true")
    ap.add_argument("--lan-port", type=int, default=UG.LAN_PORT)
    ap.add_argument("--server", default=os.path.join(UG.B20, "build-k1-cargo", "release", "blt2-server"))
    ap.add_argument("--label", default=None)
    ap.add_argument("--stub", action="store_true", help="a BLT2_SESSION_STUB build: no ROM, the stub's battle and `stub ok`")
    ap.add_argument("--off", action="store_true", help="[SONAN-35] the Ayarlar switch off (action set_son_an 0): no recording, no board")
    ap.add_argument("--env-off", action="store_true", help="[SONAN-35] BLT2_SONAN=0 (the test hard off): no recording, no board")
    ap.add_argument("--v3-setup", choices=["auto", "on", "off"], default="auto",
                    help="[H-DERLEME-KUCUK INT4-2] a BLT2_V3_SETUP build takes the ROM from its Kurulum row, not from the gate's env: "
                         "'on' seeds the row from --rom (tools/v3_app_gates.seed_kurulum), 'auto' (default) does so when CMakeCache.txt "
                         "next to --bin says BLT2_V3_SETUP=ON, 'off' never. Without the row a V3 build stays on the Kurulum screen")
    args = ap.parse_args()
    args.out = os.path.abspath(args.out)
    args.bios_dir = None
    os.makedirs(args.out, exist_ok=True)
    label = args.label or "sonan_%s%s_%d_%d" % ("stub_" if args.stub else "", args.fmt, args.tile, args.fps)
    if args.stub:
        return stub_main(args, label)
    if args.v3_setup == "auto":   # same rule as u3_gates.py; a packaged binary has no cache: pass --v3-setup on
        try:
            with open(os.path.join(os.path.dirname(os.path.abspath(args.bin)), "CMakeCache.txt")) as cf:
                args.v3_setup = "on" if any(ln.strip() == "BLT2_V3_SETUP:BOOL=ON" for ln in cf) else "off"
        except OSError:
            args.v3_setup = "off"
    if args.v3_setup == "on":
        sys.path.insert(0, os.path.join(UG.B20, "tools"))
        import v3_app_gates as V3   # noqa: E402  (seed_kurulum; idempotent)
        V3.seed_kurulum(UG)
        lg("v3 setup build: the Kurulum row seeded from --rom (tools/v3_app_gates.seed_kurulum)")
    saves = S.saves_dir_for(args.out, "single")
    g = UG.Gate(label, S.gate_ns(args, os.path.abspath(args.bin), saves, bios=False))
    script = os.path.join(g.dir, "keys_in.txt")
    write_script(script, args.play_secs)
    kl = os.path.join(g.dir, "keys.txt")
    # [SONAN-35] no BLT2_SONAN: on by default; --env-off sets BLT2_SONAN=0
    env = {"BLT2_SONAN_FMT": args.fmt, "BLT2_SONAN_TILE": str(args.tile), "BLT2_SONAN_FPS": str(args.fps)}
    if args.env_off:
        env["BLT2_SONAN"] = "0"
    if args.study:
        env["BLT2_SONAN_STUDY"] = "1"
    a = g.app("a", 0, runner_env=["BLT2_KEY_SCRIPT=" + script, "BLT2_KEY_LOG=" + kl], extra_env=env, size=args.size)
    P = UG.RUN_PORTS[0]
    res = {"label": label, "bin": args.bin, "dir": g.dir, "knobs": env, "rounds": []}
    log_path = os.path.join(g.dir, "a.log")
    try:
        U.check("%s: app started" % label, a.start())
        a.cmd("ui_name Ayşe")
        U.check("%s: home" % label, a.wait_state("home", 30) is not None)
        a.cmd("single_ui")
        if not U.check("%s: match state" % label, a.wait_state("match", 90) is not None):
            raise RuntimeError("no match state: %s" % json.dumps(a.state().get("problem"), ensure_ascii=False))
        if args.off:
            a.cmd("action set_son_an 0")   # [SONAN-35] the Ayarlar switch (the battle has not started yet)
        for rnd in range(1, args.rounds + 1):
            r = {"round": rnd}
            st = a.wait("round-end screen %d" % rnd, ok_active, args.max_secs)
            r["round_end"] = st is not None
            if not U.check("%s: round %d reached its round-end screen" % (label, rnd), st is not None):
                break
            t0 = time.time()
            r["shots"] = []
            for at in [float(x) for x in args.shots.split(",") if x]:
                while time.time() - t0 < at:
                    time.sleep(0.05)
                if not ok_active(a.state()):
                    break
                p = a.shot("%s_r%d_t%04.1f" % (label, rnd, at))
                r["shots"].append(p)
            lines = sonan_lines(log_path)
            r["board_shown"] = any("board shown" in ln for ln in lines)
            if args.off or args.env_off:   # [SONAN-35] nothing recorded, no board
                U.check("%s: round %d: off: no board and no recording" % (label, rnd), not r["board_shown"] and not summaries(lines), lines[-3:])
            else:
                U.check("%s: round %d: the board was shown" % (label, rnd), r["board_shown"], lines[-3:])
                U.check("%s: round %d: %d screenshots" % (label, rnd, len(r["shots"])), len(r["shots"]) >= 2 and all(r["shots"]))
            # [SONAN2 R1] the round-decided signal ended the survivors' clips: "decided at N" is the recorded-frame count
            # when 0x02139DD0 rose; the recorded frames after it are only a dying track's last second
            sm = summaries(lines)
            d = decided_of(sm[rnd - 1]) if len(sm) >= rnd else None
            r["decided"] = d
            r["survivor_frames"] = survivor_frames(sm[rnd - 1]) if len(sm) >= rnd else []
            if not (args.off or args.env_off):
                check_tail("%s: round %d" % (label, rnd), d, sm[rnd - 1] if len(sm) >= rnd else None)
            # A for the round-end screen (P1's own input through the runner debug port; the script has ended)
            for _ in range(6):
                G.press(P, "A", 0.25, 1.0)
                if not ok_active(a.state()):
                    break
            r["left_round_end"] = not ok_active(a.state())
            res["rounds"].append(r)
            if rnd < args.rounds:
                deadline = time.time() + 120
                freed = bool(args.off or args.env_off)   # nothing was kept when it is off
                while time.time() < deadline and not freed:
                    freed = any(re.search(r"battle view: round %d recording \(the last round's clips deleted" % (rnd + 1), ln)
                                for ln in sonan_lines(log_path))
                    time.sleep(1.0)
                r["freed_on_next_round"] = freed
                U.check("%s: round %d's clips deleted when round %d started" % (label, rnd, rnd + 1), freed or args.off or args.env_off)
        res["session"] = a.cmd("session").get("session")
        res["quit"] = S.leave_and_quit(a)
    except Exception as e:   # noqa: BLE001
        U.check("%s: no exception" % label, False, repr(e))
    finally:
        g.finish()
    res["sonan_log"] = sonan_lines(log_path)
    # [SONAN2 R3] leaving the match frees the last round's rings: "clips deleted (the match ended; N MiB freed)"
    freed_at_exit = any("clips deleted (the match ended" in ln for ln in res["sonan_log"][-4:])
    res["freed_at_exit"] = freed_at_exit
    U.check("%s: freed at the match end" % label, freed_at_exit or args.off or args.env_off, res["sonan_log"][-2:])
    res["checks"] = U.CHECKS
    res["ok"] = all(c["ok"] for c in U.CHECKS)
    with open(os.path.join(args.out, "result_%s.json" % label), "w") as f:
        json.dump(res, f, indent=1, default=str, ensure_ascii=False)
    for ln in res["sonan_log"]:
        lg(ln)
    lg("result:", "PASS" if res["ok"] else "FAIL", "(%d checks)" % len(U.CHECKS))
    return 0 if res["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
