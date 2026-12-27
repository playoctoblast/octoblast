#!/usr/bin/env python3
"""ps4_menu_sfx_desk.py -- [3.7 Y-PS4IZLE] the PS4 program's menu sounds on its Mac desk twin (no console, no network but 127.0.0.1).

Two runs of the twin (ps4/tools/ps4_desk_station.sh: SDL dummy video and audio, one virtual DualShock 4):
  device  BLT2_MENU_SFX=1 (the desk twin's switch: under an automation port the twin opens no menu device unless asked, as the
          desktop): the policy is "device"; nothing is open before the first sound; d-pad presses on the home screen (right / left across its cards) trigger
          sounds, the own device opens ONCE and mixes them (started > 0); a session started on the twin closes the
          device ("device": false), the game's callback carries the sounds from then on (the session: start_single).
  off     no BLT2_MENU_SFX: the policy is "off_desk_twin"; the presses still count (triggered) but no device opens.
Every check prints PASS / FAIL; the summary goes to <out>/menu_sfx_desk.json. Exit 1 on any FAIL.

python3 -I ps4/tools/ps4_menu_sfx_desk.py --ps4-bin <host build>/blt2_app20_ps4.elf --rom <ROM> --bios-dir <dir> --out <dir>
    --port <free port of the job's port block> (it uses port, port + 1 (lobby), port + 2 (the session's debug port))
"""
import argparse
import json
import os
import signal
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
STATION = os.path.join(HERE, "ps4_desk_station.sh")
RES = {"checks": []}


def check(name, ok, detail=None):
    RES["checks"].append({"name": name, "ok": bool(ok), "detail": detail})
    print("%s %s %s" % ("PASS" if ok else "FAIL", name, "" if ok else json.dumps(detail)[:400]), flush=True)
    return ok


def cmd(port, line, timeout=5.0):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=timeout) as s:
            s.sendall((line + "\n").encode())
            buf = b""
            while not buf.endswith(b"\n"):
                part = s.recv(65536)
                if not part:
                    break
                buf += part
        return json.loads(buf.decode() or "null")
    except (OSError, ValueError):
        return None


def wait(fn, timeout, poll=0.25):
    t0 = time.time()
    while time.time() - t0 < timeout:
        v = fn()
        if v:
            return v
        time.sleep(poll)
    return None


def sfx(port):
    st = cmd(port, "state") or {}
    return st.get("menu_sfx") or {}


def run(args, label, force):
    d = os.path.join(args.out, label)
    os.makedirs(d, exist_ok=True)
    env = dict(os.environ)
    env.update({"BLT2_CONFIG_DIR": d, "PS4_DESK_BIN": os.path.abspath(args.ps4_bin), "PS4_DESK_ROM": os.path.abspath(args.rom),
                "PS4_DESK_BIOS": os.path.abspath(args.bios_dir), "PS4_DESK_ASSETS": os.path.join(ROOT, "app20", "assets"),
                "BLT2_APP_DEBUG_PORT": str(args.port), "BLT2_PS4_HOST_VPADS": "1", "BLT2_LOBBY_PORT": str(args.port + 1),
                "BLT2_RUNNER_DEBUG_PORT": str(args.port + 2), "BLT2_NO_EXTERNAL_OPEN": "1",
                "BLT2_RUNNER_ENV": "BLT2_AUDIO_MUTE=1,BLT2_TEST_NOFOCUS=1"})
    env.pop("BLT2_MENU_SFX", None)
    if force:
        env["BLT2_MENU_SFX"] = "1"
    log = open(os.path.join(d, "twin.log"), "w")
    p = subprocess.Popen(["/bin/bash", STATION], env=env, stdout=log, stderr=subprocess.STDOUT)
    out = {}
    try:
        up = wait(lambda: (cmd(args.port, "ping") or {}).get("ok") or cmd(args.port, "ping"), 60)
        check("%s: the twin answers on its automation port" % label, up, up)
        wait(lambda: (cmd(args.port, "state") or {}).get("menu_sfx"), 30)
        s0 = sfx(args.port)
        out["start"] = s0
        check("%s: the state carries the menu_sfx block" % label, bool(s0), s0)
        check("%s: the policy is %s" % (label, "device" if force else "off_desk_twin"),
              wait(lambda: sfx(args.port).get("policy") == ("device" if force else "off_desk_twin"), 10), sfx(args.port))
        check("%s: no device open before the first sound" % label, s0.get("device") is False and s0.get("opens") == 0, s0)
        time.sleep(3.0)   # the home screen settles (its first frames make no sound)
        t_before = sfx(args.port).get("triggered", 0)
        for b in ("right", "right", "left", "left", "right"):   # the home cards (d-pad up / down do nothing there)
            cmd(args.port, "vpad 1 %s 4" % b)
            time.sleep(0.6)
        time.sleep(1.0)
        s1 = sfx(args.port)
        out["after_presses"] = s1
        check("%s: the d-pad presses triggered menu sounds" % label, s1.get("triggered", 0) - t_before >= 3, {"before": t_before, "after": s1})
        if force:
            check("device: the own device opened once on the first sound", s1.get("device") is True and s1.get("opens") == 1, s1)
            check("device: the device mixed the sounds (started > 0)", s1.get("started", 0) >= 1, s1)
            # a session (the single-player game: the shortest way to one on a lone station); the device closes before the session's
            cmd(args.port, "action start_single")
            ses = wait(lambda: (cmd(args.port, "state") or {}).get("session"), 90, poll=1.0)
            check("device: a session started on the twin (start_single)", bool(ses), ses)
            s2 = sfx(args.port)
            out["in_session"] = s2
            check("device: the own device is closed while the session runs", s2.get("device") is False, s2)
            time.sleep(1.0)   # the host log (ps4_host.log in the data folder) is written line by line
            with open(os.path.join(d, "ps4_host.log"), errors="replace") as fh:
                txt = fh.read()
            check("device: the host log says the device closed for the session", "own output device closed (a session starts)" in txt,
                  [l for l in txt.splitlines() if "menu sounds" in l][-5:])
            check("device: one open in the whole run (no reopen while the session runs)", s2.get("opens") == 1, s2)
        else:
            check("off: no device opened", s1.get("device") is False and s1.get("opens") == 0, s1)
            check("off: nothing mixed (started 0)", s1.get("started", 0) == 0, s1)
    finally:
        cmd(args.port, "quit")
        try:
            p.wait(15)
        except subprocess.TimeoutExpired:
            p.send_signal(signal.SIGTERM)
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                p.kill()
        log.close()
    RES[label] = out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ps4-bin", required=True)
    ap.add_argument("--rom", required=True)
    ap.add_argument("--bios-dir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--port", type=int, required=True)
    args = ap.parse_args()
    if args.port in (26700, 26790):
        raise SystemExit("never the live or TEST port")
    os.makedirs(args.out, exist_ok=True)
    run(args, "device", True)
    time.sleep(1.0)
    run(args, "off", False)
    fails = [c for c in RES["checks"] if not c["ok"]]
    RES["result"] = "PASS" if not fails else "FAIL"
    with open(os.path.join(args.out, "menu_sfx_desk.json"), "w") as f:
        json.dump(RES, f, indent=1)
    print("ps4_menu_sfx_desk: %s (%d checks, %d failed)" % (RES["result"], len(RES["checks"]), len(fails)))
    sys.exit(0 if not fails else 1)


if __name__ == "__main__":
    main()
