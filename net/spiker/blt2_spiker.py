#!/usr/bin/env python3
"""blt2_spiker.py -- the commentator's writing program (3.7 Z-SUNUCU, row O-054, rulings 453-458).

docs/v37/SPIKER_PROTOCOL.md (the list, the keys, the checks, the prompt) and docs/v37/Z-SUNUCU.md (why it is built this way).

The ONLY program that has the Claude key. It runs beside blt2-server as its own user in its own unit (tools/pkg/server-kit-37/
blt2-spiker.service), takes a match from blt2-server over loopback, has Claude write the lines once, checks them and hands them back.
Python 3.9 or newer, standard library only (nothing is downloaded or installed: Ubuntu has it).

  blt2_spiker.py serve --listen 127.0.0.1:26702 --state-dir DIR --settings FILE [--run-dir DIR] [--creds DIR]
      DIR of --creds (default $CREDENTIALS_DIRECTORY, systemd's LoadCredential) holds two files: `anahtar` (the Claude key)
      and `token` (the secret shared with blt2-server). [--api URL] is for tests and takes a loopback address only.
  blt2_spiker.py dene --connect 127.0.0.1:26702 --token-file FILE [--style STYLE]     one real, paid match with invented names: lines,
      time, dollars; without --style the program picks one at random, as for every match
  blt2_spiker.py durum --run-dir DIR                                  the last state as text (Turkish), for durum.sh

What never happens: the key in an argument, an environment variable, a log line, an error text, a file or an answer. Every message
this program prints is one of its own fixed texts, a number, or a word made of [a-z0-9_]; an exception's text is never printed.
"""
import argparse
import datetime
import hashlib
import hmac
import http.client
import json
import os
import queue
import random
import re
import secrets
import signal
import socket
import ssl
import sys
import threading
import time
import unicodedata
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))
API = "https://api.anthropic.com"
API_VERSION = "2026-10-21"
PATH = "/v1/messages"
REQ_LABEL = b"blt2-spiker req 1\n"
ANS_LABEL = b"blt2-spiker ans 1\n"
LIST_V = 1
MOMENTS_MAX = 64
TEXT_MAX = 45
LINE_MAX = 64 * 1024          # one request of blt2-server
QUEUE_MAX = 8                 # matches waiting (blt2-server has at most 8 itself)
CONNS_MAX = 16                # connections of blt2-server at once
CONN_TIMEOUT = 5.0
TRIES_PAID = 2                # paid requests per match at most (the second only after an unusable answer or a crash)
RETRY_WAITS = (3.0, 15.0)     # waits before the 2nd and 3rd attempt after a server or connection error
RETRY_WAIT_MAX = 60.0
CALL_TIMEOUT = 300.0          # one request, all of it
CONNECT_TIMEOUT = 15.0
BODY_MAX = 4 * 1024 * 1024
KEEP_DAYS = 100               # job files (a replay lives 90 days at most)
PAUSE_CONFIG = 3600           # after a 4xx that every match would get (key, permission, request)
PAUSE_TROUBLE = 120           # after the last retry of a server or connection error
DEFAULTS = {"acik": True, "aylik_dolar": 100, "gunluk_dolar": 5, "gunluk_mac": 60, "effort": ""}     # effort "" = istem.json's
EFFORTS = ("medium", "high")  # the levels istem.json has a max_tokens for


def log(msg):
    print("[spiker] " + msg, flush=True)


def word(s):
    """A remote word made harmless: at most 40 of [a-z0-9_]."""
    return re.sub(r"[^a-z0-9_]", "", str(s).lower())[:40] or "?"


# ---------------------------------------------------------------- the checks and the prompt (twins of proto/spiker.rs)

def is_dropped(c):
    """event_store::is_dropped"""
    u = ord(c)
    return (u < 0x20 or 0x7F <= u <= 0x9F or u in (0xAD, 0x061C, 0x180E, 0xFEFF) or 0x200B <= u <= 0x200F or 0x2028 <= u <= 0x202E
            or 0x2060 <= u <= 0x206F or 0xFFF9 <= u <= 0xFFFB or 0xE0000 <= u <= 0xE007F)


def _alnum(c):
    """Rust's char::is_alphanumeric, as near as the lines need it: letters, letter-like marks and numbers."""
    return unicodedata.category(c)[0] in "LN"


def _char_ok(c):
    u = ord(c)
    return ((c.isascii() and c.isalnum()) or c in " .,!?:;'\"()-+/%&" or (0xC0 <= u <= 0x24F and u not in (0xD7, 0xF7))
            or u in (0xAB, 0xBB, 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2026))


def text_ok(s, names):
    if not isinstance(s, str) or not s or len(s) > TEXT_MAX or s[0] == " " or s[-1] == " ":
        return False
    if not any(unicodedata.category(c)[0] == "L" for c in s):
        return False
    if any(is_dropped(c) or 0xD800 <= ord(c) <= 0xDFFF or not (_char_ok(c) or any(c in n for n in names)) for c in s):
        return False
    low = s.lower()
    if "//" in low or "www." in low:
        return False
    latin = re.compile(r"[A-Za-z]{2}")
    for i in range(1, len(s) - 2):
        if s[i] == "." and _alnum(s[i - 1]) and latin.fullmatch(s[i + 1:i + 3]):
            return False
    for i in range(len(s) - 1):
        if (s[i] in "PB" and s[i + 1] in "12345678" and not (i + 2 < len(s) and _alnum(s[i + 2])) and not (i > 0 and _alnum(s[i - 1]))
                and not any(s[i:i + 2] in n for n in names)):
            return False
    return True


def key_of(m):
    head = "g%dr%d" % (m["g"], m["r"])
    if m.get("h"):
        return head + "d%d" % min(h[1] for h in m["h"])
    if m.get("x") is not None:
        return head + "x"
    return head + "k%d" % m["o"]


def _int(v, lo, hi):
    return isinstance(v, int) and not isinstance(v, bool) and lo <= v <= hi


FACTS = {1: (0, 31), 2: (0, 31), 3: (0, 7), 4: (0, 7), 5: (1, 1), 6: (2, 99), 7: (0, 7), 8: (0, 8), 9: (1, 1), 10: (0, 7),
         11: (2, 99), 12: (0, 50), 13: (0, 7), 14: (0, 7), 15: (2, 8), 16: (0, 3), 17: (0, 2), 18: (0, 7), 19: (0, 799)}
SEAT_FACTS = (3, 4, 7, 10, 13, 14, 18)
SEAT_AND_NUMBER = 19          # value = 100 * seat + number
FACTS_MAX = 12


def fact_seat(c, v):
    """The seat a fact names, or None (also for a code of a newer app)."""
    return v if c in SEAT_FACTS else v // 100 if c == SEAT_AND_NUMBER else None


def seats_of(m):
    """Every seat a moment names: who did it, who died, who left, the seats of its facts."""
    s = {a for a, _ in m.get("h", []) if a < 8} | {b for _, b in m.get("h", [])} | {fact_seat(c, v) for c, v in m.get("f", [])} | {m.get("x")}
    return s - {None}


def _pairs(v, n):
    return isinstance(v, list) and len(v) <= n and all(isinstance(p, list) and len(p) == 2 for p in v)


def moment_ok(m):
    if not isinstance(m, dict) or not (_int(m.get("g"), 1, 64) and _int(m.get("r"), 1, 99) and _int(m.get("s"), 0, 999) and _int(m.get("n"), 0, 2**32 - 1)):
        return False
    k, h, f = m.get("k"), m.get("h", []), m.get("f", [])
    if not (isinstance(k, list) and 1 <= len(k) <= 8 and all(_int(x, 0, 16) for x in k) and len(set(k)) == len(k)):
        return False
    if not (_pairs(h, 8) and all(_int(a, 0, 8) and _int(b, 0, 7) for a, b in h) and len(set(b for _, b in h)) == len(h)):
        return False
    # a code this program does not know is a newer app's: any number, left out of the prompt
    if not (_pairs(f, FACTS_MAX) and all(_int(c, 0, 2**32 - 1) and _int(v, *FACTS.get(c, (0, 2**32 - 1))) for c, v in f) and len(set(map(tuple, f))) == len(f)):
        return False
    x, o = m.get("x"), m.get("o")
    if not (x is None or _int(x, 0, 7)) or not (o is None or (_int(o, 1, 9) and 8 in k)) or not _int(m.get("c", 0), 0, 255):
        return False
    return bool(h) or x is not None or o is not None


def list_ok(m):
    if not (isinstance(m, list) and 1 <= len(m) <= MOMENTS_MAX and all(moment_ok(x) for x in m)):
        return False
    at = [(x["g"], x["r"], x["n"]) for x in m]
    ks = [key_of(x) for x in m]
    return at == sorted(at) and len(set(ks)) == len(ks)


def good_lines(ks, got, names, speakers=None):
    """Of an answer: the list's keys only, the first of each, both texts good; nothing repaired. `speakers` (a style whose lines are a
    player's) = {key: {seat code: seat}}: a line's `s` that is none of its scene's codes goes, the line stays."""
    first = {}
    for l in got if isinstance(got, list) else []:
        if isinstance(l, dict) and isinstance(l.get("k"), str) and l["k"] not in first:
            first[l["k"]] = l
    good = [{"k": k, "tr": first[k]["tr"], "en": first[k]["en"]} for k in ks
            if k in first and text_ok(first[k].get("tr"), names) and text_ok(first[k].get("en"), names)]
    for l in good if speakers else []:
        code = first[l["k"]].get("s")
        if isinstance(code, str) and code in speakers[l["k"]]:
            l["s"] = speakers[l["k"]][code]
    return good


def seat_code(seat, x, names):
    """A seat as the prompt writes it in the moment x: B = a computer then, or nobody the record has a name for."""
    return "%s%d" % ("B" if x.get("c", 0) >> seat & 1 or seat not in names else "P", seat + 1)


def speakers_of(m, names):
    return {key_of(x): {seat_code(s, x, names): s for s in seats_of(x)} for x in m}


def user_text(istem, style, names, m):
    """istem.json `_bicim`; names = {seat: name}. Golden: spiker_prompt.txt."""
    names = {s: "".join(c for c in n if not is_dropped(c)) for s, n in names.items()}
    comp = set()

    def who(seat, x):
        code = seat_code(seat, x, names)
        if code[0] == "B":
            comp.add(seat)
        return code

    def fact(c, v, x):
        t, seat = istem["facts"][str(c)], fact_seat(c, v)
        if str(c) in istem["words"]:
            t = t.replace("{w}", istem["words"][str(c)][v])
        return t.replace("{d}", str(len(x.get("h", [])))).replace("{n}", str(v % 100 if c == SEAT_AND_NUMBER else v)).replace("{p}", "" if seat is None else who(seat, x))

    games = any(x["g"] > 1 for x in m)
    scenes = []
    for x in m:
        did = []
        for a, b in x.get("h", []):
            t = istem["hit_nobody"] if a == 8 else istem["hit_self"] if a == b else istem["hit_other"]
            did.append(t.replace("{a}", who(a, x) if a < 8 else "").replace("{b}", who(b, x)))
        if x.get("x") is not None:
            did.append(istem["exit"].replace("{b}", who(x["x"], x)))
        count = [fact(c, v, x) for c, v in x.get("f", []) if c == 8]        # how many died, how many live: a part of its own (ruling 464)
        facts = [fact(c, v, x) for c, v in x.get("f", []) if c != 8 and str(c) in istem["facts"]]
        when = ("Oyun %d, " % x["g"] if games else "") + "Tur %d, %d. saniye" % (x["r"], x["s"])
        parts = [key_of(x), when, " + ".join(istem["kinds"][k] for k in x["k"]), ", ".join(did), "; ".join(count), "; ".join(facts)]
        scenes.append(" | ".join(p for p in parts if p))
    people = ['P%d = "%s"' % (s + 1, names[s].replace("\\", "\\\\").replace('"', '\\"')) for s in sorted(names)]
    people += ["B%d = bilgisayar" % (s + 1) for s in sorted(comp)]
    return "\n".join(["ÜSLUP: " + istem["styles"][style], "", istem["players_head"]] + people + ["", istem["scenes_head"]] + scenes)


def body_of(istem, text, effort=""):
    effort = effort or istem["effort"]
    return {
        "model": istem["model"],
        "max_tokens": istem["max_tokens"][effort],
        "system": istem["system"],
        "messages": [{"role": "user", "content": text}],
        "output_config": {"effort": effort, "format": {"type": "json_schema", "schema": istem["schema"]}},
    }


def load_istem(path=None):
    with open(path or os.path.join(HERE, "istem.json"), encoding="utf-8") as f:
        d = json.load(f)
    if (d.get("format") != "blt2-spiker-istem 2" or not d["styles"] or not all(re.fullmatch(r"[a-z]{1,16}", s) for s in d["styles"])
            or not set(d["speaker_styles"]) <= set(d["styles"]) or len(d["kinds"]) != 17 or set(d["facts"]) != {str(c) for c in FACTS}
            or set(d["max_tokens"]) != set(EFFORTS) or d["effort"] not in EFFORTS):
        raise ValueError("istem.json")
    return d


# ---------------------------------------------------------------- files

def write_atomic(path, text, mode=0o600):
    tmp = "%s.%d.%d.tmp" % (path, os.getpid(), threading.get_ident())
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, mode)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise
    d = os.open(os.path.dirname(path) or ".", os.O_RDONLY)
    try:
        os.fsync(d)
    finally:
        os.close(d)


def read_secret(path, what):
    """The key or the token: one line, printable, no space. Raises ValueError with OUR text only."""
    try:
        with open(path, "rb") as f:
            b = f.read(4096)
    except OSError:
        raise ValueError(what + " dosyası okunamadı") from None
    s = b.decode("ascii", "replace").strip("\r\n")
    if not re.fullmatch(r"[!-~]{16,512}", s):
        raise ValueError(what + " dosyası beklenen biçimde değil") from None
    return s


class Money:
    """The ledger of dollars (whole micro-dollars), days and months in UTC. A request's worst case is counted BEFORE it is sent and
    set right afterwards, so a crash or a kill leaves the greater number, and no cap is ever passed.
    An entry: usd, istek = paid requests, mac = matches that had at least one (REV-ZS-7). The number cap (`gunluk_mac`) is held
    against istek: a match may need two requests, and a day never has more paid requests than that number."""

    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()
        self.bad = False
        self.d = {"format": "blt2-spiker-para 1", "gun": {}, "ay": {}, "kapali_gun": "", "kapali_neden": ""}
        try:
            with open(path, encoding="utf-8") as f:
                d = json.load(f)
            ok = d.get("format") == self.d["format"] and all(
                isinstance(d.get(t), dict) and all(_int(v.get("usd"), 0, 10**12) and _int(v.get("mac"), 0, 10**9) and _int(v.get("istek", 0), 0, 10**9)
                                                   for v in d[t].values()) for t in ("gun", "ay"))
            if not ok:
                raise ValueError
            for t in ("gun", "ay"):              # an entry of the first version counted requests under "mac"
                for v in d[t].values():
                    v.setdefault("istek", v["mac"])
            self.d.update(d)
        except FileNotFoundError:
            pass
        except (OSError, ValueError, AttributeError):
            self.bad = True      # an unreadable ledger is not an empty one: nothing is written until the owner looks

    @staticmethod
    def today():
        return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")

    def save(self):
        self.d["gun"] = dict(sorted(self.d["gun"].items())[-62:])
        self.d["ay"] = dict(sorted(self.d["ay"].items())[-24:])
        write_atomic(self.path, json.dumps(self.d, ensure_ascii=False, sort_keys=True) + "\n")

    def add(self, day, usd, requests, day_match=0, month_match=0):
        for t, k, m in (("gun", day, day_match), ("ay", day[:7], month_match)):
            e = self.d[t].setdefault(k, {"usd": 0, "istek": 0, "mac": 0})
            e["usd"] = max(0, e["usd"] + usd)
            e["istek"] = max(0, e["istek"] + requests)
            e["mac"] = max(0, e["mac"] + m)

    def spent(self):
        z = {"usd": 0, "istek": 0, "mac": 0}
        day = self.today()
        return dict(self.d["gun"].get(day, z)), dict(self.d["ay"].get(day[:7], z))

    def room(self, ayar, usd):
        """'' or the cap that `usd` more would pass."""
        g, a = self.spent()
        if a["usd"] + usd > ayar["aylik_dolar"] * 10**6:
            return "aylık dolar sınırı"
        if g["usd"] + usd > ayar["gunluk_dolar"] * 10**6:
            return "günlük dolar sınırı"
        if g["istek"] >= ayar["gunluk_mac"]:
            return "günlük istek sınırı"
        return ""


def read_settings(path):
    """The owner's settings, read again before every match; None = not readable or a wrong value (then nothing is written)."""
    try:
        with open(path, encoding="utf-8") as f:
            d = json.load(f)
    except (OSError, ValueError):
        return None
    if not isinstance(d, dict):
        return None
    a = dict(DEFAULTS)
    a.update({k: d[k] for k in DEFAULTS if k in d})
    if "gunluk_dolar" not in d:
        a["gunluk_dolar"] = a["aylik_dolar"] / 20 if isinstance(a["aylik_dolar"], (int, float)) else None

    def num(v, hi):
        return isinstance(v, (int, float)) and not isinstance(v, bool) and 0 <= v <= hi
    ok = isinstance(a["acik"], bool) and num(a["aylik_dolar"], 10000) and num(a["gunluk_dolar"], 10000) and _int(a["gunluk_mac"], 0, 10000)
    ok = ok and a["effort"] in ("",) + EFFORTS
    return a if ok else None


# ---------------------------------------------------------------- the call

class V4HTTPS(http.client.HTTPSConnection):
    """IPv4 only: the owner's allowlist in the Console holds the server's IPv4 address."""

    def connect(self):
        s = v4_socket(self.host, self.port)
        try:
            self.sock = self._context.wrap_socket(s, server_hostname=self.host)
        except BaseException:
            s.close()
            raise


class V4HTTP(http.client.HTTPConnection):
    def connect(self):
        self.sock = v4_socket(self.host, self.port)


def v4_socket(host, port):
    err = OSError("no address")
    for fam, kind, proto, _, addr in socket.getaddrinfo(host, port, socket.AF_INET, socket.SOCK_STREAM):
        s = socket.socket(fam, kind, proto)
        s.settimeout(CONNECT_TIMEOUT)
        try:
            s.connect(addr)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
            return s
        except OSError as e:
            s.close()
            err = e
    raise err


class Answer:
    """What one HTTP attempt came to. kind: 'ok' (200 with a body), 'http' (another status), 'lost' (sent, no whole answer: it may have
    been billed), 'unsent' (no connection)."""

    def __init__(self, kind, status=0, body=None, etype="", code="", retry=None, after=None):
        self.kind, self.status, self.body, self.etype, self.code, self.retry, self.after = kind, status, body, etype, code, retry, after
        self.message = ""


def call(api, secret, body, timeout):
    """One POST. No redirect is followed (http.client never does). The key goes into the header and nowhere else."""
    u = urllib.parse.urlsplit(api)
    data = json.dumps(body, ensure_ascii=False).encode("utf-8")
    if u.scheme == "https":
        ctx = ssl.create_default_context()
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        c = V4HTTPS(u.hostname, u.port or 443, context=ctx, timeout=timeout)
    else:
        c = V4HTTP(u.hostname, u.port, timeout=timeout)
    end = time.monotonic() + timeout
    try:
        try:
            c.connect()
        except Exception as e:  # noqa: BLE001 (no text of it is printed)
            return Answer("unsent", etype="tls" if isinstance(e, ssl.SSLError) else "baglanti")
        try:
            c.sock.settimeout(timeout)
            c.request("POST", PATH, body=data, headers={
                "authorization": "Bearer " + secret, "anthropic-version": API_VERSION, "content-type": "application/json",
                "accept": "application/json", "user-agent": "octoblast-spiker/1"})
            r = c.getresponse()
            got = bytearray()
            while True:
                left = end - time.monotonic()
                if left <= 0 or len(got) > BODY_MAX:
                    return Answer("lost", r.status, etype="zaman")
                if c.sock is not None:
                    c.sock.settimeout(left)
                b = r.read1(65536)
                if not b:
                    break
                got += b
        except Exception as e:  # noqa: BLE001
            return Answer("lost", etype="zaman" if isinstance(e, (socket.timeout, TimeoutError)) else "koptu")
    finally:
        c.close()
    try:
        d = json.loads(bytes(got).decode("utf-8"))
    except ValueError:
        d = None
    if r.status == 200:
        return Answer("ok", 200, d)
    a = Answer("http", r.status, d)
    e = d.get("error") if isinstance(d, dict) else None
    if isinstance(e, dict):
        a.etype = word(e.get("type"))
        det = e.get("details")
        a.code = word(det.get("error_code")) if isinstance(det, dict) and det.get("error_code") else ""
        a.message = str(e.get("message", ""))[:2000].lower()     # looked at (out_of_credit), never printed
    a.retry = {"true": True, "false": False}.get(r.getheader("x-should-retry"))
    try:
        a.after = max(0.0, float(r.getheader("retry-after")))
    except (TypeError, ValueError):
        a.after = None
    return a


def out_of_credit(a):
    """No money at Anthropic's side: a 402, the spend-cap code, or one of the messages of a 400 that names it."""
    if a.status == 402 or a.code == "enforced_spend_limit_reached" or a.etype == "billing_error":
        return True
    return a.status in (400, 403, 429) and any(t in a.message for t in ("credit balance", "usage limit", "spend limit", "spending limit"))


def cost_of(prices, usage):
    """Micro-dollars of an answer's usage numbers; None when they are not there."""
    if not isinstance(usage, dict) or not _int(usage.get("input_tokens"), 0, 10**9) or not _int(usage.get("output_tokens"), 0, 10**9):
        return None

    def n(k):
        return usage[k] if _int(usage.get(k), 0, 10**9) else 0
    usd = (n("input_tokens") * prices["input"] + n("output_tokens") * prices["output"]
           + n("cache_creation_input_tokens") * prices["cache_write"] + n("cache_read_input_tokens") * prices["cache_read"])
    return int(usd + 0.999)


# ---------------------------------------------------------------- the service

class Service:
    def __init__(self, a, secret, token, istem):
        self.api, self.secret, self.token, self.istem = a.api, secret, token.encode(), istem
        self.styles = tuple(istem["styles"])
        self.settings_path, self.run_dir = a.settings, a.run_dir
        self.timeout = a.timeout
        self.waits = RETRY_WAITS if a.api == API else tuple(w * a.wait_scale for w in RETRY_WAITS)
        self.jobs_dir = os.path.join(a.state_dir, "isler")
        os.makedirs(self.jobs_dir, mode=0o700, exist_ok=True)
        self.money = Money(os.path.join(a.state_dir, "para.json"))
        self.lock = threading.Lock()
        self.waiting = {}                    # key -> True: queued or being written
        self.q = queue.Queue()
        self.busy = False
        self.paused_until, self.paused_why = 0.0, ""
        self.full_until, self.full_why = 0.0, ""     # a dollar cap has no room for a whole match: "limit", not "off"
        self.last_error = None               # (unix, text)
        self.started = int(time.time())
        self.slots = threading.BoundedSemaphore(CONNS_MAX)
        for n in os.listdir(self.jobs_dir):
            if n.endswith(".tmp"):
                os.unlink(os.path.join(self.jobs_dir, n))
        self.prune()

    # -- job files: <key>.json {"st": "open" | "done" | "failed" | "acked", "try": paid requests, "t": unix, "style", "lines", "usage"}

    def job_path(self, key):
        return os.path.join(self.jobs_dir, key + ".json")

    def job(self, key):
        try:
            with open(self.job_path(key), encoding="utf-8") as f:
                d = json.load(f)
            if isinstance(d, dict) and d.get("st") in ("open", "done", "failed", "acked") and _int(d.get("try"), 0, 99):
                return d
        except FileNotFoundError:
            return None
        except (OSError, ValueError):
            pass
        return {"st": "failed", "try": TRIES_PAID, "t": 0}     # damaged: never paid for again

    def put_job(self, key, d):
        write_atomic(self.job_path(key), json.dumps(d, ensure_ascii=False) + "\n")

    def prune(self):
        old = time.time() - KEEP_DAYS * 86400
        for n in os.listdir(self.jobs_dir):
            p = os.path.join(self.jobs_dir, n)
            try:
                if os.stat(p).st_mtime < old:
                    os.unlink(p)
            except OSError:
                pass

    @staticmethod
    def kept(j, d):
        """What a job remembers through every state: the day it was last counted as a match, and that it was written again."""
        d.update({k: j[k] for k in ("gun", "yeniden") if k in j})
        return d

    # -- state

    def state(self):
        """(on|limit|off, why)"""
        ayar = read_settings(self.settings_path)
        if ayar is None:
            return "off", "ayar dosyası okunamadı"
        if not ayar["acik"]:
            return "off", "kapatıldı"
        if self.money.bad:
            return "off", "para defteri okunamadı"
        with self.money.lock:
            if self.money.d["kapali_gun"] == self.money.today():
                return "off", self.money.d["kapali_neden"]
            full = self.money.room(ayar, 1)
        if full:
            return "limit", full
        if time.time() < self.paused_until:
            return "off", self.paused_why
        if time.time() < self.full_until:
            return "limit", self.full_why
        return "on", ""

    def error(self, text):
        self.last_error = (int(time.time()), text)
        log("hata: " + text)

    def pause(self, secs, why):
        self.paused_until, self.paused_why = time.time() + secs, why

    def write_status(self):
        if not self.run_dir:
            return
        st, why = self.state()
        ayar = read_settings(self.settings_path) or {}
        with self.money.lock:
            g, m = self.money.spent()
        d = {"durum": st, "neden": why, "bugun": g, "ay": m, "ayar": ayar, "sirada": len(self.waiting), "yaziyor": self.busy, "model": self.istem["model"],
             "effort": ayar.get("effort") or self.istem["effort"], "basladi": self.started, "yazildi": int(time.time()), "son_hata": self.last_error}
        try:
            write_atomic(os.path.join(self.run_dir, "durum.json"), json.dumps(d, ensure_ascii=False) + "\n")
        except OSError:
            pass

    # -- requests of blt2-server

    def handle(self, r):
        op, key = r.get("op"), r.get("key")
        if op == "state":
            self.write_status()                  # every 20 s, also while a request is under way
            return {"r": self.state()[0]}
        if not (isinstance(key, str) and re.fullmatch(r"[0-9a-f]{32}", key)):
            return {"r": "bad"}
        if op == "ack":
            with self.lock:
                j = self.job(key)
                if j and j["st"] == "done":
                    self.put_job(key, self.kept(j, {"st": "acked", "try": j["try"], "t": j["t"]}))     # the texts are blt2-server's now
            return {"r": "ok"}
        if op != "write":
            return {"r": "bad"}
        style = r.get("style")                   # only the owner's trial names one (dene); blt2-server never does
        if style is not None and style not in self.styles:
            return {"r": "bad"}
        names = {}
        for n in r.get("names") if isinstance(r.get("names"), list) else []:
            if isinstance(n, dict) and _int(n.get("seat"), 0, 7) and isinstance(n.get("name"), str) and len(n["name"]) <= 40:
                names[n["seat"]] = n["name"]
        if r.get("v") != LIST_V or not list_ok(r.get("m")):
            return {"r": "failed"}
        with self.lock:
            if key in self.waiting:
                return {"r": "writing"}
            j = self.job(key)
            again = False
            if j:
                if j["st"] == "done":
                    return {"r": "done", "style": j["style"], "lines": j["lines"], "usage": j.get("usage")}
                # REV-ZS-9: blt2-server only asks when it has no lines, so asking for delivered ones means they went with their
                # replay and the match is stored again: written once more, never a third time
                again = j["st"] == "acked" and not j.get("yeniden")
                if not again and (j["st"] in ("failed", "acked") or j["try"] >= TRIES_PAID):
                    return {"r": "failed"}
            st = self.state()[0]
            if st != "on":
                return {"r": st}
            if len(self.waiting) >= QUEUE_MAX:
                return {"r": "busy"}
            if again:
                self.put_job(key, self.kept(j, {"st": "open", "try": 0, "t": int(time.time()), "yeniden": True}))
            self.waiting[key] = True
        self.q.put((key, names, r["m"], style))
        return {"r": "writing"}

    def serve_conn(self, c):
        try:
            c.settimeout(CONN_TIMEOUT)
            end = time.monotonic() + CONN_TIMEOUT
            b = bytearray()
            while not b.endswith(b"\n"):
                if len(b) > LINE_MAX or time.monotonic() > end:
                    return
                x = c.recv(65536)
                if not x:
                    return
                b += x
            p = bytes(b[:-1]).split(b" ", 2)
            if len(p) != 3 or not re.fullmatch(rb"[0-9a-f]{32}", p[1]):
                return
            want = hmac.new(self.token, REQ_LABEL + p[1] + b"\n" + p[2], hashlib.sha256).hexdigest().encode()
            if not hmac.compare_digest(want, p[0]):
                return                       # not blt2-server: no answer at all
            r = json.loads(p[2].decode("utf-8"))
            js = json.dumps(self.handle(r) if isinstance(r, dict) else {"r": "bad"}, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
            c.sendall(hmac.new(self.token, ANS_LABEL + p[1] + b"\n" + js, hashlib.sha256).hexdigest().encode() + b" " + js + b"\n")
        except (OSError, ValueError, KeyError, TypeError, RecursionError):
            pass
        finally:
            c.close()
            self.slots.release()

    # -- the writing thread

    def work(self):
        while True:
            try:
                key, names, m, style = self.q.get(timeout=60)
            except queue.Empty:
                self.write_status()
                continue
            self.busy = True
            self.write_status()
            try:
                self.one(key, names, m, style)
            except Exception as e:  # noqa: BLE001 (one match must not stop the program; only the class name is printed)
                self.error("beklenmeyen: " + word(type(e).__name__))
                self.pause(PAUSE_TROUBLE, "beklenmeyen hata")
            finally:
                self.busy = False
                with self.lock:
                    self.waiting.pop(key, None)
                self.write_status()

    def reserve(self, body):
        """The most this request can cost: every byte of it a token in, max_tokens out."""
        p = self.istem["usd_per_mtok"]
        return int(len(json.dumps(body, ensure_ascii=False).encode("utf-8")) * max(p["input"], p["cache_write"]) + body["max_tokens"] * p["output"]) + 1

    def one(self, key, names, m, style=None):
        ks = [key_of(x) for x in m]
        j = self.job(key) or {"st": "open", "try": 0, "t": int(time.time())}
        if j["st"] != "open":
            return
        if j.get("style") not in self.styles:                     # none yet, or one that an update took away
            j["style"] = style or random.SystemRandom().choice(self.styles)
        style = j["style"]
        effort = (read_settings(self.settings_path) or {}).get("effort") or self.istem["effort"]
        body = body_of(self.istem, user_text(self.istem, style, names, m), effort)
        speakers = speakers_of(m, names) if style in self.istem["speaker_styles"] else None
        check = ["".join(c for c in n if not is_dropped(c)) for n in names.values()]
        most = self.reserve(body)
        t0 = time.monotonic()
        total = {"input": 0, "output": 0, "usd": 0, "istek": 0}     # of every paid request of this writing
        while j["try"] < TRIES_PAID:
            ayar = read_settings(self.settings_path)
            if self.state()[0] != "on" or ayar is None:
                return                                   # switched off or full meanwhile: the match may be asked for again
            with self.money.lock:
                full = self.money.room(ayar, most)
                if full:
                    log("sınır: " + full)
                    if self.money.room(ayar, 1) == "":   # room for something, not for a whole match: the same as full
                        self.full_until, self.full_why = time.time() + PAUSE_TROUBLE, full + " (bir maçlık yer kalmadı)"
                    return
                day = self.money.today()
                before = j.get("gun", "")                # a match counts once a day and once a month, however many requests
                first = (int(before != day), int(before[:7] != day[:7]))
                self.money.add(day, most, 1, *first)
                self.money.save()                        # counted before a byte is sent
            j["try"] += 1
            j["gun"] = day
            self.put_job(key, j)
            a = self.attempt(body)
            usd = cost_of(self.istem["usd_per_mtok"], a.body.get("usage") if a.kind == "ok" and isinstance(a.body, dict) else None)
            free = a.kind in ("unsent", "http")          # no answer was made: nothing to pay
            with self.money.lock:
                if free:
                    self.money.add(day, 0 - most, -1, 0 - first[0], 0 - first[1])
                else:
                    self.money.add(day, usd - most if usd is not None else 0, 0)
                self.money.save()
            if free:
                j["try"] -= 1
                j["gun"] = before
                if not before:
                    del j["gun"]
                self.put_job(key, j) if j["try"] or before or j.get("yeniden") else self.drop_job(key)
                self.trouble(a)
                return
            lines, why, again = self.read(a, ks, check, speakers)
            secs = time.monotonic() - t0
            u = a.body.get("usage", {}) if a.kind == "ok" and isinstance(a.body, dict) else {}
            use = {"input": u.get("input_tokens", 0), "output": u.get("output_tokens", 0), "usd": (usd if usd is not None else most) / 10**6, "secs": round(secs, 1)}
            for k in ("input", "output", "usd"):
                total[k] += use[k] if isinstance(use[k], (int, float)) else 0
            total["istek"] += 1
            log("maç %s: %s, %d/%d satır, %.1f sn, %s, giriş %s çıkış %s jeton, %.4f dolar" % (
                key[:8], "yazıldı" if lines else why, len(lines), len(ks), secs, effort, use["input"], use["output"], use["usd"]))
            if lines:
                self.put_job(key, self.kept(j, {"st": "done", "try": j["try"], "t": int(time.time()), "style": style, "lines": lines,
                                                "usage": dict(total, secs=use["secs"], effort=effort)}))
                return
            self.error(why)
            if not again:
                break
        self.put_job(key, self.kept(j, {"st": "failed", "try": j["try"], "t": int(time.time())}))

    def drop_job(self, key):
        try:
            os.unlink(self.job_path(key))
        except OSError:
            pass

    def attempt(self, body):
        """The request, with few retries: only when nothing came of it (no connection, 5xx); never after a 4xx, never after a
        request that got lost on the way back (it may have been billed)."""
        for w in self.waits + (None,):
            a = call(self.api, self.secret, body, self.timeout)
            again = a.kind == "unsent" or (a.kind == "http" and a.status >= 500 and a.retry is not False)
            if not again or w is None:
                return a
            log("yeniden denenecek: %s" % self.what(a))
            time.sleep(min(RETRY_WAIT_MAX, max(w, a.after or 0.0)))
        return a

    @staticmethod
    def what(a):
        t = {"unsent": "bağlantı kurulamadı", "lost": "cevap yolda kaldı", "http": "HTTP %d" % a.status, "ok": "cevap"}[a.kind]
        return " ".join(x for x in (t, a.etype, a.code) if x)

    def trouble(self, a):
        """Nothing was made and nothing is owed. Whose fault it is decides how long to stay away."""
        w = self.what(a)
        self.error(w)
        if a.kind == "http" and out_of_credit(a):
            with self.money.lock:
                self.money.d["kapali_gun"], self.money.d["kapali_neden"] = self.money.today(), "Claude hesabında kredi ya da harcama sınırı bitti"
                self.money.save()
        elif a.kind == "http" and a.status == 429:
            self.pause(min(3600.0, max(60.0, a.after or 0.0)), "Claude çok istek var dedi")
        elif a.kind == "http" and 400 <= a.status < 500:
            self.pause(PAUSE_CONFIG, "Claude isteği reddetti: " + w)
        else:
            self.pause(PAUSE_TROUBLE, "Claude'a ulaşılamadı: " + w)

    def read(self, a, ks, names, speakers=None):
        """(good lines, why none, worth a second paid try)"""
        if a.kind == "lost":
            return [], self.what(a), True
        b = a.body
        if not isinstance(b, dict):
            return [], "cevap JSON değil", True
        stop = b.get("stop_reason")
        if stop == "refusal":
            return [], "Claude yazmak istemedi (refusal)", False
        if stop != "end_turn":
            return [], "yarım cevap (%s)" % word(stop), True
        texts = [c.get("text") for c in b.get("content", []) if isinstance(c, dict) and c.get("type") == "text"] if isinstance(b.get("content"), list) else []
        try:
            d = json.loads(texts[-1])
        except (IndexError, ValueError, TypeError, RecursionError):
            return [], "cevabın içi JSON değil", True
        good = good_lines(ks, d.get("lines") if isinstance(d, dict) else None, names, speakers)
        return good, "" if good else "kullanılabilir satır yok", True


def quiet_hooks():
    """An unforeseen exception prints its class name only: its text could hold a header or a name."""
    sys.excepthook = lambda t, v, tb: log("durdu: " + word(t.__name__))
    threading.excepthook = lambda x: log("iş parçacığı durdu: " + word(x.exc_type.__name__))


def loopback(s):
    host, _, port = s.rpartition(":")
    if host != "127.0.0.1" or not port.isdigit() or not 0 < int(port) < 65536:
        raise argparse.ArgumentTypeError("127.0.0.1:PORT")
    return host, int(port)


def test_api(s):
    u = urllib.parse.urlsplit(s)
    if s != API and (u.hostname != "127.0.0.1" or u.scheme not in ("http", "https") or not u.port or u.path not in ("", "/")):
        raise argparse.ArgumentTypeError("a test address is http(s)://127.0.0.1:PORT")
    return s


def serve(a):
    quiet_hooks()
    creds = a.creds or os.environ.get("CREDENTIALS_DIRECTORY", "")
    try:
        secret = read_secret(os.path.join(creds, "anahtar"), "anahtar")
        token = read_secret(os.path.join(creds, "token"), "token")
    except ValueError as e:
        log("başlamadı: %s" % e)             # our own text
        return 1
    sv = Service(a, secret, token, load_istem())
    del secret, token
    ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(a.listen)
    ls.listen(CONNS_MAX)
    signal.signal(signal.SIGTERM, lambda *_: os._exit(0))     # a request under way stays counted at its worst case
    threading.Thread(target=sv.work, daemon=True).start()
    st, why = sv.state()
    log("başladı: 127.0.0.1:%d, model %s, durum %s%s" % (a.listen[1], sv.istem["model"], st, " (%s)" % why if why else ""))
    sv.write_status()
    day = time.time()
    while True:
        c, _ = ls.accept()
        if not sv.slots.acquire(blocking=False):
            c.close()
            continue
        threading.Thread(target=sv.serve_conn, args=(c,), daemon=True).start()
        if time.time() - day > 86400:
            day = time.time()
            sv.prune()


# ---------------------------------------------------------------- the owner's tools

def ask(addr, token, d):
    nonce = secrets.token_hex(16).encode()
    js = json.dumps(d, ensure_ascii=False).encode("utf-8")
    with socket.create_connection(addr, timeout=5) as s:
        s.sendall(hmac.new(token, REQ_LABEL + nonce + b"\n" + js, hashlib.sha256).hexdigest().encode() + b" " + nonce + b" " + js + b"\n")
        b = b""
        while not b.endswith(b"\n"):
            x = s.recv(65536)
            if not x:
                raise ConnectionError
            b += x
    h, _, js = b[:-1].partition(b" ")
    if not hmac.compare_digest(hmac.new(token, ANS_LABEL + nonce + b"\n" + js, hashlib.sha256).hexdigest().encode(), h):
        raise ConnectionError
    return json.loads(js.decode("utf-8"))


# a match with invented names (14 moments): a throw and its revenge, two who die at the exit's edge with the key, a computer that robs and
# kicks Cem, a queue at the exit, a robbed robber. Consistent in itself, so that a running joke has something to run on. Every moment has
# the facts of Z-DIL2: how many live (8), where the fire came from (16), whether the round goes on (17); a steal its victim (18); Cem and
# Ali have won nothing so far (19).
DENEME_ADLAR = {0: "Ali", 1: "Bea", 2: "Cem", 3: "Dov"}
DENEME = [
    {"g": 1, "r": 1, "n": 2700, "s": 45, "k": [0, 11], "h": [[2, 5], [2, 2]], "c": 0xF0, "f": [[8, 6], [1, 1], [16, 0], [17, 0]]},
    {"g": 1, "r": 2, "n": 10412, "s": 27, "k": [4], "h": [[0, 3]], "c": 0xF0, "f": [[8, 6], [1, 12], [16, 1], [17, 0]]},
    {"g": 1, "r": 2, "n": 12930, "s": 69, "k": [16, 15], "h": [[8, 0]], "x": 5, "c": 0xF0, "f": [[8, 3], [2, 3], [14, 0], [16, 2], [17, 1]]},
    {"g": 1, "r": 3, "n": 16800, "s": 38, "k": [10], "h": [[3, 1], [1, 3]], "c": 0xF0, "f": [[8, 5], [9, 1], [16, 1], [17, 0]]},
    {"g": 1, "r": 4, "n": 20511, "s": 41, "k": [4], "h": [[3, 0]], "c": 0xF0, "f": [[8, 6], [1, 14], [16, 3], [17, 0]]},
    {"g": 1, "r": 5, "n": 27650, "s": 76, "k": [6], "x": 4, "c": 0xF0, "f": [[8, 4], [3, 2], [18, 6], [17, 1]]},
    {"g": 1, "r": 6, "n": 32100, "s": 52, "k": [3], "h": [[4, 2]], "c": 0xF0, "f": [[8, 5], [1, 6], [16, 0], [17, 0]]},
    {"g": 1, "r": 7, "n": 38210, "s": 30, "k": [5], "x": 1, "c": 0xF0, "f": [[8, 7], [12, 31], [18, 4], [17, 1]]},
    {"g": 1, "r": 9, "n": 44120, "s": 9, "k": [8, 0, 11], "h": [[0, 6], [0, 0]], "c": 0xF0, "f": [[8, 6], [6, 6], [16, 2], [17, 0]]},
    {"g": 1, "r": 11, "n": 56700, "s": 42, "k": [7], "h": [[8, 0], [8, 1], [8, 2]], "c": 0xF0, "f": [[8, 3], [15, 3], [16, 1], [17, 0], [19, 200]]},
    {"g": 1, "r": 14, "n": 73900, "s": 86, "k": [12, 6], "h": [[5, 1]], "x": 6, "c": 0xF0, "f": [[8, 2], [13, 1], [16, 3], [18, 5], [17, 1]]},
    {"g": 1, "r": 16, "n": 83600, "s": 71, "k": [6], "x": 0, "c": 0xF0, "f": [[8, 5], [12, 5], [18, 7], [17, 1], [19, 0]]},
    {"g": 1, "r": 18, "n": 94200, "s": 64, "k": [16], "h": [[3, 3]], "c": 0xF0, "f": [[8, 3], [2, 2], [14, 3], [16, 0], [17, 0]]},
    {"g": 1, "r": 20, "n": 103400, "s": 46, "k": [2, 14], "h": [[1, 0], [1, 2], [1, 3]], "c": 0xF0, "f": [[8, 1], [7, 1], [16, 0], [17, 0], [19, 200]]},
]


def dene(a):
    try:
        token = read_secret(a.token_file, "token").encode()
    except ValueError as e:
        print("olmadı: %s" % e)
        return 1
    req = {"op": "write", "key": secrets.token_hex(16), "v": LIST_V, "names": [{"seat": s, "name": n} for s, n in DENEME_ADLAR.items()], "m": DENEME}
    if a.style:
        req["style"] = a.style
    print("Uydurma adlı bir maç (%d an) Claude'a yazdırılıyor; bu gerçek ve paralı bir istektir." % len(DENEME), flush=True)
    end = time.monotonic() + a.wait
    while True:
        try:
            r = ask(a.connect, token, req)
        except (OSError, ValueError):
            print("olmadı: spiker servisi cevap vermiyor")
            return 1
        if r.get("r") not in ("writing", "busy") or time.monotonic() > end:
            break
        time.sleep(1)
    if r.get("r") != "done":
        print("olmadı: %s (nedeni: durum)" % {"off": "servis yazmıyor", "limit": "sınır dolu", "failed": "Claude'un cevabı kullanılamadı",
                                              "writing": "süre doldu, hâlâ yazıyor"}.get(r.get("r"), "beklenmeyen cevap"))
        return 1
    u = r.get("usage") or {}
    print("üslup: %s" % r["style"])
    if a.style and r["style"] != a.style:
        print("UYARI: istenen üslup %s; sunucudaki spiker eski, üslup seçemiyor (./spiker_kur.sh ile yenile)" % a.style)
    at = {key_of(x): x for x in DENEME}
    for l in r["lines"]:
        who = ""
        if _int(l.get("s"), 0, 7) and l["k"] in at:                  # magdur, eden: whose words they are, before the line
            code = seat_code(l["s"], at[l["k"]], DENEME_ADLAR)
            who = (DENEME_ADLAR[l["s"]] if code[0] == "P" else "bilgisayar " + code) + ": "
        print("  %-8s %s%s\n  %-8s %s%s" % (l["k"], who, l["tr"], "", who, l["en"]))
    print("satır:  %d / %d (denetimden geçen)" % (len(r["lines"]), len(DENEME)))
    print("çaba:   %s" % u.get("effort", "?"))
    print("süre:   %s sn\njeton:  giriş %s, çıkış %s (düşünme dahil)\nücret:  %.4f dolar (%s istek; günlük ve aylık sınıra sayıldı)" % (
        u.get("secs", "?"), u.get("input", "?"), u.get("output", "?"), u.get("usd", 0.0), u.get("istek", "?")))
    try:
        ask(a.connect, token, {"op": "ack", "key": req["key"]})
    except (OSError, ValueError):
        pass
    return 0


def durum(a):
    try:
        with open(os.path.join(a.run_dir, "durum.json"), encoding="utf-8") as f:
            d = json.load(f)
        ay, g, m = d["ayar"], d["bugun"], d["ay"]
        w = {"on": "AÇIK", "limit": "SINIR DOLU", "off": "YAZMIYOR"}[d["durum"]]
        print("spiker:        %s%s, model %s, çaba %s" % (w, " (%s)" % d["neden"] if d["neden"] else "", d["model"], d.get("effort", "?")))
        print("spiker bugün:  %d maç, %d istek, %.2f dolar (sınır %s istek, %s dolar; gün UTC)" % (
            g["mac"], g["istek"], g["usd"] / 1e6, ay.get("gunluk_mac", "?"), ay.get("gunluk_dolar", "?")))
        print("spiker bu ay:  %d maç, %d istek, %.2f dolar (sınır %s dolar)" % (m["mac"], m["istek"], m["usd"] / 1e6, ay.get("aylik_dolar", "?")))
        e = d.get("son_hata")
        print("spiker hatası: %s" % ("yok" if not e else "%s UTC: %s" % (time.strftime("%d.%m %H:%M", time.gmtime(e[0])), e[1])))
        if time.time() - d["yazildi"] > 300:
            print("UYARI:         spiker durumu %d dakikadır yenilenmedi (servis takılı ya da kapalı)" % ((time.time() - d["yazildi"]) // 60))
    except (OSError, ValueError, KeyError, TypeError):
        print("spiker:        durum dosyası yok (servis çalışmıyor)")
    return 0


def main():
    p = argparse.ArgumentParser(description="Octoblast spiker")
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("serve")
    s.add_argument("--listen", type=loopback, required=True)
    s.add_argument("--state-dir", required=True)
    s.add_argument("--settings", required=True)
    s.add_argument("--run-dir", default="")
    s.add_argument("--creds", default="")
    s.add_argument("--api", type=test_api, default=API)
    s.add_argument("--timeout", type=float, default=CALL_TIMEOUT)
    s.add_argument("--wait-scale", type=float, default=1.0, help="tests only (needs --api)")
    d = sub.add_parser("dene")
    d.add_argument("--connect", type=loopback, required=True)
    d.add_argument("--token-file", required=True)
    d.add_argument("--wait", type=float, default=600.0)
    d.add_argument("--style")
    d = sub.add_parser("durum")
    d.add_argument("--run-dir", required=True)
    a = p.parse_args()
    if a.cmd == "dene" and a.style and a.style not in load_istem()["styles"]:
        p.error("--style: " + " ".join(load_istem()["styles"]))
    return {"serve": serve, "dene": dene, "durum": durum}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
