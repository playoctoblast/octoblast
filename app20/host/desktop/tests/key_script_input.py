#!/usr/bin/env python3
# app20/host/desktop/tests/key_script_input.py -- v2.2 polish 2, F-1, on the stub build of `blt2` (CTest
# host_key_script_input): with BLT2_KEY_SCRIPT set (a key-scripted test run) the host must ignore this machine's own
# keyboard and pads, also for the UI's own navigation, while the automation's synthetic input still works.
#
# The owner's devices are stood in for by `vpad attach <name> physical` (an SDL virtual controller the host must treat as
# a real one; [PAD-NIN] its confirm button is the EAST one, "b": Nintendo by position) and `input key <name> tap physical` (an untagged SDL key event, as a real keyboard sends it).
#   control run (no BLT2_KEY_SCRIPT): the "physical" pad's A and the "physical" Return each open Parti Modu from Ana
#     ekran (card 1 has the focus), as they always did.
#   key-scripted run: the same presses leave Ana ekran alone (no pad_added for that pad, events counted as dropped);
#     the tagged `input key Return` and a plain `vpad attach` pad still open Parti Modu.
#
#   key_script_input.py path/to/blt2 [work_dir] [--v3]
#
# [v3 polish 1, V2-3] --v3 (CTest passes it for a BLT2_V3_SETUP=ON build): first a key-scripted v3 start, which must open
# on Kurulum (state "setup") and stay there when the "physical" Return and pad A are pressed; the runs below then use the
# 2.x flow of the same stub binary (BLT2_STUB_V3_SETUP=0, a stub-only override).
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
                    chunk = c.recv(1 << 20)
                    if not chunk:
                        break
                    buf += chunk
                return json.loads(buf.decode() or "null")
        except (ConnectionRefusedError, OSError):
            if time.time() > deadline:
                raise
            time.sleep(0.05)


FAILS = []


def check(name, ok, detail=""):
    print("  %-62s %s%s" % (name, "ok" if ok else "FAIL", ("  (" + detail + ")") if detail else ""))
    if not ok:
        FAILS.append(name)


V3 = False   # [V2-3] a BLT2_V3_SETUP=ON stub build (--v3)


class App:
    def __init__(self, exe, work, tag, key_script=None, v3_flow=False):
        self.port = free_port()
        cfg = os.path.join(work, tag)
        os.makedirs(cfg, exist_ok=True)
        env = dict(os.environ)
        env.update({"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "BLT2_NO_EXTERNAL_OPEN": "1",
                    "BLT2_CONFIG_DIR": cfg, "BLT2_STUB_BOOT_MS": "200"})
        env.pop("BLT2_KEY_SCRIPT", None)
        env.pop("BLT2_STUB_V3_SETUP", None)
        if V3 and not v3_flow:
            env["BLT2_STUB_V3_SETUP"] = "0"   # the 2.x flow of the v3 stub binary
        if key_script:
            env["BLT2_KEY_SCRIPT"] = key_script
        self.err = open(os.path.join(cfg, "stderr.txt"), "w")
        self.proc = subprocess.Popen([exe, "--headless", "--size", "1280x720", "--no-prewarm", "--debug-port", str(self.port)],
                                     env=env, stdout=subprocess.DEVNULL, stderr=self.err)
        if not ask(self.port, "ping", timeout=15).get("ok"):
            raise RuntimeError("no ping")
        if v3_flow:
            self.first = "setup" if self.wait_state("setup", 10) else self.state().get("state")
            return
        self.wait_state("home", 10)
        # a fresh config has no BIOS: close Ana ekran's BIOS card, so that card 1 (Parti Modu) has the focus
        ask(self.port, "action problem_dismiss")
        deadline = time.time() + 5
        while self.state().get("problem") is not None and time.time() < deadline:
            time.sleep(0.05)

    def state(self):
        return ask(self.port, "state")

    def wait_state(self, want, secs):
        deadline = time.time() + secs
        st = None
        while time.time() < deadline:
            st = self.state()
            if st.get("state") == want:
                return True
            time.sleep(0.05)
        return False

    def stays(self, want, secs):
        """True when the state is `want` during the whole window."""
        deadline = time.time() + secs
        while time.time() < deadline:
            if self.state().get("state") != want:
                return False
            time.sleep(0.05)
        return True

    def pads_added(self):
        return [e for e in ask(self.port, "events").get("events", []) if e.get("event") == "pad_added"]

    def press_vpad(self, button, n):
        ask(self.port, "vpad button %s down %d" % (button, n))
        time.sleep(0.25)
        ask(self.port, "vpad button %s up %d" % (button, n))

    def back_home(self):
        ask(self.port, "action back")
        return self.wait_state("home", 5)

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        self.err.close()


def main():
    global V3
    args = [a for a in sys.argv[1:] if a != "--v3"]
    V3 = "--v3" in sys.argv[1:]
    if len(args) < 1:
        print("usage: key_script_input.py path/to/blt2 [work_dir] [--v3]", file=sys.stderr)
        return 2
    exe = args[0]
    work = args[1] if len(args) > 1 else tempfile.mkdtemp(prefix="blt2-keyscript-input-")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    script = os.path.join(work, "keys.txt")
    with open(script, "w") as f:
        f.write("# empty: the stub session does not read it; the host only looks at the variable\n")

    if V3:
        print("v3 first start (key-scripted, the v3 flow):")
        v = App(exe, work, "v3_first", key_script=script, v3_flow=True)
        try:
            check("v3: the first start opens on Kurulum", v.first == "setup", "state %s" % v.first)
            ask(v.port, "input key Return tap physical")
            ask(v.port, "vpad attach owner physical")
            time.sleep(0.3)
            v.press_vpad("b", 0)
            check("v3: the owner's Return and pad leave Kurulum alone", v.stays("setup", 1.0))
        finally:
            v.close()

    print("control run (no BLT2_KEY_SCRIPT):")
    a = App(exe, work, "control")
    try:
        st = a.state()
        check("owner input on", st.get("owner_input", {}).get("off") is False, json.dumps(st.get("owner_input")))
        ask(a.port, "vpad attach owner physical")
        time.sleep(0.6)
        check("the physical pad is opened (pad_added)", len(a.pads_added()) == 1)
        a.press_vpad("b", 0)
        check("physical pad A opens Parti Modu", a.wait_state("party", 3), a.state().get("state"))
        check("back to Ana ekran", a.back_home())
        ask(a.port, "input key Return tap physical")
        check("physical Return opens Parti Modu", a.wait_state("party", 3), a.state().get("state"))
    finally:
        a.close()

    print("key-scripted run (BLT2_KEY_SCRIPT set):")
    b = App(exe, work, "scripted", key_script=script)
    try:
        st = b.state()
        check("owner input off", st.get("owner_input", {}).get("off") is True, json.dumps(st.get("owner_input")))
        ask(b.port, "vpad attach owner physical")
        time.sleep(0.6)
        check("the physical pad is never opened (no pad_added)", len(b.pads_added()) == 0)
        b.press_vpad("b", 0)
        check("physical pad A leaves Ana ekran alone", b.stays("home", 1.5), b.state().get("state"))
        b.press_vpad("dpright", 0)
        b.press_vpad("b", 0)
        check("physical pad right + A leaves Ana ekran alone", b.stays("home", 1.5), b.state().get("state"))
        ask(b.port, "input key Return tap physical")
        check("physical Return leaves Ana ekran alone", b.stays("home", 1.5), b.state().get("state"))
        dropped = b.state().get("owner_input", {}).get("dropped", 0)
        check("the owner's events were dropped", dropped > 0, "dropped %d" % dropped)
        ask(b.port, "input key Return tap")
        check("the tagged `input key Return` still opens Parti Modu", b.wait_state("party", 3), b.state().get("state"))
        check("back to Ana ekran", b.back_home())
        ask(b.port, "vpad attach test")
        time.sleep(0.6)
        check("a plain vpad is opened (pad_added)", len(b.pads_added()) == 1)
        b.press_vpad("b", 1)
        check("the plain vpad's A still opens Parti Modu", b.wait_state("party", 3), b.state().get("state"))
    finally:
        b.close()

    if FAILS:
        print("key_script_input: FAIL (%d): %s" % (len(FAILS), ", ".join(FAILS)), file=sys.stderr)
        return 1
    print("key_script_input: OK")
    if len(args) <= 1:
        shutil.rmtree(work, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
