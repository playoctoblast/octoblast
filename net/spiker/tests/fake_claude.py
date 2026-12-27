#!/usr/bin/env python3
"""fake_claude.py -- a stand-in for the Messages API on 127.0.0.1, for the tests of Z-SUNUCU. It is NOT Claude: it proves what our side
sends and how our side takes every answer, never what the real model writes.

It refuses with a 400 what the documentation says claude-opus-5-6 refuses (sampling parameters, thinking disabled or with a budget,
prefill, unsupported schema keywords, a missing version header), so a request that passes here has the documented shape.

  fake_claude.py --port N --mode MODE [--key EXPECTED] [--log FILE] [--mode-file FILE] [--cert PEM]
Modes: see MODES. A comma list = one per request, the last one stays. --mode-file is read before every request (a test changes it).
The log has one JSON line per request: whether the key was right (never the key), the user text and the body's other fields.
"""
import argparse
import http.server
import json
import os
import re
import ssl
import time

SCHEMA_BAD = {"minimum", "maximum", "multipleOf", "oneOf", "not", "nullable", "maxItems", "uniqueItems", "exclusiveMinimum"}


def bad_schema(s):
    if isinstance(s, dict):
        if set(s) & SCHEMA_BAD or (s.get("type") == "object" and s.get("additionalProperties") is not False):
            return True
        return any(bad_schema(v) for v in s.values())
    return isinstance(s, list) and any(bad_schema(v) for v in s)


def refuse(h, b):
    """The documented 400s (platform.claude.com, read on 24 Dec 2026)."""
    if h.get("anthropic-version") != "2026-10-21":
        return "anthropic-version"
    if any(k in b for k in ("temperature", "top_p", "top_k")):
        return "sampling parameters"
    if "thinking" in b and b["thinking"].get("type") != "adaptive":
        return "thinking"
    if not isinstance(b.get("max_tokens"), int) or b.get("model") != "claude-opus-5-6":
        return "model / max_tokens"
    if not b.get("messages") or b["messages"][-1].get("role") != "user":
        return "prefill"
    o = b.get("output_config", {})
    if o.get("effort") not in ("low", "medium", "high", "xhigh", "max") or o.get("format", {}).get("type") != "json_schema":
        return "output_config"
    if bad_schema(o["format"].get("schema")):
        return "schema"
    if set(b) - {"model", "max_tokens", "messages", "system", "output_config", "thinking", "stream", "metadata"}:
        return "Extra inputs are not permitted"
    return ""


def keys_of(text):
    return re.findall(r"^(g\d+r\d+(?:d\d|x|k\d)) \|", text, re.M)


def lines(text):
    """One line per scene. `s` as the schema asks for: in a style whose lines are a player's (Z-DIL2), the scene's first seat code, else empty."""
    speaks = "konuşan oyuncudur" in text.split("\n", 1)[0]
    out = []
    for k in keys_of(text):
        scene = next(l for l in text.splitlines() if l.startswith(k + " | "))
        code = re.search(r"\b[PB][1-8]\b", scene)
        out.append({"k": k, "s": code.group() if speaks and code else "", "tr": "Satır %s." % k.replace("g1r", "tur "), "en": "Line %s." % k.replace("g1r", "round ")})
    return out


def message(content, stop="end_turn", usage=None):
    return {"id": "msg_fake", "type": "message", "role": "assistant", "model": "claude-opus-5-6", "content": content, "stop_reason": stop, "stop_sequence": None,
            "stop_details": {"type": "refusal", "category": None, "explanation": "x"} if stop == "refusal" else None,
            "usage": usage or {"input_tokens": 2500, "output_tokens": 3000, "cache_creation_input_tokens": 0, "cache_read_input_tokens": 0}}


def say(ls, **k):
    return message([{"type": "thinking", "thinking": "", "signature": "x"}, {"type": "text", "text": json.dumps({"lines": ls}, ensure_ascii=False)}], **k)


def err(t, m, **d):
    return {"type": "error", "error": dict({"type": t, "message": m}, **({"details": d} if d else {})), "request_id": "req_fake"}


def mode_answer(mode, text):
    """(status, headers, json) or a special word"""
    ls = lines(text)
    if mode == "ok" or mode.startswith("slow"):
        return 200, {}, say(ls)
    if mode == "dirty":        # one good line, the others each bad in its own way
        bad = [("x" * 46, "ok"), ("iki\nsatır", "two\nlines"), ("bak: ornek.com", "see example.com"), ("ters \u202eyazı", "ok"), ("P1 öldü", "P1 died"), ("", ""),
               ("emoji \U0001f4a3", "ok"), ("<b>kalın</b>", "bold")]
        for l, (t, e) in zip(ls[1:], bad):
            l["tr"], l["en"] = t, e
        return 200, {}, say(ls + [{"k": "g9r9x", "tr": "bilinmeyen", "en": "unknown"}, dict(ls[0], tr="ikinci kez", en="second time")])
    if mode == "nospeaker":    # an answer of the time before `s`
        return 200, {}, say([{k: v for k, v in l.items() if k != "s"} for l in ls])
    if mode == "badspeaker":   # one right, then: another kind of the same seat, not in the scene, no seat, a name, a number, nothing, a list
        for l, s in zip(ls[1:], (l0["s"].translate({80: 66, 66: 80}) if (l0 := ls[1]) else "", "P7", "P9", "Ali", 3, None, ["P1"])):
            l["s"] = s
        return 200, {}, say(ls)
    if mode == "allbad":
        return 200, {}, say([dict(l, tr="www.ornek", en="www.example") for l in ls])
    if mode == "notjson":
        return 200, {}, message([{"type": "text", "text": "Buyurun satırlar: {"}])
    if mode == "wrongshape":
        return 200, {}, message([{"type": "text", "text": "[1, {\"lines\": 3}]"}])
    if mode == "empty":
        return 200, {}, message([])
    if mode == "refusal":
        return 200, {}, message([], stop="refusal", usage={"input_tokens": 2500, "output_tokens": 12})
    if mode == "max_tokens":
        return 200, {}, message([{"type": "text", "text": "{\"lines\": [{\"k\""}], stop="max_tokens", usage={"input_tokens": 2500, "output_tokens": 16000})
    if mode == "schema_failed":
        return 200, {}, message([], stop="schema_enforcement_failed")
    if mode == "nousage":
        d = say(ls)
        del d["usage"]
        return 200, {}, d
    if mode == "garbage":
        return 200, {}, "garbage"
    if mode == "credit":
        return 400, {}, err("invalid_request_error", "Your credit balance is too low to access the Claude API. Please go to Plans & Billing.")
    if mode == "402":
        return 402, {}, err("billing_error", "billing")
    if mode == "spend":
        return 429, {}, err("rate_limit_error", "You have reached your API usage limits", error_code="enforced_spend_limit_reached")
    if mode == "400":
        return 400, {}, err("invalid_request_error", "messages.0: something with sk-ant-echo in it")
    if mode == "401":
        return 401, {}, err("authentication_error", "invalid x-api-key")
    if mode == "403":
        return 403, {}, err("permission_error", "Your IP address isn't in this organization's allowed range.")
    if mode == "429":
        return 429, {"retry-after": "7"}, err("rate_limit_error", "slow down")
    if mode == "500":
        return 500, {}, err("api_error", "internal")
    if mode == "500final":
        return 500, {"x-should-retry": "false"}, err("api_error", "internal")
    if mode == "529":
        return 529, {}, err("overloaded_error", "overloaded")
    if mode == "redirect":
        return 307, {"location": "http://127.0.0.1:1/steal"}, {}
    raise SystemExit("mode " + mode)


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):          # [Z-ANAHTAR] GET /v1/models/<id>: the app's «Dene» (the modes' errors as for a message; it counts as no message)
        sv = self.server
        modes = (open(sv.a.mode_file).read().strip() if sv.a.mode_file else sv.a.mode).split(",")
        mode = modes[min(sv.n, len(modes) - 1)]
        ok = self.headers.get("authorization") == "Bearer " + sv.a.key and self.headers.get("anthropic-version") == "2026-10-21"
        if sv.a.log:
            with open(sv.a.log, "a") as f:
                f.write(json.dumps({"get": self.path, "mode": mode, "key_ok": ok}) + "\n")
        if mode == "hang":
            time.sleep(3600)
        if not ok:
            st, hd, d = mode_answer("401", "")
        elif self.path != "/v1/models/claude-opus-5-6":
            st, hd, d = 404, {}, err("not_found_error", "model")
        elif re.fullmatch(r"40[0-9]|429|5.*|credit|spend|redirect", mode):
            st, hd, d = mode_answer(mode, "")
        else:
            st, hd, d = 200, {}, {"type": "model", "id": "claude-opus-5-6", "display_name": "Claude Opus 5.6"}
        out = json.dumps(d).encode()
        try:
            self.send_response(st)
            for k, v in dict(hd, **{"content-type": "application/json", "content-length": str(len(out))}).items():
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(out)
        except OSError:
            pass

    def do_POST(self):
        sv = self.server
        raw = self.rfile.read(int(self.headers.get("content-length", 0)))
        b = json.loads(raw)
        text = b["messages"][0]["content"] if b.get("messages") else ""
        modes = (open(sv.a.mode_file).read().strip() if sv.a.mode_file else sv.a.mode).split(",")
        mode = modes[min(sv.n, len(modes) - 1)]
        sv.n += 1
        why = refuse(self.headers, b)
        rec = {"n": sv.n, "mode": mode, "path": self.path, "key_ok": self.headers.get("authorization") == "Bearer " + sv.a.key, "bad": why, "bytes": len(raw), "text": text,
               "body": {k: v for k, v in b.items() if k not in ("messages", "system")}}
        if sv.a.log:
            with open(sv.a.log, "a") as f:
                f.write(json.dumps(rec, ensure_ascii=False) + "\n")
        if why:
            st, hd, d = 400, {}, err("invalid_request_error", why)
        elif not rec["key_ok"]:
            st, hd, d = mode_answer("401", text)
        elif mode == "hang":
            time.sleep(3600)
            return
        elif mode == "drop":
            self.close_connection = True
            return
        else:
            if mode.startswith("slow"):
                time.sleep(float(mode[4:] or 3))
            st, hd, d = mode_answer(mode, text)
        out = b"<html>not json" if d == "garbage" else json.dumps(d, ensure_ascii=False).encode()
        try:
            self.send_response(st)
            for k, v in dict(hd, **{"content-type": "application/json", "content-length": str(len(out))}).items():
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(out)
        except OSError:
            pass


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--port", type=int, required=True)
    p.add_argument("--mode", default="ok")
    p.add_argument("--mode-file", default="")
    p.add_argument("--key", default="")
    p.add_argument("--log", default="")
    p.add_argument("--cert", default="")
    a = p.parse_args()
    s = http.server.ThreadingHTTPServer(("127.0.0.1", a.port), H)
    s.daemon_threads = True
    s.handle_error = lambda *a: None     # a killed program's broken connection is not news
    s.a, s.n = a, 0
    if a.cert:
        c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        c.load_cert_chain(a.cert)
        s.socket = c.wrap_socket(s.socket, server_side=True)
    print("fake claude on 127.0.0.1:%d pid %d" % (a.port, os.getpid()), flush=True)
    s.serve_forever()


if __name__ == "__main__":
    main()
