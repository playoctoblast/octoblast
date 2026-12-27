#!/usr/bin/env python3
"""android_station.py -- AND-12 (docs/v35/AND-12.md): an Android TEST app as a station of the desktop gates.

Library for android/tools/and12_run.py (and for any gate that wants a phone or an emulator as one more station). Nothing here
runs a game; it drives the app of this repository's TEST build through the automation port, exactly as the desktop gates drive
the desktop app (app20/tools/u3_flow.py App protocol), only over `adb forward`.

What it is made of
  * Target          one adb target addressed ALWAYS by serial (`adb -s SERIAL ...`), on an adb server of its own (default port
                    5039: the default server 5037 and the second one 5038 belong to other work and are never started, stopped
                    or listed). An emulator serial (emulator-NNNN) is the default; a physical device needs allow_device=True
                    (the tools never set it by themselves: it is a flag of the command line, `--allow-device`).
  * Avd             the job's own emulator AVD (name blt2_test_and12): created from the system image that is already installed
                    (no download), started headless with the memory limits of the project (CPU_PROTOCOL / 15 Nov 2026), stopped
                    again. The existing AVDs of other projects are never touched.
  * AndroidStation  a u3_flow.App whose app is the TEST APK on a Target. The settings of the run go in as `am start -e KEY VALUE`
                    string extras (BLT2_*, NDS_*, SDL_*): the TEST app (debuggable AND manifest channel "test") puts them into its
                    process environment before its native side starts (OctoblastActivity.applyTestEnv). The live app has none of this.
  * pure helpers    frame log -> CSV, digest parse / compare, memory guard parsing, `am start` command line: unit-tested by
                    android/tools/and12_selftest.py (a ctest, no device).
Contacts nothing but 127.0.0.1 and the one emulator (its host alias 10.0.2.2 is this Mac).
"""
import hashlib
import json
import os
import re
import shlex
import socket
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))

SDK = os.environ.get("ANDROID_HOME") or os.path.expanduser("~/Library/Android/sdk")
ADB = os.path.join(SDK, "platform-tools", "adb")
EMULATOR = os.path.join(SDK, "emulator", "emulator")
ADB_SERVER_PORT = 5039             # this job's own adb server (never 5037 / 5038)
AVD_NAME = "blt2_test_and12"
EMU_CONSOLE_PORT = 5584            # serial emulator-5584 (console port; adb port 5585): high in the range, away from other emulators
EMU_SERIAL = "emulator-%d" % EMU_CONSOLE_PORT
EMU_RAM_MB = 2048                  # the brief: at most 2 GB
SYSIMG_REL = "system-images/android-36/google_apis/arm64-v8a/"
ACTIVITY_CLASS = "com.octoblast.app.OctoblastActivity"   # the class keeps its package whatever the application id
DEFAULT_PKG = "com.octoblast.app.test.and12"   # the job's own TEST application id (build_nogradle.sh OCTOBLAST_APP_ID)
FORBIDDEN_PKG_ON_DEVICE = "com.octoblast.app.test"   # the owner's TEST app on a physical phone: never touched by an automated run
JOB_PKG_PREFIX = FORBIDDEN_PKG_ON_DEVICE + "."
ENV_NAME_RE = re.compile(r"^(BLT2|NDS|SDL)_[A-Z0-9_]+$")   # the same rule as OctoblastActivity.applyTestEnv
def _project_dir():
    """The owner's project folder next to the repository (outside git; its tools/cpu/ holds the CPU protocol files):
    BLT2_PROJECT_DIR, else the first bomberman-lt2/ with a tools/cpu/ beside ROOT or one or two folders above it (job worktrees
    live in wt/). [3.7 V-EKSIK] no absolute home path in the file: the public tree carries it (andsec_apk_check.py imports it).
    Not found: the default path below does not exist, so read_cpu_lock() answers None and the emulator start refuses (held)."""
    env = os.environ.get("BLT2_PROJECT_DIR")
    if env:
        return env
    d = ROOT
    for _ in range(3):
        d = os.path.dirname(d)
        c = os.path.join(d, "bomberman-lt2")
        if os.path.isdir(os.path.join(c, "tools", "cpu")):
            return c
    return os.path.join(os.path.dirname(ROOT), "bomberman-lt2")


PROJ = _project_dir()   # the owner's project folder (outside git): tools/cpu/
CPU_LOCK = os.path.join(PROJ, "tools", "cpu", "cpu.lock")   # tools/cpu/CPU_PROTOCOL.md: `free` or `<TAG> <HH:MM:SS>` (an exclusive timing run)


def lg(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


# ───────────────────────────────────────── pure helpers (unit-tested) ─────────────────────────────────────────

def parse_memory_pressure(text):
    """`memory_pressure` -> free percentage (int) or None."""
    m = re.search(r"free percentage:\s*(\d+)%", text or "")
    return int(m.group(1)) if m else None


def parse_swap_used_mb(text):
    """`sysctl vm.swapusage` -> used MB (float) or None."""
    m = re.search(r"used\s*=\s*([0-9.]+)([MG])", text or "")
    if not m:
        return None
    v = float(m.group(1))
    return v * 1024 if m.group(2) == "G" else v


def memory_state():
    """(free_pct, swap_used_mb) of this Mac right now."""
    try:
        mp = subprocess.run(["memory_pressure"], capture_output=True, text=True, timeout=30).stdout
        sw = subprocess.run(["sysctl", "vm.swapusage"], capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return None, None
    return parse_memory_pressure(mp), parse_swap_used_mb(sw)


def memory_ok_to_start(free_pct, swap_mb, min_free=40, max_swap=2500):
    """The emulator's start rule (brief, CPU protocol 22 Nov): >= 40 % free and swap used < 2500 M."""
    return free_pct is not None and swap_mb is not None and free_pct >= min_free and swap_mb < max_swap


def memory_must_stop(swap_mb, limit=3000):
    """The emulator's stop rule: swap used past 3000 M."""
    return swap_mb is not None and swap_mb > limit


def check_env_names(env):
    """The names the TEST app accepts as extras; returns the list of refused names (a typo is better found here than as a silent no-op)."""
    return [k for k in env if not ENV_NAME_RE.match(k)]


def am_start_argv(pkg, env, extras=None):
    """The `am start` argument list (before shell quoting) for a cold start of the TEST app with `env` as string extras."""
    argv = ["am", "start", "-W", "-n", "%s/%s" % (pkg, ACTIVITY_CLASS)]
    for k in sorted(env):
        argv += ["-e", k, str(env[k])]
    for k, v in sorted((extras or {}).items()):   # non-environment extras (octoblast_* test hooks of the activity): -e as well
        argv += ["-e", k, str(v)]
    return argv


def shell_line(argv):
    """`adb shell` joins its arguments into one device shell line: quote every word."""
    return " ".join(shlex.quote(a) for a in argv)


def frame_log_to_csv(text):
    """NDS_FRAME_LOG text (wp2/src/frame_logs.h: `F frame vblank9 t_us emu_us drain_us [P probes...]`) -> (csv text, summary dict).
    The summary is information only (no verdict): frames, wall seconds, FPS over the log, p50 / p99 / max of the frame interval
    and of emu_us in ms."""
    rows = []
    for line in (text or "").splitlines():
        if not line.startswith("F "):
            continue
        t = line.split()
        if len(t) < 6:
            continue
        try:
            rows.append(tuple(int(x) for x in t[1:6]))
        except ValueError:
            continue
    out = ["frame,vblank9,t_us,emu_us,drain_us"] + [",".join(str(x) for x in r) for r in rows]
    s = {"frames": len(rows)}
    if len(rows) > 2:
        span = (rows[-1][2] - rows[0][2]) / 1e6
        ivl = sorted((b[2] - a[2]) / 1000.0 for a, b in zip(rows, rows[1:]))
        emu = sorted(r[3] / 1000.0 for r in rows)
        pick = lambda v, q: v[min(len(v) - 1, int(len(v) * q))]   # noqa: E731
        s.update({"span_s": round(span, 2), "fps": round((len(rows) - 1) / span, 3) if span > 0 else None,
                  "interval_ms_p50": round(pick(ivl, 0.5), 2), "interval_ms_p99": round(pick(ivl, 0.99), 2),
                  "interval_ms_max": round(ivl[-1], 2), "emu_ms_p50": round(pick(emu, 0.5), 2),
                  "emu_ms_p99": round(pick(emu, 0.99), 2)})
    return "\n".join(out) + "\n", s


DIGEST_FIELDS = ("rng", "scene", "recs", "objs")


def parse_digest_text(text):
    """BLT2_REPLAY_DIGEST text: `D <epoch> <kind> <n> k=v ...` -> {(kind-or-epoch, n): {k: v}} (the same keys as and3_phone_gate)."""
    d = {}
    for line in (text or "").splitlines():
        if not line.startswith("D "):
            continue
        t = line.split()
        try:
            d[(t[2], int(t[3]))] = dict(x.split("=", 1) for x in t[4:] if "=" in x)
        except (IndexError, ValueError):
            continue
    return d


def compare_digests(a, b):
    """Ruling 133: every common set, rng / scene / recs / objs; ANY difference is a FAIL."""
    common = sorted(set(a) & set(b))
    cnt, first = {}, {}
    for k in common:
        for f in DIGEST_FIELDS:
            if a[k].get(f) != b[k].get(f):
                cnt[f] = cnt.get(f, 0) + 1
                first.setdefault(f, k)
    return {"common": len(common), "a_sets": len(a), "b_sets": len(b), "diff": cnt, "first": first}


def is_emulator_serial(serial):
    return bool(re.match(r"^emulator-\d+$", serial or ""))


# [AND-SEC part B] two guards of the install / start path (REV-AND12-5, REV-AND12-4 of docs/release/ACIK_ISLER.md)

def parse_badging_package(text):
    """`aapt2 dump badging` text -> the application id of the APK (the `package: name='...'` line) or None."""
    m = re.search(r"^package:\s+name='([^']*)'", text or "", re.M)
    return m.group(1) if m and m.group(1) else None


def aapt2_path():
    """The newest aapt2 of the installed SDK's build-tools (None if there is none: nothing is downloaded)."""
    import glob

    def ver(p):
        return [int(x) if x.isdigit() else 0 for x in re.split(r"[.\-]", os.path.basename(os.path.dirname(p)))]
    c = sorted(glob.glob(os.path.join(SDK, "build-tools", "*", "aapt2")), key=ver)
    return c[-1] if c else None


def _run_aapt(argv):
    r = subprocess.run(argv, capture_output=True, text=True, timeout=60)
    return r.stdout if r.returncode == 0 else ""


def apk_package_name(apk, run=None):
    """The application id INSIDE the APK file (aapt2 dump badging). `run(argv) -> text` is injectable for the unit test.
    Returns None when the file is missing, aapt2 is missing or the answer holds no package line."""
    if not apk or not os.path.isfile(apk):
        return None
    tool = aapt2_path() if run is None else "aapt2"
    if tool is None:
        return None
    try:
        return parse_badging_package((run or _run_aapt)([tool, "dump", "badging", apk]))
    except (OSError, subprocess.SubprocessError):
        return None


def check_apk_package(apk, pkg, run=None):
    """REV-AND12-5: the APK about to be installed (`adb install -r`: the data of an app with the same id stays) must carry exactly the
    application id the Target was made for. Raises SystemExit (the same style as the other refusals) on a mismatch or when the id
    cannot be read: a file that cannot be judged is not installed."""
    got = apk_package_name(apk, run)
    if got is None:
        raise SystemExit("refusing to install %s: its application id cannot be read (aapt2 dump badging); nothing is installed" % apk)
    if got != pkg:
        raise SystemExit("refusing to install %s: it is the package %s but this target is %s (an install over another app keeps and may "
                         "break its data); nothing is installed" % (apk, got, pkg))
    return got


def parse_cpu_lock(text):
    """cpu.lock text -> None when it reads exactly `free`, else the holder's tag line (an unreadable or empty file counts as held)."""
    t = (text or "").strip()
    return None if t == "free" else (t or "unreadable")


def cpu_lock_allows_start(text, own_tag=None):
    """REV-AND12-4: an emulator run is heavy (CPU_PROTOCOL: take a slot, and cpu.lock must read `free`: no exclusive timing run is going on).
    Allowed only when the lock is free, or held under the caller's own tag (`own_tag`: the first word of the holder line)."""
    holder = parse_cpu_lock(text)
    if holder is None:
        return True
    return bool(own_tag) and holder.split()[0] == own_tag


def read_cpu_lock(path=CPU_LOCK):
    try:
        with open(path) as f:
            return f.read()
    except OSError:
        return None   # unreadable -> held


# ───────────────────────────────────────── adb target ─────────────────────────────────────────

class Target:
    """One adb target by serial, on this job's own adb server."""

    def __init__(self, serial=EMU_SERIAL, pkg=DEFAULT_PKG, adb_port=ADB_SERVER_PORT, allow_device=False):
        if not is_emulator_serial(serial) and not allow_device:
            raise SystemExit("refusing %r: it is not an emulator serial (a physical phone needs --allow-device; AND-12 runs never use one)" % serial)
        if not is_emulator_serial(serial) and not pkg.startswith(JOB_PKG_PREFIX):
            # only a job-own id (com.octoblast.app.test.<suffix>) may be installed/uninstalled/cleared on a physical device;
            # the live app (com.octoblast.app) and the owner's TEST app (com.octoblast.app.test) are never touched (their saves live in app-private data)
            raise SystemExit("refusing the package %s on a physical device (only a job-own %s<suffix> id is allowed; the live app and the owner's TEST app are never touched)" % (pkg, JOB_PKG_PREFIX))
        self.serial, self.pkg, self.adb_port = serial, pkg, adb_port
        self.files = "/data/user/0/%s/files" % pkg
        self.env = dict(os.environ)
        self.env["ANDROID_ADB_SERVER_PORT"] = str(adb_port)
        self.env.pop("ANDROID_SERIAL", None)

    @property
    def act(self):
        return "%s/%s" % (self.pkg, ACTIVITY_CLASS)

    def adb(self, *a, inp=None, timeout=90, check=True, raw=False):
        r = subprocess.run([ADB, "-s", self.serial] + list(a), input=inp, env=self.env, capture_output=True, timeout=timeout)
        if check and r.returncode != 0:
            raise RuntimeError("adb %s: rc %d %s" % (a[0] if a else "", r.returncode, r.stderr.decode(errors="replace")[:300]))
        return r.stdout if raw else r.stdout.decode(errors="replace")

    def shell(self, argv, **kw):
        return self.adb("shell", shell_line(argv) if isinstance(argv, (list, tuple)) else argv, **kw)

    def run_as(self, cmd, inp=None, timeout=180, check=True):
        """A command in the TEST app's sandbox (run-as; cwd = /data/user/0/<pkg>); binary stdin (bytes or a local path) / stdout."""
        line = "run-as %s sh -c %s" % (self.pkg, shlex.quote(cmd))
        base = [ADB, "-s", self.serial]
        if isinstance(inp, str):
            with open(inp, "rb") as fh:
                r = subprocess.run(base + ["shell", "-T", line], stdin=fh, env=self.env, capture_output=True, timeout=timeout)
        elif inp is not None:
            r = subprocess.run(base + ["shell", "-T", line], input=inp, env=self.env, capture_output=True, timeout=timeout)
        else:
            r = subprocess.run(base + ["exec-out", line], env=self.env, capture_output=True, timeout=timeout)
        if check and r.returncode != 0:
            raise RuntimeError("run-as %s: rc %d %s" % (cmd[:60], r.returncode, r.stderr.decode(errors="replace")[:300]))
        return r.stdout

    def push_file(self, local, rel):
        with open(local, "rb") as f:
            data = f.read()
        want = hashlib.sha256(data).hexdigest()
        d = os.path.dirname(rel)
        got = ""
        for _try in range(4):   # a small stream is sometimes cut short: check by sha256, retry
            self.run_as("umask 077; mkdir -p files/%s && cat > files/%s" % (d, rel), inp=local, check=False)
            got = self.run_as("sha256sum files/%s 2>/dev/null" % rel, check=False).decode().split(" ")[0].strip()
            if got == want:
                return
            time.sleep(1.0)
        raise RuntimeError("push %s: sha256 %s of %d bytes" % (rel, got, len(data)))

    def size_of(self, rel):
        out = self.run_as("wc -c < files/%s 2>/dev/null" % shlex.quote(rel), check=False).decode().strip()
        return int(out) if out.isdigit() else 0

    def pid(self):
        out = self.adb("shell", "pidof", self.pkg, check=False).strip()
        return int(out.split()[0]) if out else 0

    def now(self):
        return float(self.adb("shell", "date", "+%s").strip())

    def logcat(self, path, tags=("octoblast", "SDL", "AndroidRuntime", "DEBUG")):
        """The device's log (this app's tags and the crash buffers) into `path`; returns the line count."""
        args = ["logcat", "-d", "-v", "epoch"] + ["%s:*" % t for t in tags] + ["*:S"]
        out = self.adb(*args, check=False, timeout=120)
        with open(path, "w") as f:
            f.write(out)
        return out.count("\n")

    def screencap(self, path):
        data = self.adb("exec-out", "screencap", "-p", raw=True, timeout=60, check=False)
        if len(data) < 100:
            return None
        with open(path, "wb") as f:
            f.write(data)
        return path

    def forward(self, port):
        self.adb("forward", "tcp:%d" % port, "tcp:%d" % port)

    def unforward(self, port):
        self.adb("forward", "--remove", "tcp:%d" % port, check=False)

    def installed(self):
        return self.pkg in self.adb("shell", "pm", "list", "packages", self.pkg, check=False)

    def install(self, apk, aapt_run=None):
        check_apk_package(apk, self.pkg, aapt_run)   # [AND-SEC B, REV-AND12-5] the id inside the APK must be this target's id
        out = self.adb("install", "-r", "-t", apk, timeout=300)
        if "Success" not in out:
            raise RuntimeError("install: " + out[:200])

    def uninstall(self):
        return self.adb("uninstall", self.pkg, check=False)

    def kill_server(self):
        """Stops this job's own adb server (the port of THIS target only)."""
        subprocess.run([ADB, "kill-server"], env=self.env, capture_output=True, timeout=30)


# ───────────────────────────────────────── the job's emulator ─────────────────────────────────────────

AVD_CONFIG = """avd.ini.encoding=UTF-8
AvdId=%(name)s
avd.ini.displayname=%(name)s
PlayStore.enabled=no
abi.type=arm64-v8a
disk.dataPartition.size=6G
fastboot.forceColdBoot=yes
hw.accelerometer=no
hw.arc=false
hw.audioInput=no
hw.audioOutput=no
hw.battery=no
hw.camera.back=none
hw.camera.front=none
hw.cpu.arch=arm64
hw.cpu.ncore=4
hw.dPad=no
hw.device.manufacturer=Generic
hw.device.name=medium_phone
hw.gps=no
hw.gpu.enabled=yes
hw.gpu.mode=swiftshader_indirect
hw.initialOrientation=landscape
hw.keyboard=yes
hw.lcd.density=280
hw.lcd.height=720
hw.lcd.width=1600
hw.mainKeys=no
hw.ramSize=%(ram)d
hw.sdCard=no
hw.sensors.orientation=no
hw.trackBall=no
image.sysdir.1=%(sysimg)s
runtime.network.latency=none
runtime.network.speed=full
showDeviceFrame=no
tag.display=Google APIs
tag.id=google_apis
target=android-36
vm.heapSize=256
"""


class Avd:
    """The job's own emulator. Never touches another AVD."""

    def __init__(self, name=AVD_NAME, serial=EMU_SERIAL, console_port=EMU_CONSOLE_PORT, adb_port=ADB_SERVER_PORT):
        self.name, self.serial, self.console_port, self.adb_port = name, serial, console_port, adb_port
        self.home = os.path.expanduser("~/.android/avd")
        self.dir = os.path.join(self.home, name + ".avd")
        self.proc = None
        self.log_path = None
        self.watch_stop = threading.Event()
        self.killed_for_swap = False

    def exists(self):
        return os.path.isfile(os.path.join(self.dir, "config.ini")) and os.path.isfile(os.path.join(self.home, self.name + ".ini"))

    def create(self):
        """Writes the AVD by hand (no cmdline-tools / avdmanager needed, nothing is downloaded). Refuses a name that exists and is not ours."""
        img = os.path.join(SDK, SYSIMG_REL)
        if not os.path.isfile(os.path.join(img, "system.img")):
            raise SystemExit("the android-36 arm64 system image is not installed under %s (nothing is downloaded: report to the owner)" % img)
        if self.name != AVD_NAME:
            raise SystemExit("this tool only creates the AVD %s" % AVD_NAME)
        if self.exists():
            return False
        os.makedirs(self.dir, exist_ok=True)
        with open(os.path.join(self.dir, "config.ini"), "w") as f:
            f.write(AVD_CONFIG % {"name": self.name, "ram": EMU_RAM_MB, "sysimg": SYSIMG_REL})
        with open(os.path.join(self.home, self.name + ".ini"), "w") as f:
            f.write("avd.ini.encoding=UTF-8\npath=%s\npath.rel=avd/%s.avd\ntarget=android-36\n" % (self.dir, self.name))
        return True

    def start(self, out_dir, boot_timeout=420, gpu="swiftshader_indirect", cpu_lock_path=CPU_LOCK, cpu_lock_own_tag=None):
        lock = read_cpu_lock(cpu_lock_path)   # [AND-SEC B, REV-AND12-4] no emulator next to an exclusive timing run
        if not cpu_lock_allows_start(lock, cpu_lock_own_tag):
            raise SystemExit("not starting the emulator: cpu.lock reads %r (an exclusive timing run is going on, or the file cannot be read; "
                             "CPU_PROTOCOL.md): wait until it reads `free`" % (parse_cpu_lock(lock),))
        free, swap = memory_state()
        if not memory_ok_to_start(free, swap):
            raise SystemExit("not starting the emulator: %s %% free, swap used %s M (needs >= 40 %% and < 2500 M)" % (free, swap))
        self.create()
        env = dict(os.environ)
        env["ANDROID_ADB_SERVER_PORT"] = str(self.adb_port)
        env["ANDROID_AVD_HOME"] = self.home
        os.makedirs(out_dir, exist_ok=True)
        self.log_path = os.path.join(out_dir, "emulator.log")
        cmd = [EMULATOR, "-avd", self.name, "-port", str(self.console_port), "-no-window", "-no-audio", "-no-boot-anim",
               "-no-snapshot", "-memory", str(EMU_RAM_MB), "-gpu", gpu, "-no-metrics"]
        lg("emulator: %s" % " ".join(cmd))
        self.proc = subprocess.Popen(cmd, env=env, stdout=open(self.log_path, "w"), stderr=subprocess.STDOUT, start_new_session=True)
        t = Target(self.serial, "x.y", self.adb_port)
        deadline = time.time() + boot_timeout
        booted = False
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError("the emulator exited early (rc %s): see %s" % (self.proc.returncode, self.log_path))
            try:
                out = t.adb("shell", "getprop", "sys.boot_completed", check=False, timeout=15).strip()
                if out == "1":
                    booted = True
                    break
            except Exception:   # noqa: BLE001
                pass
            time.sleep(3)
        if not booted:
            self.stop()
            raise RuntimeError("the emulator did not finish booting in %d s" % boot_timeout)
        threading.Thread(target=self._watch, daemon=True).start()
        lg("emulator %s booted (RAM %d MB, headless, no audio)" % (self.serial, EMU_RAM_MB))
        return t

    def _watch(self):
        while not self.watch_stop.wait(20):
            _free, swap = memory_state()
            if memory_must_stop(swap):
                lg("emulator: swap used %s M > 3000 M: stopping the emulator (CPU protocol)" % swap)
                self.killed_for_swap = True
                self.stop()
                return

    def stop(self):
        self.watch_stop.set()
        env = dict(os.environ)
        env["ANDROID_ADB_SERVER_PORT"] = str(self.adb_port)
        try:
            subprocess.run([ADB, "-s", self.serial, "emu", "kill"], env=env, capture_output=True, timeout=30)
        except Exception:   # noqa: BLE001
            pass
        if self.proc is not None:
            try:
                self.proc.wait(timeout=40)
            except subprocess.TimeoutExpired:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
            self.proc = None

    def running(self):
        return self.proc is not None and self.proc.poll() is None


# ───────────────────────────────────────── the app as a gate station ─────────────────────────────────────────

class AndroidStation:
    """The TEST app on a Target with the interface of app20/tools/u3_flow.App that the gates use (start / cmd / wait_state / quit ...).
    It subclasses u3_flow.App lazily (that module is imported by the caller: `AndroidStation.bind(U)`), so this library imports
    without the desktop gate tree (the unit test needs only the pure helpers)."""

    @staticmethod
    def bind(U):
        class _Station(U.App):
            def __init__(self, name, args, port, runner_port, target, runner_env=None, extra_env=None, settings=None, tile=1):
                super().__init__(name, args, port, tile, extra_env=extra_env, runner_port=runner_port, runner_env=runner_env,
                                 lobby_port=args.port, saves=False)
                self.t = target
                self.settings = settings or {}

            def env_dict(self):
                """What goes into the start command: the same set the desktop gates give a desktop station, minus what only a desktop has."""
                files = self.t.files
                env = {
                    "BLT2_APP_DEBUG_PORT": str(self.port),
                    "BLT2_LOBBY_PORT": str(self.lobby_port),
                    "BLT2_AUTO_STATUS": files + "/status.jsonl",
                    "BLT2_NO_EXTERNAL_OPEN": "1",
                    "BLT2_RUNNER_DEBUG_PORT": str(self.runner_port),
                    "BLT2_RUNNER_ENV": ",".join(self.runner_env),
                    "BLT2_MENU_SFX": "1",
                    # an emulator has no audio device: the session's own driver is "dummy" there (the run is not a timing run)
                }
                env.update(self.extra_env)
                bad = check_env_names(env)
                if bad:
                    raise SystemExit("start command: names the TEST app would ignore: %s" % bad)
                return env

            def start(self, fresh=True):
                os.makedirs(self.dir, exist_ok=True)
                t = self.t
                t.adb("shell", "am", "force-stop", t.pkg)
                time.sleep(0.5)
                t.run_as("umask 077; mkdir -p files", check=False)   # a fresh install has no files folder until the app creates it
                if fresh:
                    t.run_as("rm -f files/status.jsonl files/dig_*.txt files/octoblast.log files/frames_*.log", check=False)
                t.run_as("umask 077; cat > files/launcher_settings.json", inp=json.dumps(self.settings).encode())
                # no octoblast_test_env.txt: the settings travel in the start command (a stale file of an older run would be read too)
                t.run_as("rm -f files/octoblast_test_env.txt", check=False)
                for p in (self.port, self.runner_port):
                    t.forward(p)
                self.t_start = time.time()
                self.start_argv = am_start_argv(t.pkg, self.env_dict())
                t.adb("shell", shell_line(self.start_argv), timeout=120)
                deadline = time.time() + 90
                while time.time() < deadline:
                    if self.connect():
                        return True
                    time.sleep(0.5)
                return False

            def connect(self):
                try:
                    self.sock = socket.create_connection(("127.0.0.1", self.port), timeout=2)
                    self.sock.settimeout(30)
                    self.buf = b""
                    self.cmd("ping")
                    return True
                except (OSError, RuntimeError, ValueError):
                    self.sock = None
                    return False

            def reconnect(self, timeout=30):
                deadline = time.time() + timeout
                while time.time() < deadline:
                    if self.connect():
                        return True
                    time.sleep(0.5)
                return False

            def quit(self):
                try:
                    self.cmd("quit")
                except Exception:   # noqa: BLE001
                    pass
                t0 = time.time()
                while time.time() - t0 < 20 and self.t.pid():
                    time.sleep(0.5)
                if self.t.pid():
                    self.t.adb("shell", "am", "force-stop", self.t.pkg, check=False)
                    return "timeout (force-stop)"
                return 0

            def kill9(self):
                self.t.adb("shell", "am", "force-stop", self.t.pkg, check=False)

            def pull(self, rel, local):
                data = self.t.run_as("cat files/%s" % rel, check=False)
                with open(local, "wb") as f:
                    f.write(data)
                return len(data)

        return _Station
