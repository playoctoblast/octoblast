#!/usr/bin/env python3
"""ownkey_hosttest.py -- [3.7 Z-ANAHTAR]: Android's HTTPS half of the player's own Claude key (OwnKeyCall.java) on the desk's JDK 17 against the fake
Claude (net/spiker/tests/fake_claude.py) on 127.0.0.1: no device, nothing downloaded. The desk's Java is not Android's: this proves our code, not the
phone's library. Exit 0 = PASS, 77 = skipped (no JDK), anything else = FAIL."""
import json
import os
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
from andsec_hosttest import find_jdk   # noqa: E402

KEY = "sk-ant-" + "test-INVENTED-0123456789-Zq7W"   # in two parts: no scanner takes this file for one with a key
fails = 0


def check(what, ok, more=""):
    global fails
    fails += not ok
    print(("OK    " if ok else "FAIL  ") + what + ("" if ok else "  " + str(more)[:300]))


def port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def main():
    jh = find_jdk()
    if not jh:
        print("skip: no JDK 17 on this machine")
        return 77
    with tempfile.TemporaryDirectory(prefix="ownkey_hosttest_") as out:
        cls = os.path.join(out, "c")
        src = os.path.join(HERE, "..", "app", "src", "main", "java", "com", "octoblast", "app", "OwnKeyCall.java")
        if subprocess.run([os.path.join(jh, "bin", "javac"), "-Xlint:all", "--release", "11", "-d", cls, src, os.path.join(HERE, "hosttest", "OwnKeyCallTest.java")]).returncode:
            return 1
        pem = os.path.join(out, "c.pem")
        subprocess.run(["/usr/bin/openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=127.0.0.1", "-keyout", pem, "-out", pem + ".crt"],
                       capture_output=True, check=True)
        with open(pem, "a") as f, open(pem + ".crt") as c:
            f.write(c.read())
        istem = json.load(open(os.path.join(ROOT, "net", "spiker", "istem.json"), encoding="utf-8"))
        body = json.dumps({"model": istem["model"], "max_tokens": 16000, "system": "x", "messages": [{"role": "user", "content": "g1r1d0 | ş 💣"}],
                           "output_config": {"effort": "medium", "format": {"type": "json_schema", "schema": istem["schema"]}}}, ensure_ascii=False)

        def run(mode, method="POST", b=body, key=KEY, timeout=5000, cut=-1, tls=False, up=True, path="/v1/messages", certed=None):
            p, log = port(), os.path.join(out, "log")
            if os.path.exists(log):
                os.unlink(log)
            srv = None
            if up:
                srv = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "net", "spiker", "tests", "fake_claude.py"), "--port", str(p), "--mode", mode, "--key", KEY, "--log", log] +
                                       (["--cert", pem] if tls else []), stdout=subprocess.PIPE, text=True)
                srv.stdout.readline()
            try:
                r = subprocess.run([os.path.join(jh, "bin", "java"), "-Djava.net.preferIPv4Stack=true", "-cp", cls, "com.octoblast.app.OwnKeyCallTest", method, "%s://127.0.0.1:%d%s" % ("https" if tls else "http", p, path),
                                    key, b, str(timeout), str(cut)], capture_output=True, text=True, timeout=60)
            finally:
                if srv:
                    time.sleep(0.2)
                    srv.kill()
                    srv.wait()
            got = [json.loads(x) for x in open(log, encoding="utf-8")] if os.path.exists(log) else []
            check("%s: the key is in no output" % mode, KEY not in r.stdout + r.stderr, r.stderr)
            head, _, ms = r.stdout.strip().rpartition("#")
            return head, got, int(ms or 0)

        h, got, _ = run("ok")
        check("an answer", h.startswith("http|200|||{") and "end_turn" in h, h)
        check("one request, the key right, the body as sent", len(got) == 1 and got[0]["key_ok"] and not got[0]["bad"] and got[0]["text"].endswith("ş 💣"), got)
        h, got, _ = run("ok", "GET", "", path="/v1/models/claude-opus-5-6")
        check("«Dene»", h.startswith("http|200|") and got == [{"get": "/v1/models/claude-opus-5-6", "mode": "ok", "key_ok": True}], (h, got))
        for mode, want in (("401", "http|401|"), ("402", "http|402|"), ("429", "http|429|7|"), ("500final", "http|500||false|"), ("529", "http|529|"), ("credit", "http|400|")):
            h, got, _ = run(mode)
            check("%s: its status, one request" % mode, h.startswith(want) and len(got) == 1, (h, got))
        h, got, _ = run("redirect")
        check("a redirect is not followed", h.startswith("http|307|") and len(got) == 1, (h, got))
        h, got, _ = run("ok", tls=True)
        check("a certificate nobody vouches for: refused, nothing sent", h.startswith("cert|") and got == [], (h, got))
        h, got, _ = run("ok", up=False)
        check("nobody there", h.startswith("unsent|"), h)
        h, got, _ = run("drop")
        check("cut off after the request: lost, not sent again", h.startswith("lost|") and len(got) == 1, (h, got))
        h, got, ms = run("hang", timeout=1500)
        check("no answer in time: lost", h.startswith("lost|") and len(got) == 1, (h, got, ms))
        h, got, ms = run("hang", timeout=20000, cut=500)
        check("a cancel ends it at once", h.startswith("cancelled|") and ms < 1500 and len(got) == 1, (h, got, ms))
    print("ownkey_hosttest: " + ("PASS" if fails == 0 else "FAIL (%d)" % fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
