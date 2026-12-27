#!/usr/bin/env python3
# app20/host/desktop/tests/v21_quit.py -- task E (U3-Q1, V21-SES) end to end on the stub build of `blt2` (CTest
# host_v21_quit): a headless app with its automation port on 127.0.0.1, a single-player match on the stub session,
# `action set_volume 40` -> `stub keys` says 40, then `action quit` (the window-close path: Quit -> AppMachine::quit ->
# req.quit) -> the process exits with 0 within 2 s, the settings file holds the volume and the status file has
# session_destroyed why=quit.
#
#   v21_quit.py path/to/blt2 [work_dir] [--v3]
#
# [v3 polish 1, V2-3] --v3 (CTest passes it for a BLT2_V3_SETUP=ON build): the first start must open on Kurulum (state
# "setup") and refuse single player; the quit path is then tested on the 2.x flow of the same stub binary
# (BLT2_STUB_V3_SETUP=0, a stub-only override), in a fresh folder.
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def ask(port, line, timeout=5.0):
    """One request line, one JSON reply line (a fresh connection per request)."""
    deadline = time.time() + timeout
    while True:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=timeout) as c:
                c.sendall((line + "\n").encode())
                buf = b""
                while not buf.endswith(b"\n"):
                    chunk = c.recv(65536)
                    if not chunk:
                        break
                    buf += chunk
                return json.loads(buf.decode() or "null")
        except (ConnectionRefusedError, OSError):
            if time.time() > deadline:
                raise
            time.sleep(0.05)


def fail(msg, proc=None):
    print("v21_quit: FAIL: " + msg, file=sys.stderr)
    if proc is not None and proc.poll() is None:
        proc.kill()
    sys.exit(1)


def v3_first_start(exe, work):
    """[V2-3] a v3 build's first start: Kurulum, and single player refused there."""
    cfg = os.path.join(work, "v3_first")
    os.makedirs(cfg)
    env = dict(os.environ)
    env.update({"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "BLT2_NO_EXTERNAL_OPEN": "1", "BLT2_CONFIG_DIR": cfg,
                "BLT2_STUB_BOOT_MS": "200"})
    env.pop("BLT2_STUB_V3_SETUP", None)
    port = free_port()
    proc = subprocess.Popen([exe, "--headless", "--size", "1280x720", "--no-prewarm", "--quiet", "--debug-port", str(port)],
                            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        if not ask(port, "ping", timeout=15).get("ok"):
            fail("v3: no ping", proc)
        deadline = time.time() + 10
        while ask(port, "state").get("state") != "setup":
            if time.time() > deadline:
                fail("v3: the first start is not Kurulum (state %r)" % ask(port, "state").get("state"), proc)
            time.sleep(0.05)
        ask(port, "single_ui")
        time.sleep(0.5)
        st = ask(port, "state").get("state")
        if st != "setup":
            fail("v3: single player left Kurulum (state %r)" % st, proc)
        ask(port, "action quit")
        if proc.wait(timeout=5.0) != 0:
            fail("v3: exit code %r" % proc.returncode)
    finally:
        if proc.poll() is None:
            proc.kill()
    print("v21_quit: v3 first start opens on Kurulum, single player refused there")


def main():
    args = [a for a in sys.argv[1:] if a != "--v3"]
    v3 = "--v3" in sys.argv[1:]
    if len(args) < 1:
        print("usage: v21_quit.py path/to/blt2 [work_dir] [--v3]", file=sys.stderr)
        return 2
    exe = args[0]
    work = args[1] if len(args) > 1 else tempfile.mkdtemp(prefix="blt2-v21-quit-")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    if v3:
        v3_first_start(exe, work)
    status = os.path.join(work, "status.jsonl")
    env = dict(os.environ)
    env.update({"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "BLT2_NO_EXTERNAL_OPEN": "1",
                "BLT2_CONFIG_DIR": work, "BLT2_AUTO_STATUS": status, "BLT2_STUB_BOOT_MS": "200"})
    if v3:
        env["BLT2_STUB_V3_SETUP"] = "0"   # the 2.x flow of this stub binary (the quit path is the same code)
    port = free_port()
    proc = subprocess.Popen([exe, "--headless", "--size", "1280x720", "--no-prewarm", "--quiet", "--debug-port", str(port)],
                            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        if not ask(port, "ping", timeout=15).get("ok"):
            fail("no ping", proc)
        ask(port, "single_ui")
        deadline = time.time() + 15
        while ask(port, "state").get("state") != "match":
            if time.time() > deadline:
                fail("no match", proc)
            time.sleep(0.05)
        if not ask(port, "action set_volume 40").get("ok"):
            fail("set_volume refused", proc)
        deadline = time.time() + 5
        while ask(port, "stub keys").get("volume") != 40:
            if time.time() > deadline:
                fail("the session never got volume 40", proc)
            time.sleep(0.05)
        t0 = time.time()
        ask(port, "action quit")
        try:
            rc = proc.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            fail("still running 2 s after `action quit`", proc)
        took = time.time() - t0
        if rc != 0:
            fail("exit code %d" % rc)
    finally:
        if proc.poll() is None:
            proc.kill()
    with open(os.path.join(work, "launcher_settings.json"), encoding="utf-8") as f:
        settings = json.load(f)
    if settings.get("volume") != 40:
        fail("settings file has volume %r" % settings.get("volume"))
    events = []
    with open(status, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                try:
                    events.append(json.loads(line))
                except ValueError:
                    pass
    destroyed = [e for e in events if e.get("event") == "session_destroyed"]
    if not destroyed or destroyed[-1].get("detail", {}).get("why") != "quit":
        fail("no session_destroyed why=quit in the status file: %r" % destroyed)
    print("v21_quit: OK (exit 0 after %.2f s, volume 40 saved, session_destroyed why=quit)" % took)
    if len(args) <= 1:
        shutil.rmtree(work, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
